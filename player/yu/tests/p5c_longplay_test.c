/*
 * P5C C11 unit tests (-std=c11 -O2 -Wall -Wextra -Werror):
 * - 10,000-frame continuous 4K 24000/1001 longplay crossing W-04 8660 checkpoint
 * - 200,000-frame O(1) bounded memory ring buffer check (ring stays 256)
 * - Streaming P50/P95/P99, max abs A/V delta, >40ms duration, pre/post seek & segments
 * - Audio endpoint rebuild mid-playback with audio_epoch bump & anchor recovery latency
 * - Negative test: audio_deadline_error strictly flips w04_clean=false & blocks 8660 pass
 * - Negative test: unrecoverable drift (>=500ms) flips w04_clean=false (NO 3000ms relaxation)
 * - Natural EOF -> restore -> second Reopen with zero stale state & intact initial snapshot
 * - W-05 decoupled 7-step audit when media_exit_outcome == failed
 */

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "player/yu/longplay_telemetry.h"
#include "player/yu/output_manager.h"

static struct yu_display_mode make_mode(int32_t w, int32_t h, int32_t rn, int32_t rd, bool hdr)
{
    struct yu_display_mode m = {
        .width = w, .height = h,
        .refresh_num = rn, .refresh_den = rd,
        .hdr = hdr, .wcg = false, .vrr = false,
        .color_format = "rgb_full_8b",
    };
    return m;
}

static void test_10k_frames_w04_checkpoint_seek_and_rebuild(void)
{
    struct yu_longplay_telemetry lp;
    yu_lp_init(&lp, "s-p5c-10k", 1);

    const double frame_ms = 1001.0 / 24.0;
    const int total = 10000;

    for (int i = 0; i < total; i++) {
        if (i == 5000) {
            yu_lp_mark_seek(&lp);
        }
        if (i == 6200) {
            yu_lp_record_audio_endpoint_rebuild(&lp, 2, 24500);
        }

        double pts = (double)i * frame_ms;
        double delta = 4.0 + (double)(i % 10); /* 4..13 ms normal */
        if (i >= 5000 && i < 5020) {
            delta = 48.0; /* 20 frames slightly > 40ms post-seek transient */
        }
        struct yu_lp_frame_sample s = {
            .title_pts_ms = pts,
            .has_audio_clock = true,
            .playing_audio_pts_ms = pts - delta,
            .av_delta_ms = delta,
            .decode_queue_depth = 4,
            .io_wait_us = 450 + (uint32_t)(i % 300),
            .reconstruct_us = 3800 + (uint32_t)(i % 700),
            .gpu_fence_us = 1200 + (uint32_t)(i % 400),
            .present_us = 800 + (uint32_t)(i % 200),
            .late_us = (i == 5005) ? 18000U : 0U,
            .segment_index = (i < 4000) ? 1 : 2,
            .post_seek = false,
            .audio_epoch = lp.audio_epoch,
            .audio_deadline_error = false,
            .dropped = (i == 5005),
            .repeated = (i == 6201),
            .audio_underrun = (i == 6200),
        };
        yu_lp_record_frame(&lp, &s);

        if (i == 8659) {
            /* Frame 8660: NOT yet strictly > 8660 */
            assert(lp.total_frames == 8660);
            assert(lp.passed_w04_8660_checkpoint == false);
        } else if (i == 8660) {
            /* Frame 8661: crossed historical 8660 fault point cleanly! */
            assert(lp.total_frames == 8661);
            assert(lp.passed_w04_8660_checkpoint == true);
        }
    }

    assert(lp.total_frames == 10000);
    assert(lp.ring_count == YU_LP_RING_CAPACITY);
    assert(lp.w04_clean == true);
    assert(lp.tolerance_relaxed == false);
    assert(lp.audio_deadline_budget_ms < 250.0); /* STRICT: never 3000ms */
    assert(lp.passed_w04_8660_checkpoint == true);
    assert(lp.audio_deadline_errors == 0);
    assert(lp.dropped_frames == 1);
    assert(lp.repeated_frames == 1);
    assert(lp.audio_underrun_count == 1);
    assert(lp.audio_epoch == 2);
    assert(lp.audio_endpoint_rebuild_count == 1);
    assert(lp.last_anchor_recovery_us == 24500);
    assert(lp.max_anchor_recovery_us == 24500);
    assert(lp.over_40ms_frames == 20);
    assert(fabs(lp.max_abs_av_delta_ms - 48.0) < 0.001);
    assert(lp.over_40ms_duration_ms > 800.0 && lp.over_40ms_duration_ms < 900.0);

    /* Pre-seek vs post-seek & per-segment breakdowns */
    assert(lp.pre_seek.frames == 5000);
    assert(lp.post_seek.frames == 5000);
    assert(lp.pre_seek.max_abs_av_delta_ms <= 14.0);
    assert(lp.post_seek.max_abs_av_delta_ms >= 47.9);
    assert(lp.segment_count == 2);
    assert(lp.segments[0].segment_index == 1 && lp.segments[0].stats.frames == 4000);
    assert(lp.segments[1].segment_index == 2 && lp.segments[1].stats.frames == 6000);

    /* Percentiles ordered & finite */
    double p50 = yu_lp_hist_percentile(&lp.av_delta_hist, 0.50);
    double p95 = yu_lp_hist_percentile(&lp.av_delta_hist, 0.95);
    double p99 = yu_lp_hist_percentile(&lp.av_delta_hist, 0.99);
    assert(p50 > 0.0 && p50 <= p95 && p95 <= p99 && p99 <= lp.max_abs_av_delta_ms + 1.0);

    /* Chronological copy of bounded ring buffer returns frames 9745..10000 */
    struct yu_lp_frame_sample tail[YU_LP_RING_CAPACITY];
    size_t n = yu_lp_copy_recent_frames(&lp, tail, YU_LP_RING_CAPACITY);
    assert(n == YU_LP_RING_CAPACITY);
    assert(tail[0].frame_index == 10000 - YU_LP_RING_CAPACITY + 1);
    assert(tail[n - 1].frame_index == 10000);
    assert(tail[n - 1].audio_epoch == 2);

    printf("PASS test_10k_frames_w04_checkpoint_seek_and_rebuild\n");
}

static void test_w04_negative_deadline_error_and_drift_no_relax(void)
{
    struct yu_longplay_telemetry lp;
    yu_lp_init(&lp, "s-p5c-neg", 1);

    /* 8659 clean frames, then 1 audio_deadline_error right at 8660 */
    for (int i = 0; i < 9000; i++) {
        struct yu_lp_frame_sample s = {
            .title_pts_ms = (double)i * 41.708,
            .has_audio_clock = true,
            .playing_audio_pts_ms = (double)i * 41.708 - 3.0,
            .av_delta_ms = 3.0,
            .decode_queue_depth = 4,
            .segment_index = 1,
            .audio_deadline_error = (i == 8659),
        };
        yu_lp_record_frame(&lp, &s);
    }
    assert(lp.audio_deadline_errors == 1);
    assert(lp.w04_clean == false);
    assert(lp.passed_w04_8660_checkpoint == false);
    assert(lp.tolerance_relaxed == false);

    /* Unrecoverable drift (>=500ms) also marks w04_clean=false without relaxing */
    yu_lp_init(&lp, "s-p5c-drift", 1);
    struct yu_lp_frame_sample bad_drift = {
        .title_pts_ms = 1000.0,
        .has_audio_clock = true,
        .playing_audio_pts_ms = 0.0,
        .av_delta_ms = 1000.0,
        .decode_queue_depth = 1,
        .segment_index = 1,
    };
    yu_lp_record_frame(&lp, &bad_drift);
    assert(lp.unrecoverable_drift_count == 1);
    assert(lp.w04_clean == false);
    assert(lp.tolerance_relaxed == false);

    /* Missing audio clock NEVER increments av_delta_samples or fakes 0 */
    yu_lp_init(&lp, "s-p5c-noclock", 1);
    struct yu_lp_frame_sample noclk = {
        .title_pts_ms = 41.708,
        .has_audio_clock = false,
        .segment_index = 1,
    };
    yu_lp_record_frame(&lp, &noclk);
    assert(lp.total_frames == 1);
    assert(lp.av_delta_samples == 0);

    printf("PASS test_w04_negative_deadline_error_and_drift_no_relax\n");
}

static void test_eof_restore_reopen_and_w05_media_failed_decoupled(void)
{
    struct yu_display_mode m60 = make_mode(3840, 2160, 60, 1, false);
    struct yu_display_mode m23976 = make_mode(3840, 2160, 24000, 1001, true);
    struct yu_output_manager mgr;
    yu_output_mgr_init(&mgr, "s-p5c-reopen", "mock-sony-a80k", "ep-sony-1", &m60, true);

    struct yu_longplay_telemetry lp;
    yu_lp_init(&lp, "s-p5c-reopen", 1);

    const char *err = NULL;
    assert(yu_output_mgr_begin_preflight(&mgr, "lease-1", 1, &m23976, &err));
    assert(yu_output_mgr_begin_apply(&mgr, &err));
    assert(yu_output_mgr_confirm_active(&mgr, &m23976, &err));

    for (int i = 0; i < 8700; i++) {
        struct yu_lp_frame_sample s = {
            .title_pts_ms = (double)i * 41.708,
            .has_audio_clock = true,
            .playing_audio_pts_ms = (double)i * 41.708 - 2.0,
            .av_delta_ms = 2.0,
            .segment_index = 1,
        };
        yu_lp_record_frame(&lp, &s);
    }
    assert(lp.passed_w04_8660_checkpoint == true);
    yu_lp_mark_eof(&lp, 500000);
    assert(lp.eof_reached == true);

    /* Restore after EOF -> W-05 trace populated & initial snapshot still 60Hz */
    assert(yu_output_mgr_leave_dedicated(&mgr, &m60, &err));
    assert(mgr.tx_state == YU_OUT_ORDINARY);
    assert(mgr.initial_snapshot.refresh_num == 60);
    assert(mgr.w05_trace.active == true);
    assert(mgr.w05_trace.desktop_recovery_verdict == YU_DESK_REC_RESTORED_EXACT);

    /* Second Reopen: zero stale state, bumped audio_epoch & play_run_index */
    yu_lp_prepare_reopen(&lp, 3);
    assert(lp.reopen_clean == true);
    assert(lp.play_run_index == 2);
    assert(lp.reopen_count == 1);
    assert(lp.total_frames == 0);
    assert(lp.ring_count == 0);
    assert(lp.eof_reached == false);
    assert(lp.passed_w04_8660_checkpoint == false);
    assert(lp.audio_epoch == 3);

    /* W-05 decoupled audit when media_exit_outcome == FAILED */
    struct yu_w05_trace t_ok;
    yu_w05_trace_begin(&t_ok, YU_MEDIA_EXIT_FAILED, "guardian");
    for (int i = 0; i < YU_W05_STEP_COUNT; i++) {
        yu_w05_trace_record_step(&t_ok, (enum yu_w05_step)i,
                                 1000 + (uint64_t)i * 50,
                                 1040 + (uint64_t)i * 50,
                                 true, NULL);
    }
    yu_w05_trace_finalize_verdict(&t_ok, false);
    assert(t_ok.media_exit_outcome == YU_MEDIA_EXIT_FAILED);
    assert(t_ok.desktop_recovery_verdict == YU_DESK_REC_RESTORED_EXACT);

    /* Media failed AND readback_2 failed -> verdict MUST be pending (NOT restored) */
    struct yu_w05_trace t_bad;
    yu_w05_trace_begin(&t_bad, YU_MEDIA_EXIT_FAILED, "guardian");
    for (int i = 0; i < YU_W05_STEP_COUNT; i++) {
        bool ok = (i != YU_W05_READBACK_2);
        yu_w05_trace_record_step(&t_bad, (enum yu_w05_step)i,
                                 2000 + (uint64_t)i * 50,
                                 2040 + (uint64_t)i * 50,
                                 ok, ok ? NULL : "readback_edid_mismatch");
    }
    yu_w05_trace_finalize_verdict(&t_bad, false);
    assert(t_bad.media_exit_outcome == YU_MEDIA_EXIT_FAILED);
    assert(t_bad.desktop_recovery_verdict == YU_DESK_REC_PENDING);
    assert(strcmp(t_bad.steps[YU_W05_READBACK_2].failure_reason, "readback_edid_mismatch") == 0);

    printf("PASS test_eof_restore_reopen_and_w05_media_failed_decoupled\n");
}

static void test_200k_frames_zero_growth(void)
{
    struct yu_longplay_telemetry lp;
    yu_lp_init(&lp, "s-p5c-200k", 1);

    for (int i = 0; i < 200000; i++) {
        struct yu_lp_frame_sample s = {
            .title_pts_ms = (double)i * 41.708,
            .has_audio_clock = true,
            .playing_audio_pts_ms = (double)i * 41.708 - 5.0,
            .av_delta_ms = 5.0,
            .segment_index = (uint64_t)(i / 10000 + 1),
        };
        yu_lp_record_frame(&lp, &s);
    }
    assert(lp.total_frames == 200000);
    assert(lp.ring_count == YU_LP_RING_CAPACITY);
    assert(lp.segment_count == YU_LP_MAX_SEGMENTS);
    assert(lp.passed_w04_8660_checkpoint == true);
    assert(lp.w04_clean == true);

    printf("PASS test_200k_frames_zero_growth\n");
}

int main(void)
{
    test_10k_frames_w04_checkpoint_seek_and_rebuild();
    test_w04_negative_deadline_error_and_drift_no_relax();
    test_eof_restore_reopen_and_w05_media_failed_decoupled();
    test_200k_frames_zero_growth();
    printf("ALL P5C LONGPLAY TELEMETRY TESTS PASSED\n");
    return 0;
}
