/*
 * DV Core HEVC POC coordinate tracker, joint-IDR anchor aligner, and AU NAL inspector.
 * Uses checked 64-bit signed arithmetic throughout; never double-unwraps POC LSBs.
 */
#include "identity.h"

#include <limits.h>

/* HEVC NAL unit types (ITU-T H.265 Table 7-1) */
#define HEVC_NAL_RASL_R     9
#define HEVC_NAL_BLA_W_LP   16
#define HEVC_NAL_IDR_W_RADL 19
#define HEVC_NAL_IDR_N_LP   20
#define HEVC_NAL_CRA_NUT    21
#define HEVC_NAL_RSV_IRAP23 23

void dv_poc_tracker_reset(struct dv_poc_tracker *t)
{
    if (!t)
        return;
    t->off = 0;
    t->high = 0;
    t->count = 0;
    t->initialized = false;
    t->failed = false;
}

bool dv_poc_tracker_push(struct dv_poc_tracker *t, const struct dv_poc_sample *s,
                         int64_t *out_pos)
{
    if (out_pos)
        *out_pos = 0;
    if (!t || !s || t->failed)
        return false;
    if (!s->ok || s->nonzero_layer || s->poc == DV_POC_INVALID || !s->param_sets_ok) {
        t->failed = true;
        return false;
    }

    int64_t next_off = t->off;
    /* Advance offset strictly on closed-sequence IDR reset to POC 0 after prior samples. */
    if (t->initialized && s->is_idr && s->poc == 0) {
        if (__builtin_add_overflow(t->high, 1, &next_off)) {
            t->failed = true;
            return false;
        }
    }

    int64_t pos = 0;
    if (__builtin_add_overflow(next_off, (int64_t)s->poc, &pos)) {
        t->failed = true;
        return false;
    }

    t->off = next_off;
    if (!t->initialized) {
        t->high = pos; /* first sample may be negative */
        t->initialized = true;
    } else if (pos > t->high) {
        t->high = pos;
    }
    t->count++;
    if (out_pos)
        *out_pos = pos;
    return true;
}

void dv_poc_aligner_reset(struct dv_poc_aligner *a)
{
    if (!a)
        return;
    a->locked = false;
    a->anchor_kind = DV_ANCHOR_NONE;
    a->shift = 0;
    a->failed = false;
}

bool dv_poc_aligner_anchor(struct dv_poc_aligner *a,
                           int64_t bl_pos, bool bl_idr, bool bl_params_ok,
                           int64_t el_pos, bool el_idr, bool el_params_ok,
                           bool same_source_au, bool no_packet_loss,
                           bool is_cra_only)
{
    if (!a || a->failed)
        return false;

    /* CRA / ordinary IRAP are diagnostic only and must never grant residual eligibility. */
    if (is_cra_only) {
        a->locked = false;
        a->anchor_kind = DV_ANCHOR_CRA;
        return false;
    }

    if (!same_source_au || !no_packet_loss || !bl_idr || !el_idr ||
        !bl_params_ok || !el_params_ok) {
        if (!a->locked)
            a->anchor_kind = DV_ANCHOR_ESTIMATED;
        return false;
    }

    int64_t shift = 0;
    if (__builtin_sub_overflow(bl_pos, el_pos, &shift)) {
        a->locked = false;
        a->failed = true;
        a->anchor_kind = DV_ANCHOR_NONE;
        return false;
    }

    if (a->locked && a->anchor_kind == DV_ANCHOR_JOINT_IDR && a->shift != shift) {
        /* Contradictory joint anchor invalidates the interval immediately. */
        a->locked = false;
        a->failed = true;
        a->anchor_kind = DV_ANCHOR_NONE;
        return false;
    }

    a->locked = true;
    a->anchor_kind = DV_ANCHOR_JOINT_IDR;
    a->shift = shift;
    a->anchor_rev++;
    return true;
}

bool dv_poc_aligner_matches(const struct dv_poc_aligner *a,
                            int64_t bl_pos, int64_t el_pos)
{
    if (!a || a->failed || !a->locked || a->anchor_kind != DV_ANCHOR_JOINT_IDR)
        return false;
    int64_t expected_bl = 0;
    if (__builtin_add_overflow(el_pos, a->shift, &expected_bl))
        return false;
    return bl_pos == expected_bl;
}

static bool inspect_one_nal(uint8_t b0, uint8_t b1,
                            bool *is_idr, bool *is_irap,
                            bool *is_cra, bool *nonzero_layer,
                            uint8_t *nal_type)
{
    /* HEVC NAL header: forbidden(1) | type(6) | layer_id(6) | tid+1(3) */
    if (b0 & 0x80)
        return false;
    uint8_t type = (uint8_t)((b0 >> 1) & 0x3F);
    uint8_t layer_id = (uint8_t)(((b0 & 0x01) << 5) | ((b1 >> 3) & 0x1F));
    bool is_vcl = (type <= HEVC_NAL_RASL_R) ||
                  (type >= HEVC_NAL_BLA_W_LP && type <= HEVC_NAL_RSV_IRAP23);
    if (!is_vcl)
        return false;

    if (layer_id > 0)
        *nonzero_layer = true;
    if (type == HEVC_NAL_IDR_W_RADL || type == HEVC_NAL_IDR_N_LP) {
        *is_idr = true;
        *is_irap = true;
    } else if (type == HEVC_NAL_CRA_NUT) {
        *is_cra = true;
        *is_irap = true;
    } else if (type >= HEVC_NAL_BLA_W_LP && type <= HEVC_NAL_RSV_IRAP23) {
        *is_irap = true;
    }
    if (*nal_type == 0)
        *nal_type = type;
    return true;
}

bool dv_hevc_inspect_au(const uint8_t *data, size_t size, int nal_length_size,
                        bool *out_is_idr, bool *out_is_irap,
                        bool *out_is_cra, bool *out_nonzero_layer,
                        uint8_t *out_nal_type)
{
    bool is_idr = false, is_irap = false, is_cra = false, nonzero_layer = false;
    uint8_t nal_type = 0;
    bool found_vcl = false;

    if (!data || size < 2)
        return false;

    if (nal_length_size > 0 && nal_length_size <= 4) {
        size_t pos = 0;
        while (pos + (size_t)nal_length_size <= size) {
            uint32_t len = 0;
            for (int k = 0; k < nal_length_size; k++)
                len = (len << 8) | data[pos + (size_t)k];
            pos += (size_t)nal_length_size;
            if (len == 0 || pos + len > size)
                break;
            if (len >= 2)
                found_vcl |= inspect_one_nal(data[pos], data[pos + 1],
                                             &is_idr, &is_irap, &is_cra,
                                             &nonzero_layer, &nal_type);
            pos += len;
        }
    } else {
        /* Annex B start-code scan */
        size_t i = 0;
        while (i + 4 < size) {
            size_t sc = 0;
            if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
                sc = 3;
            else if (i + 5 < size && data[i] == 0 && data[i + 1] == 0 &&
                     data[i + 2] == 0 && data[i + 3] == 1)
                sc = 4;
            if (!sc) {
                i++;
                continue;
            }
            size_t hdr = i + sc;
            if (hdr + 2 <= size)
                found_vcl |= inspect_one_nal(data[hdr], data[hdr + 1],
                                             &is_idr, &is_irap, &is_cra,
                                             &nonzero_layer, &nal_type);
            i = hdr + 1;
        }
    }

    if (out_is_idr) *out_is_idr = is_idr;
    if (out_is_irap) *out_is_irap = is_irap;
    if (out_is_cra) *out_is_cra = is_cra && !is_idr;
    if (out_nonzero_layer) *out_nonzero_layer = nonzero_layer;
    if (out_nal_type) *out_nal_type = nal_type;
    return found_vcl;
}
