/*
 * P4D C11 unit tests: 5 BL/EL decode combinations, surface pool deduplication,
 * single-layer fault rebuild, and R11 cinema audio passthrough matrix.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "player/yu/audio_plan.h"
#include "video/dv_core/decode_policy.h"

static void test_dual_layer_five_combos(void)
{
    struct dv_layer_decode_caps caps = {
        .d3d11va_supported = true,
        .d3d11va_copy_supported = true,
        .surface_budget_ok = true,
        .format_and_crop_ok = true,
        .same_device_sync_ok = true,
    };
    struct dv_dual_decode_state st;
    dv_dual_decode_init(&st);

    /* 1. Dual D3D11VA native */
    dv_dual_decode_plan(&st, DV_DEC_PREF_D3D11VA, DV_DEC_PREF_D3D11VA, true, &caps, &caps);
    assert(st.bl.actual == DV_ACTUAL_DEC_D3D11VA && st.bl.transfer == DV_XFER_NATIVE_SURFACE);
    assert(st.el.actual == DV_ACTUAL_DEC_D3D11VA && st.el.transfer == DV_XFER_NATIVE_SURFACE);
    assert(st.mixed_combo_valid);

    /* 2. Native BL + Software EL */
    dv_dual_decode_plan(&st, DV_DEC_PREF_D3D11VA, DV_DEC_PREF_SOFTWARE, true, &caps, &caps);
    assert(st.bl.actual == DV_ACTUAL_DEC_D3D11VA && st.bl.transfer == DV_XFER_NATIVE_SURFACE);
    assert(st.el.actual == DV_ACTUAL_DEC_SOFTWARE && st.el.transfer == DV_XFER_CPU);

    /* 3. Dual copyback */
    dv_dual_decode_plan(&st, DV_DEC_PREF_D3D11VA_COPY, DV_DEC_PREF_D3D11VA_COPY, true, &caps, &caps);
    assert(st.bl.actual == DV_ACTUAL_DEC_D3D11VA_COPY && st.bl.transfer == DV_XFER_COPYBACK);
    assert(st.el.actual == DV_ACTUAL_DEC_D3D11VA_COPY && st.el.transfer == DV_XFER_COPYBACK);

    /* 4. Copyback BL + Software EL */
    dv_dual_decode_plan(&st, DV_DEC_PREF_D3D11VA_COPY, DV_DEC_PREF_SOFTWARE, true, &caps, &caps);
    assert(st.bl.actual == DV_ACTUAL_DEC_D3D11VA_COPY);
    assert(st.el.actual == DV_ACTUAL_DEC_SOFTWARE);

    /* 5. Dual software */
    dv_dual_decode_plan(&st, DV_DEC_PREF_SOFTWARE, DV_DEC_PREF_SOFTWARE, true, &caps, &caps);
    assert(st.bl.actual == DV_ACTUAL_DEC_SOFTWARE && st.el.actual == DV_ACTUAL_DEC_SOFTWARE);

    /* Never fake preference as actual hwdec when hwdec unavailable */
    struct dv_layer_decode_caps no_hw = {
        .d3d11va_supported = false,
        .d3d11va_copy_supported = false,
        .surface_budget_ok = true,
        .format_and_crop_ok = true,
        .same_device_sync_ok = false,
    };
    dv_dual_decode_plan(&st, DV_DEC_PREF_D3D11VA, DV_DEC_PREF_D3D11VA, true, &no_hw, &no_hw);
    assert(st.bl.requested == DV_DEC_PREF_D3D11VA);
    assert(st.bl.actual == DV_ACTUAL_DEC_SOFTWARE);
    assert(st.el.actual == DV_ACTUAL_DEC_SOFTWARE);
    assert(st.bl.reason != NULL);
    printf("PASS test_dual_layer_five_combos\n");
}

static void test_surface_pool_and_layer_fault(void)
{
    /* Shared surface IDs must not be double-counted */
    struct dv_surface_ref refs[] = {
        { .surface_id = 101, .owner_mask = 1u },
        { .surface_id = 101, .owner_mask = 4u }, /* shared ref */
        { .surface_id = 102, .owner_mask = 2u },
        { .surface_id = 103, .owner_mask = 8u },
        { .surface_id = 102, .owner_mask = 16u }, /* shared ref */
    };
    struct dv_surface_pool_report rep = dv_surface_pool_account(refs, 5, 3);
    assert(rep.raw_references == 5);
    assert(rep.unique_surfaces == 3);
    assert(rep.within_budget);

    rep = dv_surface_pool_account(refs, 5, 2);
    assert(!rep.within_budget);

    /* Single-layer EL fault bumps ONLY EL decode_gen */
    struct dv_layer_decode_caps caps = {
        .d3d11va_supported = true,
        .d3d11va_copy_supported = true,
        .surface_budget_ok = true,
        .format_and_crop_ok = true,
        .same_device_sync_ok = true,
    };
    struct dv_dual_decode_state st;
    dv_dual_decode_init(&st);
    dv_dual_decode_plan(&st, DV_DEC_PREF_D3D11VA, DV_DEC_PREF_D3D11VA, true, &caps, &caps);
    uint64_t bl_gen_before = st.bl.decode_gen;
    uint64_t el_gen_before = st.el.decode_gen;

    dv_dual_decode_handle_layer_fault(&st, true, true, "el_surface_exhausted");
    assert(st.bl.decode_gen == bl_gen_before); /* BL untouched */
    assert(st.bl.actual == DV_ACTUAL_DEC_D3D11VA);
    assert(st.el.decode_gen == el_gen_before + 1);
    assert(st.el.actual == DV_ACTUAL_DEC_D3D11VA_COPY);

    /* Device loss invalidates both layers */
    dv_dual_decode_handle_device_loss(&st);
    assert(st.device_lost);
    assert(st.bl.decode_gen == bl_gen_before + 1);
    assert(st.el.decode_gen == el_gen_before + 2);
    assert(st.bl.actual == DV_ACTUAL_DEC_SOFTWARE && st.el.actual == DV_ACTUAL_DEC_SOFTWARE);
    printf("PASS test_surface_pool_and_layer_fault\n");
}

static void test_audio_r11_format_matrix(void)
{
    struct yu_audio_intent intent;
    yu_audio_intent_init_default(&intent);
    intent.passthrough_enabled = true;
    intent.allowed_formats_mask = YU_AUDIO_FMT_ALL;

    struct yu_audio_endpoint_caps ep = {
        .endpoint_version = 1,
        .pcm_available = true,
        .supported_passthrough_mask = YU_AUDIO_FMT_ALL,
        .reject_current_attempt = false,
        .ao_driver = "wasapi",
    };
    snprintf(ep.endpoint_id, sizeof(ep.endpoint_id), "avr-jbl-1000");

    /* AAC / MP3 / FLAC / LPCM / transcoded MUST NEVER pass through */
    enum yu_audio_codec non_pt[] = {
        YU_ACODEC_AAC, YU_ACODEC_MP3, YU_ACODEC_FLAC, YU_ACODEC_LPCM
    };
    for (size_t i = 0; i < 4; i++) {
        struct yu_audio_plan p = yu_audio_build_plan(&intent, &ep, 1, 1, non_pt[i], false);
        assert(!p.want_passthrough);
        assert(strcmp(p.target_format, "pcm_s32le") == 0);
    }
    struct yu_audio_plan tp = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_AC3, true);
    assert(!tp.want_passthrough);

    /* AC-3, E-AC-3, TrueHD, DTS, DTS-HD MA pass through when allowed */
    enum yu_audio_codec pt[] = {
        YU_ACODEC_AC3, YU_ACODEC_EAC3, YU_ACODEC_DTS, YU_ACODEC_DTS_HD, YU_ACODEC_TRUEHD
    };
    for (size_t i = 0; i < 5; i++) {
        struct yu_audio_plan p = yu_audio_build_plan(&intent, &ep, 1, 1, pt[i], false);
        assert(p.want_passthrough);
    }

    /* DTS core MUST NOT count as DTS-HD */
    intent.allowed_formats_mask = YU_AUDIO_FMT_DTS_HD;
    struct yu_audio_plan dts_core = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_DTS, false);
    struct yu_audio_plan dts_hd   = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_DTS_HD, false);
    assert(!dts_core.want_passthrough);
    assert(dts_hd.want_passthrough);

    intent.allowed_formats_mask = YU_AUDIO_FMT_DTS;
    dts_core = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_DTS, false);
    dts_hd   = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_DTS_HD, false);
    assert(dts_core.want_passthrough);
    assert(!dts_hd.want_passthrough);
    printf("PASS test_audio_r11_format_matrix\n");
}

static void test_audio_r11_fallback_retry_and_clock(void)
{
    struct yu_audio_intent intent;
    yu_audio_intent_init_default(&intent);
    intent.passthrough_enabled = true;
    intent.allowed_formats_mask = YU_AUDIO_FMT_ALL;

    struct yu_audio_endpoint_caps ep = {
        .endpoint_version = 1,
        .pcm_available = true,
        .supported_passthrough_mask = YU_AUDIO_FMT_ALL,
        .reject_current_attempt = true,
        .ao_driver = "wasapi",
    };
    snprintf(ep.endpoint_id, sizeof(ep.endpoint_id), "tv-direct-hdmi");

    struct yu_audio_retry_guard guard;
    memset(&guard, 0, sizeof(guard));
    struct yu_audio_receipt rec;
    memset(&rec, 0, sizeof(rec));
    struct yu_audio_clock_sample no_clk = { .valid = true, .has_audio_clock = false };

    /* Endpoint refuses passthrough -> falls back to PCM, preserves user preference! */
    struct yu_audio_plan p = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_TRUEHD, false);
    yu_audio_evaluate_receipt(&intent, &p, &ep, &no_clk, false, &guard, &rec);
    assert(intent.passthrough_enabled == true); /* NEVER mutated */
    assert(intent.allowed_formats_mask == YU_AUDIO_FMT_ALL);
    assert(rec.passthrough_requested == true);
    assert(rec.passthrough_active == false);
    assert(rec.rebuild_stage == YU_AREBUILD_FALLBACK_PCM);
    assert(rec.fallback_reason != NULL);
    assert(!rec.retry_suppressed);
    assert(rec.volume_controllable == true);
    assert(!rec.has_av_delta); /* MUST be null when no audio clock */
    assert(rec.sync_state == YU_ASYNC_VIDEO_ONLY);

    /* Identical endpoint + version + codec + prefs -> retry suppressed */
    ep.reject_current_attempt = false;
    p = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_TRUEHD, false);
    yu_audio_evaluate_receipt(&intent, &p, &ep, &no_clk, false, &guard, &rec);
    assert(rec.retry_suppressed == true);
    assert(rec.passthrough_active == false);
    assert(rec.passthrough_requested == true);

    /* New endpoint version -> re-evaluates and succeeds with passthrough + clock */
    ep.endpoint_version = 2;
    struct yu_audio_clock_sample good_clk = {
        .valid = true,
        .has_audio_clock = true,
        .video_pts = 10.025,
        .playing_audio_pts = 10.010,
        .user_delay_sec = 0.0,
    };
    p = yu_audio_build_plan(&intent, &ep, 1, 1, YU_ACODEC_TRUEHD, false);
    yu_audio_evaluate_receipt(&intent, &p, &ep, &good_clk, false, &guard, &rec);
    assert(!rec.retry_suppressed);
    assert(rec.passthrough_active == true);
    assert(rec.volume_controllable == false);
    assert(rec.has_av_delta);
    assert(fabs(rec.av_delta_ms - 15.0) < 0.01);
    assert(rec.sync_state == YU_ASYNC_PASSTHROUGH_MASTER);
    printf("PASS test_audio_r11_fallback_retry_and_clock\n");
}

int main(void)
{
    test_dual_layer_five_combos();
    test_surface_pool_and_layer_fault();
    test_audio_r11_format_matrix();
    test_audio_r11_fallback_retry_and_clock();
    printf("ALL 4/4 P4D DECODE+AUDIO TESTS PASSED\n");
    return 0;
}
