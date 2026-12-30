/*
 * YU Player Core P6A+P6B unit tests (C11, -Wall -Wextra -Werror).
 * Zero real OS display mode switching calls.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "player/yu/output_manager.h"
#include "player/yu/overlay_compose.h"
#include "stream/bluray_state.h"
#include "video/out/d3d11/tvled_worker_backend.h"

static void fill_bar_source(float *buf, uint32_t w, uint32_t h, uint32_t bar_h)
{
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t idx = ((size_t)y * w + x) * 4u;
            bool bar = (y < bar_h || y >= h - bar_h);
            buf[idx + 0] = bar ? 0.0f : (0.20f + 0.60f * ((float)x / (float)w));
            buf[idx + 1] = bar ? 0.0f : (0.35f + 0.30f * ((float)y / (float)h));
            buf[idx + 2] = bar ? 0.0f : 0.55f;
            buf[idx + 3] = 1.0f;
        }
    }
}

static void init_mgr_and_ctx(struct yu_output_manager *mgr,
                             struct yu_overlay_compose_ctx *ctx)
{
    struct yu_display_mode sdr = {
        .width = 3840, .height = 2160,
        .refresh_num = 60, .refresh_den = 1,
        .hdr = false, .wcg = false, .vrr = false,
        .color_format = "rgb_full_8b",
    };
    yu_output_mgr_init(mgr, "p6-sess-1", "mock-sony-a80k", "mock-ep-1", &sdr, false);
    yu_overlay_compose_init(ctx, "p6-sess-1", 1, mgr->output_epoch, 1);

    /* Enter simulated active DV TV-led mode */
    struct yu_display_mode dv = {
        .width = 3840, .height = 2160,
        .refresh_num = 24000, .refresh_den = 1001,
        .hdr = true, .wcg = false, .vrr = false,
        .color_format = "rgb_full_8b",
    };
    const char *err = NULL;
    assert(yu_output_mgr_begin_preflight(mgr, "lease-1", 1, &dv, &err));
    assert(yu_output_mgr_begin_apply(mgr, &err));
    assert(yu_output_mgr_confirm_active(mgr, &dv, &err));
    yu_overlay_compose_on_output_epoch_change(ctx, mgr->output_epoch);
}

static void test_zorder_geometries_ref_white_and_pg_dedup(void)
{
    struct yu_output_manager mgr;
    struct yu_overlay_compose_ctx ctx;
    init_mgr_and_ctx(&mgr, &ctx);

    /* Verify strict Z-order names */
    assert(YU_LAYER_VIDEO_BG < YU_LAYER_SUBTITLE_ASS);
    assert(YU_LAYER_SUBTITLE_ASS < YU_LAYER_SUBTITLE_PGS);
    assert(YU_LAYER_SUBTITLE_PGS < YU_LAYER_DISC_HDMV_IG);
    assert(YU_LAYER_DISC_HDMV_IG < YU_LAYER_DISC_BDJ_ARGB);
    assert(YU_LAYER_DISC_BDJ_ARGB < YU_LAYER_DISC_STILL);
    assert(YU_LAYER_DISC_STILL < YU_LAYER_NATIVE_CONTROLS);
    assert(YU_LAYER_NATIVE_CONTROLS < YU_LAYER_MODAL_PANEL);
    assert(YU_LAYER_MODAL_PANEL < YU_LAYER_DIAGNOSTICS);

    /* Disc layer attempting to inherit UI reference white MUST be denied/isolated */
    struct yu_layer_desc disc = {
        .kind = YU_LAYER_DISC_HDMV_IG,
        .visible = true,
        .alpha_mode = YU_ALPHA_PREMULTIPLIED,
        .ref_white_nits = 203.0f,
        .inherits_ui_ref_white = true,
        .color_rgba = { 0.5f, 0.5f, 0.5f, 0.5f },
    };
    assert(yu_overlay_compose_set_layer(&ctx, &disc, false));
    assert(!ctx.disc_inherits_ui_ref_white);
    assert(!ctx.live_layers[YU_LAYER_DISC_HDMV_IG].inherits_ui_ref_white);
    assert(ctx.live_layers[YU_LAYER_DISC_HDMV_IG].ref_white_nits == YU_REF_WHITE_DISC_DEFAULT_NITS);
    assert(!bd_disc_layer_inherits_ui_ref_white());

    /* PG single-source dedup: demux PGS + BD-J ARGB carrying PG -> demux suppressed */
    struct yu_layer_desc pgs = {
        .kind = YU_LAYER_SUBTITLE_PGS,
        .visible = true,
        .alpha_mode = YU_ALPHA_PREMULTIPLIED,
        .ref_white_nits = YU_REF_WHITE_SUB_DEFAULT_NITS,
        .color_rgba = { 0.7f, 0.7f, 0.7f, 0.8f },
    };
    struct yu_layer_desc bdj = {
        .kind = YU_LAYER_DISC_BDJ_ARGB,
        .visible = true,
        .alpha_mode = YU_ALPHA_STRAIGHT,
        .ref_white_nits = YU_REF_WHITE_DISC_DEFAULT_NITS,
        .color_rgba = { 0.4f, 0.6f, 0.9f, 0.6f },
    };
    assert(yu_overlay_compose_set_layer(&ctx, &pgs, false));
    assert(yu_overlay_compose_set_layer(&ctx, &bdj, true));
    struct yu_layer_snapshot snap;
    assert(yu_overlay_snapshot_layers(&ctx, &snap));
    assert(snap.pg_demux_suppressed);
    assert(!snap.layers[YU_LAYER_SUBTITLE_PGS].visible);
    assert(snap.layers[YU_LAYER_DISC_BDJ_ARGB].visible);
    assert(ctx.pg_dedup_dropped_count > 0);
    assert(bd_select_pg_source(true, true) == BD_PG_SRC_BDJ_ARGB);
    assert(bd_select_pg_source(true, false) == BD_PG_SRC_DEMUX);
    assert(bd_select_pg_source(false, false) == BD_PG_SRC_NONE);

    /* Strict Z-order order inside snapshot */
    for (uint32_t i = 1; i < snap.active_layer_count; i++)
        assert(snap.active_z_order[i] > snap.active_z_order[i - 1]);

    /* Clearing a layer MUST strictly bump layer_revision */
    uint64_t rev_before = ctx.layer_revision;
    assert(yu_overlay_compose_clear_layer(&ctx, YU_LAYER_DISC_BDJ_ARGB));
    assert(ctx.layer_revision == rev_before + 1);

    rev_before = ctx.layer_revision;
    yu_overlay_compose_clear_all(&ctx);
    assert(ctx.layer_revision == rev_before + 1);
    printf("[PASS] test_zorder_geometries_ref_white_and_pg_dedup\n");
}

static void test_byte_exact_and_carrier_unpack(void)
{
    const uint32_t w = 128, h = 64;
    const uint32_t bar = 8;
    const uint32_t l5[4] = { 0, 0, bar, bar };
    size_t n = (size_t)w * (size_t)h * 4u;
    float *bare = (float *)malloc(n * sizeof(float));
    float *composed = (float *)malloc(n * sizeof(float));
    uint8_t *carrier_bare = (uint8_t *)malloc(n);
    uint8_t *carrier_ovl = (uint8_t *)malloc(n);
    uint8_t *carrier_zero = (uint8_t *)malloc(n);
    assert(bare && composed && carrier_bare && carrier_ovl && carrier_zero);

    fill_bar_source(bare, w, h, bar);

    struct yu_output_manager mgr;
    struct yu_overlay_compose_ctx ctx;
    init_mgr_and_ctx(&mgr, &ctx);

    /* 1. No-overlay carrier MUST match P5 pure-video reference byte-for-byte */
    assert(yu_overlay_verify_no_overlay_byte_exact(&ctx, bare, w, h, l5));
    assert(ctx.byte_exact_no_overlay);

    /* 2. Build bare carrier + independent unpack verification */
    uint8_t pkt_bare[128], pkt_ovl[128], pkt_hide[128];
    uint32_t cnt = 0;
    assert(yu_overlay_build_l5_packets(l5, false, true, 1, pkt_bare, &cnt));
    assert(yu_carrier_pack_422(bare, w, h, pkt_bare, cnt, carrier_bare, n));
    struct yu_carrier_verify_result vr =
        yu_carrier_unpack_and_verify(carrier_bare, w, h, pkt_bare, cnt);
    assert(vr.ok && vr.crc_ok && vr.packet_bytes_exact && vr.parity_ok && vr.chroma_pairs_legal);

    /* 3. Zero-alpha overlay MUST leave non-packet pixels 100% identical to bare */
    struct yu_layer_desc zero_a = {
        .kind = YU_LAYER_NATIVE_CONTROLS,
        .visible = true,
        .alpha_mode = YU_ALPHA_PREMULTIPLIED,
        .ref_white_nits = YU_REF_WHITE_UI_DEFAULT_NITS,
        .rect = { 11, 10, 41, 20 }, /* odd/even horizontal edges */
        .color_rgba = { 1.0f, 1.0f, 1.0f, 0.0f },
    };
    assert(yu_overlay_compose_set_layer(&ctx, &zero_a, false));
    struct yu_layer_snapshot snap;
    assert(yu_overlay_snapshot_layers(&ctx, &snap));
    assert(yu_overlay_compose_source_domain(&snap, bare, w, h, l5, composed));
    assert(yu_carrier_pack_422(composed, w, h, pkt_bare, cnt, carrier_zero, n));
    uint32_t diffs = 0;
    assert(yu_carrier_compare_non_packet_pixels(carrier_bare, carrier_zero, w, h, cnt, &diffs));
    assert(diffs == 0);

    /* 4. Semi-transparent + full-cover overlay over odd horizontal edge & letterbox bar */
    struct yu_layer_desc semi = {
        .kind = YU_LAYER_NATIVE_CONTROLS,
        .visible = true,
        .alpha_mode = YU_ALPHA_STRAIGHT,
        .ref_white_nits = YU_REF_WHITE_UI_DEFAULT_NITS,
        .rect = { 1, 2, 31, 12 }, /* Covers packet region, bar, and odd edge x=1..31 */
        .color_rgba = { 0.9f, 0.2f, 0.1f, 0.5f },
    };
    assert(yu_overlay_compose_set_layer(&ctx, &semi, false));
    assert(yu_overlay_snapshot_layers(&ctx, &snap));
    assert(yu_overlay_compose_source_domain(&snap, bare, w, h, l5, composed));
    /* Pixel inside letterbox bar (y=2, x=5) must now be non-zero */
    assert(composed[(2u * w + 5u) * 4u + 0] > 0.0f);
    assert(yu_overlay_build_l5_packets(l5, true, true, 2, pkt_ovl, &cnt));
    assert(yu_carrier_pack_422(composed, w, h, pkt_ovl, cnt, carrier_ovl, n));
    vr = yu_carrier_unpack_and_verify(carrier_ovl, w, h, pkt_ovl, cnt);
    assert(vr.ok && vr.crc_ok && vr.packet_bytes_exact && vr.parity_ok && vr.chroma_pairs_legal);

    /* 5. Hide overlay -> background non-packet pixels match bare 100%, L5 restored */
    assert(yu_overlay_compose_clear_layer(&ctx, YU_LAYER_NATIVE_CONTROLS));
    assert(yu_overlay_snapshot_layers(&ctx, &snap));
    assert(!snap.any_overlay_visible);
    assert(yu_overlay_compose_source_domain(&snap, bare, w, h, l5, composed));
    assert(yu_overlay_build_l5_packets(l5, false, true, 3, pkt_hide, &cnt));
    assert(yu_carrier_pack_422(composed, w, h, pkt_hide, cnt, carrier_ovl, n));
    vr = yu_carrier_unpack_and_verify(carrier_ovl, w, h, pkt_hide, cnt);
    assert(vr.ok);
    /* Non-packet pixels restored identically to bare carrier */
    assert(yu_carrier_compare_non_packet_pixels(carrier_bare, carrier_ovl, w, h, cnt, &diffs));
    assert(diffs == 0);

    free(bare);
    free(composed);
    free(carrier_bare);
    free(carrier_ovl);
    free(carrier_zero);
    printf("[PASS] test_byte_exact_and_carrier_unpack\n");
}

static void test_pause_redraw_and_out_of_order_rejection(void)
{
    const uint32_t w = 128, h = 64;
    const uint32_t l5[4] = { 0, 0, 8, 8 };
    size_t n = (size_t)w * (size_t)h * 4u;
    float *bare = (float *)malloc(n * sizeof(float));
    assert(bare);
    fill_bar_source(bare, w, h, 8);

    struct yu_output_manager mgr;
    struct yu_overlay_compose_ctx ctx;
    init_mgr_and_ctx(&mgr, &ctx);

    const int64_t pts_us = 2002000;
    assert(yu_overlay_cache_confirmed_source(&ctx, 10, pts_us, w, h, l5, bare, n, true));
    assert(ctx.fel_reconstruct_count == 1);

    /* First pause redraw with overlay visible: L5 full canvas, refresh=true, PTS unchanged */
    struct yu_layer_desc ui = {
        .kind = YU_LAYER_NATIVE_CONTROLS,
        .visible = true,
        .alpha_mode = YU_ALPHA_PREMULTIPLIED,
        .ref_white_nits = YU_REF_WHITE_UI_DEFAULT_NITS,
        .color_rgba = { 0.8f, 0.8f, 0.8f, 0.4f },
    };
    assert(yu_overlay_compose_set_layer(&ctx, &ui, false));
    const char *err = NULL;
    assert(yu_overlay_execute_pause_redraw(&ctx, &mgr, 1, bare, w, h, &err));
    assert(ctx.pause_redraw_count == 1);
    assert(ctx.l5_full_canvas_active);
    assert(ctx.l5_refresh_flag);
    assert(ctx.last_confirmed_pts_us == pts_us);
    assert(ctx.fel_reconstruct_count == 1); /* Zero second FEL reconstruction! */
    uint64_t seq1 = mgr.fence.next_present_seq - 1;

    /* Second pause redraw hiding overlay: L5 restored, refresh=true, present_seq++, PTS unchanged */
    assert(yu_overlay_compose_clear_layer(&ctx, YU_LAYER_NATIVE_CONTROLS));
    assert(yu_overlay_execute_pause_redraw(&ctx, &mgr, 1, bare, w, h, &err));
    assert(ctx.pause_redraw_count == 2);
    assert(!ctx.l5_full_canvas_active);
    assert(ctx.l5_refresh_flag);
    assert(ctx.last_confirmed_pts_us == pts_us);
    assert(mgr.fence.next_present_seq - 1 == seq1 + 1);
    assert(ctx.fel_reconstruct_count == 1);

    /* Strict rejection of out-of-order / regressed new video frames */
    struct yu_present_key bad = {0};
    snprintf(bad.session_id, sizeof(bad.session_id), "%s", ctx.session_id);
    bad.timeline_epoch = ctx.timeline_epoch;
    bad.output_epoch = mgr.output_epoch;
    bad.picture_id = 9; /* regressed picture_id */
    bad.swapchain_id = 1;
    bad.source_pts_us = 1000000; /* regressed PTS */
    bad.layer_revision = ctx.layer_revision + 1;
    bad.redraw_seq = ctx.redraw_seq + 1;
    uint64_t out_seq = 0;
    assert(!yu_output_mgr_stage_present(&mgr, &bad, &out_seq, false, &err));
    assert(strcmp(err, "regressed_or_out_of_order_frame") == 0);

    /* Strict rejection of duplicate same-PTS with NO layer/redraw advance */
    struct yu_present_key dup = bad;
    dup.picture_id = 10;
    dup.source_pts_us = pts_us;
    dup.layer_revision = mgr.fence.last_committed_layer_revision;
    dup.redraw_seq = mgr.fence.last_committed_redraw_seq;
    assert(!yu_output_mgr_stage_present(&mgr, &dup, &out_seq, false, &err));
    assert(strcmp(err, "duplicate_same_pts_no_layer_change") == 0);

    /* Seek clears transient layers and invalidates source cache */
    assert(yu_overlay_compose_set_layer(&ctx, &ui, false));
    struct yu_layer_desc sub = {
        .kind = YU_LAYER_SUBTITLE_ASS,
        .visible = true,
        .ref_white_nits = YU_REF_WHITE_SUB_DEFAULT_NITS,
    };
    assert(yu_overlay_compose_set_layer(&ctx, &sub, false));
    uint64_t rev_before = ctx.layer_revision;
    yu_overlay_compose_on_seek(&ctx, ctx.timeline_epoch + 1);
    assert(ctx.layer_revision > rev_before);
    assert(!ctx.source_cache.valid);
    assert(!ctx.live_layers[YU_LAYER_SUBTITLE_ASS].visible);

    /* Post-pack draw guard */
    assert(!yu_overlay_reject_post_pack_draw(&ctx, "icc_lut"));
    assert(ctx.post_pack_draw_rejected == 1);

    /* TV-led backend post-pack guard */
    struct yu_tvled_backend backend;
    yu_tvled_backend_init(&backend, mgr.output_epoch, 1);
    yu_tvled_backend_enable_p6_overlay(&backend, true);
    struct yu_tvled_carrier_surface surf = { .valid = true, .packed = true };
    assert(!yu_tvled_carrier_allow_post_pack_draw(&backend, &surf, "scale"));
    assert(backend.post_pack_draw_rejected == 1);

    free(bare);
    printf("[PASS] test_pause_redraw_and_out_of_order_rejection\n");
}

static void test_p6b_mode_transitions_and_fallback(void)
{
    struct yu_output_manager mgr;
    struct yu_overlay_compose_ctx ctx;
    init_mgr_and_ctx(&mgr, &ctx);

    struct yu_display_mode orig_snap = mgr.initial_snapshot;
    uint64_t orig_epoch = mgr.output_epoch;

    /* 1. Popup toggle inside DV feature: mode_switch_count == 0, output_epoch unchanged */
    const char *err = NULL;
    assert(yu_overlay_popup_toggle(&ctx, &mgr, true, &err));
    assert(yu_overlay_popup_toggle(&ctx, &mgr, false, &err));
    assert(ctx.mode_switch_count == 0);
    assert(mgr.output_epoch == orig_epoch);
    assert(!bd_popup_triggers_mode_switch());

    /* 2. DV feature -> SDR main menu (LeaveDedicated) -> DV feature round-trip keeps initial_snapshot */
    assert(yu_output_mgr_leave_dedicated(&mgr, &mgr.last_ordinary_mode, &err));
    assert(mgr.tx_state == YU_OUT_ORDINARY);
    assert(yu_mode_same_timing(&mgr.initial_snapshot, &orig_snap));
    assert(mgr.initial_snapshot.hdr == orig_snap.hdr);

    struct yu_display_mode dv = {
        .width = 3840, .height = 2160,
        .refresh_num = 24000, .refresh_den = 1001,
        .hdr = true, .color_format = "rgb_full_8b",
    };
    assert(yu_output_mgr_begin_preflight(&mgr, "lease-2", 2, &dv, &err));
    assert(yu_output_mgr_begin_apply(&mgr, &err));
    assert(yu_output_mgr_confirm_active(&mgr, &dv, &err));
    assert(yu_mode_same_timing(&mgr.initial_snapshot, &orig_snap));
    assert(mgr.initial_snapshot.hdr == orig_snap.hdr);

    /* 3. Required layer failure aborts candidate & falls back ordinary preserving subs/controls/prefs */
    assert(yu_overlay_fail_to_ordinary(&ctx, &mgr, "required_layer_missing"));
    assert(mgr.tx_state == YU_OUT_ORDINARY);
    assert(ctx.ordinary_fallback_active);
    assert(strcmp(ctx.overlay_fallback_reason, "required_layer_missing") == 0);
    assert(ctx.subtitles_preserved);
    assert(ctx.controls_preserved);
    assert(ctx.user_prefs_preserved);

    printf("[PASS] test_p6b_mode_transitions_and_fallback\n");
}

int main(void)
{
    test_zorder_geometries_ref_white_and_pg_dedup();
    test_byte_exact_and_carrier_unpack();
    test_pause_redraw_and_out_of_order_rejection();
    test_p6b_mode_transitions_and_fallback();
    puts("ALL 4/4 P6AB overlay compose C11 tests PASSED");
    return 0;
}
