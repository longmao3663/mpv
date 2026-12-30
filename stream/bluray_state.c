/*
 * This file is part of mpv (YU Player Core P3 Blu-ray state machine).
 */

#include "bluray_state.h"

#include <stdio.h>
#include <string.h>

static uint64_t unwrap_90k(struct bd_seg_record *seg, uint64_t raw)
{
    uint64_t masked = raw & BD_CLOCK_90K_MASK;
    if (!seg->has_last_raw) {
        // REV-030: anchor first packet after open/seek against segment in_time
        // so a packet arriving just after a 33-bit wrap gets the right cycle
        // instead of a massive negative offset.
        uint64_t anchor = seg->in_time_90k & BD_CLOCK_90K_MASK;
        if (masked < anchor && (anchor - masked) > BD_CLOCK_90K_HALF) {
            seg->wrap_offset_90k = (int64_t)BD_CLOCK_90K_WRAP;
        } else {
            seg->wrap_offset_90k = 0;
        }
    } else {
        if (masked < seg->last_raw_90k &&
            (seg->last_raw_90k - masked) > BD_CLOCK_90K_HALF) {
            seg->wrap_offset_90k += (int64_t)BD_CLOCK_90K_WRAP;
        } else if (masked > seg->last_raw_90k &&
                   (masked - seg->last_raw_90k) > BD_CLOCK_90K_HALF &&
                   seg->wrap_offset_90k >= (int64_t)BD_CLOCK_90K_WRAP) {
            seg->wrap_offset_90k -= (int64_t)BD_CLOCK_90K_WRAP;
        }
    }
    seg->last_raw_90k = masked;
    seg->has_last_raw = true;
    return masked + (uint64_t)seg->wrap_offset_90k;
}

bool bd_clock_map_pts_90k(struct bd_seg_record *seg,
                          uint64_t raw_clip_pts_90k,
                          int64_t *out_playlist_90k,
                          int64_t *out_playlist_ms)
{
    if (!seg)
        return false;

    uint64_t unwrapped = unwrap_90k(seg, raw_clip_pts_90k);
    uint64_t in_t = seg->in_time_90k;
    uint64_t out_t = seg->out_time_90k;

    /* Handle wrap on out_time when clip spans 33-bit boundary. */
    if (out_t > 0 && out_t < in_t && (in_t - out_t) > BD_CLOCK_90K_HALF) {
        out_t += BD_CLOCK_90K_WRAP;
    }

    int64_t rel = (int64_t)unwrapped - (int64_t)in_t;
    int64_t pl_90k = (int64_t)seg->start_time_90k + rel;
    if (out_playlist_90k)
        *out_playlist_90k = pl_90k;
    if (out_playlist_ms)
        *out_playlist_ms = (pl_90k * 1000) / (int64_t)BD_TIMEBASE_90K;

    /* Presentation window is [in_time, out_time): pre-roll before in_time returns false. */
    if (unwrapped < in_t)
        return false;
    if (out_t > in_t && unwrapped >= out_t)
        return false;
    return true;
}

void bd_cb_gen_init(struct bd_cb_gen_state *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    st->generation = 1;
    st->active = true;
}

bool bd_cb_gen_acquire(struct bd_cb_gen_state *st, uint64_t gen_token)
{
    if (!st || !st->active || st->closing)
        return false;
    if (gen_token == 0 || gen_token != st->generation)
        return false;
    st->in_flight++;
    return true;
}

void bd_cb_gen_release(struct bd_cb_gen_state *st)
{
    if (!st || st->in_flight == 0)
        return;
    st->in_flight--;
}

void bd_cb_gen_begin_close(struct bd_cb_gen_state *st)
{
    if (!st)
        return;
    st->closing = true;
    st->active = false;
    st->generation++;
}

bool bd_cb_gen_can_close(const struct bd_cb_gen_state *st)
{
    if (!st)
        return true;
    return st->closing && !st->active && st->in_flight == 0;
}

void bd_menu_failure_reset(struct bd_menu_failure_ctx *ctx)
{
    if (!ctx)
        return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->stage = BD_FAIL_NONE;
    ctx->winner = BD_CHOICE_NONE;
}

void bd_menu_failure_set(struct bd_menu_failure_ctx *ctx,
                         enum bd_menu_failure_stage stage,
                         bool retryable,
                         bool readable_with_titles,
                         uint64_t seq)
{
    if (!ctx)
        return;
    bd_menu_failure_reset(ctx);
    ctx->stage = stage;
    ctx->retryable = retryable;
    if (stage == BD_FAIL_NONE)
        return;

    uint32_t actions = BD_ACT_CANCEL;
    if (retryable)
        actions |= BD_ACT_RETRY;
    /* Q8: main_title button ONLY when disc is readable and has valid titles. */
    if (readable_with_titles &&
        stage != BD_FAIL_UNREADABLE_DISC &&
        stage != BD_FAIL_ENCRYPTED_DISC) {
        actions |= BD_ACT_MAIN_TITLE;
    }
    ctx->available_actions = actions;
    snprintf(ctx->failure_id, sizeof(ctx->failure_id), "fail-%04llu",
             (unsigned long long)(seq ? seq : 1));
}

enum bd_menu_decide_rc bd_menu_failure_decide(struct bd_menu_failure_ctx *ctx,
                                              const char *failure_id,
                                              enum bd_menu_choice choice)
{
    if (!ctx || ctx->stage == BD_FAIL_NONE || !failure_id || !failure_id[0])
        return BD_DECIDE_WRONG_ID;
    if (strcmp(ctx->failure_id, failure_id) != 0)
        return BD_DECIDE_WRONG_ID;

    uint32_t bit = 0;
    if (choice == BD_CHOICE_RETRY)
        bit = BD_ACT_RETRY;
    else if (choice == BD_CHOICE_MAIN_TITLE)
        bit = BD_ACT_MAIN_TITLE;
    else if (choice == BD_CHOICE_CANCEL)
        bit = BD_ACT_CANCEL;
    else
        return BD_DECIDE_NOT_ALLOWED;

    if (ctx->decided) {
        return (ctx->winner == choice) ? BD_DECIDE_ALREADY_SAME : BD_DECIDE_CONFLICT;
    }
    if (!(ctx->available_actions & bit))
        return BD_DECIDE_NOT_ALLOWED;

    ctx->decided = true;
    ctx->winner = choice;
    return BD_DECIDE_OK;
}

const char *bd_menu_failure_stage_name(enum bd_menu_failure_stage stage)
{
    switch (stage) {
    case BD_FAIL_MISSING_JVM:     return "missing_jvm";
    case BD_FAIL_MISSING_JAR:     return "missing_jar";
    case BD_FAIL_CORRUPT_JAR:     return "corrupt_jar";
    case BD_FAIL_BD_PLAY_FAILED:  return "bd_play_failed";
    case BD_FAIL_NO_MENU_SUPPORT: return "no_menu_support";
    case BD_FAIL_UNREADABLE_DISC: return "unreadable_disc";
    case BD_FAIL_ENCRYPTED_DISC:  return "encrypted_disc";
    case BD_FAIL_NONE:
    default:                      return "none";
    }
}

const char *bd_menu_choice_name(enum bd_menu_choice choice)
{
    switch (choice) {
    case BD_CHOICE_RETRY:      return "retry";
    case BD_CHOICE_MAIN_TITLE: return "main_title";
    case BD_CHOICE_CANCEL:     return "cancel";
    case BD_CHOICE_NONE:
    default:                   return "none";
    }
}

const char *bd_still_mode_name(enum bd_still_mode mode)
{
    switch (mode) {
    case BD_STILL_TIMED:      return "timed";
    case BD_STILL_INDEFINITE: return "indefinite";
    case BD_STILL_NONE:
    default:                  return "none";
    }
}

const char *bd_focus_owner_name(enum bd_focus_owner owner)
{
    switch (owner) {
    case BD_FOCUS_DISC:     return "disc";
    case BD_FOCUS_CONTROLS: return "controls";
    case BD_FOCUS_MODAL:    return "modal";
    case BD_FOCUS_NONE:
    default:                return "none";
    }
}

void bd_still_enter(struct bd_still_state *st, int still_seconds, uint64_t now_us)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    if (still_seconds > 0) {
        st->mode = BD_STILL_TIMED;
        st->budget_us = (uint64_t)still_seconds * UINT64_C(1000000);
        st->last_tick_us = now_us;
    } else {
        st->mode = BD_STILL_INDEFINITE;
        st->last_tick_us = now_us;
    }
}

void bd_still_clear(struct bd_still_state *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    st->mode = BD_STILL_NONE;
}

bool bd_still_tick(struct bd_still_state *st,
                   uint64_t now_us,
                   bool paused,
                   bool av_drained)
{
    if (!st || st->mode != BD_STILL_TIMED)
        return false;

    bool should_count = !paused && av_drained;
    if (st->counting && should_count && now_us > st->last_tick_us) {
        st->elapsed_us += now_us - st->last_tick_us;
    }
    st->counting = should_count;
    st->last_tick_us = now_us;

    if (st->elapsed_us >= st->budget_us) {
        bd_still_clear(st);
        return true;
    }
    return false;
}

bool bd_still_is_real_eof(const struct bd_still_state *st)
{
    if (!st)
        return true;
    /* Neither timed nor indefinite still is a real end-of-file. */
    return st->mode == BD_STILL_NONE;
}

bool bd_segments_are_seamless(const struct bd_seg_record *prev,
                              const struct bd_seg_record *next)
{
    if (!prev || !next)
        return false;
    if (prev->mpls != next->mpls)
        return false;
    uint64_t prev_dur = prev->out_time_90k > prev->in_time_90k
                            ? (prev->out_time_90k - prev->in_time_90k)
                            : 0;
    uint64_t expected_next_start = prev->start_time_90k + prev_dur;
    /* Allow 1 frame (~3750 ticks at 24fps) tolerance for integer rounding. */
    int64_t delta = (int64_t)next->start_time_90k - (int64_t)expected_next_start;
    if (delta < 0)
        delta = -delta;
    return delta <= 4500;
}

bool bd_same_pair_segment(const struct bd_seg_record *a,
                          const struct bd_seg_record *b)
{
    if (!a || !b)
        return false;
    /* Duplicate Clip references across PlayItems have distinct source_segment
     * and play_item IDs, so identical clip-relative PTS values never cross-pair. */
    return a->source_segment != 0 &&
           a->source_segment == b->source_segment &&
           a->mpls == b->mpls &&
           a->play_item == b->play_item &&
           a->angle == b->angle;
}

enum bd_pg_source bd_select_pg_source(bool demux_pg_active, bool bdj_argb_carries_pg)
{
    /* Single-source PG dedup: BD-J ARGB PG takes precedence over demux PGS. */
    if (bdj_argb_carries_pg)
        return BD_PG_SRC_BDJ_ARGB;
    if (demux_pg_active)
        return BD_PG_SRC_DEMUX;
    return BD_PG_SRC_NONE;
}

bool bd_popup_triggers_mode_switch(void)
{
    return false; /* Popup overlay updates layers only; zero mode switch. */
}

bool bd_disc_layer_inherits_ui_ref_white(void)
{
    return false; /* Disc graphic planes never inherit player control reference white. */
}
