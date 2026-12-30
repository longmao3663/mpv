/*
 * YU Player Core P5A/P5B DisplayOutputManager implementation.
 * Pure C11, zero real OS display mode switching calls.
 */

#include "player/yu/output_manager.h"

#include <stdio.h>
#include <string.h>

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0)
        return;
    snprintf(dst, dst_sz, "%s", src ? src : "");
}

const char *yu_output_tx_state_name(enum yu_output_tx_state s)
{
    switch (s) {
    case YU_OUT_ORDINARY:         return "ordinary";
    case YU_OUT_PREFLIGHT:        return "preflight";
    case YU_OUT_APPLYING:         return "applying";
    case YU_OUT_ACTIVE:           return "active";
    case YU_OUT_RECOVERING:       return "recovering";
    case YU_OUT_RESTORING:        return "restoring";
    case YU_OUT_RECOVERY_PENDING: return "recovery_pending";
    default:                      return "recovery_pending";
    }
}

const char *yu_present_result_name(enum yu_present_result r)
{
    switch (r) {
    case YU_PRESENT_NONE:           return "none";
    case YU_PRESENT_ACCEPTED:       return "accepted";
    case YU_PRESENT_SKIPPED:        return "skipped";
    case YU_PRESENT_FAILED:         return "failed";
    case YU_PRESENT_STATE_MISMATCH: return "presented_state_mismatch";
    case YU_PRESENT_CANCELED:       return "canceled";
    default:                        return "none";
    }
}

const char *yu_lease_state_name(enum yu_lease_state s)
{
    switch (s) {
    case YU_LEASE_NONE:             return "none";
    case YU_LEASE_HELD:             return "held";
    case YU_LEASE_EXPIRED:          return "expired";
    case YU_LEASE_REVOKED:          return "revoked";
    case YU_LEASE_RECOVERY_PENDING: return "recovery_pending";
    default:                        return "none";
    }
}

const char *yu_recovery_state_name(enum yu_recovery_state s)
{
    switch (s) {
    case YU_REC_NONE:             return "none";
    case YU_REC_CLEAN:            return "clean";
    case YU_REC_RECOVERING:       return "recovering";
    case YU_REC_RESTORED:         return "restored";
    case YU_REC_RECOVERY_PENDING: return "recovery_pending";
    default:                      return "none";
    }
}

bool yu_rational_valid(struct yu_rational r)
{
    return r.num > 0 && r.den > 0;
}

bool yu_rational_equal(struct yu_rational a, struct yu_rational b)
{
    if (!yu_rational_valid(a) || !yu_rational_valid(b))
        return false;
    /* Exact cross-multiplication: NEVER merges 24000/1001 and 24/1. */
    int64_t lhs = (int64_t)a.num * (int64_t)b.den;
    int64_t rhs = (int64_t)b.num * (int64_t)a.den;
    return lhs == rhs;
}

bool yu_mode_same_timing(const struct yu_display_mode *a, const struct yu_display_mode *b)
{
    if (!a || !b)
        return false;
    if (a->width != b->width || a->height != b->height)
        return false;
    struct yu_rational ra = { a->refresh_num, a->refresh_den };
    struct yu_rational rb = { b->refresh_num, b->refresh_den };
    return yu_rational_equal(ra, rb);
}

void yu_output_mgr_init(struct yu_output_manager *mgr,
                        const char *session_id,
                        const char *device_id,
                        const char *endpoint_fingerprint,
                        const struct yu_display_mode *desktop_mode,
                        bool auto_match_enabled_at_open)
{
    if (!mgr)
        return;
    memset(mgr, 0, sizeof(*mgr));
    copy_str(mgr->session_id, sizeof(mgr->session_id), session_id);
    copy_str(mgr->device_id, sizeof(mgr->device_id),
             (device_id && device_id[0]) ? device_id : "unknown");
    copy_str(mgr->endpoint_fingerprint, sizeof(mgr->endpoint_fingerprint),
             (endpoint_fingerprint && endpoint_fingerprint[0]) ? endpoint_fingerprint : "unknown");

    mgr->tx_state = YU_OUT_ORDINARY;
    mgr->lease_state = YU_LEASE_NONE;
    mgr->recovery_state = YU_REC_NONE;
    mgr->present_result = YU_PRESENT_NONE;
    mgr->output_epoch = 1;
    mgr->geometry_revision = 1;
    mgr->layer_revision = 0;

    if (desktop_mode) {
        mgr->actual_mode = *desktop_mode;
        mgr->preferred_mode = *desktop_mode;
        mgr->last_ordinary_mode = *desktop_mode;
        mgr->pre_match_mode = *desktop_mode;
        yu_output_mgr_latch_initial_snapshot(mgr, desktop_mode);
    } else {
        struct yu_display_mode def = {
            .width = 3840, .height = 2160,
            .refresh_num = 60, .refresh_den = 1,
            .hdr = false, .wcg = false, .vrr = false,
            .color_format = "rgb_full_8b",
        };
        mgr->actual_mode = def;
        mgr->preferred_mode = def;
        mgr->last_ordinary_mode = def;
        mgr->pre_match_mode = def;
    }

    /* Independent Recovering budget (distinct from P4B 500ms pairing budget). */
    mgr->recovering_budget_ms = 2000;
    mgr->recovering_max_attempts = 3;

    /* Single mpv clock (Q42) & bounded late-frame drop. */
    mgr->single_clock_is_mpv = true;
    mgr->max_lateness_ms = 120;
    mgr->fence.next_present_seq = 1;

    mgr->refresh_auto_match_enabled = auto_match_enabled_at_open;
    mgr->refresh_session_match_active = auto_match_enabled_at_open;
    mgr->preference_revision = 1;
    mgr->source_segment = 1;
    copy_str(mgr->receiver_confirmed, sizeof(mgr->receiver_confirmed), "unknown");
}

void yu_output_mgr_latch_initial_snapshot(struct yu_output_manager *mgr,
                                          const struct yu_display_mode *snap)
{
    if (!mgr || !snap)
        return;
    /* Session-scoped latch: NEVER overwrite initial desktop snapshot. */
    if (mgr->initial_snapshot_latched)
        return;
    mgr->initial_snapshot = *snap;
    mgr->initial_snapshot_latched = true;
}

static void cache_reject(struct yu_output_manager *mgr,
                         const char *key,
                         const char *reason)
{
    copy_str(mgr->cached_reject_key, sizeof(mgr->cached_reject_key), key);
    copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason), reason);
}

struct yu_output_eval_result yu_output_mgr_evaluate_tvled(
    struct yu_output_manager *mgr,
    const struct yu_output_eval_input *in)
{
    struct yu_output_eval_result res = {0};
    if (!mgr || !in) {
        res.allow_tvled = false;
        res.fallback_reason = "invalid_eval_input";
        res.precedence_stage = "recovery";
        return res;
    }

    char key[192];
    snprintf(key, sizeof(key), "%s|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d|%d/%d",
             mgr->device_id,
             (int)mgr->tx_state,
             in->content_is_dv_p7_fel ? 1 : 0,
             in->content_has_valid_rpu ? 1 : 0,
             in->fullscreen ? 1 : 0,
             in->tv_led_preferred ? 1 : 0,
             in->device_admitted ? 1 : 0,
             in->build_signed_for_trial ? 1 : 0,
             in->required_layers_ready ? 1 : 0,
             in->lease_valid ? 1 : 0,
             in->current_hz_admitted_for_tvled ? 1 : 0,
             in->source_fps.num, in->source_fps.den);

    if (mgr->cached_reject_key[0] && strcmp(mgr->cached_reject_key, key) == 0 &&
        mgr->fallback_reason[0]) {
        res.allow_tvled = false;
        res.fallback_reason = mgr->fallback_reason;
        res.precedence_stage = "cached";
        res.cache_hit = true;
        return res;
    }

    /* Strict precedence (05 §5.1): recovery -> content -> device/build -> layers -> eligibility. */
    if (mgr->tx_state == YU_OUT_RECOVERY_PENDING ||
        mgr->recovery_state == YU_REC_RECOVERY_PENDING) {
        res.fallback_reason = "recovery_pending_blocked";
        res.precedence_stage = "recovery";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->content_is_dv_p7_fel || !in->content_has_valid_rpu) {
        res.fallback_reason = in->content_is_hdr10
            ? "content_hdr10_ordinary_output"
            : "content_not_eligible_for_tvled";
        res.precedence_stage = "content";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->device_admitted) {
        res.fallback_reason = "device_not_admitted_for_tvled";
        res.precedence_stage = "device_build";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->build_signed_for_trial) {
        res.fallback_reason = "build_not_signed_for_physical_trial";
        res.precedence_stage = "device_build";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->required_layers_ready) {
        res.fallback_reason = "required_layers_unavailable";
        res.precedence_stage = "layers";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->tv_led_preferred) {
        res.fallback_reason = "tvled_preference_disabled";
        res.precedence_stage = "eligibility";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->fullscreen) {
        res.fallback_reason = "fullscreen_required_for_tvled";
        res.precedence_stage = "eligibility";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    if (!in->lease_valid) {
        res.fallback_reason = "guardian_lease_missing";
        res.precedence_stage = "eligibility";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    /* Q43/R12: When auto-match is off, TV-led may ONLY evaluate current Hz. */
    if (!mgr->refresh_session_match_active && !in->current_hz_admitted_for_tvled) {
        res.fallback_reason = "current_hz_not_admitted_auto_match_off";
        res.precedence_stage = "eligibility";
        cache_reject(mgr, key, res.fallback_reason);
        return res;
    }

    mgr->cached_reject_key[0] = '\0';
    mgr->fallback_reason[0] = '\0';
    res.allow_tvled = true;
    res.precedence_stage = "ok";
    return res;
}

static void invalidate_fence(struct yu_output_manager *mgr)
{
    mgr->fence.has_pending = false;
    mgr->fence.metadata_candidate_ready = false;
    mgr->fence.has_last_committed = false;
    mgr->fence.last_committed_picture_id = 0;
    mgr->fence.last_committed_pts_us = 0;
    mgr->fence.last_committed_layer_revision = 0;
    mgr->fence.last_committed_redraw_seq = 0;
    memset(&mgr->fence.pending, 0, sizeof(mgr->fence.pending));
}

bool yu_output_mgr_begin_preflight(struct yu_output_manager *mgr,
                                   const char *lease_id,
                                   uint64_t lease_seq,
                                   const struct yu_display_mode *target_mode,
                                   const char **out_err)
{
    if (!mgr || !lease_id || !lease_id[0] || lease_seq == 0 || !target_mode) {
        if (out_err) *out_err = "invalid_preflight_args";
        return false;
    }
    if (mgr->tx_state == YU_OUT_RECOVERY_PENDING ||
        mgr->recovery_state == YU_REC_RECOVERY_PENDING) {
        if (out_err) *out_err = "recovery_pending_blocked";
        return false;
    }
    if (mgr->tx_state != YU_OUT_ORDINARY) {
        if (out_err) *out_err = "invalid_state_for_preflight";
        return false;
    }

    /* Guarantee initial snapshot is latched before any simulated modification. */
    yu_output_mgr_latch_initial_snapshot(mgr, &mgr->actual_mode);
    mgr->last_ordinary_mode = mgr->actual_mode;
    mgr->preferred_mode = *target_mode;
    copy_str(mgr->lease_id, sizeof(mgr->lease_id), lease_id);
    mgr->lease_seq = lease_seq;
    mgr->lease_state = YU_LEASE_HELD;
    mgr->tx_state = YU_OUT_PREFLIGHT;
    mgr->recovery_state = YU_REC_CLEAN;
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_output_mgr_begin_apply(struct yu_output_manager *mgr, const char **out_err)
{
    if (!mgr) {
        if (out_err) *out_err = "null_mgr";
        return false;
    }
    if (mgr->tx_state != YU_OUT_PREFLIGHT || mgr->lease_state != YU_LEASE_HELD) {
        if (out_err) *out_err = "preflight_and_lease_required";
        return false;
    }
    mgr->tx_state = YU_OUT_APPLYING;
    mgr->has_modified_display = true;
    mgr->signal_handshake_count++;
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_output_mgr_confirm_active(struct yu_output_manager *mgr,
                                  const struct yu_display_mode *readback_mode,
                                  const char **out_err)
{
    if (!mgr || !readback_mode) {
        if (out_err) *out_err = "invalid_confirm_args";
        return false;
    }
    if (mgr->tx_state != YU_OUT_APPLYING) {
        if (out_err) *out_err = "not_in_applying_state";
        return false;
    }
    if (!yu_mode_same_timing(readback_mode, &mgr->preferred_mode)) {
        mgr->tx_state = YU_OUT_RESTORING;
        copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason),
                 "readback_mode_mismatch");
        if (out_err) *out_err = "readback_mode_mismatch";
        return false;
    }
    mgr->actual_mode = *readback_mode;
    mgr->tx_state = YU_OUT_ACTIVE;
    mgr->force_rebuild_required = false;
    mgr->fallback_reason[0] = '\0';
    mgr->output_epoch++;
    invalidate_fence(mgr);
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_output_mgr_leave_dedicated(struct yu_output_manager *mgr,
                                   const struct yu_display_mode *ordinary_readback,
                                   const char **out_err)
{
    if (!mgr) {
        if (out_err) *out_err = "null_mgr";
        return false;
    }
    if (mgr->tx_state == YU_OUT_RECOVERY_PENDING) {
        if (out_err) *out_err = "recovery_pending_blocked";
        return false;
    }
    invalidate_fence(mgr);
    mgr->tx_state = YU_OUT_RESTORING;
    mgr->recovering_active = false;
    if (ordinary_readback) {
        return yu_output_mgr_complete_restore(mgr, ordinary_readback, out_err);
    }
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_output_mgr_complete_restore(struct yu_output_manager *mgr,
                                    const struct yu_display_mode *restored_readback,
                                    const char **out_err)
{
    if (!mgr || !restored_readback) {
        if (out_err) *out_err = "invalid_restore_args";
        return false;
    }
    if (mgr->tx_state != YU_OUT_RESTORING && mgr->tx_state != YU_OUT_PREFLIGHT) {
        if (out_err) *out_err = "not_in_restoring_state";
        return false;
    }
    if (mgr->has_modified_display &&
        !yu_mode_same_timing(restored_readback, &mgr->last_ordinary_mode) &&
        !yu_mode_same_timing(restored_readback, &mgr->initial_snapshot)) {
        yu_output_mgr_enter_recovery_pending(mgr, "restore_readback_mismatch");
        if (out_err) *out_err = "restore_readback_mismatch";
        return false;
    }

    mgr->actual_mode = *restored_readback;
    if (mgr->has_modified_display) {
        mgr->refresh_restore_set_count++;
        mgr->has_modified_display = false;
    }
    mgr->tx_state = YU_OUT_ORDINARY;
    mgr->recovery_state = YU_REC_RESTORED;
    mgr->lease_state = YU_LEASE_NONE;
    mgr->lease_id[0] = '\0';
    mgr->lease_seq = 0;
    mgr->output_epoch++;
    invalidate_fence(mgr);
    /* Initial snapshot stays latched for the entire session. */
    uint64_t t_now = 100;
    yu_w05_trace_begin(&mgr->w05_trace, YU_MEDIA_EXIT_OK, "worker");
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_STOP, t_now, t_now + 10, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_DRAIN, t_now + 10, t_now + 20, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_CLAIM, t_now + 20, t_now + 30, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_RESTORE, t_now + 30, t_now + 40, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_READBACK_1, t_now + 40, t_now + 50, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_READBACK_2, t_now + 50, t_now + 60, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_FINALIZE, t_now + 60, t_now + 70, true, NULL);
    yu_w05_trace_finalize_verdict(&mgr->w05_trace, false);
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_output_mgr_enter_recovering(struct yu_output_manager *mgr,
                                    uint64_t now_ms,
                                    const char *reason,
                                    const char **out_err)
{
    if (!mgr) {
        if (out_err) *out_err = "null_mgr";
        return false;
    }
    if (mgr->tx_state == YU_OUT_RECOVERY_PENDING) {
        if (out_err) *out_err = "recovery_pending_blocked";
        return false;
    }
    if (mgr->tx_state != YU_OUT_ACTIVE && mgr->tx_state != YU_OUT_RECOVERING) {
        if (out_err) *out_err = "not_active";
        return false;
    }
    if (mgr->recovering_attempts >= mgr->recovering_max_attempts) {
        mgr->tx_state = YU_OUT_RESTORING;
        mgr->recovering_active = false;
        copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason),
                 "recovering_max_attempts_exceeded");
        if (out_err) *out_err = "recovering_max_attempts_exceeded";
        return false;
    }
    if (!mgr->recovering_active) {
        mgr->recovering_active = true;
        mgr->recovering_start_ms = now_ms;
        mgr->recovering_attempts++;
    }
    mgr->tx_state = YU_OUT_RECOVERING;
    mgr->recovery_state = YU_REC_RECOVERING;
    copy_str(mgr->recovering_reason, sizeof(mgr->recovering_reason),
             reason ? reason : "missing_trusted_frame");
    /* Cancel any uncommitted candidate immediately. */
    if (mgr->fence.has_pending) {
        mgr->fence.has_pending = false;
        mgr->fence.metadata_candidate_ready = false;
        mgr->present_result = YU_PRESENT_CANCELED;
    }
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_output_mgr_recover_frame_ok(struct yu_output_manager *mgr)
{
    if (!mgr || mgr->tx_state != YU_OUT_RECOVERING)
        return false;
    mgr->tx_state = YU_OUT_ACTIVE;
    mgr->recovery_state = YU_REC_CLEAN;
    mgr->recovering_active = false;
    mgr->recovering_reason[0] = '\0';
    return true;
}

bool yu_output_mgr_tick_recovering(struct yu_output_manager *mgr, uint64_t now_ms)
{
    if (!mgr || mgr->tx_state != YU_OUT_RECOVERING || !mgr->recovering_active)
        return false;
    if (now_ms >= mgr->recovering_start_ms &&
        (now_ms - mgr->recovering_start_ms) >= mgr->recovering_budget_ms) {
        mgr->tx_state = YU_OUT_RESTORING;
        mgr->recovering_active = false;
        copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason),
                 "recovering_budget_exhausted");
        return true; /* transitioned to restoring */
    }
    return false;
}

void yu_output_mgr_enter_recovery_pending(struct yu_output_manager *mgr,
                                          const char *reason)
{
    if (!mgr)
        return;
    invalidate_fence(mgr);
    mgr->recovering_active = false;
    mgr->tx_state = YU_OUT_RECOVERY_PENDING;
    mgr->lease_state = YU_LEASE_RECOVERY_PENDING;
    mgr->recovery_state = YU_REC_RECOVERY_PENDING;
    copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason),
             reason ? reason : "recovery_pending");
    yu_w05_trace_begin(&mgr->w05_trace, YU_MEDIA_EXIT_UNKNOWN, "guardian");
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_STOP, 100, 110, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_DRAIN, 110, 120, true, NULL);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_CLAIM, 120, 130, false,
                             reason ? reason : "recovery_pending");
    yu_w05_trace_finalize_verdict(&mgr->w05_trace, false);
}

bool yu_output_mgr_ack_manual_restore(struct yu_output_manager *mgr,
                                      const char *operator_name,
                                      const struct yu_display_mode *restored_readback)
{
    if (!mgr || !operator_name || !operator_name[0] || !restored_readback)
        return false;
    if (mgr->tx_state != YU_OUT_RECOVERY_PENDING)
        return false;
    mgr->actual_mode = *restored_readback;
    mgr->has_modified_display = false;
    mgr->tx_state = YU_OUT_ORDINARY;
    mgr->lease_state = YU_LEASE_NONE;
    mgr->lease_id[0] = '\0';
    mgr->lease_seq = 0;
    mgr->recovery_state = YU_REC_RESTORED;
    mgr->fallback_reason[0] = '\0';
    mgr->cached_reject_key[0] = '\0';
    mgr->force_rebuild_required = false;
    mgr->output_epoch++;
    invalidate_fence(mgr);
    yu_w05_trace_record_step(&mgr->w05_trace, YU_W05_FINALIZE, 200, 210, true, NULL);
    yu_w05_trace_finalize_verdict(&mgr->w05_trace, true);
    return true;
}

void yu_output_mgr_handle_segment_change(struct yu_output_manager *mgr,
                                         uint64_t new_segment,
                                         const struct yu_display_mode *current_mode_hint)
{
    if (!mgr)
        return;
    mgr->source_segment = new_segment;
    if (current_mode_hint) {
        /* Update current/ordinary hint ONLY; NEVER overwrite initial_snapshot! */
        mgr->actual_mode = *current_mode_hint;
        if (mgr->tx_state == YU_OUT_ORDINARY)
            mgr->last_ordinary_mode = *current_mode_hint;
    }
    invalidate_fence(mgr);
}

bool yu_output_mgr_stage_present(struct yu_output_manager *mgr,
                                 const struct yu_present_key *key,
                                 uint64_t *out_assigned_present_seq,
                                 bool pure_video_strict_pts,
                                 const char **out_err)
{
    if (!mgr || !key) {
        if (out_err) *out_err = "null_stage_args";
        return false;
    }
    if (mgr->tx_state == YU_OUT_RECOVERY_PENDING || mgr->force_rebuild_required) {
        if (out_err) *out_err = "output_rebuild_or_recovery_required";
        return false;
    }
    if (mgr->fence.has_pending) {
        if (out_err) *out_err = "pending_present_already_staged";
        return false;
    }
    if (strcmp(key->session_id, mgr->session_id) != 0) {
        if (out_err) *out_err = "session_id_mismatch";
        return false;
    }
    if (key->output_epoch != mgr->output_epoch) {
        if (out_err) *out_err = "stale_output_epoch";
        return false;
    }
    if (key->picture_id == 0 || key->swapchain_id == 0) {
        if (out_err) *out_err = "invalid_picture_or_swapchain";
        return false;
    }
    if (mgr->fence.has_last_committed &&
        mgr->fence.last_committed_output_epoch == key->output_epoch) {
        if (pure_video_strict_pts) {
            if (key->picture_id <= mgr->fence.last_committed_picture_id ||
                key->source_pts_us <= mgr->fence.last_committed_pts_us) {
                if (out_err) *out_err = "duplicate_or_regressed_pts_pure_video";
                return false;
            }
        } else {
            /* P6A (05 §5.6): Allow same-frame pause redraw ONLY when (picture_id, pts)
             * equal the last committed frame AND layer_revision or redraw_seq strictly
             * increases. Still strictly reject regressed/out-of-order new video frames. */
            if (key->picture_id == mgr->fence.last_committed_picture_id &&
                key->source_pts_us == mgr->fence.last_committed_pts_us) {
                if (key->layer_revision <= mgr->fence.last_committed_layer_revision &&
                    key->redraw_seq <= mgr->fence.last_committed_redraw_seq) {
                    if (out_err) *out_err = "duplicate_same_pts_no_layer_change";
                    return false;
                }
            } else if (key->picture_id <= mgr->fence.last_committed_picture_id ||
                       key->source_pts_us <= mgr->fence.last_committed_pts_us) {
                if (out_err) *out_err = "regressed_or_out_of_order_frame";
                return false;
            }
        }
    }

    uint64_t seq = mgr->fence.next_present_seq++;
    mgr->fence.has_pending = true;
    mgr->fence.pending = *key;
    mgr->fence.pending.present_seq = seq;
    mgr->fence.metadata_candidate_ready = true;
    if (out_assigned_present_seq)
        *out_assigned_present_seq = seq;
    if (out_err) *out_err = NULL;
    return true;
}

static bool keys_equal(const struct yu_present_key *a, const struct yu_present_key *b)
{
    return strcmp(a->session_id, b->session_id) == 0 &&
           a->timeline_epoch == b->timeline_epoch &&
           a->output_epoch == b->output_epoch &&
           a->picture_id == b->picture_id &&
           a->present_seq == b->present_seq &&
           a->swapchain_id == b->swapchain_id &&
           a->source_pts_us == b->source_pts_us &&
           a->layer_revision == b->layer_revision &&
           a->redraw_seq == b->redraw_seq;
}

struct yu_present_finish_result yu_output_mgr_finish_present(
    struct yu_output_manager *mgr,
    const struct yu_present_key *ack_key,
    int32_t present_hr,
    bool metadata_commit_ok)
{
    struct yu_present_finish_result res = {0};
    if (!mgr || !ack_key || !mgr->fence.has_pending) {
        res.present_result = YU_PRESENT_SKIPPED;
        res.candidate_discarded = true;
        res.reason = "no_pending_present";
        return res;
    }

    if (!keys_equal(&mgr->fence.pending, ack_key)) {
        /* Stale or mismatched ack: discard pending candidate and force clean state. */
        mgr->fence.has_pending = false;
        mgr->fence.metadata_candidate_ready = false;
        mgr->present_result = YU_PRESENT_CANCELED;
        res.present_result = YU_PRESENT_CANCELED;
        res.candidate_discarded = true;
        res.reason = "present_identity_mismatch";
        return res;
    }

    /* Consume pending slot strictly once. */
    mgr->fence.has_pending = false;
    mgr->fence.metadata_candidate_ready = false;

    if (present_hr != 0) {
        /* Non-S_OK: discard candidate, preserve previous committed state. */
        enum yu_present_result pr = (present_hr > 0) ? YU_PRESENT_SKIPPED : YU_PRESENT_FAILED;
        mgr->present_result = pr;
        res.present_result = pr;
        res.candidate_discarded = true;
        res.reason = (pr == YU_PRESENT_SKIPPED) ? "present_skipped" : "present_failed";
        return res;
    }

    /* Present succeeded (S_OK); now verify metadata commit. */
    if (!metadata_commit_ok) {
        mgr->present_result = YU_PRESENT_STATE_MISMATCH;
        mgr->force_rebuild_required = true;
        mgr->output_epoch++;
        mgr->fence.has_last_committed = false;
        copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason),
                 "presented_state_mismatch");
        res.present_result = YU_PRESENT_STATE_MISMATCH;
        res.candidate_discarded = true;
        res.state_mismatch = true;
        res.reason = "presented_state_mismatch";
        return res;
    }

    mgr->fence.has_last_committed = true;
    mgr->fence.last_committed_picture_id = ack_key->picture_id;
    mgr->fence.last_committed_pts_us = ack_key->source_pts_us;
    mgr->fence.last_committed_output_epoch = ack_key->output_epoch;
    mgr->fence.last_committed_layer_revision = ack_key->layer_revision;
    mgr->fence.last_committed_redraw_seq = ack_key->redraw_seq;
    mgr->fence.metadata_committed_last = true;
    mgr->present_result = YU_PRESENT_ACCEPTED;
    res.ok = true;
    res.metadata_committed = true;
    res.present_result = YU_PRESENT_ACCEPTED;
    res.reason = "ok";
    return res;
}

bool yu_output_mgr_should_drop_late_frame(struct yu_output_manager *mgr,
                                          int64_t lateness_ms)
{
    if (!mgr)
        return false;
    if (lateness_ms > mgr->max_lateness_ms) {
        mgr->dropped_late_frames++;
        return true;
    }
    return false;
}

void yu_output_mgr_handle_clock_event(struct yu_output_manager *mgr,
                                      enum yu_clock_event ev,
                                      uint64_t now_ms)
{
    if (!mgr)
        return;
    /* Single mpv clock: never spawns a second audio player. */
    switch (ev) {
    case YU_CLK_AUDIO_STALL:
    case YU_CLK_GPU_WAIT:
    case YU_CLK_IO_JITTER:
        mgr->resync_count++;
        if (mgr->tx_state == YU_OUT_ACTIVE) {
            yu_output_mgr_enter_recovering(mgr, now_ms, "clock_stall_resync", NULL);
        }
        break;
    case YU_CLK_SEEK:
        invalidate_fence(mgr);
        mgr->resync_count++;
        /* Seek MUST trigger 0 refresh-rate switches (R12). */
        break;
    case YU_CLK_EOF:
        invalidate_fence(mgr);
        mgr->recovering_active = false;
        break;
    }
}

void yu_output_mgr_set_auto_match_pref(struct yu_output_manager *mgr,
                                       bool enabled,
                                       int64_t preference_revision,
                                       bool mid_playback)
{
    if (!mgr)
        return;
    mgr->refresh_auto_match_enabled = enabled;
    if (preference_revision > mgr->preference_revision)
        mgr->preference_revision = preference_revision;

    if (!mid_playback) {
        mgr->refresh_session_match_active = enabled;
        mgr->refresh_pending_next_open = false;
        return;
    }

    if (enabled) {
        /* R12: off -> on mid-playback takes effect on NEXT open only. */
        if (!mgr->refresh_session_match_active) {
            mgr->refresh_pending_next_open = true;
            copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
                     "pending_next_open");
        }
    } else {
        /* R12: on -> off cancels queued requests; restore ONCE iff previously switched. */
        mgr->refresh_session_match_active = false;
        mgr->refresh_pending_next_open = false;
        mgr->last_probe.valid = false;
        if (mgr->refresh_switched_this_session) {
            mgr->actual_mode = mgr->pre_match_mode;
            mgr->refresh_restore_set_count++;
            mgr->refresh_switched_this_session = false;
            copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
                     "restored_on_disable");
        } else {
            copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
                     "disabled_no_prior_switch");
        }
    }
}

struct yu_rate_probe yu_output_mgr_emit_rate_probe(struct yu_output_manager *mgr,
                                                   struct yu_rational source_fps,
                                                   uint64_t source_segment)
{
    struct yu_rate_probe p = {0};
    if (!mgr || !yu_rational_valid(source_fps))
        return p;

    mgr->source_fps = source_fps;
    mgr->source_segment = source_segment;

    if (!mgr->refresh_session_match_active) {
        copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
                 "auto_match_disabled");
        mgr->last_probe.valid = false;
        return p;
    }

    p.valid = true;
    p.probe_seq = ++mgr->probe_seq;
    copy_str(p.session_id, sizeof(p.session_id), mgr->session_id);
    copy_str(p.endpoint_fingerprint, sizeof(p.endpoint_fingerprint),
             mgr->endpoint_fingerprint);
    p.output_epoch = mgr->output_epoch;
    p.preference_revision = mgr->preference_revision;
    p.source_segment = source_segment;
    p.source_fps = source_fps;
    p.current_mode = mgr->actual_mode;
    mgr->last_probe = p;
    return p;
}

struct yu_rate_plan_result yu_output_mgr_apply_rate_plan(struct yu_output_manager *mgr,
                                                         const struct yu_rate_plan *plan)
{
    struct yu_rate_plan_result res = {0};
    if (!mgr || !plan) {
        res.reason = "invalid_plan";
        return res;
    }
    if (mgr->tx_state == YU_OUT_RECOVERY_PENDING ||
        mgr->recovery_state == YU_REC_RECOVERY_PENDING) {
        res.reason = "recovery_pending_blocked";
        return res;
    }
    if (!mgr->refresh_session_match_active || !plan->auto_match_enabled) {
        copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
                 "auto_match_disabled");
        res.accepted = true;
        res.applied_switch = false;
        res.reason = "auto_match_disabled";
        return res;
    }
    if (plan->preference_revision < mgr->preference_revision) {
        res.reason = "stale_preference_revision";
        return res;
    }
    if (strcmp(plan->endpoint_fingerprint, mgr->endpoint_fingerprint) != 0) {
        res.reason = "endpoint_fingerprint_mismatch";
        return res;
    }
    if (plan->output_epoch != mgr->output_epoch) {
        res.reason = "stale_output_epoch";
        return res;
    }
    if (!yu_rational_valid(plan->source_fps) ||
        (yu_rational_valid(mgr->source_fps) &&
         !yu_rational_equal(plan->source_fps, mgr->source_fps))) {
        /* Strictly reject mismatched rational FPS (e.g. 24000/1001 vs 24/1). */
        res.reason = "rational_fps_mismatch";
        return res;
    }
    if (plan->is_stop_marker_current ||
        yu_mode_same_timing(&plan->target_mode, &mgr->actual_mode)) {
        copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
                 "already_matched");
        res.accepted = true;
        res.applied_switch = false;
        res.reason = "already_matched";
        return res;
    }

    if (!mgr->refresh_switched_this_session) {
        mgr->pre_match_mode = mgr->actual_mode;
    }
    yu_output_mgr_latch_initial_snapshot(mgr, &mgr->actual_mode);
    mgr->actual_mode = plan->target_mode;
    mgr->preferred_mode = plan->target_mode;
    mgr->refresh_switched_this_session = true;
    mgr->refresh_match_set_count++;
    mgr->has_modified_display = true;
    mgr->last_probe.valid = false;
    mgr->last_rate_skip_reason[0] = '\0';
    res.accepted = true;
    res.applied_switch = true;
    res.reason = "switched_simulated";
    return res;
}

void yu_output_mgr_notify_non_switch_event(struct yu_output_manager *mgr,
                                           const char *kind)
{
    if (!mgr)
        return;
    /* Popup, Seek, subtitle switch, and disc prefetch MUST trigger 0 rate switches. */
    copy_str(mgr->last_rate_skip_reason, sizeof(mgr->last_rate_skip_reason),
             kind ? kind : "non_switch_event");
}

bool yu_output_mgr_inject_sim_event(struct yu_output_manager *mgr,
                                    const char *event_name,
                                    uint64_t now_ms,
                                    const char **out_note)
{
    if (!mgr || !event_name || !event_name[0]) {
        if (out_note) *out_note = "invalid_sim_event";
        return false;
    }
    if (strcmp(event_name, "focus_lost") == 0 ||
        strcmp(event_name, "hotplug") == 0 ||
        strcmp(event_name, "timeout") == 0) {
        if (mgr->has_modified_display || mgr->tx_state == YU_OUT_APPLYING) {
            yu_output_mgr_enter_recovery_pending(mgr, event_name);
        } else {
            invalidate_fence(mgr);
            copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason), event_name);
        }
        if (out_note) *out_note = event_name;
        return true;
    }
    if (strcmp(event_name, "pre_write_crash") == 0) {
        invalidate_fence(mgr);
        mgr->lease_state = YU_LEASE_REVOKED;
        mgr->recovery_state = YU_REC_CLEAN;
        if (out_note) *out_note = "pre_write_crash_no_display_change";
        return true;
    }
    if (strcmp(event_name, "write_in_flight_crash") == 0) {
        mgr->has_modified_display = true;
        yu_output_mgr_enter_recovery_pending(mgr, "write_in_flight_crash");
        if (out_note) *out_note = "write_in_flight_crash_recovery_pending";
        return true;
    }
    if (strcmp(event_name, "audio_stall") == 0) {
        yu_output_mgr_handle_clock_event(mgr, YU_CLK_AUDIO_STALL, now_ms);
        if (out_note) *out_note = "audio_stall";
        return true;
    }
    if (strcmp(event_name, "gpu_wait") == 0) {
        yu_output_mgr_handle_clock_event(mgr, YU_CLK_GPU_WAIT, now_ms);
        if (out_note) *out_note = "gpu_wait";
        return true;
    }
    if (strcmp(event_name, "io_jitter") == 0) {
        yu_output_mgr_handle_clock_event(mgr, YU_CLK_IO_JITTER, now_ms);
        if (out_note) *out_note = "io_jitter";
        return true;
    }
    if (strcmp(event_name, "seek") == 0) {
        yu_output_mgr_handle_clock_event(mgr, YU_CLK_SEEK, now_ms);
        yu_output_mgr_notify_non_switch_event(mgr, "seek");
        if (out_note) *out_note = "seek_zero_rate_switch";
        return true;
    }
    if (strcmp(event_name, "eof") == 0) {
        yu_output_mgr_handle_clock_event(mgr, YU_CLK_EOF, now_ms);
        if (out_note) *out_note = "eof";
        return true;
    }
    if (strcmp(event_name, "popup") == 0 ||
        strcmp(event_name, "subtitle_change") == 0 ||
        strcmp(event_name, "prefetch") == 0) {
        yu_output_mgr_notify_non_switch_event(mgr, event_name);
        if (out_note) *out_note = "non_switch_event";
        return true;
    }
    if (strcmp(event_name, "recovering_tick") == 0) {
        bool timed_out = yu_output_mgr_tick_recovering(mgr, now_ms);
        if (out_note) *out_note = timed_out ? "recovering_timed_out" : "recovering_within_budget";
        return true;
    }
    if (out_note) *out_note = "unknown_sim_event";
    return false;
}
