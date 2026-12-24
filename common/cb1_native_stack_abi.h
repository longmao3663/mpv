/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <libavcodec/avcodec.h>
#include <libavutil/dovi_meta.h>
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/colorspace.h>
#include <hdr210_gpu_common.h>

/* This internal consumer is explicitly built against the modified ABI.
 * Windows direct DLL imports bind to each provider's actual exported
 * marker; missing markers fail to load rather than consuming stock structs.
 * Keep configuration probe and early runtime guard on the same function.
 * A validated native stack is not CB1 rendering or TV-led output support.
 */
static inline bool mp_cb1_native_stack_abi_supported(void)
{
    const uint64_t av_expected = av_dovi_cb1_metadata_abi_expected();
    const uint64_t hdr210_expected =
        ((uint64_t)sizeof(struct pl_render_params) << 32) |
        ((uint64_t)sizeof(struct pl_dovi_metadata) << 16) |
        sizeof(struct pl_color_map_params);
    return av_expected &&
           av_dovi_cb1_metadata_abi() == av_expected &&
           avcodec_dovi_cb1_metadata_abi() == av_expected &&
           pl_cb1_curve_abi() == PL_CB1_CURVE_ABI &&
           pl_cb1_processing_abi() == PL_CB1_PROCESSING_ABI &&
           pl_cb1_chroma_filter_abi() == PL_CB1_CHROMA_FILTER_API &&
           pl_cb1_expert_tone_abi() == PL_CB1_EXPERT_TONE_ABI &&
           pl_cb1_dovi_reference_abi() == PL_CB1_DOVI_REFERENCE_ABI &&
           pl_cb1_fel_filter_abi() == PL_CB1_FEL_FILTER_API &&
           hdr210_gpu_cb1_libplacebo_abi() == hdr210_expected;
}
