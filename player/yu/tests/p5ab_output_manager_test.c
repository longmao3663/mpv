/*
 * P5A+P5B C11 unit tests (-std=c11 -Wall -Wextra -Werror):
 * - Single Present fence, candidate commit/rollback, presented_state_mismatch
 * - Pure-video TV-led backend (pack_reconstructed parity, format/dim/epoch/dup rejection)
 * - Bounded resync, late-frame drop, single mpv clock
 * - Initial desktop snapshot latch across segment changes
 * - R12 adaptive refresh rate all 6 scenarios + rational preservation (23.976 vs 24)
 * - R14 simulated faults & recovery_pending reentry blocking
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "player/yu/output_manager.h"
#include "video/out/d3d11/tvled_worker_backend.h"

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

static void test_p5a_single_present_fence_and_backend(void)
{
    struct yu_display_mode desktop60 = make_mode(3840, 2160, 60, 1, false);
    struct yu_display_mode tvled23976 = make_mode(3840, 2160, 24000, 1001, true);
    struct yu_output_manager mgr;
    yu_output_mgr_init(&mgr, "s-p5a", "mock-sony-a80k", "ep-sony-1", &desktop60, true);
    assert(mgr.single_clock_is_mpv == true);
    assert(strcmp(mgr.receiver_confirmed, "unknown") == 0);

    const char *err = NULL;
    assert(yu_output_mgr_begin_preflight(&mgr, "lease-1", 1, &tvled23976, &err));
    assert(mgr.tx_state == YU_OUT_PREFLIGHT);
    assert(yu_output_mgr_begin_apply(&mgr, &err));
    assert(mgr.tx_state == YU_OUT_APPLYING);
    assert(mgr.signal_handshake_count == 1);
    assert(yu_output_mgr_confirm_active(&mgr, &tvled23976, &err));
    assert(mgr.tx_state == YU_OUT_ACTIVE);

    struct yu_tvled_backend backend;
    yu_tvled_backend_init(&backend, mgr.output_epoch, 100);

    /* Minimal valid raster for 1 packet: 3072 pixels -> 64x48 */
    const uint32_t w = 64, h = 48;
    size_t rgba_floats = (size_t)w * h * 4u;
    size_t bgra_bytes = (size_t)w * h * 4u;
    float *scratch = calloc(rgba_floats, sizeof(float));
    uint8_t *bgra = calloc(bgra_bytes, 1);
    uint8_t pkt[128];
    memset(pkt, 0xA5, sizeof(pkt));
    assert(scratch && bgra);

    /* Reject unsupported surface format */
    struct yu_tvled_paired_input bad_fmt = {
        .session_id = "s-p5a", .timeline_epoch = 1, .output_epoch = mgr.output_epoch,
        .swapchain_id = 100, .picture_id = 1, .source_pts_us = 1000,
        .width = w, .height = h, .bl_width = w, .bl_height = h,
        .format = YU_TVLED_FMT_UNSUPPORTED, .paired_verified = true, .rpu_valid = true,
    };
    struct yu_tvled_source_frame src;
    assert(!yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));

    /* Reject mismatched dimensions & stale output_epoch */
    bad_fmt.format = YU_TVLED_FMT_D3D11_P010;
    bad_fmt.bl_width = w + 2;
    assert(!yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));
    bad_fmt.bl_width = w;
    bad_fmt.output_epoch = mgr.output_epoch + 99;
    assert(!yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));

    /* Valid prepare for all 3 supported formats (D3D11_P010, CPU_P010, YUV420P10LE) */
    bad_fmt.output_epoch = mgr.output_epoch;
    for (int f = YU_TVLED_FMT_D3D11_P010; f <= YU_TVLED_FMT_YUV420P10LE; f++) {
        bad_fmt.format = (enum yu_tvled_surface_format)f;
        assert(yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));
        assert(src.read_only && !src.has_overlay);
    }

    /* Pack & Present skip -> candidate discarded, no commit */
    struct yu_tvled_carrier_surface carrier;
    assert(yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier, bgra, bgra_bytes));
    /* Single Present fence: second concurrent stage must be rejected */
    struct yu_tvled_carrier_surface carrier2;
    assert(!yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier2, bgra, bgra_bytes));
    struct yu_present_finish_result skip_res =
        yu_tvled_finish_present(&backend, &mgr, &carrier, 1 /* skipped */, true);
    assert(!skip_res.ok && skip_res.candidate_discarded && !skip_res.metadata_committed);
    assert(skip_res.present_result == YU_PRESENT_SKIPPED);

    /* Pack & Present S_OK -> committed */
    assert(yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier, bgra, bgra_bytes));
    struct yu_present_finish_result ok_res =
        yu_tvled_finish_present(&backend, &mgr, &carrier, 0 /* S_OK */, true);
    assert(ok_res.ok && ok_res.metadata_committed);
    assert(ok_res.present_result == YU_PRESENT_ACCEPTED);

    /* P5A pure-video: duplicate same PTS MUST be rejected */
    assert(!yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier2, bgra, bgra_bytes));

    /* Next frame: Present S_OK but metadata commit fails -> presented_state_mismatch + rebuild epoch bump */
    uint64_t prev_epoch = mgr.output_epoch;
    bad_fmt.picture_id = 2;
    bad_fmt.source_pts_us = 42709;
    assert(yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));
    assert(yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier, bgra, bgra_bytes));
    struct yu_present_finish_result mm_res =
        yu_tvled_finish_present(&backend, &mgr, &carrier, 0 /* S_OK */, false /* meta fail */);
    assert(!mm_res.ok && mm_res.state_mismatch);
    assert(mm_res.present_result == YU_PRESENT_STATE_MISMATCH);
    assert(mgr.force_rebuild_required == true);
    assert(mgr.output_epoch == prev_epoch + 1);
    assert(backend.output_epoch == mgr.output_epoch);

    /* Confirm deterministic parity check on carrier byte range (bit-exact repeatability) */
    uint8_t *bgra_ref = calloc(bgra_bytes, 1);
    assert(bgra_ref);
    assert(yu_output_mgr_leave_dedicated(&mgr, &desktop60, &err));
    assert(mgr.tx_state == YU_OUT_ORDINARY);
    assert(yu_output_mgr_begin_preflight(&mgr, "lease-2", 2, &tvled23976, &err));
    assert(yu_output_mgr_begin_apply(&mgr, &err));
    assert(yu_output_mgr_confirm_active(&mgr, &tvled23976, &err));
    yu_tvled_backend_rebind_epoch(&backend, mgr.output_epoch, 101);
    bad_fmt.output_epoch = mgr.output_epoch;
    bad_fmt.swapchain_id = 101;
    bad_fmt.picture_id = 10;
    bad_fmt.source_pts_us = 100000;
    assert(yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));
    assert(yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier, bgra, bgra_bytes));
    assert(yu_tvled_finish_present(&backend, &mgr, &carrier, 0, true).ok);
    bad_fmt.picture_id = 11;
    bad_fmt.source_pts_us = 141708;
    assert(yu_tvled_prepare_source(&backend, &bad_fmt, &src, scratch, rgba_floats));
    assert(yu_tvled_pack_reconstructed(&backend, &mgr, &src, pkt, 1, &carrier2, bgra_ref, bgra_bytes));
    assert(memcmp(bgra, bgra_ref, bgra_bytes) == 0);
    assert(yu_tvled_finish_present(&backend, &mgr, &carrier2, 0, true).ok);

    /* Initial snapshot stays 60Hz even after segment change */
    yu_output_mgr_handle_segment_change(&mgr, 9, &tvled23976);
    assert(mgr.initial_snapshot.refresh_num == 60 && mgr.initial_snapshot.refresh_den == 1);

    free(bgra_ref);
    free(bgra);
    free(scratch);
    printf("PASS test_p5a_single_present_fence_and_backend\n");
}

static void test_p5b_r12_all_six_scenarios(void)
{
    struct yu_display_mode m60 = make_mode(3840, 2160, 60, 1, false);
    struct yu_display_mode m23976 = make_mode(3840, 2160, 24000, 1001, false);
    struct yu_display_mode m24 = make_mode(3840, 2160, 24, 1, false);
    struct yu_rational f23976 = { 24000, 1001 };
    struct yu_rational f24 = { 24, 1 };

    assert(!yu_rational_equal(f23976, f24)); /* NEVER merge 23.976 and 24 */

    /* Scenario 1: off before open -> 0 match SET; TV-led evaluates current Hz only */
    struct yu_output_manager mgr;
    yu_output_mgr_init(&mgr, "s-r12-1", "mock-sony", "ep-1", &m60, false);
    struct yu_rate_probe p_off = yu_output_mgr_emit_rate_probe(&mgr, f23976, 1);
    assert(!p_off.valid);
    assert(mgr.refresh_match_set_count == 0);
    struct yu_output_eval_input ev = {
        .content_is_dv_p7_fel = true, .content_has_valid_rpu = true,
        .fullscreen = true, .tv_led_preferred = true,
        .device_admitted = true, .build_signed_for_trial = true,
        .required_layers_ready = true, .lease_valid = true,
        .current_hz_admitted_for_tvled = false, .source_fps = f23976,
    };
    struct yu_output_eval_result er = yu_output_mgr_evaluate_tvled(&mgr, &ev);
    assert(!er.allow_tvled && mgr.refresh_match_set_count == 0);

    /* Scenario 5: off -> on mid-playback -> effective on NEXT open only */
    yu_output_mgr_set_auto_match_pref(&mgr, true, 2, true);
    assert(mgr.refresh_pending_next_open == true);
    assert(!yu_output_mgr_emit_rate_probe(&mgr, f23976, 1).valid);
    assert(mgr.refresh_match_set_count == 0);

    /* Scenario 2: on & already matched -> 0 redundant SET */
    yu_output_mgr_init(&mgr, "s-r12-2", "mock-sony", "ep-1", &m23976, true);
    struct yu_rate_probe p2 = yu_output_mgr_emit_rate_probe(&mgr, f23976, 1);
    assert(p2.valid);
    struct yu_rate_plan already = {
        .preference_revision = p2.preference_revision,
        .endpoint_fingerprint = "ep-1",
        .output_epoch = p2.output_epoch,
        .source_segment = 1,
        .source_fps = f23976,
        .auto_match_enabled = true,
        .is_stop_marker_current = true,
        .is_exact_or_multiple = true,
        .target_mode = m23976,
    };
    struct yu_rate_plan_result rr2 = yu_output_mgr_apply_rate_plan(&mgr, &already);
    assert(rr2.accepted && !rr2.applied_switch && mgr.refresh_match_set_count == 0);

    /* Scenario 3: on & switch needed -> 1 match SET; reject mismatched 24 vs 23.976 */
    yu_output_mgr_init(&mgr, "s-r12-3", "mock-sony", "ep-1", &m60, true);
    struct yu_rate_probe p3 = yu_output_mgr_emit_rate_probe(&mgr, f23976, 1);
    assert(p3.valid);
    struct yu_rate_plan bad_fps = {
        .preference_revision = p3.preference_revision,
        .endpoint_fingerprint = "ep-1",
        .output_epoch = p3.output_epoch,
        .source_segment = 1,
        .source_fps = f24, /* mismatch! */
        .auto_match_enabled = true,
        .is_stop_marker_current = false,
        .target_mode = m24,
    };
    assert(!yu_output_mgr_apply_rate_plan(&mgr, &bad_fps).accepted);
    assert(mgr.refresh_match_set_count == 0);

    struct yu_rate_plan good = bad_fps;
    good.source_fps = f23976;
    good.target_mode = m23976;
    good.is_exact_or_multiple = true;
    struct yu_rate_plan_result rr3 = yu_output_mgr_apply_rate_plan(&mgr, &good);
    assert(rr3.accepted && rr3.applied_switch && mgr.refresh_match_set_count == 1);
    assert(mgr.actual_mode.refresh_num == 24000 && mgr.actual_mode.refresh_den == 1001);

    /* Scenario 6: Popup / Seek / subtitle / prefetch -> 0 switches */
    const char *note = NULL;
    assert(yu_output_mgr_inject_sim_event(&mgr, "popup", 100, &note));
    assert(yu_output_mgr_inject_sim_event(&mgr, "seek", 110, &note));
    assert(yu_output_mgr_inject_sim_event(&mgr, "subtitle_change", 120, &note));
    assert(yu_output_mgr_inject_sim_event(&mgr, "prefetch", 130, &note));
    assert(mgr.refresh_match_set_count == 1);
    assert(mgr.refresh_restore_set_count == 0);

    /* Scenario 4: on -> off mid-playback -> restore ONCE iff previously switched */
    yu_output_mgr_set_auto_match_pref(&mgr, false, 3, true);
    assert(mgr.refresh_restore_set_count == 1);
    assert(mgr.actual_mode.refresh_num == 60 && mgr.actual_mode.refresh_den == 1);
    /* Toggling off again does NOT trigger another restore */
    yu_output_mgr_set_auto_match_pref(&mgr, false, 4, true);
    assert(mgr.refresh_restore_set_count == 1);

    printf("PASS test_p5b_r12_all_six_scenarios\n");
}

static void test_p5b_r14_faults_resync_and_recovery_pending(void)
{
    struct yu_display_mode m60 = make_mode(3840, 2160, 60, 1, false);
    struct yu_display_mode m23976 = make_mode(3840, 2160, 24000, 1001, true);
    struct yu_output_manager mgr;
    yu_output_mgr_init(&mgr, "s-r14", "mock-sony", "ep-1", &m60, true);

    const char *err = NULL;
    const char *note = NULL;

    /* Pre-write crash leaves display clean (no recovery_pending) */
    assert(yu_output_mgr_inject_sim_event(&mgr, "pre_write_crash", 10, &note));
    assert(mgr.tx_state == YU_OUT_ORDINARY && mgr.recovery_state == YU_REC_CLEAN);

    /* Enter TV-led active, inject audio_stall / gpu_wait / io_jitter / late frame */
    assert(yu_output_mgr_begin_preflight(&mgr, "l-1", 1, &m23976, &err));
    assert(yu_output_mgr_begin_apply(&mgr, &err));
    assert(yu_output_mgr_confirm_active(&mgr, &m23976, &err));

    assert(yu_output_mgr_should_drop_late_frame(&mgr, 50) == false);
    assert(yu_output_mgr_should_drop_late_frame(&mgr, 200) == true);
    assert(mgr.dropped_late_frames == 1);

    /* Independent Recovering budget (2000 ms, distinct from 500ms pairing budget) */
    assert(yu_output_mgr_inject_sim_event(&mgr, "audio_stall", 1000, &note));
    assert(mgr.tx_state == YU_OUT_RECOVERING);
    assert(!yu_output_mgr_tick_recovering(&mgr, 1600)); /* 600ms > 500ms pair budget, STILL recovering! */
    assert(mgr.tx_state == YU_OUT_RECOVERING);
    assert(yu_output_mgr_tick_recovering(&mgr, 3100)); /* 2100ms >= 2000ms -> restoring */
    assert(mgr.tx_state == YU_OUT_RESTORING);

    /* Hotplug/write_in_flight_crash -> recovery_pending blocks reentry */
    assert(yu_output_mgr_inject_sim_event(&mgr, "write_in_flight_crash", 3200, &note));
    assert(mgr.tx_state == YU_OUT_RECOVERY_PENDING);
    assert(!yu_output_mgr_begin_preflight(&mgr, "l-2", 2, &m23976, &err));
    assert(strcmp(err, "recovery_pending_blocked") == 0);

    /* Precedence check: recovery_pending overrides everything */
    struct yu_output_eval_input ev = {
        .content_is_dv_p7_fel = true, .content_has_valid_rpu = true,
        .fullscreen = true, .tv_led_preferred = true,
        .device_admitted = true, .build_signed_for_trial = true,
        .required_layers_ready = true, .lease_valid = true,
        .current_hz_admitted_for_tvled = true,
    };
    struct yu_output_eval_result er = yu_output_mgr_evaluate_tvled(&mgr, &ev);
    assert(!er.allow_tvled && strcmp(er.precedence_stage, "recovery") == 0);

    /* Cached rejection hit on repeated evaluation */
    struct yu_output_eval_result er2 = yu_output_mgr_evaluate_tvled(&mgr, &ev);
    assert(er2.cache_hit == true);

    /* Manual restore confirmation clears recovery_pending */
    assert(yu_output_mgr_ack_manual_restore(&mgr, "qa-lead", &m60));
    assert(mgr.tx_state == YU_OUT_ORDINARY && mgr.recovery_state == YU_REC_RESTORED);
    assert(mgr.initial_snapshot.refresh_num == 60);

    printf("PASS test_p5b_r14_faults_resync_and_recovery_pending\n");
}

int main(void)
{
    test_p5a_single_present_fence_and_backend();
    test_p5b_r12_all_six_scenarios();
    test_p5b_r14_faults_resync_and_recovery_pending();
    printf("ALL P5AB OUTPUT MANAGER TESTS PASSED\n");
    return 0;
}
