/*
 * P4C C11 unit tests: mutually exclusive routing, P8 leak fix, Q16 independence,
 * dynamic switch, popup preservation, and graded 34-parameter catalog/rollback.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "video/dv_core/param_catalog.h"
#include "video/dv_core/policy.h"
#include "video/filter/hdr210_dovi.h"

static struct dv_route_caps full_caps(void)
{
    struct dv_route_caps c = {
        .cb1_ref_available = true,
        .cb1_hdr10_available = true,
        .cb1_master_available = true,
        .hdr210_available = true,
        .hdr210_p5_uhd_supported = true,
        .tv_led_link_admitted = false,
        .hdr10_needs_tone_mapping = false,
    };
    return c;
}

static void test_auto_and_manual_routes(void)
{
    struct dv_route_caps caps = full_caps();
    struct dv_route_prefs prefs = {
        .ordinary_engine = DV_ENGINE_PREF_AUTO,
        .tv_led_preferred = false,
    };

    /* 1. SDR -> Native */
    struct dv_route_input in = {
        .declared_source = DV_SOURCE_SDR,
        .actual_frame_source = DV_SOURCE_SDR,
        .bl_transfer = DV_TRC_SDR,
    };
    struct dv_render_decision d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.output_transfer == DV_TRC_SDR);
    assert(!d.allow_hdr210_prefilter);
    assert(d.mutual_exclusion_ok);

    /* 2. HDR10 without tone-mapping -> Native */
    in = (struct dv_route_input){
        .declared_source = DV_SOURCE_HDR10,
        .actual_frame_source = DV_SOURCE_HDR10,
        .bl_transfer = DV_TRC_PQ,
        .is_hdr_display_target = true,
    };
    caps.hdr10_needs_tone_mapping = false;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.mutual_exclusion_ok);

    /* 3. HDR10 needing tone-mapping -> qualified HDR210 */
    caps.hdr10_needs_tone_mapping = true;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_HDR210);
    assert(d.allow_hdr210_prefilter);
    assert(d.mutual_exclusion_ok);

    /* 4. DV P5 with valid RPU -> CB1 Ref (auto); explicit HDR210 allowed for single-layer UHD P5 */
    in = (struct dv_route_input){
        .declared_source = DV_SOURCE_DV_P5,
        .actual_frame_source = DV_SOURCE_DV_P5,
        .bl_transfer = DV_TRC_PQ,
        .frame_has_rpu = true,
        .rpu_valid = true,
        .is_hdr_display_target = true,
    };
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_CB1_REF);
    assert(d.mutual_exclusion_ok);

    prefs.ordinary_engine = DV_ENGINE_PREF_HDR210;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_HDR210);
    assert(d.route_mode == DV_ROUTE_MANUAL);
    assert(d.allow_hdr210_prefilter);

    /* 5. P5 with missing RPU -> MUST suppress picture, never HDR10 */
    in.frame_has_rpu = false;
    in.rpu_valid = false;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_SUPPRESS);
    assert(d.suppress_picture);
    assert(!d.allow_hdr210_prefilter);
    assert(d.mutual_exclusion_ok);

    /* 6. P8.1 -> CB1 Ref when valid RPU; Native HDR10-compatible BL when RPU missing */
    prefs.ordinary_engine = DV_ENGINE_PREF_AUTO;
    in = (struct dv_route_input){
        .declared_source = DV_SOURCE_DV_P8_1,
        .actual_frame_source = DV_SOURCE_DV_P8_1,
        .bl_transfer = DV_TRC_PQ,
        .frame_has_rpu = true,
        .rpu_valid = true,
        .hdr10_compatible_bl = true,
    };
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_CB1_REF);

    in.frame_has_rpu = false;
    in.rpu_valid = false;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.route_mode == DV_ROUTE_FALLBACK);
    assert(!d.allow_hdr210_prefilter);

    /* 7. P8.4 HLG -> MUST NEVER force PQ */
    in = (struct dv_route_input){
        .declared_source = DV_SOURCE_DV_P8_4,
        .actual_frame_source = DV_SOURCE_DV_P8_4,
        .bl_transfer = DV_TRC_HLG,
        .frame_has_rpu = true,
        .rpu_valid = true,
        .is_hdr_display_target = true,
    };
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.output_transfer == DV_TRC_HLG);
    assert(d.force_pq_disallowed);
    assert(!d.allow_hdr210_prefilter);

    prefs.ordinary_engine = DV_ENGINE_PREF_CB1_HDR10;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.output_transfer == DV_TRC_HLG);

    /* 8. P7 MEL & FEL -> CB1 Ref, never HDR210 */
    prefs.ordinary_engine = DV_ENGINE_PREF_HDR210;
    in = (struct dv_route_input){
        .declared_source = DV_SOURCE_DV_P7_SINGLE,
        .actual_frame_source = DV_SOURCE_DV_P7_SINGLE,
        .frame_has_rpu = true,
        .rpu_valid = true,
        .has_el = true,
        .layered = true,
    };
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.route_mode == DV_ROUTE_FALLBACK);
    assert(!d.allow_hdr210_prefilter);

    prefs.ordinary_engine = DV_ENGINE_PREF_AUTO;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_CB1_REF);
    assert(!d.allow_hdr210_prefilter);

    /* Split screen mode */
    prefs.ordinary_engine = DV_ENGINE_PREF_CB1_SDR;
    prefs.split_screen = true;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_CB1_REF);
    assert(d.route_mode == DV_ROUTE_SPLIT);
    printf("PASS test_auto_and_manual_routes\n");
}

static void test_mutual_exclusion_and_q16_independence(void)
{
    struct dv_route_caps caps = full_caps();
    caps.tv_led_link_admitted = true;

    struct dv_route_prefs prefs = {
        .ordinary_engine = DV_ENGINE_PREF_NATIVE,
        .tv_led_preferred = true,
        .auto_match_refresh_rate = false,
    };
    struct dv_route_input in = {
        .declared_source = DV_SOURCE_DV_P7_SINGLE,
        .actual_frame_source = DV_SOURCE_DV_P7_SINGLE,
        .frame_has_rpu = true,
        .rpu_valid = true,
        .has_el = true,
        .layered = true,
    };

    /* TV-led admitted -> source-domain intent ONLY; ordinary pref preserved; refresh untouched */
    struct dv_render_decision d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper == DV_MAPPER_CB1_MASTER);
    assert(d.route_mode == DV_ROUTE_TV_LED_INTENT);
    assert(d.tv_led_source_domain_intent);
    assert(d.ordinary_pref_preserved);
    assert(d.tv_led_pref_preserved);
    assert(!d.auto_refresh_rate_touched);
    assert(d.mutual_exclusion_ok);

    /* HDR210 already mapped frame -> MUST NEVER feed CB1 Master */
    in.input_already_mapped_by_hdr210 = true;
    d = dv_select_route(&in, &prefs, &caps, NULL);
    assert(d.mapper != DV_MAPPER_CB1_MASTER);
    assert(!d.tv_led_source_domain_intent);
    assert(d.mutual_exclusion_ok);
    assert(!dv_route_assert_exclusive(
        &(struct dv_render_decision){ .mapper = DV_MAPPER_CB1_MASTER }, true));

    /* Popup-only change preserves previous route */
    in.input_already_mapped_by_hdr210 = false;
    struct dv_render_decision prev = {
        .mapper = DV_MAPPER_CB1_REF,
        .route_mode = DV_ROUTE_AUTO,
        .output_transfer = DV_TRC_PQ,
    };
    in.popup_only_change = true;
    d = dv_select_route(&in, &prefs, &caps, &prev);
    assert(d.keep_previous_route);
    assert(d.mapper == DV_MAPPER_CB1_REF);
    assert(!d.reset_stale_metadata);

    /* Dynamic content switch resets stale metadata */
    in.popup_only_change = false;
    in.dynamic_content_switch = true;
    caps.tv_led_link_admitted = false;
    d = dv_select_route(&in, &prefs, &caps, &prev);
    assert(d.reset_stale_metadata);
    assert(d.mapper == DV_MAPPER_NATIVE);
    assert(d.tv_led_pref_preserved);
    printf("PASS test_mutual_exclusion_and_q16_independence\n");
}

static void test_p8_hdr210_leak_fix(void)
{
    /* Legacy signature compatibility + P8 leak closed */
    assert(!hdr210_dovi_native_required(0, false, false, false)); /* HDR10 */
    assert(!hdr210_dovi_native_required(5, true, false, false));  /* P5 single layer */
    assert(hdr210_dovi_native_required(7, false, false, false));  /* P7 missing frame meta */
    assert(hdr210_dovi_native_required(8, true, false, false));   /* P8 with RPU */
    assert(hdr210_dovi_native_required(8, false, false, false));  /* P8 leak FIX: no frame RPU */
    assert(hdr210_dovi_native_required(5, true, true, false));    /* P5 with EL blocked */
    assert(hdr210_dovi_native_required(0, false, false, true));   /* Layered blocked */

    /* Extended context check: track declared P8 + no frame DV metadata -> BLOCK HDR210 */
    assert(hdr210_dovi_native_required_ctx(0, true, 8, false, false, false, false));
    assert(hdr210_dovi_native_required_ctx(0, false, 0, true, false, false, false));
    assert(!hdr210_dovi_native_required_ctx(5, true, 5, false, true, false, false));
    assert(!hdr210_dovi_native_required_ctx(0, false, 0, false, false, false, false));
    printf("PASS test_p8_hdr210_leak_fix\n");
}

static void test_param_catalog_and_atomic_rollback(void)
{
    assert(dv_param_catalog_count() == 34);
    assert(dv_param_catalog_find("motion") >= 0);
    assert(dv_param_catalog_find("tone-mapping") >= 0);
    assert(dv_param_catalog_find("hdr210-signal") >= 0);
    assert(dv_param_catalog_find("cb1-reference") >= 0);
    assert(dv_param_catalog_find("cb1-d3d11-hdr10-contract") >= 0);

    struct dv_param_state st;
    dv_param_state_init_defaults(&st);
    assert(st.revision == 1);

    /* Immediate update */
    struct dv_param_update_item imm[] = {
        { .key = "tone-mapping", .value = { .type = DV_PTYPE_CHOICE, .str_val = "bt.2390" } },
    };
    struct dv_param_apply_result r = dv_param_state_apply_batch(&st, imm, 1);
    assert(r.ok && !r.rolled_back && r.accepted_revision == 2);
    assert(r.apply_timing == DV_TIMING_IMMEDIATE);

    /* Local rebuild update */
    struct dv_param_update_item reb[] = {
        { .key = "cb1-reference", .value = { .type = DV_PTYPE_CHOICE, .str_val = "sdr" } },
    };
    r = dv_param_state_apply_batch(&st, reb, 1);
    assert(r.ok && r.accepted_revision == 3);
    assert(r.apply_timing == DV_TIMING_LOCAL_REBUILD);

    /* Reopen-required update */
    struct dv_param_update_item reopen[] = {
        { .key = "cb1-d3d11-hdr10-contract", .value = { .type = DV_PTYPE_INT, .int_val = 1 } },
    };
    r = dv_param_state_apply_batch(&st, reopen, 1);
    assert(r.ok && r.accepted_revision == 4);
    assert(r.apply_timing == DV_TIMING_REOPEN_REQUIRED);

    /* Invalid range in batch -> atomic rollback, revision unchanged */
    struct dv_param_update_item bad[] = {
        { .key = "tone-mapping", .value = { .type = DV_PTYPE_CHOICE, .str_val = "clip" } },
        { .key = "hdr210-target-gamma", .value = { .type = DV_PTYPE_FLOAT, .float_val = 9.9 } },
    };
    r = dv_param_state_apply_batch(&st, bad, 2);
    assert(!r.ok && r.rolled_back && r.accepted_revision == 4);
    assert(strcmp(r.error_key, "hdr210-target-gamma") == 0);
    int tm_idx = dv_param_catalog_find("tone-mapping");
    assert(strcmp(st.values[tm_idx].str_val, "bt.2390") == 0);

    /* Mutual exclusion: cb1-reference=sdr + icc=yes -> rollback */
    struct dv_param_update_item excl[] = {
        { .key = "icc", .value = { .type = DV_PTYPE_CHOICE, .str_val = "yes" } },
    };
    r = dv_param_state_apply_batch(&st, excl, 1);
    assert(!r.ok && r.rolled_back && r.accepted_revision == 4);
    assert(strcmp(r.error_reason, "mutually_exclusive_with_icc") == 0);

    /* Unknown key -> rollback */
    struct dv_param_update_item unk[] = {
        { .key = "raw-cli-inject", .value = { .type = DV_PTYPE_CHOICE, .str_val = "x" } },
    };
    r = dv_param_state_apply_batch(&st, unk, 1);
    assert(!r.ok && r.rolled_back && r.accepted_revision == 4);
    printf("PASS test_param_catalog_and_atomic_rollback\n");
}

int main(void)
{
    test_auto_and_manual_routes();
    test_mutual_exclusion_and_q16_independence();
    test_p8_hdr210_leak_fix();
    test_param_catalog_and_atomic_rollback();
    printf("ALL 4/4 P4C ROUTE+PARAM TESTS PASSED\n");
    return 0;
}
