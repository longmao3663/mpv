/*
 * DV Core frame receipt builder and diagnostic enum string helpers.
 */
#include "identity.h"

struct dv_frame_receipt dv_record_receipt(uint64_t picture_id,
                                          uint64_t timeline_epoch,
                                          uint64_t output_epoch,
                                          const struct dv_frame_evidence *ev,
                                          bool residual_submitted,
                                          bool backend_receipt_valid,
                                          bool backend_residual_applied,
                                          uint32_t reject_reason,
                                          const char *degrade_reason)
{
    struct dv_frame_receipt r = {
        .picture_id = picture_id,
        .timeline_epoch = timeline_epoch,
        .output_epoch = output_epoch,
        .residual_submitted = residual_submitted,
        .residual_applied_known = backend_receipt_valid,
        .residual_applied = backend_receipt_valid ? backend_residual_applied : false,
        .reject_reason = reject_reason,
        .degrade_reason = degrade_reason ? degrade_reason : "",
        .el_type = DV_EL_UNKNOWN,
        .rpu_origin = DV_RPU_MISSING,
    };
    if (ev) {
        r.paired = ev->pair.paired;
        r.rpu_valid = ev->rpu.valid && !ev->rpu.conflict;
        r.el_type = ev->rpu.el_type;
        r.rpu_origin = ev->rpu.origin;
        if (!r.reject_reason && ev->pair.reason_code != DV_PAIR_REASON_NONE && !ev->pair.paired)
            r.reject_reason = ev->pair.reason_code;
    }
    return r;
}

const char *dv_source_kind_name(enum dv_source_kind k)
{
    switch (k) {
    case DV_SOURCE_SDR: return "sdr";
    case DV_SOURCE_HDR10: return "hdr10";
    case DV_SOURCE_DV_P5: return "dv_p5";
    case DV_SOURCE_DV_P7_SINGLE: return "dv_p7_single";
    case DV_SOURCE_DV_P7_DUAL: return "dv_p7_dual";
    case DV_SOURCE_DV_P8_1: return "dv_p8_1";
    case DV_SOURCE_DV_P8_4: return "dv_p8_4";
    case DV_SOURCE_CONFLICT: return "conflict";
    default: return "unknown";
    }
}

const char *dv_rpu_origin_name(enum dv_rpu_origin o)
{
    switch (o) {
    case DV_RPU_NEW: return "new_rpu";
    case DV_RPU_REUSED: return "reused_rpu";
    case DV_RPU_PARSE_FAILED: return "parse_failed";
    default: return "missing";
    }
}

const char *dv_rpu_crc_name(enum dv_rpu_crc_status s)
{
    switch (s) {
    case DV_CRC_PASS: return "pass";
    case DV_CRC_WARN: return "warn";
    case DV_CRC_REJECTED: return "rejected";
    default: return "unchecked";
    }
}

const char *dv_el_type_name(enum dv_el_type t)
{
    switch (t) {
    case DV_EL_DISABLED: return "disabled";
    case DV_EL_MEL: return "MEL";
    case DV_EL_FEL: return "FEL";
    default: return "unknown";
    }
}

const char *dv_pair_mode_name(enum dv_pair_mode m)
{
    switch (m) {
    case DV_PAIR_MODE_SHADOW: return "shadow";
    case DV_PAIR_MODE_POC: return "poc";
    default: return "off";
    }
}

const char *dv_pair_reason_name(enum dv_pair_reason r)
{
    switch (r) {
    case DV_PAIR_REASON_NONE: return "none";
    case DV_PAIR_REASON_MATCHED_SPLIT_AU: return "matched_split_au";
    case DV_PAIR_REASON_MATCHED_PTS: return "matched_pts";
    case DV_PAIR_REASON_MATCHED_POC: return "matched_poc";
    case DV_PAIR_REASON_NO_EL_EXPECTED: return "no_el_expected";
    case DV_PAIR_REASON_EL_EOF: return "el_eof";
    case DV_PAIR_REASON_EL_TIMEOUT: return "el_timeout";
    case DV_PAIR_REASON_EL_MISSING: return "el_missing";
    case DV_PAIR_REASON_BL_CORRUPT: return "bl_corrupt";
    case DV_PAIR_REASON_EL_CORRUPT: return "el_corrupt";
    case DV_PAIR_REASON_DOMAIN_MISMATCH: return "domain_mismatch";
    case DV_PAIR_REASON_AMBIGUOUS_DUPLICATE: return "ambiguous_duplicate";
    case DV_PAIR_REASON_ANCHOR_UNTRUSTED: return "anchor_untrusted";
    case DV_PAIR_REASON_POC_OVERFLOW: return "poc_overflow";
    case DV_PAIR_REASON_POC_BACKWARD: return "poc_backward";
    case DV_PAIR_REASON_REF_QUARANTINED: return "ref_quarantined";
    case DV_PAIR_REASON_DEADLOCK_DRAIN: return "deadlock_drain";
    case DV_PAIR_REASON_RPU_CONFLICT: return "rpu_conflict";
    case DV_PAIR_REASON_KEY_MISSING: return "key_missing";
    case DV_PAIR_REASON_PTS_MIRRORED: return "pts_mirrored";
    case DV_PAIR_REASON_NONZERO_LAYER: return "nonzero_layer";
    case DV_PAIR_REASON_POLICY_DISABLED: return "policy_disabled";
    default: return "unknown";
    }
}
