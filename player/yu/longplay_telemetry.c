/*
 * YU Player Core P5C Longplay Telemetry (W-04) & Recovery Step Audit (W-05).
 * Pure C11, O(1) memory, zero real OS display calls.
 */

#include "player/yu/longplay_telemetry.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static void lp_copy_str(char *dst, size_t sz, const char *src)
{
    if (!dst || sz == 0)
        return;
    snprintf(dst, sz, "%s", src ? src : "");
}

static void hist_init(struct yu_lp_histogram *h, double bin_width)
{
    memset(h, 0, sizeof(*h));
    h->bin_width = bin_width > 0.0 ? bin_width : 1.0;
}

static void hist_add(struct yu_lp_histogram *h, double val)
{
    if (val < 0.0 || isnan(val))
        return;
    if (val > h->max_value)
        h->max_value = val;
    size_t idx = (size_t)(val / h->bin_width);
    if (idx >= YU_LP_HIST_BINS)
        idx = YU_LP_HIST_BINS - 1;
    h->bins[idx]++;
    h->total++;
}

double yu_lp_hist_percentile(const struct yu_lp_histogram *h, double q)
{
    if (!h || h->total == 0)
        return 0.0;
    if (q <= 0.0)
        return 0.0;
    if (q >= 1.0)
        return h->max_value;
    uint64_t target = (uint64_t)ceil(q * (double)h->total);
    if (target == 0)
        target = 1;
    if (target > h->total)
        target = h->total;
    uint64_t acc = 0;
    for (size_t i = 0; i < YU_LP_HIST_BINS; i++) {
        acc += h->bins[i];
        if (acc >= target) {
            if (i == YU_LP_HIST_BINS - 1)
                return h->max_value;
            double est = (double)(i + 1) * h->bin_width;
            return est < h->max_value ? est : h->max_value;
        }
    }
    return h->max_value;
}

const char *yu_w05_step_name(enum yu_w05_step step)
{
    switch (step) {
    case YU_W05_STOP:       return "stop";
    case YU_W05_DRAIN:      return "drain";
    case YU_W05_CLAIM:      return "claim";
    case YU_W05_RESTORE:    return "restore";
    case YU_W05_READBACK_1: return "readback_1";
    case YU_W05_READBACK_2: return "readback_2";
    case YU_W05_FINALIZE:   return "finalize";
    default:                return "unknown";
    }
}

const char *yu_media_exit_outcome_name(enum yu_media_exit_outcome o)
{
    switch (o) {
    case YU_MEDIA_EXIT_NONE:     return "none";
    case YU_MEDIA_EXIT_OK:       return "ok";
    case YU_MEDIA_EXIT_EOF:      return "eof";
    case YU_MEDIA_EXIT_FAILED:   return "failed";
    case YU_MEDIA_EXIT_CANCELED: return "canceled";
    case YU_MEDIA_EXIT_UNKNOWN:
    default:                     return "unknown";
    }
}

const char *yu_desktop_recovery_verdict_name(enum yu_desktop_recovery_verdict v)
{
    switch (v) {
    case YU_DESK_REC_NONE:           return "none";
    case YU_DESK_REC_RESTORED_EXACT: return "restored_exact";
    case YU_DESK_REC_PENDING:        return "pending";
    case YU_DESK_REC_FAILED:         return "failed";
    case YU_DESK_REC_UNKNOWN:
    default:                         return "unknown";
    }
}

enum yu_media_exit_outcome yu_parse_media_exit_outcome(const char *s)
{
    if (!s || !s[0])
        return YU_MEDIA_EXIT_UNKNOWN;
    if (strcmp(s, "ok") == 0)
        return YU_MEDIA_EXIT_OK;
    if (strcmp(s, "eof") == 0)
        return YU_MEDIA_EXIT_EOF;
    if (strcmp(s, "failed") == 0 || strcmp(s, "media_failed") == 0)
        return YU_MEDIA_EXIT_FAILED;
    if (strcmp(s, "canceled") == 0)
        return YU_MEDIA_EXIT_CANCELED;
    if (strcmp(s, "none") == 0)
        return YU_MEDIA_EXIT_NONE;
    return YU_MEDIA_EXIT_UNKNOWN;
}

static void lp_reset_run_stats(struct yu_longplay_telemetry *lp,
                               uint64_t audio_epoch)
{
    memset(lp->ring, 0, sizeof(lp->ring));
    lp->ring_head = 0;
    lp->ring_count = 0;

    lp->total_frames = 0;
    lp->dropped_frames = 0;
    lp->repeated_frames = 0;
    lp->audio_underrun_count = 0;
    lp->audio_deadline_errors = 0;
    lp->unrecoverable_drift_count = 0;
    lp->w04_clean = true;
    lp->passed_w04_8660_checkpoint = false;

    /* STRICT: never relax tolerance (e.g. historical 3000 ms). */
    lp->tolerance_relaxed = false;
    lp->max_allowed_av_delta_ms = YU_LP_MAX_ALLOWED_AV_DELTA_MS;
    lp->audio_deadline_budget_ms = YU_LP_DEFAULT_AUDIO_DEADLINE_BUDGET_MS;

    lp->av_delta_samples = 0;
    lp->max_abs_av_delta_ms = 0.0;
    lp->over_40ms_frames = 0;
    lp->over_40ms_duration_ms = 0.0;
    lp->nominal_frame_duration_ms = 1001.0 / 24.0; /* 4K 24000/1001 default */

    hist_init(&lp->av_delta_hist, 1.0);       /* 0..127+ ms, 1 ms bins */
    hist_init(&lp->io_wait_hist, 250.0);      /* 0..32 ms */
    hist_init(&lp->reconstruct_hist, 250.0);  /* 0..32 ms */
    hist_init(&lp->gpu_fence_hist, 250.0);    /* 0..32 ms */
    hist_init(&lp->present_hist, 250.0);      /* 0..32 ms */
    lp->late_max_us = 0;

    lp->post_seek_active = false;
    memset(&lp->pre_seek, 0, sizeof(lp->pre_seek));
    memset(&lp->post_seek, 0, sizeof(lp->post_seek));
    memset(lp->segments, 0, sizeof(lp->segments));
    lp->segment_count = 0;

    lp->audio_epoch = audio_epoch > 0 ? audio_epoch : 1;
    lp->audio_endpoint_rebuild_count = 0;
    lp->last_anchor_recovery_us = 0;
    lp->max_anchor_recovery_us = 0;

    lp->eof_reached = false;
    lp->eof_monotonic_us = 0;
}

void yu_lp_init(struct yu_longplay_telemetry *lp,
                const char *session_id,
                uint64_t initial_audio_epoch)
{
    if (!lp)
        return;
    memset(lp, 0, sizeof(*lp));
    lp_copy_str(lp->session_id, sizeof(lp->session_id), session_id);
    lp->play_run_index = 1;
    lp->reopen_count = 0;
    lp->reopen_clean = true;
    lp_reset_run_stats(lp, initial_audio_epoch);
    lp_copy_str(lp->w05.recovery_owner, sizeof(lp->w05.recovery_owner), "none");
}

static struct yu_lp_segment_stats *find_or_alloc_segment(
    struct yu_longplay_telemetry *lp, uint64_t seg_idx)
{
    for (size_t i = 0; i < YU_LP_MAX_SEGMENTS; i++) {
        if (lp->segments[i].used && lp->segments[i].segment_index == seg_idx)
            return &lp->segments[i];
    }
    if (lp->segment_count < YU_LP_MAX_SEGMENTS) {
        struct yu_lp_segment_stats *slot = &lp->segments[lp->segment_count++];
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        slot->segment_index = seg_idx;
        return slot;
    }
    /* Bounded: reuse last slot when exceeding 16 segments (O(1) memory). */
    struct yu_lp_segment_stats *slot = &lp->segments[YU_LP_MAX_SEGMENTS - 1];
    return slot;
}

static void update_bucket(struct yu_lp_bucket_stats *b,
                          const struct yu_lp_frame_sample *s,
                          bool has_abs_delta,
                          double abs_delta_ms,
                          bool over_40,
                          double frame_dur_ms)
{
    b->frames++;
    if (s->dropped)
        b->dropped_frames++;
    if (s->audio_deadline_error)
        b->audio_deadline_errors++;
    if (has_abs_delta) {
        if (abs_delta_ms > b->max_abs_av_delta_ms)
            b->max_abs_av_delta_ms = abs_delta_ms;
        if (over_40)
            b->over_40ms_duration_ms += frame_dur_ms;
    }
}

void yu_lp_record_frame(struct yu_longplay_telemetry *lp,
                        const struct yu_lp_frame_sample *sample)
{
    if (!lp || !sample)
        return;

    struct yu_lp_frame_sample s = *sample;
    lp->total_frames++;
    s.frame_index = lp->total_frames;
    if (s.audio_epoch == 0)
        s.audio_epoch = lp->audio_epoch;
    if (lp->post_seek_active)
        s.post_seek = true;

    /* Never fabricate 0 for missing audio clock. */
    if (!s.has_audio_clock) {
        s.playing_audio_pts_ms = 0.0;
        s.av_delta_ms = 0.0;
    }

    /* Push into fixed 256-frame ring buffer. */
    lp->ring[lp->ring_head] = s;
    lp->ring_head = (lp->ring_head + 1) % YU_LP_RING_CAPACITY;
    if (lp->ring_count < YU_LP_RING_CAPACITY)
        lp->ring_count++;

    if (s.dropped)
        lp->dropped_frames++;
    if (s.repeated)
        lp->repeated_frames++;
    if (s.audio_underrun)
        lp->audio_underrun_count++;

    /* Strictly forbid relaxing audio deadline tolerance. */
    lp->tolerance_relaxed = false;
    if (s.audio_deadline_error) {
        lp->audio_deadline_errors++;
        lp->w04_clean = false;
    }

    bool has_delta = s.has_audio_clock && !isnan(s.av_delta_ms);
    double abs_delta = has_delta ? fabs(s.av_delta_ms) : 0.0;
    bool over_40 = has_delta && (abs_delta > lp->max_allowed_av_delta_ms);

    if (has_delta) {
        lp->av_delta_samples++;
        hist_add(&lp->av_delta_hist, abs_delta);
        if (abs_delta > lp->max_abs_av_delta_ms)
            lp->max_abs_av_delta_ms = abs_delta;
        if (over_40) {
            lp->over_40ms_frames++;
            lp->over_40ms_duration_ms += lp->nominal_frame_duration_ms;
        }
        /* Unrecoverable drift marks w04_clean = false immediately. */
        if (abs_delta >= YU_LP_UNRECOVERABLE_DRIFT_MS) {
            lp->unrecoverable_drift_count++;
            lp->w04_clean = false;
        }
    }

    hist_add(&lp->io_wait_hist, (double)s.io_wait_us);
    hist_add(&lp->reconstruct_hist, (double)s.reconstruct_us);
    hist_add(&lp->gpu_fence_hist, (double)s.gpu_fence_us);
    hist_add(&lp->present_hist, (double)s.present_us);
    if (s.late_us > lp->late_max_us)
        lp->late_max_us = s.late_us;

    if (s.post_seek)
        update_bucket(&lp->post_seek, &s, has_delta, abs_delta, over_40,
                      lp->nominal_frame_duration_ms);
    else
        update_bucket(&lp->pre_seek, &s, has_delta, abs_delta, over_40,
                      lp->nominal_frame_duration_ms);

    struct yu_lp_segment_stats *seg = find_or_alloc_segment(lp, s.segment_index);
    if (seg)
        update_bucket(&seg->stats, &s, has_delta, abs_delta, over_40,
                      lp->nominal_frame_duration_ms);

    /* Checkpoint flag: strictly > 8660 frames, 0 deadline errors, and w04_clean. */
    lp->passed_w04_8660_checkpoint =
        (lp->total_frames > YU_LP_W04_CHECKPOINT_FRAME &&
         lp->audio_deadline_errors == 0 &&
         lp->w04_clean);
}

void yu_lp_mark_seek(struct yu_longplay_telemetry *lp)
{
    if (!lp)
        return;
    lp->post_seek_active = true;
}

void yu_lp_record_audio_endpoint_rebuild(struct yu_longplay_telemetry *lp,
                                         uint64_t new_audio_epoch,
                                         uint64_t anchor_recovery_us)
{
    if (!lp)
        return;
    if (new_audio_epoch > lp->audio_epoch)
        lp->audio_epoch = new_audio_epoch;
    else
        lp->audio_epoch++;
    lp->audio_endpoint_rebuild_count++;
    lp->last_anchor_recovery_us = anchor_recovery_us;
    if (anchor_recovery_us > lp->max_anchor_recovery_us)
        lp->max_anchor_recovery_us = anchor_recovery_us;
}

void yu_lp_mark_eof(struct yu_longplay_telemetry *lp, uint64_t now_monotonic_us)
{
    if (!lp)
        return;
    lp->eof_reached = true;
    lp->eof_monotonic_us = now_monotonic_us;
}

void yu_lp_prepare_reopen(struct yu_longplay_telemetry *lp,
                          uint64_t new_audio_epoch)
{
    if (!lp)
        return;
    bool prev_eof = lp->eof_reached;
    uint64_t prev_run = lp->play_run_index;
    uint64_t prev_reopens = lp->reopen_count;
    uint64_t epoch = (new_audio_epoch > lp->audio_epoch)
        ? new_audio_epoch : (lp->audio_epoch + 1);

    lp_reset_run_stats(lp, epoch);
    lp->play_run_index = prev_run + 1;
    lp->reopen_count = prev_reopens + 1;
    lp->reopen_clean = (lp->total_frames == 0 &&
                        lp->ring_count == 0 &&
                        lp->audio_deadline_errors == 0 &&
                        lp->dropped_frames == 0 &&
                        lp->w04_clean &&
                        !lp->eof_reached &&
                        !lp->passed_w04_8660_checkpoint &&
                        prev_eof);
    /* Reset W-05 trace for the new run only if previous run wasn't left pending. */
    if (lp->w05.desktop_recovery_verdict != YU_DESK_REC_PENDING &&
        lp->w05.desktop_recovery_verdict != YU_DESK_REC_FAILED) {
        memset(&lp->w05, 0, sizeof(lp->w05));
        lp_copy_str(lp->w05.recovery_owner, sizeof(lp->w05.recovery_owner), "none");
    }
}

void yu_w05_trace_begin(struct yu_w05_trace *trace,
                        enum yu_media_exit_outcome media_outcome,
                        const char *recovery_owner)
{
    if (!trace)
        return;
    memset(trace, 0, sizeof(*trace));
    trace->active = true;
    trace->media_exit_outcome = media_outcome;
    trace->desktop_recovery_verdict = YU_DESK_REC_UNKNOWN;
    lp_copy_str(trace->recovery_owner, sizeof(trace->recovery_owner),
                (recovery_owner && recovery_owner[0]) ? recovery_owner : "worker");
}

void yu_w05_trace_record_step(struct yu_w05_trace *trace,
                              enum yu_w05_step step,
                              uint64_t start_us,
                              uint64_t end_us,
                              bool ok,
                              const char *failure_reason)
{
    if (!trace || step < 0 || step >= YU_W05_STEP_COUNT)
        return;
    trace->active = true;
    struct yu_w05_step_record *rec = &trace->steps[step];
    rec->recorded = true;
    rec->start_monotonic_us = start_us;
    rec->end_monotonic_us = end_us >= start_us ? end_us : start_us;
    rec->ok = ok;
    if (!ok && failure_reason && failure_reason[0])
        lp_copy_str(rec->failure_reason, sizeof(rec->failure_reason), failure_reason);
    else
        rec->failure_reason[0] = '\0';
}

void yu_w05_trace_finalize_verdict(struct yu_w05_trace *trace,
                                   bool manual_restore_acked)
{
    if (!trace || !trace->active)
        return;

    /* Verdict is STRICTLY decoupled from media_exit_outcome. */
    if (manual_restore_acked) {
        trace->desktop_recovery_verdict = YU_DESK_REC_RESTORED_EXACT;
        return;
    }

    bool all_recorded = true;
    bool all_ok = true;
    bool restore_or_readback_failed = false;

    for (int i = 0; i < YU_W05_STEP_COUNT; i++) {
        if (!trace->steps[i].recorded) {
            all_recorded = false;
        } else if (!trace->steps[i].ok) {
            all_ok = false;
            if (i == YU_W05_RESTORE || i == YU_W05_READBACK_1 ||
                i == YU_W05_READBACK_2 || i == YU_W05_FINALIZE) {
                restore_or_readback_failed = true;
            }
        }
    }

    if (all_recorded && all_ok) {
        trace->desktop_recovery_verdict = YU_DESK_REC_RESTORED_EXACT;
    } else if (restore_or_readback_failed || !all_ok) {
        trace->desktop_recovery_verdict = YU_DESK_REC_PENDING;
    } else {
        trace->desktop_recovery_verdict = YU_DESK_REC_UNKNOWN;
    }
}

size_t yu_lp_copy_recent_frames(const struct yu_longplay_telemetry *lp,
                                struct yu_lp_frame_sample *out,
                                size_t max_out)
{
    if (!lp || !out || max_out == 0 || lp->ring_count == 0)
        return 0;
    size_t n = lp->ring_count < max_out ? lp->ring_count : max_out;
    /* Start from the oldest of the last `n` frames. */
    size_t start = (lp->ring_head + YU_LP_RING_CAPACITY - n) % YU_LP_RING_CAPACITY;
    for (size_t i = 0; i < n; i++) {
        out[i] = lp->ring[(start + i) % YU_LP_RING_CAPACITY];
    }
    return n;
}
