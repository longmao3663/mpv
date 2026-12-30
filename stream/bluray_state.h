/*
 * This file is part of mpv (YU Player Core P3 Blu-ray state machine).
 *
 * Pure C11, zero mpv-internal dependencies so it is independently unit-testable
 * under -Wall -Wextra -Werror.
 */

#ifndef MPV_STREAM_BLURAY_STATE_H
#define MPV_STREAM_BLURAY_STATE_H

#include <stdbool.h>
#include <stdint.h>

#define BD_CLOCK_90K_WRAP (UINT64_C(1) << 33)
#define BD_CLOCK_90K_MASK (BD_CLOCK_90K_WRAP - 1)
#define BD_CLOCK_90K_HALF (UINT64_C(1) << 32)
#define BD_TIMEBASE_90K   UINT64_C(90000)

/* Exact failure stage taxonomy (P3-contract-v1 §1 / Q8). */
enum bd_menu_failure_stage {
    BD_FAIL_NONE = 0,
    BD_FAIL_MISSING_JVM,
    BD_FAIL_MISSING_JAR,
    BD_FAIL_CORRUPT_JAR,
    BD_FAIL_BD_PLAY_FAILED,
    BD_FAIL_NO_MENU_SUPPORT,
    BD_FAIL_UNREADABLE_DISC,
    BD_FAIL_ENCRYPTED_DISC,
};

enum bd_menu_action_bits {
    BD_ACT_RETRY      = 1u << 0,
    BD_ACT_MAIN_TITLE = 1u << 1,
    BD_ACT_CANCEL     = 1u << 2,
};

enum bd_menu_choice {
    BD_CHOICE_NONE = 0,
    BD_CHOICE_RETRY,
    BD_CHOICE_MAIN_TITLE,
    BD_CHOICE_CANCEL,
};

enum bd_menu_decide_rc {
    BD_DECIDE_OK = 0,
    BD_DECIDE_ALREADY_SAME,
    BD_DECIDE_CONFLICT,
    BD_DECIDE_WRONG_ID,
    BD_DECIDE_NOT_ALLOWED,
};

enum bd_still_mode {
    BD_STILL_NONE = 0,
    BD_STILL_TIMED,
    BD_STILL_INDEFINITE,
};

enum bd_focus_owner {
    BD_FOCUS_NONE = 0,
    BD_FOCUS_DISC,
    BD_FOCUS_CONTROLS,
    BD_FOCUS_MODAL,
};

/* Immutable PlayItem segment record keyed by unique monotonic source_segment. */
struct bd_seg_record {
    uint64_t source_segment;
    int32_t mpls;
    int32_t play_item;
    int32_t clip_index;
    int32_t angle;          /* 1-based */
    uint64_t in_time_90k;
    uint64_t out_time_90k;
    uint64_t start_time_90k;
    bool has_last_raw;
    uint64_t last_raw_90k;
    int64_t wrap_offset_90k;
};

/* 33-bit wrap-aware 90 kHz PlayItem integer mapping:
 *   playlist_time = start_time + unwrap(clip_pts) - in_time
 * Returns true when the sample lies within the presentation interval
 * [in_time, out_time); pre-roll samples before in_time return false while
 * still writing their signed/mapped playlist timestamp for decoding.
 */
bool bd_clock_map_pts_90k(struct bd_seg_record *seg,
                          uint64_t raw_clip_pts_90k,
                          int64_t *out_playlist_90k,
                          int64_t *out_playlist_ms);

/* Callback registration generation guard for teardown safety:
 * invalidate -> stop reads -> unregister callbacks -> drain in-flight -> bd_close
 */
struct bd_cb_gen_state {
    uint64_t generation;
    bool active;
    bool closing;
    uint32_t in_flight;
};

void bd_cb_gen_init(struct bd_cb_gen_state *st);
bool bd_cb_gen_acquire(struct bd_cb_gen_state *st, uint64_t gen_token);
void bd_cb_gen_release(struct bd_cb_gen_state *st);
void bd_cb_gen_begin_close(struct bd_cb_gen_state *st);
bool bd_cb_gen_can_close(const struct bd_cb_gen_state *st);

/* Menu startup failure context + single-winner operation fence (Q8). */
struct bd_menu_failure_ctx {
    enum bd_menu_failure_stage stage;
    bool retryable;
    uint32_t available_actions;
    char failure_id[64];
    bool decided;
    enum bd_menu_choice winner;
};

void bd_menu_failure_reset(struct bd_menu_failure_ctx *ctx);
void bd_menu_failure_set(struct bd_menu_failure_ctx *ctx,
                         enum bd_menu_failure_stage stage,
                         bool retryable,
                         bool readable_with_titles,
                         uint64_t seq);
enum bd_menu_decide_rc bd_menu_failure_decide(struct bd_menu_failure_ctx *ctx,
                                              const char *failure_id,
                                              enum bd_menu_choice choice);
const char *bd_menu_failure_stage_name(enum bd_menu_failure_stage stage);
const char *bd_menu_choice_name(enum bd_menu_choice choice);
const char *bd_still_mode_name(enum bd_still_mode mode);
const char *bd_focus_owner_name(enum bd_focus_owner owner);

/* Timed / indefinite still state machine (pause never burns timed budget). */
struct bd_still_state {
    enum bd_still_mode mode;
    uint64_t budget_us;
    uint64_t elapsed_us;
    uint64_t last_tick_us;
    bool counting;
};

void bd_still_enter(struct bd_still_state *st, int still_seconds, uint64_t now_us);
void bd_still_clear(struct bd_still_state *st);
/* Returns true if timed still expired and should skip; NEVER true for indefinite still. */
bool bd_still_tick(struct bd_still_state *st,
                   uint64_t now_us,
                   bool paused,
                   bool av_drained);
bool bd_still_is_real_eof(const struct bd_still_state *st);

/* Check whether two segments can keep the same timeline_epoch (seamless transition). */
bool bd_segments_are_seamless(const struct bd_seg_record *prev,
                              const struct bd_seg_record *next);

/* Check whether two packets can pair inside the same clip segment (prevents
 * duplicate clip references from pairing across different PlayItems). */
bool bd_same_pair_segment(const struct bd_seg_record *a,
                          const struct bd_seg_record *b);

/* P6B disc overlay & mode transition helpers (04 §4.4, 05 §5.5). */
enum bd_pg_source {
    BD_PG_SRC_NONE = 0,
    BD_PG_SRC_DEMUX,
    BD_PG_SRC_BDJ_ARGB,
};

enum bd_pg_source bd_select_pg_source(bool demux_pg_active, bool bdj_argb_carries_pg);
bool bd_popup_triggers_mode_switch(void);
bool bd_disc_layer_inherits_ui_ref_white(void);

#endif /* MPV_STREAM_BLURAY_STATE_H */
