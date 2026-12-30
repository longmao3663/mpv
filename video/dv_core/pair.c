/*
 * DV Core pairing decision engine (off/shadow/poc + independent PTS)
 * and 4-step DV-03 bounded queue & reference-chain quarantine state machine.
 */
#include "identity.h"

#include <limits.h>
#include <math.h>
#include <string.h>

static bool same_domain(const struct dv_frame_identity *bl,
                        const struct dv_frame_identity *el)
{
    if (!bl || !el)
        return false;
    if (!bl->timeline_epoch || !bl->source_segment || !bl->decode_gen ||
        !el->timeline_epoch || !el->source_segment || !el->decode_gen)
        return false;
    return bl->session_id == el->session_id &&
           bl->timeline_epoch == el->timeline_epoch &&
           bl->source_segment == el->source_segment &&
           bl->stream_group_revision == el->stream_group_revision;
}

static bool pts_within_1us(const struct dv_frame_identity *bl,
                           const struct dv_frame_identity *el,
                           enum dv_pair_reason *out_reason)
{
    if (!(bl->flags & DV_ID_PTS_VALID) || !(el->flags & DV_ID_PTS_VALID)) {
        if (out_reason) *out_reason = DV_PAIR_REASON_KEY_MISSING;
        return false;
    }
    if ((bl->flags & DV_ID_PTS_MIRRORED) || (el->flags & DV_ID_PTS_MIRRORED)) {
        if (out_reason) *out_reason = DV_PAIR_REASON_PTS_MIRRORED;
        return false;
    }
    if (bl->raw_pts != DV_RAW_PTS_INVALID && el->raw_pts != DV_RAW_PTS_INVALID &&
        bl->timebase_num > 0 && bl->timebase_den > 0 &&
        el->timebase_num > 0 && el->timebase_den > 0) {
        __int128 lhs = (__int128)bl->raw_pts * (__int128)bl->timebase_num *
                       (__int128)el->timebase_den;
        __int128 rhs = (__int128)el->raw_pts * (__int128)el->timebase_num *
                       (__int128)bl->timebase_den;
        __int128 diff = lhs >= rhs ? (lhs - rhs) : (rhs - lhs);
        __int128 denom = (__int128)bl->timebase_den * (__int128)el->timebase_den;
        if (diff <= denom / 1000000 + 1 && diff * (__int128)1000000 <= denom) {
            if (out_reason) *out_reason = DV_PAIR_REASON_MATCHED_PTS;
            return true;
        }
        if (out_reason) *out_reason = DV_PAIR_REASON_EL_MISSING;
        return false;
    }
    if (isfinite(bl->pts_sec) && isfinite(el->pts_sec) &&
        fabs(bl->pts_sec - el->pts_sec) <= 1e-6) {
        if (out_reason) *out_reason = DV_PAIR_REASON_MATCHED_PTS;
        return true;
    }
    if (out_reason) *out_reason = DV_PAIR_REASON_KEY_MISSING;
    return false;
}

static bool layer_is_unhealthy(const struct dv_frame_identity *id)
{
    return !id ||
           (id->flags & (DV_ID_CORRUPT | DV_ID_REF_BROKEN |
                         DV_ID_NONZERO_LAYER | DV_ID_PARSE_FAILED));
}

static void record_shadow(struct dv_shadow_state *shadow,
                          const struct dv_frame_identity *bl,
                          const struct dv_frame_identity *el,
                          bool off_matched, bool poc_matched)
{
    if (!shadow || !bl || !el)
        return;
    shadow->total_samples++;
    if (off_matched != poc_matched) {
        shadow->divergence_count++;
        struct dv_shadow_entry *e = &shadow->ring[shadow->write_idx % DV_SHADOW_LOG_CAP];
        e->bl_au = bl->au_id;
        e->el_au_off = off_matched ? el->au_id : 0;
        e->el_au_poc = poc_matched ? el->au_id : 0;
        e->bl_pos = bl->position;
        e->el_pos = el->position;
        e->diverged = true;
        shadow->write_idx++;
    }
}

struct dv_pair_decision dv_pair_decide(enum dv_pair_mode mode,
                                       bool poc_whitelisted,
                                       const struct dv_poc_aligner *aligner,
                                       const struct dv_frame_identity *bl,
                                       const struct dv_frame_identity *el,
                                       struct dv_shadow_state *shadow)
{
    struct dv_pair_decision d;
    memset(&d, 0, sizeof(d));
    if (bl) {
        d.bl = *bl;
        d.unified_bl_pts = bl->pts_sec;
        if (bl->layer_role == DV_LAYER_BL && !layer_is_unhealthy(bl))
            d.health_flags |= DV_PAIR_HEALTH_BL_VALID;
        if (bl->flags & DV_ID_EL_EXPECTED)
            d.health_flags |= DV_PAIR_HEALTH_EL_EXPECTED;
        if (bl->flags & DV_ID_CORRUPT)
            d.health_flags |= DV_PAIR_HEALTH_BL_CORRUPT;
        if (bl->flags & DV_ID_REF_BROKEN)
            d.health_flags |= DV_PAIR_HEALTH_REF_BROKEN;
    }
    if (el) {
        d.el = *el;
        if (el->flags & DV_ID_CORRUPT)
            d.health_flags |= DV_PAIR_HEALTH_EL_CORRUPT;
        if (el->flags & DV_ID_REF_BROKEN)
            d.health_flags |= DV_PAIR_HEALTH_REF_BROKEN;
    }

    if (!bl || bl->layer_role != DV_LAYER_BL) {
        d.reason_code = DV_PAIR_REASON_KEY_MISSING;
        return d;
    }
    if (layer_is_unhealthy(bl)) {
        d.reason_code = DV_PAIR_REASON_BL_CORRUPT;
        return d;
    }
    if (!el) {
        d.reason_code = DV_PAIR_REASON_EL_MISSING;
        return d;
    }
    if (el->layer_role != DV_LAYER_EL) {
        d.reason_code = DV_PAIR_REASON_DOMAIN_MISMATCH;
        return d;
    }
    if (el->flags & DV_ID_NONZERO_LAYER) {
        d.reason_code = DV_PAIR_REASON_NONZERO_LAYER;
        return d;
    }
    if (layer_is_unhealthy(el)) {
        d.reason_code = DV_PAIR_REASON_EL_CORRUPT;
        return d;
    }
    if (!same_domain(bl, el)) {
        d.reason_code = DV_PAIR_REASON_DOMAIN_MISMATCH;
        return d;
    }

    const bool is_split = (bl->flags & DV_ID_SPLIT_AU) || (el->flags & DV_ID_SPLIT_AU);

    /* Independent dual-track ALWAYS uses exact real decoded PTS, never POC. */
    if (!is_split) {
        enum dv_pair_reason r = DV_PAIR_REASON_EL_MISSING;
        if (pts_within_1us(bl, el, &r)) {
            d.paired = true;
            d.key_kind = DV_PAIR_KEY_INDEPENDENT_PTS;
            d.reason_code = DV_PAIR_REASON_MATCHED_PTS;
            d.health_flags |= DV_PAIR_HEALTH_EL_VALID | DV_PAIR_HEALTH_RESIDUAL_ALLOWED;
        } else {
            d.reason_code = r;
        }
        return d;
    }

    /* Single-track split stream: never guess PTS! */
    const bool both_split = (bl->flags & DV_ID_SPLIT_AU) && (el->flags & DV_ID_SPLIT_AU);
    const bool au_match = both_split && bl->au_id != 0 && bl->au_id == el->au_id;
    const bool poc_eligible = poc_whitelisted && both_split &&
                              (bl->flags & DV_ID_POC_VALID) &&
                              (el->flags & DV_ID_POC_VALID) &&
                              aligner && aligner->locked && !aligner->failed &&
                              aligner->anchor_kind == DV_ANCHOR_JOINT_IDR;
    const bool poc_match = poc_eligible &&
                           dv_poc_aligner_matches(aligner, bl->position, el->position);

    if (mode == DV_PAIR_MODE_SHADOW && shadow && poc_eligible)
        record_shadow(shadow, bl, el, au_match, poc_match);

    if (mode == DV_PAIR_MODE_POC && poc_whitelisted) {
        if (!aligner || aligner->failed || !aligner->locked ||
            aligner->anchor_kind != DV_ANCHOR_JOINT_IDR) {
            d.anchor_kind = aligner ? aligner->anchor_kind : DV_ANCHOR_NONE;
            d.reason_code = DV_PAIR_REASON_ANCHOR_UNTRUSTED;
            return d;
        }
        if (!(bl->flags & DV_ID_POC_VALID) || !(el->flags & DV_ID_POC_VALID)) {
            d.reason_code = DV_PAIR_REASON_KEY_MISSING;
            return d;
        }
        if (poc_match) {
            d.paired = true;
            d.key_kind = DV_PAIR_KEY_POC_ANCHORED;
            d.anchor_kind = DV_ANCHOR_JOINT_IDR;
            d.shift = aligner->shift;
            d.reason_code = DV_PAIR_REASON_MATCHED_POC;
            d.health_flags |= DV_PAIR_HEALTH_EL_VALID | DV_PAIR_HEALTH_RESIDUAL_ALLOWED;
        } else {
            d.reason_code = DV_PAIR_REASON_EL_MISSING;
        }
        return d;
    }

    /* off / shadow / non-whitelisted: exact same-AU only, never fall back to PTS. */
    if (au_match) {
        d.paired = true;
        d.key_kind = DV_PAIR_KEY_SPLIT_AU;
        d.reason_code = DV_PAIR_REASON_MATCHED_SPLIT_AU;
        d.health_flags |= DV_PAIR_HEALTH_EL_VALID | DV_PAIR_HEALTH_RESIDUAL_ALLOWED;
    } else {
        d.reason_code = both_split ? DV_PAIR_REASON_EL_MISSING : DV_PAIR_REASON_KEY_MISSING;
    }
    return d;
}

bool dv_pair_ids_match(enum dv_pair_mode mode,
                       bool poc_whitelisted,
                       const struct dv_poc_aligner *aligner,
                       const struct dv_frame_identity *bl,
                       const struct dv_frame_identity *el)
{
    return dv_pair_decide(mode, poc_whitelisted, aligner, bl, el, NULL).paired;
}

/* --- DV-03 4-step bounded queue & quarantine state machine --- */

void dv_pair_queue_ctrl_reset(struct dv_pair_queue_ctrl *c)
{
    if (!c)
        return;
    memset(c, 0, sizeof(*c));
    c->wait_state = DV_WAIT_READY;
}

void dv_pair_queue_ctrl_freeze(struct dv_pair_queue_ctrl *c, bool freeze, uint64_t now_ns)
{
    if (!c || c->budget_frozen == freeze)
        return;
    c->budget_frozen = freeze;
    if (freeze) {
        if (c->wait_state == DV_WAIT_ARMED && c->active_deadline_ns > now_ns)
            c->paused_remaining_ns = c->active_deadline_ns - now_ns;
        else if (c->wait_state == DV_WAIT_ARMED)
            c->paused_remaining_ns = 1; /* preserve remaining tick */
        c->active_deadline_ns = 0;
    } else {
        if (c->wait_state == DV_WAIT_ARMED && c->paused_remaining_ns > 0) {
            c->active_deadline_ns = now_ns + c->paused_remaining_ns;
            c->paused_remaining_ns = 0;
        }
    }
}

void dv_pair_queue_ctrl_on_timeout(struct dv_pair_queue_ctrl *c)
{
    if (!c || c->budget_frozen)
        return;
    if (c->wait_state == DV_WAIT_ARMED) {
        c->wait_state = DV_WAIT_EXHAUSTED;
        c->active_deadline_ns = 0;
        c->wait_timeouts++;
    }
}

void dv_pair_queue_ctrl_on_el_corrupt(struct dv_pair_queue_ctrl *c)
{
    if (!c)
        return;
    if (!c->quarantine_active)
        c->ref_quarantines++;
    c->quarantine_active = true;
}

bool dv_pair_queue_ctrl_admit_el(struct dv_pair_queue_ctrl *c,
                                 const struct dv_frame_identity *el,
                                 uint64_t current_epoch)
{
    if (!c || !el)
        return false;
    if (current_epoch && el->timeline_epoch != current_epoch)
        return false;
    if (layer_is_unhealthy(el)) {
        dv_pair_queue_ctrl_on_el_corrupt(c);
        return false;
    }
    if (c->quarantine_active) {
        /* Only a clean sync IDR (not CRA/IRAP alone) lifts reference-chain quarantine. */
        if (!(el->flags & DV_ID_IS_IDR))
            return false;
        c->quarantine_active = false;
    }
    return true;
}

static bool el_provably_older_than_bl(enum dv_pair_mode mode,
                                      bool poc_whitelisted,
                                      const struct dv_frame_identity *bl,
                                      const struct dv_frame_identity *el)
{
    if (!bl || !el)
        return false;
    /* AU numbers and mirrored PTS can NEVER establish display order. */
    if ((bl->flags & DV_ID_SPLIT_AU) || (el->flags & DV_ID_SPLIT_AU)) {
        if (mode == DV_PAIR_MODE_POC && poc_whitelisted &&
            (bl->flags & DV_ID_POC_VALID) && (el->flags & DV_ID_POC_VALID))
            return el->position < bl->position;
        return false;
    }
    if ((bl->flags & DV_ID_PTS_VALID) && (el->flags & DV_ID_PTS_VALID) &&
        !(bl->flags & DV_ID_PTS_MIRRORED) && !(el->flags & DV_ID_PTS_MIRRORED) &&
        isfinite(bl->pts_sec) && isfinite(el->pts_sec)) {
        return el->pts_sec < bl->pts_sec - 1e-6;
    }
    return false;
}

struct dv_queue_action dv_pair_queue_step(struct dv_pair_queue_ctrl *c,
                                          enum dv_pair_mode mode,
                                          bool poc_whitelisted,
                                          const struct dv_poc_aligner *aligner,
                                          const struct dv_frame_identity *bl_q,
                                          int bl_count,
                                          const struct dv_frame_identity *el_q,
                                          int el_count,
                                          bool bl_eof,
                                          bool el_eof,
                                          bool downstream_ready,
                                          bool el_possible,
                                          bool wait_expired,
                                          uint64_t current_epoch,
                                          bool allow_el_drop_stale)
{
    struct dv_queue_action act = { .kind = DV_QACT_NEED_INPUT, .el_index = -1 };
    if (!c)
        return act;

    if (!downstream_ready) {
        act.kind = DV_QACT_WAIT;
        return act;
    }

    if (bl_count <= 0) {
        if (bl_eof) {
            act.kind = DV_QACT_EOF;
            act.drain_el = el_count > 0;
            act.reset_timer = true;
            return act;
        }
        act.kind = DV_QACT_NEED_INPUT;
        return act;
    }

    const struct dv_frame_identity *bl = &bl_q[0];

    /* Drop stale-epoch BL immediately without outputting across a seek barrier. */
    if (current_epoch && bl->timeline_epoch != current_epoch) {
        act.kind = DV_QACT_DROP_BL;
        act.reason = DV_PAIR_REASON_DOMAIN_MISMATCH;
        return act;
    }

    /* Check monotonic BL position regression in strict POC mode. */
    const bool strict_poc = (mode == DV_PAIR_MODE_POC) && poc_whitelisted &&
                            (bl->flags & DV_ID_SPLIT_AU) &&
                            (bl->flags & DV_ID_POC_VALID);
    if (strict_poc && c->has_last_bl_pos && bl->position <= c->last_bl_pos) {
        dv_pair_queue_ctrl_on_el_corrupt(c);
        act.kind = DV_QACT_EMIT_BL;
        act.reason = DV_PAIR_REASON_POC_BACKWARD;
        act.drain_el = el_count > 0;
        c->last_bl_pos = bl->position;
        return act;
    }

    /* Step 1: Drop corrupt / wrong-epoch ELs before matching so they never block progress. */
    for (int i = 0; i < el_count; i++) {
        if (current_epoch && el_q[i].timeline_epoch != current_epoch) {
            act.kind = DV_QACT_DROP_EL;
            act.el_index = i;
            act.reason = DV_PAIR_REASON_DOMAIN_MISMATCH;
            c->el_dropped_count++;
            return act;
        }
        if (layer_is_unhealthy(&el_q[i])) {
            dv_pair_queue_ctrl_on_el_corrupt(c);
            act.kind = DV_QACT_DROP_EL;
            act.el_index = i;
            act.reason = DV_PAIR_REASON_EL_CORRUPT;
            c->el_dropped_count++;
            return act;
        }
    }

    /* Step 1b: Fixed earliest BL -> scan all ELs, then reverse-scan remaining BLs for uniqueness. */
    if (!(bl->flags & (DV_ID_CORRUPT | DV_ID_REF_BROKEN)) && !c->quarantine_active) {
        int match_idx = -1;
        int num_matches = 0;
        for (int i = 0; i < el_count; i++) {
            if (dv_pair_ids_match(mode, poc_whitelisted, aligner, bl, &el_q[i])) {
                match_idx = i;
                num_matches++;
            }
        }
        if (num_matches == 1) {
            for (int j = 1; j < bl_count; j++) {
                if (dv_pair_ids_match(mode, poc_whitelisted, aligner, &bl_q[j], &el_q[match_idx]))
                    num_matches++;
            }
        }
        if (num_matches > 1) {
            /* Ambiguous duplicate key: isolate interval and drain ELs instead of picking arbitrarily. */
            dv_pair_queue_ctrl_on_el_corrupt(c);
            act.kind = DV_QACT_EMIT_BL;
            act.reason = DV_PAIR_REASON_AMBIGUOUS_DUPLICATE;
            act.drain_el = el_count > 0;
            if (strict_poc) {
                c->has_last_bl_pos = true;
                c->last_bl_pos = bl->position;
            }
            return act;
        }
        if (num_matches == 1) {
            c->wait_state = DV_WAIT_READY;
            c->active_deadline_ns = 0;
            c->paused_remaining_ns = 0;
            c->bl_scans_since_el_progress = 0;
            if (strict_poc) {
                c->has_last_bl_pos = true;
                c->last_bl_pos = bl->position;
            }
            act.kind = DV_QACT_MATCH;
            act.el_index = match_idx;
            act.reset_timer = true;
            act.reason = strict_poc ? DV_PAIR_REASON_MATCHED_POC :
                         (bl->flags & DV_ID_SPLIT_AU) ? DV_PAIR_REASON_MATCHED_SPLIT_AU :
                                                        DV_PAIR_REASON_MATCHED_PTS;
            return act;
        }
    }

    /* Drop provably stale EL ONLY when monotonic display position or real non-mirrored PTS proves it.
     * In DV-03 (BL100 missing, EL101-108 full), EL101 is NOT older than BL100 so it is PRESERVED! */
    if (allow_el_drop_stale && el_count > 0 &&
        el_provably_older_than_bl(mode, poc_whitelisted, bl, &el_q[0])) {
        act.kind = DV_QACT_DROP_EL;
        act.el_index = 0;
        act.reason = DV_PAIR_REASON_EL_MISSING;
        c->el_dropped_count++;
        return act;
    }

    /* Immediate BL-only forward reasons (no wait needed). */
    if (bl->flags & (DV_ID_CORRUPT | DV_ID_REF_BROKEN)) {
        act.kind = DV_QACT_EMIT_BL;
        act.reason = DV_PAIR_REASON_BL_CORRUPT;
        return act;
    }

    /* Note: in strict POC mode, an AU with !EL_EXPECTED may still receive its EL in another AU. */
    const bool no_split_el = (mode != DV_PAIR_MODE_POC || !poc_whitelisted) &&
                             (bl->flags & DV_ID_SPLIT_AU) && bl->au_id != 0 &&
                             !(bl->flags & DV_ID_EL_EXPECTED);
    if (el_eof) {
        act.kind = DV_QACT_EMIT_BL;
        act.reason = DV_PAIR_REASON_EL_EOF;
        if (strict_poc) {
            c->has_last_bl_pos = true;
            c->last_bl_pos = bl->position;
        }
        return act;
    }
    if (no_split_el) {
        act.kind = DV_QACT_EMIT_BL;
        act.reason = DV_PAIR_REASON_NO_EL_EXPECTED;
        if (strict_poc) {
            c->has_last_bl_pos = true;
            c->last_bl_pos = bl->position;
        }
        return act;
    }
    if (c->quarantine_active) {
        act.kind = DV_QACT_EMIT_BL;
        act.reason = DV_PAIR_REASON_REF_QUARANTINED;
        return act;
    }

    /* Step 2: Single bounded wait budget on the first unmatched BL (also covers 1-7 frame short tails). */
    if (wait_expired)
        dv_pair_queue_ctrl_on_timeout(c);

    if (el_possible && !c->budget_frozen && c->wait_state != DV_WAIT_EXHAUSTED) {
        if (c->wait_state == DV_WAIT_READY) {
            c->wait_state = DV_WAIT_ARMED;
            act.arm_timer = true;
        }
        act.kind = DV_QACT_WAIT;
        act.reason = DV_PAIR_REASON_EL_MISSING;
        return act;
    }
    if (el_possible && c->budget_frozen && c->wait_state != DV_WAIT_EXHAUSTED) {
        /* While paused / buffering, freeze budget and wait without dropping frames. */
        act.kind = DV_QACT_WAIT;
        act.reason = DV_PAIR_REASON_EL_MISSING;
        return act;
    }

    /* Step 3 & Step 4: Budget exhausted (or EL not possible).
     * Emit BL WITHOUT popping EL101-108 so BL101 can still match EL101!
     * If a full BL window (8 scans) finishes with zero EL progress, drain to prevent deadlock. */
    if (el_count > 0 && c->wait_state == DV_WAIT_EXHAUSTED) {
        c->bl_scans_since_el_progress++;
        if (c->bl_scans_since_el_progress >= DV_PAIR_QUEUE_CAP) {
            act.drain_el = true;
            c->deadlock_drains++;
            c->bl_scans_since_el_progress = 0;
            c->quarantine_active = true;
            act.kind = DV_QACT_EMIT_BL;
            act.reason = DV_PAIR_REASON_DEADLOCK_DRAIN;
            if (strict_poc) {
                c->has_last_bl_pos = true;
                c->last_bl_pos = bl->position;
            }
            return act;
        }
    }

    if (strict_poc) {
        c->has_last_bl_pos = true;
        c->last_bl_pos = bl->position;
    }
    act.kind = DV_QACT_EMIT_BL;
    act.reason = el_possible ? DV_PAIR_REASON_EL_TIMEOUT : DV_PAIR_REASON_EL_MISSING;
    return act;
}
