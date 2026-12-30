/*
 * DV Core RPU origin, CRC status, ownership conflict check, and 3-channel NLQ MEL/FEL classifier.
 * Matches FFmpeg AVDOVIMetadata layout safely via explicit offset/bounds validation.
 */
#include "identity.h"

#include <string.h>

#ifdef DV_CORE_STANDALONE
/* Minimal ABI-compatible mirror of FFmpeg libavutil/dovi_meta.h for pure C11 unit tests.
 * In mpv builds we always include the real <libavutil/dovi_meta.h>. */
#include <libavutil/dovi_meta.h>
#else
#include <libavutil/dovi_meta.h>
#endif

static bool validate_and_extract_nlq(const void *buf, size_t size,
                                     bool *out_residual_known,
                                     bool *out_residual_enabled,
                                     enum dv_el_type *out_el_type)
{
    *out_residual_known = false;
    *out_residual_enabled = false;
    *out_el_type = DV_EL_UNKNOWN;

    if (!buf)
        return false;

    const size_t prefix_size = offsetof(AVDOVIMetadata, color_offset) + sizeof(size_t);
    if (size < prefix_size)
        return false;

    AVDOVIMetadata meta = {0};
    memcpy(&meta, buf, prefix_size);

    const size_t header_size = offsetof(AVDOVIRpuDataHeader, disable_residual_flag) +
                               sizeof(uint8_t);
    const size_t map_size = offsetof(AVDOVIDataMapping, nlq_method_idc) +
                            sizeof(enum AVDOVINLQMethod);

    if (meta.header_offset < prefix_size || meta.header_offset > size ||
        size - meta.header_offset < header_size ||
        meta.mapping_offset < meta.header_offset + header_size ||
        meta.mapping_offset > size ||
        size - meta.mapping_offset < map_size ||
        meta.color_offset < meta.mapping_offset + map_size ||
        meta.color_offset >= size)
        return false;

    const uint8_t *bytes = (const uint8_t *)buf;
    AVDOVIRpuDataHeader header = {0};
    enum AVDOVINLQMethod nlq = AV_DOVI_NLQ_NONE;
    memcpy(&header, bytes + meta.header_offset, header_size);
    memcpy(&nlq, bytes + meta.mapping_offset + offsetof(AVDOVIDataMapping, nlq_method_idc),
           sizeof(nlq));

    if (header.rpu_type != 2)
        return false;

    if (header.disable_residual_flag == 1 && nlq == AV_DOVI_NLQ_NONE) {
        *out_residual_known = true;
        *out_residual_enabled = false;
        *out_el_type = DV_EL_DISABLED;
        return true;
    }

    if (header.disable_residual_flag == 0 &&
        header.el_spatial_resampling_filter_flag == 1 &&
        nlq == AV_DOVI_NLQ_LINEAR_DZ) {
        *out_residual_known = true;
        *out_residual_enabled = true;

        const size_t coeff_offset = offsetof(AVDOVIDataMapping, nlq);
        AVDOVINLQParams coeff[3];
        if (header.vdr_rpu_profile == 1 &&
            header.vdr_bit_depth == 12 &&
            !(header.rpu_format & 0x700) &&
            header.coef_log2_denom >= 13 &&
            header.coef_log2_denom <= 32 &&
            meta.color_offset - meta.mapping_offset >= coeff_offset + sizeof(coeff)) {
            memcpy(coeff, bytes + meta.mapping_offset + coeff_offset, sizeof(coeff));
            const uint64_t unit = UINT64_C(1) << header.coef_log2_denom;
            bool neutral = true;
            for (int c = 0; c < 3; c++) {
                if (coeff[c].nlq_offset ||
                    coeff[c].vdr_in_max != unit ||
                    coeff[c].linear_deadzone_slope ||
                    coeff[c].linear_deadzone_threshold) {
                    neutral = false;
                    break;
                }
            }
            *out_el_type = neutral ? DV_EL_MEL : DV_EL_FEL;
        } else {
            /* Prerequisites not satisfied: honestly report UNKNOWN, never mislabel as FEL. */
            *out_el_type = DV_EL_UNKNOWN;
        }
        return true;
    }

    return true;
}

static enum dv_rpu_crc_status resolve_crc_status(const struct dv_rpu_layer_input *in)
{
    if (!in || !in->crc_checked)
        return DV_CRC_UNCHECKED;
    if (!in->crc_failed)
        return DV_CRC_PASS;
    return in->crc_strict_exploded ? DV_CRC_REJECTED : DV_CRC_WARN;
}

static bool metadata_semantically_equal(const void *a, size_t asz,
                                        const void *b, size_t bsz)
{
    if (!a || !b || asz != bsz)
        return false;
    return memcmp(a, b, asz) == 0;
}

struct dv_rpu_evidence dv_metadata_resolve(const struct dv_rpu_layer_input *bl,
                                           const struct dv_rpu_layer_input *el,
                                           bool el_associated_same_domain,
                                           bool el_pixels_to_be_dropped)
{
    struct dv_rpu_evidence out = {
        .origin = DV_RPU_MISSING,
        .crc_status = DV_CRC_UNCHECKED,
        .el_type = DV_EL_UNKNOWN,
        .source_layer = DV_LAYER_UNKNOWN,
        .reason = "rpu_missing",
    };

    const bool bl_has_meta = bl && bl->parsed_meta && bl->parsed_meta_size > 0 &&
                             !bl->parse_failed && bl->frame_healthy;
    const bool el_has_meta = el && el_associated_same_domain && el->parsed_meta &&
                             el->parsed_meta_size > 0 && !el->parse_failed &&
                             el->frame_healthy;

    if (bl && (bl->parse_failed || bl->crc_strict_exploded)) {
        out.origin = DV_RPU_PARSE_FAILED;
        out.crc_status = resolve_crc_status(bl);
        out.source_layer = DV_LAYER_BL;
        out.reason = "bl_rpu_parse_failed";
        return out;
    }

    if (el && el_associated_same_domain && (el->parse_failed || el->crc_strict_exploded)) {
        /* If BL itself has valid metadata, do not discard BL; only deny EL inheritance/conflict. */
        if (!bl_has_meta) {
            out.origin = DV_RPU_PARSE_FAILED;
            out.crc_status = resolve_crc_status(el);
            out.source_layer = DV_LAYER_EL;
            out.reason = "el_rpu_parse_failed";
            return out;
        }
    }

    if (bl_has_meta && el_has_meta) {
        if (!metadata_semantically_equal(bl->parsed_meta, bl->parsed_meta_size,
                                         el->parsed_meta, el->parsed_meta_size)) {
            out.origin = DV_RPU_MISSING;
            out.crc_status = resolve_crc_status(bl);
            out.source_layer = DV_LAYER_UNKNOWN;
            out.conflict = true;
            out.valid = false;
            out.reason = "bl_el_rpu_conflict";
            return out;
        }
    }

    const struct dv_rpu_layer_input *chosen = NULL;
    if (bl_has_meta) {
        chosen = bl;
        out.source_layer = DV_LAYER_BL;
    } else if (el_has_meta) {
        chosen = el;
        out.source_layer = DV_LAYER_EL;
    } else {
        return out;
    }

    bool residual_known = false;
    bool residual_enabled = false;
    enum dv_el_type el_type = DV_EL_UNKNOWN;
    if (!validate_and_extract_nlq(chosen->parsed_meta, chosen->parsed_meta_size,
                                  &residual_known, &residual_enabled, &el_type)) {
        out.origin = DV_RPU_PARSE_FAILED;
        out.crc_status = resolve_crc_status(chosen);
        out.reason = "rpu_layout_or_header_invalid";
        return out;
    }

    out.crc_status = resolve_crc_status(chosen);
    out.origin = chosen->raw_rpu_present ? DV_RPU_NEW : DV_RPU_REUSED;
    out.el_type = el_type;
    out.residual_signaled = residual_known && residual_enabled;
    out.raw_rpu_size = chosen->raw_rpu_present ? chosen->raw_rpu_size : 0;
    out.parsed_meta_size = chosen->parsed_meta_size;

    /* Warned CRC cannot grant trusted FEL residual qualification. */
    out.valid = (out.crc_status != DV_CRC_REJECTED);
    if (out.crc_status == DV_CRC_WARN && el_type == DV_EL_FEL) {
        out.valid = false;
        out.reason = "rpu_crc_warn_blocks_fel";
        return out;
    }

    if (el_type == DV_EL_MEL && out.source_layer == DV_LAYER_EL && el_pixels_to_be_dropped)
        out.mel_retain_metadata_refs = true;

    out.reason = out.origin == DV_RPU_NEW ? "rpu_new_valid" : "rpu_reused_valid";
    return out;
}
