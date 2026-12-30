/*
 * P4AB standalone C11 unit test suite covering R01, R02, R03 (DV-03), R04 (Seek), R05 (Ref chain), R06 (RPU/NLQ).
 * Compile with: gcc -std=c11 -Wall -Wextra -Werror -O2 -I<mpv> -I<ffmpeg-inc> ...
 */
#include "video/dv_core/identity.h"

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/dovi_meta.h>

static int g_tests_passed = 0;

static struct dv_frame_identity make_id(uint64_t epoch, uint64_t seg, uint64_t grp,
                                        enum dv_layer_role role, uint64_t au,
                                        int64_t pos, int64_t raw_pts,
                                        int32_t tb_num, int32_t tb_den,
                                        bool split, uint32_t extra_flags)
{
    struct dv_frame_identity id = {
        .session_id = 1,
        .timeline_epoch = epoch,
        .source_segment = seg,
        .stream_group_revision = grp,
        .decode_gen = (role == DV_LAYER_EL) ? 2 : 1,
        .au_id = au,
        .raw_pts = raw_pts,
        .timebase_num = tb_num,
        .timebase_den = tb_den,
        .pts_sec = (raw_pts != DV_RAW_PTS_INVALID && tb_den > 0)
                   ? (double)raw_pts * (double)tb_num / (double)tb_den : NAN,
        .poc = (int32_t)pos,
        .position = pos,
        .layer_role = (uint8_t)role,
        .flags = DV_ID_VALID | extra_flags,
    };
    if (split)
        id.flags |= DV_ID_SPLIT_AU | DV_ID_EL_EXPECTED;
    if (raw_pts != DV_RAW_PTS_INVALID)
        id.flags |= DV_ID_PTS_VALID;
    return id;
}

/* Helper to build a valid AVDOVIMetadata blob with configurable NLQ coefficients */
struct fake_dovi_blob {
    AVDOVIMetadata meta;
    AVDOVIRpuDataHeader header;
    AVDOVIDataMapping mapping;
    AVDOVIColorMetadata color;
};

static void init_dovi_blob(struct fake_dovi_blob *b, uint8_t disable_residual,
                           uint8_t spatial_filter, enum AVDOVINLQMethod nlq_method,
                           uint8_t rpu_profile, uint8_t vdr_bits, uint16_t rpu_fmt,
                           uint8_t denom, bool neutral_nlq)
{
    memset(b, 0, sizeof(*b));
    b->meta.header_offset = offsetof(struct fake_dovi_blob, header);
    b->meta.mapping_offset = offsetof(struct fake_dovi_blob, mapping);
    b->meta.color_offset = offsetof(struct fake_dovi_blob, color);
    b->header.rpu_type = 2;
    b->header.rpu_format = rpu_fmt;
    b->header.vdr_rpu_profile = rpu_profile;
    b->header.vdr_bit_depth = vdr_bits;
    b->header.el_spatial_resampling_filter_flag = spatial_filter;
    b->header.disable_residual_flag = disable_residual;
    b->header.coef_log2_denom = denom;
    b->mapping.nlq_method_idc = nlq_method;
    if (denom <= 32) {
        uint64_t unit = UINT64_C(1) << denom;
        for (int c = 0; c < 3; c++) {
            b->mapping.nlq[c].nlq_offset = 0;
            b->mapping.nlq[c].vdr_in_max = unit;
            b->mapping.nlq[c].linear_deadzone_slope = neutral_nlq ? 0 : 12;
            b->mapping.nlq[c].linear_deadzone_threshold = 0;
        }
    }
}

/* R01: Single-track P7 POC tracker, negative POC, reset 0,2,-1->3, cross-AU 7/8, shadow vs off, overflow, CRA/estimated anchor, non-zero layer */
static void test_r01_poc_and_shadow(void)
{
    struct dv_poc_tracker bt, et;
    dv_poc_tracker_reset(&bt);
    dv_poc_tracker_reset(&et);

    /* Sequence 0, 2, -1 then closed-GOP IDR reset 0 -> must yield 3 (never 0!) */
    int64_t pos = -999;
    struct dv_poc_sample s = { .ok = true, .param_sets_ok = true };

    s.poc = 0; s.is_idr = true; s.is_irap = true;
    assert(dv_poc_tracker_push(&bt, &s, &pos) && pos == 0);
    s.poc = 2; s.is_idr = false; s.is_irap = false;
    assert(dv_poc_tracker_push(&bt, &s, &pos) && pos == 2);
    s.poc = -1;
    assert(dv_poc_tracker_push(&bt, &s, &pos) && pos == -1);
    s.poc = 0; s.is_idr = true; s.is_irap = true;
    assert(dv_poc_tracker_push(&bt, &s, &pos) && pos == 3);

    /* Negative initial POC allowed */
    dv_poc_tracker_reset(&et);
    s.poc = -4; s.is_idr = false; s.is_irap = false;
    assert(dv_poc_tracker_push(&et, &s, &pos) && pos == -4);

    /* Overflow rejected */
    struct dv_poc_tracker ot;
    dv_poc_tracker_reset(&ot);
    ot.initialized = true;
    ot.high = INT64_MAX;
    s.poc = 0; s.is_idr = true;
    assert(!dv_poc_tracker_push(&ot, &s, &pos) && ot.failed);

    /* Non-zero layer and parse failure isolate tracker */
    dv_poc_tracker_reset(&ot);
    s.poc = 1; s.is_idr = false; s.nonzero_layer = true;
    assert(!dv_poc_tracker_push(&ot, &s, &pos) && ot.failed);
    s.nonzero_layer = false;

    dv_poc_tracker_reset(&ot);
    s.ok = false; s.poc = 1;
    assert(!dv_poc_tracker_push(&ot, &s, &pos) && ot.failed);

    /* Anchor aligner: CRA & estimated rejected; joint IDR accepted */
    struct dv_poc_aligner al;
    dv_poc_aligner_reset(&al);
    assert(!dv_poc_aligner_anchor(&al, 0, false, true, 4, true, true, true, true, true));
    assert(al.anchor_kind == DV_ANCHOR_CRA && !al.locked);
    assert(!dv_poc_aligner_anchor(&al, 0, true, true, 4, true, true, false, true, false));
    assert(al.anchor_kind == DV_ANCHOR_ESTIMATED && !al.locked);
    assert(dv_poc_aligner_anchor(&al, 0, true, true, 4, true, true, true, true, false));
    assert(al.locked && al.anchor_kind == DV_ANCHOR_JOINT_IDR && al.shift == -4);
    assert(dv_poc_aligner_matches(&al, 1, 5));
    assert(!dv_poc_aligner_matches(&al, 1, 6));

    /* Constructed AU7/AU8 cross-order: BL7(pos=1)/EL7(pos=2), BL8(pos=2)/EL8(pos=1) */
    struct dv_poc_aligner a0;
    dv_poc_aligner_reset(&a0);
    assert(dv_poc_aligner_anchor(&a0, 0, true, true, 0, true, true, true, true, false));

    struct dv_frame_identity bl7 = make_id(1, 1, 1, DV_LAYER_BL, 7, 1, 1000, 1, 1000, true, DV_ID_POC_VALID);
    struct dv_frame_identity el7 = make_id(1, 1, 1, DV_LAYER_EL, 7, 2, 1000, 1, 1000, true, DV_ID_POC_VALID | DV_ID_PTS_MIRRORED);
    struct dv_frame_identity bl8 = make_id(1, 1, 1, DV_LAYER_BL, 8, 2, 2000, 1, 1000, true, DV_ID_POC_VALID);
    struct dv_frame_identity el8 = make_id(1, 1, 1, DV_LAYER_EL, 8, 1, 2000, 1, 1000, true, DV_ID_POC_VALID | DV_ID_PTS_MIRRORED);

    /* off vs shadow: identical main-chain decisions, shadow records divergence */
    struct dv_shadow_state sh;
    memset(&sh, 0, sizeof(sh));
    struct dv_pair_decision d_off = dv_pair_decide(DV_PAIR_MODE_OFF, true, &a0, &bl7, &el7, NULL);
    struct dv_pair_decision d_shd = dv_pair_decide(DV_PAIR_MODE_SHADOW, true, &a0, &bl7, &el7, &sh);
    assert(d_off.paired == d_shd.paired && d_off.key_kind == d_shd.key_kind);
    assert(d_off.paired && d_off.key_kind == DV_PAIR_KEY_SPLIT_AU);
    assert(sh.total_samples == 1 && sh.divergence_count == 1);

    /* poc mode matches BL7+EL8 and BL8+EL7 while preserving raw AUs untouched! */
    struct dv_pair_decision p78 = dv_pair_decide(DV_PAIR_MODE_POC, true, &a0, &bl7, &el8, NULL);
    assert(p78.paired && p78.key_kind == DV_PAIR_KEY_POC_ANCHORED);
    assert(p78.bl.au_id == 7 && p78.el.au_id == 8);
    assert(!dv_pair_decide(DV_PAIR_MODE_POC, true, &a0, &bl7, &el7, NULL).paired);
    struct dv_pair_decision p87 = dv_pair_decide(DV_PAIR_MODE_POC, true, &a0, &bl8, &el7, NULL);
    assert(p87.paired && p87.bl.au_id == 8 && p87.el.au_id == 7);

    /* Untrusted anchor in poc mode MUST refuse enhancement without falling back to AU */
    struct dv_poc_aligner bad_a;
    dv_poc_aligner_reset(&bad_a);
    bad_a.anchor_kind = DV_ANCHOR_ESTIMATED;
    struct dv_pair_decision ref = dv_pair_decide(DV_PAIR_MODE_POC, true, &bad_a, &bl7, &el7, NULL);
    assert(!ref.paired && ref.reason_code == DV_PAIR_REASON_ANCHOR_UNTRUSTED);

    /* HEVC NAL inspector: IDR vs CRA vs non-zero layer */
    uint8_t idr_au[] = { 0, 0, 0, 1, (19 << 1), 0x01 }; /* IDR_W_RADL, layer 0 */
    bool is_idr = false, is_irap = false, is_cra = false, nz = false;
    uint8_t nt = 0;
    assert(dv_hevc_inspect_au(idr_au, sizeof(idr_au), 0, &is_idr, &is_irap, &is_cra, &nz, &nt));
    assert(is_idr && is_irap && !is_cra && !nz && nt == 19);

    uint8_t cra_au[] = { 0, 0, 1, (21 << 1), 0x01 }; /* CRA_NUT, layer 0 */
    assert(dv_hevc_inspect_au(cra_au, sizeof(cra_au), 0, &is_idr, &is_irap, &is_cra, &nz, &nt));
    assert(!is_idr && is_irap && is_cra && !nz && nt == 21);

    uint8_t el_nz_au[] = { 0, 0, 0, 1, (1 << 1), 0x09 }; /* TRAIL_R, layer 1 */
    assert(dv_hevc_inspect_au(el_nz_au, sizeof(el_nz_au), 0, &is_idr, &is_irap, &is_cra, &nz, &nt));
    assert(nz);

    printf("PASS R01 poc/shadow/anchor/nal_inspect\n");
    g_tests_passed++;
}

/* R02: Independent dual-track real PTS (<= 1 us exact), cross-segment, missing, duplicate, mirrored, split never guesses PTS */
static void test_r02_independent_pts_and_boundaries(void)
{
    struct dv_frame_identity bl = make_id(1, 5, 1, DV_LAYER_BL, 0, 0, 1000000, 1, 1000000, false, 0);
    struct dv_frame_identity el_eq = make_id(1, 5, 1, DV_LAYER_EL, 0, 0, 1000000, 1, 1000000, false, 0);
    struct dv_frame_identity el_1us = make_id(1, 5, 1, DV_LAYER_EL, 0, 0, 1000001, 1, 1000000, false, 0);
    struct dv_frame_identity el_gt1us = make_id(1, 5, 1, DV_LAYER_EL, 0, 0, 1000002, 1, 1000000, false, 0);
    struct dv_frame_identity el_xseg = make_id(1, 9, 1, DV_LAYER_EL, 0, 0, 1000000, 1, 1000000, false, 0);
    struct dv_frame_identity el_miss = make_id(1, 5, 1, DV_LAYER_EL, 0, 0, DV_RAW_PTS_INVALID, 1, 1000000, false, 0);
    struct dv_frame_identity el_mir = make_id(1, 5, 1, DV_LAYER_EL, 0, 0, 1000000, 1, 1000000, false, DV_ID_PTS_MIRRORED);
    struct dv_frame_identity el_role = make_id(1, 5, 1, DV_LAYER_BL, 0, 0, 1000000, 1, 1000000, false, 0);

    assert(dv_pair_decide(DV_PAIR_MODE_POC, true, NULL, &bl, &el_eq, NULL).key_kind == DV_PAIR_KEY_INDEPENDENT_PTS);
    assert(dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &bl, &el_1us, NULL).paired);
    assert(!dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &bl, &el_gt1us, NULL).paired);
    assert(!dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &bl, &el_xseg, NULL).paired);
    assert(!dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &bl, &el_miss, NULL).paired);
    assert(!dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &bl, &el_mir, NULL).paired);
    assert(!dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &bl, &el_role, NULL).paired);

    /* Split stream with missing AU must NEVER guess PTS even when PTS matches identically! */
    struct dv_frame_identity sbl = make_id(1, 5, 1, DV_LAYER_BL, 0, 0, 1000000, 1, 1000000, true, 0);
    struct dv_frame_identity sel = make_id(1, 5, 1, DV_LAYER_EL, 0, 0, 1000000, 1, 1000000, true, 0);
    assert(!dv_pair_decide(DV_PAIR_MODE_OFF, false, NULL, &sbl, &sel, NULL).paired);

    printf("PASS R02 independent_pts/cross_segment/no_pts_guess\n");
    g_tests_passed++;
}

/* R03: DV-03 core fix (BL100 missing keeps EL101-108 so BL101 matches!), short tail 1-7 frames, pause freeze, deadlock drain, EOF */
static void test_r03_dv03_queue_and_budget(void)
{
    struct dv_pair_queue_ctrl q;
    dv_pair_queue_ctrl_reset(&q);

    /* BL100 missing; EL101..108 fill queue completely (8 frames). */
    struct dv_frame_identity bl[2] = {
        make_id(1, 1, 1, DV_LAYER_BL, 100, 100, 100000, 1, 1000, true, 0),
        make_id(1, 1, 1, DV_LAYER_BL, 101, 101, 101000, 1, 1000, true, 0),
    };
    struct dv_frame_identity el[8];
    for (int i = 0; i < 8; i++)
        el[i] = make_id(1, 1, 1, DV_LAYER_EL, (uint64_t)(101 + i), 101 + i,
                        101000 + i * 1000, 1, 1000, true, DV_ID_PTS_MIRRORED);

    /* First step on short BL queue (2 frames, < 8) arms timer immediately! */
    struct dv_queue_action a = dv_pair_queue_step(
        &q, DV_PAIR_MODE_OFF, false, NULL, bl, 2, el, 8,
        false, false, true, true, false, 1, true);
    assert(a.kind == DV_QACT_WAIT && a.arm_timer && q.wait_state == DV_WAIT_ARMED);

    /* Pause freezes budget: timeout signal must be ignored while frozen! */
    dv_pair_queue_ctrl_freeze(&q, true, 1000000000ULL);
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, bl, 2, el, 8,
                           false, false, true, true, true, 1, true);
    assert(a.kind == DV_QACT_WAIT && q.wait_state == DV_WAIT_ARMED);

    /* Resume and expire timer -> MUST emit BL100 WITHOUT dropping EL101! */
    dv_pair_queue_ctrl_freeze(&q, false, 2000000000ULL);
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, bl, 2, el, 8,
                           false, false, true, true, true, 1, true);
    assert(a.kind == DV_QACT_EMIT_BL && !a.drain_el && q.el_dropped_count == 0);

    /* Next step with BL101 and preserved EL101..108 MUST MATCH EL101 at index 0! */
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, &bl[1], 1, el, 8,
                           false, false, true, true, false, 1, true);
    assert(a.kind == DV_QACT_MATCH && a.el_index == 0 && a.reset_timer);
    assert(q.wait_state == DV_WAIT_READY);

    /* Anti-deadlock: 8 unorderable stale ELs + exhausted budget -> drain after 1 BL window (8 scans) */
    dv_pair_queue_ctrl_reset(&q);
    struct dv_frame_identity stale_el[8];
    for (int i = 0; i < 8; i++)
        stale_el[i] = make_id(1, 1, 1, DV_LAYER_EL, (uint64_t)(1 + i), 1 + i,
                              1000 + i * 1000, 1, 1000, true, DV_ID_PTS_MIRRORED);
    struct dv_frame_identity new_bl = make_id(1, 1, 1, DV_LAYER_BL, 500, 500, 500000, 1, 1000, true, 0);
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, &new_bl, 1, stale_el, 8,
                           false, false, true, true, false, 1, true);
    assert(a.kind == DV_QACT_WAIT && a.arm_timer);
    bool drained = false;
    for (int k = 0; k < 8; k++) {
        a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, &new_bl, 1, stale_el, 8,
                               false, false, true, true, k == 0, 1, true);
        if (a.drain_el) {
            drained = true;
            break;
        }
    }
    assert(drained && q.deadlock_drains == 1 && q.quarantine_active);

    /* EOF ordering: EL EOF lets BL advance; BL EOF drains orphaned EL once */
    dv_pair_queue_ctrl_reset(&q);
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, &new_bl, 1, NULL, 0,
                           false, true, true, false, false, 1, true);
    assert(a.kind == DV_QACT_EMIT_BL && a.reason == DV_PAIR_REASON_EL_EOF);
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, NULL, 0, stale_el, 3,
                           true, true, true, false, false, 1, true);
    assert(a.kind == DV_QACT_EOF && a.drain_el);

    /* Short tail (3 frames) wakes/arms without needing 8 BL frames */
    dv_pair_queue_ctrl_reset(&q);
    struct dv_frame_identity tail_bl[3];
    for (int i = 0; i < 3; i++)
        tail_bl[i] = make_id(1, 1, 1, DV_LAYER_BL, (uint64_t)(900 + i), 900 + i, 900000 + i, 1, 1000, true, 0);
    a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, tail_bl, 3, NULL, 0,
                           false, false, true, true, false, 1, true);
    assert(a.kind == DV_QACT_WAIT && a.arm_timer);

    printf("PASS R03 dv03_preserve_el101_short_tail_freeze_deadlock_eof\n");
    g_tests_passed++;
}

/* R04: >= 120 consecutive seeks (cache-hit & miss, superseded ops, zero stale-epoch frames or residuals) */
static void test_r04_consecutive_seeks(void)
{
    struct dv_pair_queue_ctrl q;
    uint64_t epoch = 1;
    int stale_emitted = 0;
    int stale_residual = 0;
    int cache_hits = 0, cache_misses = 0;

    for (int i = 0; i < 120; i++) {
        uint64_t old_epoch = epoch;
        epoch++; /* monotonic seek epoch */
        dv_pair_queue_ctrl_reset(&q);
        bool cache_hit = (i % 2 == 0);
        if (cache_hit) cache_hits++; else cache_misses++;

        /* Inject stale pre-seek BL & EL -> MUST be dropped, zero residual! */
        struct dv_frame_identity old_bl = make_id(old_epoch, 1, 1, DV_LAYER_BL, 10, 10, 1000, 1, 1000, true, 0);
        struct dv_frame_identity old_el = make_id(old_epoch, 1, 1, DV_LAYER_EL, 10, 10, 1000, 1, 1000, true, DV_ID_PTS_MIRRORED);
        struct dv_queue_action a = dv_pair_queue_step(
            &q, DV_PAIR_MODE_OFF, false, NULL, &old_bl, 1, &old_el, 1,
            false, false, true, true, false, epoch, true);
        if (a.kind == DV_QACT_MATCH) stale_residual++;
        if (a.kind == DV_QACT_EMIT_BL) stale_emitted++;
        assert(a.kind == DV_QACT_DROP_BL);

        /* New epoch frames pair cleanly */
        uint64_t seg = cache_hit ? 1 : (uint64_t)(i + 2);
        struct dv_frame_identity new_bl = make_id(epoch, seg, 1, DV_LAYER_BL, (uint64_t)(50 + i), 50, 5000, 1, 1000, true, DV_ID_IS_IDR);
        struct dv_frame_identity new_el = make_id(epoch, seg, 1, DV_LAYER_EL, (uint64_t)(50 + i), 50, 5000, 1, 1000, true, DV_ID_IS_IDR | DV_ID_PTS_MIRRORED);
        a = dv_pair_queue_step(&q, DV_PAIR_MODE_OFF, false, NULL, &new_bl, 1, &new_el, 1,
                               false, false, true, true, false, epoch, true);
        assert(a.kind == DV_QACT_MATCH && a.el_index == 0);
    }

    assert(stale_emitted == 0 && stale_residual == 0 && cache_hits == 60 && cache_misses == 60);
    printf("PASS R04 consecutive_seeks_120 (hits=%d misses=%d stale=0)\n", cache_hits, cache_misses);
    g_tests_passed++;
}

/* R05: EL corruption quarantines predicted frames until clean sync IDR; P8 track-declared protected */
static void test_r05_ref_quarantine_and_source_protect(void)
{
    struct dv_pair_queue_ctrl q;
    dv_pair_queue_ctrl_reset(&q);

    struct dv_frame_identity bad_el = make_id(1, 1, 1, DV_LAYER_EL, 1, 1, 1000, 1, 1000, true, DV_ID_CORRUPT);
    struct dv_frame_identity pred_el = make_id(1, 1, 1, DV_LAYER_EL, 2, 2, 2000, 1, 1000, true, 0);
    struct dv_frame_identity cra_el = make_id(1, 1, 1, DV_LAYER_EL, 3, 3, 3000, 1, 1000, true, DV_ID_IS_IRAP);
    struct dv_frame_identity idr_el = make_id(1, 1, 1, DV_LAYER_EL, 4, 4, 4000, 1, 1000, true, DV_ID_IS_IDR | DV_ID_IS_IRAP);

    assert(!dv_pair_queue_ctrl_admit_el(&q, &bad_el, 1) && q.quarantine_active);
    assert(!dv_pair_queue_ctrl_admit_el(&q, &pred_el, 1) && q.quarantine_active);
    assert(!dv_pair_queue_ctrl_admit_el(&q, &cra_el, 1) && q.quarantine_active); /* CRA alone cannot lift */
    assert(dv_pair_queue_ctrl_admit_el(&q, &idr_el, 1) && !q.quarantine_active); /* clean sync IDR lifts */

    /* Source classification: P8 with only track declaration (no frame meta yet) MUST block HDR210 prefilter */
    struct dv_source_input p8_decl = { .track_dovi = true, .dv_profile = 8, .is_hdr10_signaled = true };
    struct dv_source_classification c = dv_source_classify(&p8_decl);
    assert(c.kind == DV_SOURCE_DV_P8_1 && !c.allow_hdr210_prefilter);

    struct dv_source_input hdr10 = { .is_hdr10_signaled = true };
    c = dv_source_classify(&hdr10);
    assert(c.kind == DV_SOURCE_HDR10 && c.allow_hdr210_prefilter);

    struct dv_source_input conflict = { .dovi_split_au = true, .dovi_layered = true, .dv_profile = 7 };
    c = dv_source_classify(&conflict);
    assert(c.conflict && !c.allow_hdr210_prefilter);

    printf("PASS R05 ref_quarantine_and_source_protection\n");
    g_tests_passed++;
}

/* R06: RPU ownership (BL/EL/conflict), MEL retains refs, 3-channel NLQ MEL/FEL/disabled/unknown, CRC states */
static void test_r06_rpu_and_nlq(void)
{
    struct fake_dovi_blob mel_blob, fel_blob, dis_blob, unk_blob;
    init_dovi_blob(&mel_blob, 0, 1, AV_DOVI_NLQ_LINEAR_DZ, 1, 12, 0, 16, true);
    init_dovi_blob(&fel_blob, 0, 1, AV_DOVI_NLQ_LINEAR_DZ, 1, 12, 0, 16, false);
    init_dovi_blob(&dis_blob, 1, 0, AV_DOVI_NLQ_NONE, 1, 12, 0, 16, true);
    init_dovi_blob(&unk_blob, 0, 1, AV_DOVI_NLQ_LINEAR_DZ, 1, 10, 0, 16, false); /* vdr_bit_depth != 12 -> UNKNOWN */

    struct dv_rpu_layer_input none = { 0 };
    struct dv_rpu_layer_input el_mel = {
        .raw_rpu_present = true, .raw_rpu_size = 64,
        .parsed_meta = &mel_blob, .parsed_meta_size = sizeof(mel_blob),
        .frame_healthy = true, .crc_checked = true, .crc_failed = false,
    };
    struct dv_rpu_evidence r = dv_metadata_resolve(&none, &el_mel, true, true);
    assert(r.valid && r.origin == DV_RPU_NEW && r.crc_status == DV_CRC_PASS);
    assert(r.el_type == DV_EL_MEL && r.source_layer == DV_LAYER_EL && r.mel_retain_metadata_refs);

    /* Reused RPU (no raw buffer in this frame) */
    struct dv_rpu_layer_input bl_fel_reused = {
        .raw_rpu_present = false,
        .parsed_meta = &fel_blob, .parsed_meta_size = sizeof(fel_blob),
        .frame_healthy = true,
    };
    r = dv_metadata_resolve(&bl_fel_reused, &none, false, false);
    assert(r.valid && r.origin == DV_RPU_REUSED && r.el_type == DV_EL_FEL && r.crc_status == DV_CRC_UNCHECKED);

    /* Conflict between BL and EL stops enhancement */
    r = dv_metadata_resolve(&bl_fel_reused, &el_mel, true, false);
    assert(r.conflict && !r.valid);

    /* Disabled & unknown NLQ */
    struct dv_rpu_layer_input bl_dis = { .parsed_meta = &dis_blob, .parsed_meta_size = sizeof(dis_blob), .frame_healthy = true };
    assert(dv_metadata_resolve(&bl_dis, &none, false, false).el_type == DV_EL_DISABLED);

    struct dv_rpu_layer_input bl_unk = { .parsed_meta = &unk_blob, .parsed_meta_size = sizeof(unk_blob), .frame_healthy = true };
    assert(dv_metadata_resolve(&bl_unk, &none, false, false).el_type == DV_EL_UNKNOWN);

    /* CRC warn blocks FEL residual; strict reject marks parse_failed */
    struct dv_rpu_layer_input bl_crc_warn = {
        .raw_rpu_present = true, .raw_rpu_size = 32,
        .parsed_meta = &fel_blob, .parsed_meta_size = sizeof(fel_blob),
        .frame_healthy = true, .crc_checked = true, .crc_failed = true, .crc_strict_exploded = false,
    };
    r = dv_metadata_resolve(&bl_crc_warn, &none, false, false);
    assert(!r.valid && r.crc_status == DV_CRC_WARN);

    struct dv_rpu_layer_input bl_crc_fail = {
        .parse_failed = true, .crc_checked = true, .crc_failed = true, .crc_strict_exploded = true,
    };
    r = dv_metadata_resolve(&bl_crc_fail, &none, false, false);
    assert(!r.valid && r.origin == DV_RPU_PARSE_FAILED && r.crc_status == DV_CRC_REJECTED);

    /* Receipt reports unknown when backend receipt missing */
    struct dv_frame_evidence ev = { .rpu = r };
    struct dv_frame_receipt rec = dv_record_receipt(1, 2, 3, &ev, false, false, false, 0, "test");
    assert(!rec.residual_applied_known && !rec.residual_applied);

    printf("PASS R06 rpu_ownership_mel_retain_nlq_crc_receipt\n");
    g_tests_passed++;
}

int main(void)
{
    test_r01_poc_and_shadow();
    test_r02_independent_pts_and_boundaries();
    test_r03_dv03_queue_and_budget();
    test_r04_consecutive_seeks();
    test_r05_ref_quarantine_and_source_protect();
    test_r06_rpu_and_nlq();
    printf("ALL P4AB DV CORE TESTS PASSED: %d/6\n", g_tests_passed);
    return 0;
}
