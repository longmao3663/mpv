/*
 * Standalone C11 unit tests for P3 Blu-ray state machine & dynamic stream groups.
 * Compile with:
 *   cc -std=c11 -O2 -Wall -Wextra -Werror -I. \
 *      stream/bluray_state.c demux/disc_groups.c player/yu/tests/p3_bluray_test.c -o p3_bluray_test
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "demux/disc_groups.h"
#include "stream/bluray_state.h"

static void test_clock_90k_mapping_and_wrap(void)
{
    struct bd_seg_record seg = {
        .source_segment = 1,
        .mpls = 1,
        .play_item = 0,
        .clip_index = 0,
        .angle = 1,
        .in_time_90k = 900000,
        .out_time_90k = 1800000,
        .start_time_90k = 5400000,
    };

    int64_t pl90 = 0, plms = 0;
    /* Pre-roll packet before in_time returns false (decode only, no present). */
    assert(!bd_clock_map_pts_90k(&seg, 899000, &pl90, &plms));
    /* Doc 04 §4.6 example: in=900000, start=5400000, clip=945000 -> 5445000 (60.5s). */
    assert(bd_clock_map_pts_90k(&seg, 945000, &pl90, &plms));
    assert(pl90 == 5445000);
    assert(plms == 60500);
    /* out_time is exclusive. */
    assert(!bd_clock_map_pts_90k(&seg, 1800000, &pl90, &plms));

    /* 33-bit PTS wrap-around test. */
    uint64_t near_wrap = BD_CLOCK_90K_WRAP - 45000; /* 0.5s before wrap */
    struct bd_seg_record wrap_seg = {
        .source_segment = 2,
        .mpls = 2,
        .play_item = 0,
        .clip_index = 0,
        .angle = 1,
        .in_time_90k = near_wrap,
        .out_time_90k = 45000, /* wrapped 0.5s past 0 */
        .start_time_90k = 0,
    };
    assert(bd_clock_map_pts_90k(&wrap_seg, near_wrap, &pl90, &plms));
    assert(pl90 == 0 && plms == 0);
    assert(bd_clock_map_pts_90k(&wrap_seg, 22500, &pl90, &plms));
    assert(pl90 == 67500 && plms == 750);
    assert(!bd_clock_map_pts_90k(&wrap_seg, 45000, &pl90, &plms));
    printf("PASS test_clock_90k_mapping_and_wrap\n");
}

static void test_duplicate_clip_isolation_and_seamless(void)
{
    struct bd_seg_record pi0 = {
        .source_segment = 10, .mpls = 5, .play_item = 0, .clip_index = 1, .angle = 1,
        .in_time_90k = 900000, .out_time_90k = 1800000, .start_time_90k = 0,
    };
    struct bd_seg_record pi1 = {
        .source_segment = 11, .mpls = 5, .play_item = 1, .clip_index = 1, .angle = 1,
        .in_time_90k = 900000, .out_time_90k = 1800000, .start_time_90k = 900000,
    };
    assert(!bd_same_pair_segment(&pi0, &pi1));
    assert(bd_same_pair_segment(&pi0, &pi0));
    assert(bd_segments_are_seamless(&pi0, &pi1));

    struct bd_seg_record jump = pi1;
    jump.start_time_90k = 5000000;
    assert(!bd_segments_are_seamless(&pi0, &jump));
    printf("PASS test_duplicate_clip_isolation_and_seamless\n");
}

static void test_still_pause_freeze_and_indefinite(void)
{
    struct bd_still_state st;
    bd_still_enter(&st, 5, 1000000); /* 5s timed still */
    assert(st.mode == BD_STILL_TIMED);
    assert(!bd_still_is_real_eof(&st));

    /* Advance 2s while playing & drained. */
    assert(!bd_still_tick(&st, 3000000, false, true));
    /* Pause for 10s: must consume ZERO budget. */
    assert(!bd_still_tick(&st, 13000000, true, true));
    /* Resume for 2s: still only ~4s elapsed, not expired. */
    assert(!bd_still_tick(&st, 15000000, false, true));
    /* Wait 3s more: total ~3s unpaused after pause -> expires now! */
    assert(!bd_still_tick(&st, 18000000, false, true));
    assert(bd_still_tick(&st, 21000000, false, true));
    assert(st.mode == BD_STILL_NONE);

    /* Indefinite still never expires and is never real EOF. */
    bd_still_enter(&st, 0, 1000000);
    assert(st.mode == BD_STILL_INDEFINITE);
    assert(!bd_still_is_real_eof(&st));
    assert(!bd_still_tick(&st, 999999999, false, true));
    printf("PASS test_still_pause_freeze_and_indefinite\n");
}

static void test_cb_generation_safe_teardown(void)
{
    struct bd_cb_gen_state gen;
    bd_cb_gen_init(&gen);
    uint64_t tok = gen.generation;

    assert(bd_cb_gen_acquire(&gen, tok));
    assert(!bd_cb_gen_acquire(&gen, tok + 99)); /* wrong gen rejected */
    bd_cb_gen_begin_close(&gen);
    assert(!bd_cb_gen_acquire(&gen, tok)); /* new callbacks rejected */
    assert(!bd_cb_gen_can_close(&gen));    /* still draining in-flight */
    bd_cb_gen_release(&gen);
    assert(bd_cb_gen_can_close(&gen));     /* safe to bd_close */
    printf("PASS test_cb_generation_safe_teardown\n");
}

static void test_menu_failure_single_winner_fence(void)
{
    struct bd_menu_failure_ctx ctx;
    bd_menu_failure_set(&ctx, BD_FAIL_MISSING_JVM, true, true, 1);
    assert(strcmp(ctx.failure_id, "fail-0001") == 0);
    assert((ctx.available_actions & BD_ACT_MAIN_TITLE) != 0);

    assert(bd_menu_failure_decide(&ctx, "fail-9999", BD_CHOICE_RETRY) == BD_DECIDE_WRONG_ID);
    assert(bd_menu_failure_decide(&ctx, "fail-0001", BD_CHOICE_RETRY) == BD_DECIDE_OK);
    assert(bd_menu_failure_decide(&ctx, "fail-0001", BD_CHOICE_RETRY) == BD_DECIDE_ALREADY_SAME);
    assert(bd_menu_failure_decide(&ctx, "fail-0001", BD_CHOICE_MAIN_TITLE) == BD_DECIDE_CONFLICT);

    /* Unreadable disc must NOT expose main_title option (Q8). */
    bd_menu_failure_set(&ctx, BD_FAIL_UNREADABLE_DISC, false, false, 2);
    assert((ctx.available_actions & BD_ACT_MAIN_TITLE) == 0);
    assert(bd_menu_failure_decide(&ctx, "fail-0002", BD_CHOICE_MAIN_TITLE) == BD_DECIDE_NOT_ALLOWED);
    assert(bd_menu_failure_decide(&ctx, "fail-0002", BD_CHOICE_CANCEL) == BD_DECIDE_OK);
    printf("PASS test_menu_failure_single_winner_fence\n");
}

static void test_disc_groups_resolution_and_same_ptr_rebind(void)
{
    struct disc_group_resolver r;
    disc_group_resolver_init(&r);
    struct disc_group_snapshot snap;
    int fake_el_a = 1;

    /* 1. Disc dv_streams only -> pending candidate, NOT bind_ready. */
    struct disc_group_input in = {
        .source_segment = 1, .mpls = 1, .play_item = 0, .angle = 1,
        .bl_pid = 0x1011, .bl_coding_type = 0x24,
        .num_dv_candidates = 1,
        .dv_candidates = {{ .pid = 0x1015, .coding_type = 0x24, .is_pip = false, .is_el_role = true }},
    };
    disc_group_resolve(&r, &in, &snap);
    assert(snap.dependency_source == DISC_DEP_DISC_DV_STREAMS);
    assert(snap.confidence == DISC_CONF_PENDING);
    assert(!snap.bind_ready);

    /* 2. PiP must NEVER become EL. */
    in.dv_candidates[0].is_pip = true;
    disc_group_resolve(&r, &in, &snap);
    assert(snap.confidence == DISC_CONF_NONE);
    assert(snap.el_pid == 0);

    /* 3. Ambiguous multi-candidate -> conflict isolation. */
    in.num_dv_candidates = 2;
    in.dv_candidates[0] = (struct disc_dv_candidate){ .pid = 0x1015, .coding_type = 0x24, .is_el_role = true };
    in.dv_candidates[1] = (struct disc_dv_candidate){ .pid = 0x1016, .coding_type = 0x24, .is_el_role = true };
    disc_group_resolve(&r, &in, &snap);
    assert(snap.confidence == DISC_CONF_CONFLICT);
    assert(!snap.bind_ready);

    /* 4. PMT explicit vs conflicting disc dv_streams -> conflict. */
    in.num_dv_candidates = 1;
    in.dv_candidates[0] = (struct disc_dv_candidate){ .pid = 0x1016, .coding_type = 0x24, .is_el_role = true };
    in.has_pmt_explicit = true;
    in.pmt_el_pid = 0x1015;
    in.pmt_el_coding_type = 0x24;
    disc_group_resolve(&r, &in, &snap);
    assert(snap.confidence == DISC_CONF_CONFLICT);

    /* 5. Consistent PMT explicit, late EL waiting for demux selected_confirmed. */
    in.dv_candidates[0].pid = 0x1015;
    in.demux_selected_confirmed = false;
    disc_group_resolve(&r, &in, &snap);
    assert(snap.dependency_source == DISC_DEP_PMT_EXPLICIT);
    assert(snap.confidence == DISC_CONF_CONFIRMED);
    assert(!snap.selected_confirmed);
    assert(!snap.bind_ready);

    /* 6. Stale revision confirmation rejected; matching revision promotes bind_ready. */
    uint64_t rev = snap.stream_group_revision;
    assert(!disc_group_confirm_selection(&r, rev - 1, &fake_el_a, &snap));
    assert(disc_group_confirm_selection(&r, rev, &fake_el_a, &snap));
    assert(snap.selected_confirmed && snap.bind_ready);
    assert(snap.stream_group_revision > rev);

    /* 7. Same EL pointer reused across segment boundary clears stale EOF and rebinds. */
    uint64_t prev_rev = snap.stream_group_revision;
    in.source_segment = 2;
    in.el_stream_ptr = &fake_el_a;
    in.demux_selected_confirmed = true;
    disc_group_resolve(&r, &in, &snap);
    assert(snap.stream_group_revision > prev_rev);
    assert(snap.stale_eof_cleared);
    assert(snap.rebind_required);

    /* 8. Return to menu sharing BL PID revokes group and clears stale EOF. */
    uint64_t menu_prev = snap.stream_group_revision;
    disc_group_revoke(&r, 3, "return_to_menu", &snap);
    assert(snap.stream_group_revision > menu_prev);
    assert(snap.el_pid == 0 && snap.confidence == DISC_CONF_NONE);
    assert(snap.stale_eof_cleared && snap.rebind_required);
    printf("PASS test_disc_groups_resolution_and_same_ptr_rebind\n");
}

int main(void)
{
    test_clock_90k_mapping_and_wrap();
    test_duplicate_clip_isolation_and_seamless();
    test_still_pause_freeze_and_indefinite();
    test_cb_generation_safe_teardown();
    test_menu_failure_single_winner_fence();
    test_disc_groups_resolution_and_same_ptr_rebind();
    printf("ALL 6 P3 C UNIT TESTS PASSED\n");
    return 0;
}
