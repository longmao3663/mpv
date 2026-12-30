/*
 * YU Player Core P5A/P5B DisplayOutputManager:
 * - Strict transaction state machine (05 §5.1)
 * - Single Present fence & metadata candidate commit/rollback (05 §5.5)
 * - Session-scoped initial desktop snapshot latch (05 §5.7)
 * - Independent Recovering fault budget & bounded resync (05 §5.1, Q42)
 * - R12 adaptive refresh-rate bridge counters & rational preservation (05 §5.2)
 *
 * ZERO real OS display mode switching calls anywhere in this module.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "player/yu/longplay_telemetry.h"

#ifdef __cplusplus
extern "C" {
#endif

enum yu_output_tx_state {
    YU_OUT_ORDINARY = 0,
    YU_OUT_PREFLIGHT,
    YU_OUT_APPLYING,
    YU_OUT_ACTIVE,
    YU_OUT_RECOVERING,
    YU_OUT_RESTORING,
    YU_OUT_RECOVERY_PENDING,
};

enum yu_present_result {
    YU_PRESENT_NONE = 0,
    YU_PRESENT_ACCEPTED,
    YU_PRESENT_SKIPPED,
    YU_PRESENT_FAILED,
    YU_PRESENT_STATE_MISMATCH,
    YU_PRESENT_CANCELED,
};

enum yu_lease_state {
    YU_LEASE_NONE = 0,
    YU_LEASE_HELD,
    YU_LEASE_EXPIRED,
    YU_LEASE_REVOKED,
    YU_LEASE_RECOVERY_PENDING,
};

enum yu_recovery_state {
    YU_REC_NONE = 0,
    YU_REC_CLEAN,
    YU_REC_RECOVERING,
    YU_REC_RESTORED,
    YU_REC_RECOVERY_PENDING,
};

enum yu_clock_event {
    YU_CLK_AUDIO_STALL = 0,
    YU_CLK_GPU_WAIT,
    YU_CLK_IO_JITTER,
    YU_CLK_SEEK,
    YU_CLK_EOF,
};

struct yu_rational {
    int32_t num;
    int32_t den;
};

struct yu_display_mode {
    int32_t width;
    int32_t height;
    int32_t refresh_num;
    int32_t refresh_den;
    bool hdr;
    bool wcg;
    bool vrr;
    char color_format[24];
};

struct yu_output_eval_input {
    bool content_is_dv_p7_fel;
    bool content_is_hdr10;
    bool content_has_valid_rpu;
    bool content_has_usable_base;
    bool fullscreen;
    bool tv_led_preferred;
    bool device_admitted;
    bool build_signed_for_trial;
    bool required_layers_ready;
    bool lease_valid;
    bool current_hz_admitted_for_tvled;
    struct yu_rational source_fps;
};

struct yu_output_eval_result {
    bool allow_tvled;
    const char *fallback_reason; /* NULL if allow_tvled */
    const char *precedence_stage; /* recovery|content|device_build|layers|eligibility|ok */
    bool cache_hit;
};

struct yu_rate_probe {
    bool valid;
    uint64_t probe_seq;
    char session_id[96];
    char endpoint_fingerprint[128];
    uint64_t output_epoch;
    int64_t preference_revision;
    uint64_t source_segment;
    struct yu_rational source_fps;
    struct yu_display_mode current_mode;
};

struct yu_rate_plan {
    int64_t preference_revision;
    char endpoint_fingerprint[128];
    uint64_t output_epoch;
    uint64_t source_segment;
    struct yu_rational source_fps;
    bool auto_match_enabled;
    bool is_stop_marker_current;
    bool is_exact_or_multiple;
    struct yu_display_mode target_mode;
};

struct yu_rate_plan_result {
    bool accepted;
    bool applied_switch;
    const char *reason;
};

struct yu_present_key {
    char session_id[96];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t picture_id;
    uint64_t present_seq;
    uint64_t swapchain_id;
    int64_t source_pts_us;
    uint64_t layer_revision;
    uint64_t redraw_seq;
    bool is_pause_redraw;
};

struct yu_present_fence {
    bool has_pending;
    struct yu_present_key pending;
    bool metadata_candidate_ready;
    bool has_last_committed;
    uint64_t last_committed_picture_id;
    int64_t last_committed_pts_us;
    uint64_t last_committed_output_epoch;
    uint64_t last_committed_layer_revision;
    uint64_t last_committed_redraw_seq;
    uint64_t next_present_seq;
    bool metadata_committed_last;
};

struct yu_present_finish_result {
    bool ok;
    bool metadata_committed;
    bool candidate_discarded;
    bool state_mismatch;
    enum yu_present_result present_result;
    const char *reason;
};

struct yu_output_manager {
    char session_id[96];
    char device_id[128];
    char endpoint_fingerprint[128];

    enum yu_output_tx_state tx_state;
    enum yu_lease_state lease_state;
    enum yu_recovery_state recovery_state;
    enum yu_present_result present_result;

    bool initial_snapshot_latched;
    struct yu_display_mode initial_snapshot;
    struct yu_display_mode last_ordinary_mode;
    struct yu_display_mode actual_mode;
    struct yu_display_mode preferred_mode;
    bool tv_led_preferred;
    bool has_modified_display;

    /* Lease metadata */
    char lease_id[64];
    uint64_t lease_seq;
    uint64_t output_epoch;
    uint64_t geometry_revision;
    uint64_t layer_revision;

    /* Strict precedence rejection cache (prevents per-frame retry) */
    char cached_reject_key[192];
    char fallback_reason[128];

    /* Independent Recovering fault budget (MUST NOT reuse 500ms pair budget) */
    uint64_t recovering_budget_ms;
    uint64_t recovering_start_ms;
    uint32_t recovering_attempts;
    uint32_t recovering_max_attempts;
    bool recovering_active;
    char recovering_reason[64];

    /* Bounded resync & single-clock invariants (Q42) */
    bool single_clock_is_mpv;
    uint64_t resync_count;
    uint64_t dropped_late_frames;
    int64_t max_lateness_ms;

    /* Single Present fence */
    struct yu_present_fence fence;
    bool force_rebuild_required;

    /* R12 adaptive refresh-rate state & separate counters */
    bool refresh_auto_match_enabled;          /* persisted pref mirror */
    bool refresh_session_match_active;        /* effective gating for current open */
    bool refresh_pending_next_open;           /* toggled off->on mid-playback */
    bool refresh_switched_this_session;       /* true iff match SET happened */
    int64_t preference_revision;
    uint64_t source_segment;
    struct yu_rational source_fps;
    struct yu_display_mode pre_match_mode;
    uint64_t refresh_match_set_count;
    uint64_t refresh_restore_set_count;
    uint64_t signal_handshake_count;
    uint64_t probe_seq;
    struct yu_rate_probe last_probe;
    char last_rate_skip_reason[64];

    /* Physical receiver confirmation stays "unknown" without physical evidence */
    char receiver_confirmed[16];

    /* P5C W-05 recovery step audit trace (decoupled from media exit result) */
    struct yu_w05_trace w05_trace;
};

const char *yu_output_tx_state_name(enum yu_output_tx_state s);
const char *yu_present_result_name(enum yu_present_result r);
const char *yu_lease_state_name(enum yu_lease_state s);
const char *yu_recovery_state_name(enum yu_recovery_state s);

bool yu_rational_valid(struct yu_rational r);
bool yu_rational_equal(struct yu_rational a, struct yu_rational b);
bool yu_mode_same_timing(const struct yu_display_mode *a, const struct yu_display_mode *b);

void yu_output_mgr_init(struct yu_output_manager *mgr,
                        const char *session_id,
                        const char *device_id,
                        const char *endpoint_fingerprint,
                        const struct yu_display_mode *desktop_mode,
                        bool auto_match_enabled_at_open);

/* Strict precedence evaluation (05 §5.1). */
struct yu_output_eval_result yu_output_mgr_evaluate_tvled(
    struct yu_output_manager *mgr,
    const struct yu_output_eval_input *in);

/* Latch initial desktop snapshot ONCE per session (never overwritten on segment change). */
void yu_output_mgr_latch_initial_snapshot(struct yu_output_manager *mgr,
                                          const struct yu_display_mode *snap);

/* Simulated transaction state machine transitions (ZERO physical display calls). */
bool yu_output_mgr_begin_preflight(struct yu_output_manager *mgr,
                                   const char *lease_id,
                                   uint64_t lease_seq,
                                   const struct yu_display_mode *target_mode,
                                   const char **out_err);
bool yu_output_mgr_begin_apply(struct yu_output_manager *mgr, const char **out_err);
bool yu_output_mgr_confirm_active(struct yu_output_manager *mgr,
                                  const struct yu_display_mode *readback_mode,
                                  const char **out_err);
bool yu_output_mgr_leave_dedicated(struct yu_output_manager *mgr,
                                   const struct yu_display_mode *ordinary_readback,
                                   const char **out_err);
bool yu_output_mgr_complete_restore(struct yu_output_manager *mgr,
                                    const struct yu_display_mode *restored_readback,
                                    const char **out_err);
bool yu_output_mgr_enter_recovering(struct yu_output_manager *mgr,
                                    uint64_t now_ms,
                                    const char *reason,
                                    const char **out_err);
bool yu_output_mgr_recover_frame_ok(struct yu_output_manager *mgr);
bool yu_output_mgr_tick_recovering(struct yu_output_manager *mgr, uint64_t now_ms);
void yu_output_mgr_enter_recovery_pending(struct yu_output_manager *mgr,
                                          const char *reason);
bool yu_output_mgr_ack_manual_restore(struct yu_output_manager *mgr,
                                      const char *operator_name,
                                      const struct yu_display_mode *restored_readback);
void yu_output_mgr_handle_segment_change(struct yu_output_manager *mgr,
                                         uint64_t new_segment,
                                         const struct yu_display_mode *current_mode_hint);

/* Single Present fence (P5A pure-video: rejects duplicate same-PTS). */
bool yu_output_mgr_stage_present(struct yu_output_manager *mgr,
                                 const struct yu_present_key *key,
                                 uint64_t *out_assigned_present_seq,
                                 bool pure_video_strict_pts,
                                 const char **out_err);
struct yu_present_finish_result yu_output_mgr_finish_present(
    struct yu_output_manager *mgr,
    const struct yu_present_key *ack_key,
    int32_t present_hr,
    bool metadata_commit_ok);

/* Bounded resync & late frame drop (single mpv clock). */
bool yu_output_mgr_should_drop_late_frame(struct yu_output_manager *mgr,
                                          int64_t lateness_ms);
void yu_output_mgr_handle_clock_event(struct yu_output_manager *mgr,
                                      enum yu_clock_event ev,
                                      uint64_t now_ms);

/* R12 adaptive refresh-rate bridge. */
void yu_output_mgr_set_auto_match_pref(struct yu_output_manager *mgr,
                                       bool enabled,
                                       int64_t preference_revision,
                                       bool mid_playback);
struct yu_rate_probe yu_output_mgr_emit_rate_probe(struct yu_output_manager *mgr,
                                                   struct yu_rational source_fps,
                                                   uint64_t source_segment);
struct yu_rate_plan_result yu_output_mgr_apply_rate_plan(struct yu_output_manager *mgr,
                                                         const struct yu_rate_plan *plan);
void yu_output_mgr_notify_non_switch_event(struct yu_output_manager *mgr,
                                           const char *kind);

/* Simulated/QA fault & lifecycle injection entry point. */
bool yu_output_mgr_inject_sim_event(struct yu_output_manager *mgr,
                                    const char *event_name,
                                    uint64_t now_ms,
                                    const char **out_note);

#ifdef __cplusplus
}
#endif
