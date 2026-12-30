/*
 * YU Player Core P5C Longplay Telemetry (W-04) & Recovery Step Audit (W-05):
 * - Bounded per-frame ring buffer (256 frames) for failure triage
 * - O(1)-memory streaming summary supporting 10,000+ / 200,000+ frames
 * - Strict W-04 deadline tracking (NO tolerance relaxation to 3000 ms)
 * - Fixed 7-step W-05 recovery audit decoupled from media exit outcome
 * - Natural EOF -> restore -> Reopen state reset with audio_epoch rebuild
 *
 * Pure C11, zero real OS display calls.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YU_LP_RING_CAPACITY 256
#define YU_LP_MAX_SEGMENTS 16
#define YU_LP_W04_CHECKPOINT_FRAME 8660
#define YU_LP_MAX_ALLOWED_AV_DELTA_MS 40.0
#define YU_LP_DEFAULT_AUDIO_DEADLINE_BUDGET_MS 120.0
#define YU_LP_UNRECOVERABLE_DRIFT_MS 500.0
#define YU_LP_HIST_BINS 128

enum yu_w05_step {
    YU_W05_STOP = 0,
    YU_W05_DRAIN,
    YU_W05_CLAIM,
    YU_W05_RESTORE,
    YU_W05_READBACK_1,
    YU_W05_READBACK_2,
    YU_W05_FINALIZE,
    YU_W05_STEP_COUNT,
};

enum yu_media_exit_outcome {
    YU_MEDIA_EXIT_NONE = 0,
    YU_MEDIA_EXIT_OK,
    YU_MEDIA_EXIT_EOF,
    YU_MEDIA_EXIT_FAILED,
    YU_MEDIA_EXIT_CANCELED,
    YU_MEDIA_EXIT_UNKNOWN,
};

enum yu_desktop_recovery_verdict {
    YU_DESK_REC_NONE = 0,
    YU_DESK_REC_RESTORED_EXACT,
    YU_DESK_REC_PENDING,
    YU_DESK_REC_FAILED,
    YU_DESK_REC_UNKNOWN,
};

struct yu_lp_frame_sample {
    uint64_t frame_index;
    double title_pts_ms;
    bool has_audio_clock;
    double playing_audio_pts_ms;
    double av_delta_ms;
    int32_t decode_queue_depth;
    uint32_t io_wait_us;
    uint32_t reconstruct_us;
    uint32_t gpu_fence_us;
    uint32_t present_us;
    uint32_t late_us;
    uint64_t segment_index;
    bool post_seek;
    uint64_t audio_epoch;
    bool audio_deadline_error;
    bool dropped;
    bool repeated;
    bool audio_underrun;
};

struct yu_lp_bucket_stats {
    uint64_t frames;
    uint64_t dropped_frames;
    uint64_t audio_deadline_errors;
    double max_abs_av_delta_ms;
    double over_40ms_duration_ms;
};

struct yu_lp_segment_stats {
    bool used;
    uint64_t segment_index;
    struct yu_lp_bucket_stats stats;
};

struct yu_lp_histogram {
    uint64_t bins[YU_LP_HIST_BINS];
    uint64_t total;
    double bin_width;
    double max_value;
};

struct yu_w05_step_record {
    bool recorded;
    uint64_t start_monotonic_us;
    uint64_t end_monotonic_us;
    bool ok;
    char failure_reason[96];
};

struct yu_w05_trace {
    bool active;
    enum yu_media_exit_outcome media_exit_outcome;
    enum yu_desktop_recovery_verdict desktop_recovery_verdict;
    char recovery_owner[24]; /* none|worker|guardian|manual */
    struct yu_w05_step_record steps[YU_W05_STEP_COUNT];
};

struct yu_longplay_telemetry {
    char session_id[96];
    uint64_t play_run_index;
    uint64_t reopen_count;
    bool reopen_clean;

    /* Per-frame bounded ring buffer (zero growth for 200,000+ frames) */
    struct yu_lp_frame_sample ring[YU_LP_RING_CAPACITY];
    size_t ring_head;
    size_t ring_count;

    /* Streaming whole-film counters */
    uint64_t total_frames;
    uint64_t dropped_frames;
    uint64_t repeated_frames;
    uint64_t audio_underrun_count;
    uint64_t audio_deadline_errors;
    uint64_t unrecoverable_drift_count;
    bool w04_clean;
    bool passed_w04_8660_checkpoint;

    /* Strict non-relaxed tolerance invariants */
    bool tolerance_relaxed; /* ALWAYS false */
    double max_allowed_av_delta_ms;
    double audio_deadline_budget_ms;

    /* A/V delta streaming stats */
    uint64_t av_delta_samples;
    double max_abs_av_delta_ms;
    uint64_t over_40ms_frames;
    double over_40ms_duration_ms;
    double nominal_frame_duration_ms;
    struct yu_lp_histogram av_delta_hist;

    /* Stage latency histograms (us) */
    struct yu_lp_histogram io_wait_hist;
    struct yu_lp_histogram reconstruct_hist;
    struct yu_lp_histogram gpu_fence_hist;
    struct yu_lp_histogram present_hist;
    uint32_t late_max_us;

    /* Pre-seek vs post-seek & per-segment breakdown */
    bool post_seek_active;
    struct yu_lp_bucket_stats pre_seek;
    struct yu_lp_bucket_stats post_seek;
    struct yu_lp_segment_stats segments[YU_LP_MAX_SEGMENTS];
    size_t segment_count;

    /* Audio endpoint rebuild tracking */
    uint64_t audio_epoch;
    uint64_t audio_endpoint_rebuild_count;
    uint64_t last_anchor_recovery_us;
    uint64_t max_anchor_recovery_us;

    /* EOF tracking */
    bool eof_reached;
    uint64_t eof_monotonic_us;

    /* W-05 decoupled recovery step audit */
    struct yu_w05_trace w05;
};

const char *yu_w05_step_name(enum yu_w05_step step);
const char *yu_media_exit_outcome_name(enum yu_media_exit_outcome o);
const char *yu_desktop_recovery_verdict_name(enum yu_desktop_recovery_verdict v);
enum yu_media_exit_outcome yu_parse_media_exit_outcome(const char *s);

void yu_lp_init(struct yu_longplay_telemetry *lp,
                const char *session_id,
                uint64_t initial_audio_epoch);

/* Record a single frame sample into the bounded ring buffer and O(1) summary. */
void yu_lp_record_frame(struct yu_longplay_telemetry *lp,
                        const struct yu_lp_frame_sample *sample);

/* Mark subsequent frames as post-seek (e.g. after Seek). */
void yu_lp_mark_seek(struct yu_longplay_telemetry *lp);

/* Record an audio endpoint rebuild, bump audio_epoch, and track anchor recovery time. */
void yu_lp_record_audio_endpoint_rebuild(struct yu_longplay_telemetry *lp,
                                         uint64_t new_audio_epoch,
                                         uint64_t anchor_recovery_us);

/* Mark natural EOF reached for this run. */
void yu_lp_mark_eof(struct yu_longplay_telemetry *lp, uint64_t now_monotonic_us);

/* Reset per-run streaming counters & ring buffer for a clean second Reopen. */
void yu_lp_prepare_reopen(struct yu_longplay_telemetry *lp,
                          uint64_t new_audio_epoch);

/* W-05 step-by-step recovery audit helpers (strictly decoupled from media exit). */
void yu_w05_trace_begin(struct yu_w05_trace *trace,
                        enum yu_media_exit_outcome media_outcome,
                        const char *recovery_owner);
void yu_w05_trace_record_step(struct yu_w05_trace *trace,
                              enum yu_w05_step step,
                              uint64_t start_us,
                              uint64_t end_us,
                              bool ok,
                              const char *failure_reason);
void yu_w05_trace_finalize_verdict(struct yu_w05_trace *trace,
                                   bool manual_restore_acked);

/* Copy frame samples in chronological order (oldest -> newest). */
size_t yu_lp_copy_recent_frames(const struct yu_longplay_telemetry *lp,
                                struct yu_lp_frame_sample *out,
                                size_t max_out);

/* Histogram percentile helper (returns upper-bound estimate in histogram units). */
double yu_lp_hist_percentile(const struct yu_lp_histogram *h, double q);

#ifdef __cplusplus
}
#endif
