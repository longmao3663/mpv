/*
 * DV Core source classification & pre-filter protection.
 * Prevents premature irreversible HDR210 filtering during probe or P8 track-only declarations.
 */
#include "identity.h"

struct dv_source_classification dv_source_classify(const struct dv_source_input *in)
{
    struct dv_source_classification out = {
        .kind = DV_SOURCE_UNKNOWN,
        .allow_hdr210_prefilter = false,
        .reason = "unknown_source",
    };
    if (!in)
        return out;

    out.track_declared_dovi = in->track_dovi || in->dovi_split_au || in->dovi_layered;
    out.frame_has_dovi = in->frame_has_rpu || in->frame_has_parsed_meta;
    out.dual_layer_expected = in->dv_el_present || in->dovi_split_au ||
                              in->dovi_layered || in->has_el_sibling;

    if (in->track_conflict) {
        out.kind = DV_SOURCE_CONFLICT;
        out.conflict = true;
        out.allow_hdr210_prefilter = false;
        out.reason = "track_declaration_conflict";
        return out;
    }

    if (in->track_dovi || out.frame_has_dovi || out.dual_layer_expected) {
        /* Profile 7: single-track split or dual-track independent */
        if (in->dv_profile == 7 || out.dual_layer_expected) {
            if (in->dovi_split_au && in->dovi_layered) {
                out.kind = DV_SOURCE_CONFLICT;
                out.conflict = true;
                out.allow_hdr210_prefilter = false;
                out.reason = "conflicting_split_and_layered_flags";
                return out;
            }
            out.kind = in->dovi_layered ? DV_SOURCE_DV_P7_DUAL : DV_SOURCE_DV_P7_SINGLE;
            out.allow_hdr210_prefilter = false;
            out.reason = "protect_p7_dual_layer";
            return out;
        }
        /* Profile 8: protect even when only track-declared and current frame lacks metadata! */
        if (in->dv_profile == 8) {
            out.kind = in->is_hlg_signaled ? DV_SOURCE_DV_P8_4 : DV_SOURCE_DV_P8_1;
            out.allow_hdr210_prefilter = false;
            out.reason = out.frame_has_dovi ? "protect_p8_frame" : "protect_p8_track_declared";
            return out;
        }
        /* Profile 5: single-layer IPT-PQ-C2; HDR210 native path decides later explicitly */
        if (in->dv_profile == 5) {
            out.kind = DV_SOURCE_DV_P5;
            out.allow_hdr210_prefilter = true;
            out.reason = "dv_p5_single_layer";
            return out;
        }
        /* Unresolved DV declaration during probe: protect source frame conservatively */
        out.kind = DV_SOURCE_UNKNOWN;
        out.allow_hdr210_prefilter = false;
        out.reason = "protect_unresolved_dovi";
        return out;
    }

    if (in->is_hdr10_signaled) {
        out.kind = DV_SOURCE_HDR10;
        out.allow_hdr210_prefilter = true;
        out.reason = "hdr10_plain";
        return out;
    }

    out.kind = DV_SOURCE_SDR;
    out.allow_hdr210_prefilter = false;
    out.reason = "sdr_plain";
    return out;
}
