/*
 * Worker pure-video TV-led offscreen backend implementation (P5A / P5-01 / R09).
 *
 * Mirrors video/out/d3d11/tvled_carrier.hlsl pack_reconstructed() exactly in
 * portable C11 so Linux CPU reference tests and Windows D3D11 share one contract.
 * ZERO real OS display mode switching calls.
 */

#include "video/out/d3d11/tvled_worker_backend.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static void set_err(struct yu_tvled_backend *b, uint32_t code, const char *msg)
{
    if (!b)
        return;
    b->last_error_code = code;
    snprintf(b->last_error, sizeof(b->last_error), "%s", msg ? msg : "");
}

void yu_tvled_backend_init(struct yu_tvled_backend *b,
                           uint64_t output_epoch,
                           uint64_t swapchain_id)
{
    if (!b)
        return;
    memset(b, 0, sizeof(*b));
    b->output_epoch = output_epoch;
    b->swapchain_id = swapchain_id;
    b->pure_video_only = true;
    b->allow_source_domain_overlay = false;
    b->post_pack_draw_forbidden = true;
}

void yu_tvled_backend_enable_p6_overlay(struct yu_tvled_backend *b, bool enable)
{
    if (!b)
        return;
    b->allow_source_domain_overlay = enable;
    b->pure_video_only = !enable;
    b->post_pack_draw_forbidden = true;
}

bool yu_tvled_carrier_allow_post_pack_draw(struct yu_tvled_backend *b,
                                           const struct yu_tvled_carrier_surface *carrier,
                                           const char *op_name)
{
    (void)op_name;
    if (b && b->post_pack_draw_forbidden && carrier && carrier->packed) {
        b->post_pack_draw_rejected++;
        set_err(b, 30, "post_pack_draw_forbidden_on_carrier");
        return false;
    }
    return false; /* Carrier surface is never a general-purpose draw target. */
}

void yu_tvled_backend_rebind_epoch(struct yu_tvled_backend *b,
                                   uint64_t new_output_epoch,
                                   uint64_t new_swapchain_id)
{
    if (!b)
        return;
    b->output_epoch = new_output_epoch;
    b->swapchain_id = new_swapchain_id;
    b->last_error_code = 0;
    b->last_error[0] = '\0';
}

bool yu_tvled_format_supported(enum yu_tvled_surface_format fmt)
{
    return fmt == YU_TVLED_FMT_D3D11_P010 ||
           fmt == YU_TVLED_FMT_CPU_P010 ||
           fmt == YU_TVLED_FMT_YUV420P10LE;
}

static uint32_t popcount12(uint32_t x)
{
    uint32_t v = x & 0xFFFu;
    uint32_t c = 0;
    while (v) {
        c += v & 1u;
        v >>= 1;
    }
    return c;
}

bool yu_tvled_prepare_source(struct yu_tvled_backend *b,
                             const struct yu_tvled_paired_input *in,
                             struct yu_tvled_source_frame *out_src,
                             float *scratch_rgba32f,
                             size_t scratch_floats)
{
    if (!b || !in || !out_src)
        return false;
    memset(out_src, 0, sizeof(*out_src));

    if (!yu_tvled_format_supported(in->format)) {
        set_err(b, 1, "unsupported_surface_format");
        return false;
    }
    if (in->width == 0 || in->height == 0 || (in->width & 1u)) {
        set_err(b, 2, "invalid_or_odd_dimensions");
        return false;
    }
    if (in->bl_width != in->width || in->bl_height != in->height) {
        set_err(b, 3, "mismatched_source_dimensions");
        return false;
    }
    if (in->output_epoch != b->output_epoch) {
        set_err(b, 4, "stale_output_epoch");
        return false;
    }
    if (!in->paired_verified || !in->rpu_valid) {
        set_err(b, 5, "unpaired_or_invalid_rpu");
        return false;
    }

    size_t needed = (size_t)in->width * (size_t)in->height * 4u;
    if (in->rgba32f_override) {
        if (in->rgba32f_floats < needed) {
            set_err(b, 6, "insufficient_source_buffer");
            return false;
        }
        out_src->rgba32f_ro = in->rgba32f_override;
        out_src->rgba32f_floats = needed;
    } else {
        if (!scratch_rgba32f || scratch_floats < needed) {
            set_err(b, 6, "insufficient_scratch_buffer");
            return false;
        }
        /* Deterministic read-only source-domain stand-in when CB1 D3D11 is off. */
        for (size_t i = 0; i < needed; i += 4) {
            scratch_rgba32f[i + 0] = 0.5f;
            scratch_rgba32f[i + 1] = 0.5f;
            scratch_rgba32f[i + 2] = 0.5f;
            scratch_rgba32f[i + 3] = 1.0f;
        }
        out_src->rgba32f_ro = scratch_rgba32f;
        out_src->rgba32f_floats = needed;
    }

    snprintf(out_src->key.session_id, sizeof(out_src->key.session_id),
             "%s", in->session_id);
    out_src->key.timeline_epoch = in->timeline_epoch;
    out_src->key.output_epoch = in->output_epoch;
    out_src->key.picture_id = in->picture_id;
    out_src->key.swapchain_id = in->swapchain_id;
    out_src->key.source_pts_us = in->source_pts_us;
    out_src->width = in->width;
    out_src->height = in->height;
    out_src->format = in->format;
    out_src->read_only = true;
    out_src->has_overlay = false;
    out_src->valid = true;
    b->last_error_code = 0;
    b->last_error[0] = '\0';
    return true;
}

bool yu_tvled_pack_reconstructed(struct yu_tvled_backend *b,
                                 struct yu_output_manager *mgr,
                                 const struct yu_tvled_source_frame *src,
                                 const uint8_t *packet_bytes,
                                 uint32_t packet_count,
                                 struct yu_tvled_carrier_surface *out_carrier,
                                 uint8_t *out_bgra8,
                                 size_t out_bgra8_bytes)
{
    if (!b || !mgr || !src || !out_carrier || !out_bgra8)
        return false;
    memset(out_carrier, 0, sizeof(*out_carrier));

    if (!src->valid || !src->rgba32f_ro) {
        set_err(b, 10, "invalid_source_frame");
        return false;
    }
    if (src->has_overlay && b->pure_video_only) {
        set_err(b, 11, "overlay_forbidden_in_p5a_pure_video");
        return false;
    }
    if (packet_count < 1 || packet_count > 5 || !packet_bytes) {
        set_err(b, 12, "invalid_packet_count");
        return false;
    }
    uint64_t pixels = (uint64_t)src->width * (uint64_t)src->height;
    if (pixels < (uint64_t)packet_count * 3072u) {
        set_err(b, 13, "insufficient_raster_for_packets");
        return false;
    }
    size_t needed_bytes = (size_t)pixels * 4u;
    if (out_bgra8_bytes < needed_bytes) {
        set_err(b, 14, "carrier_buffer_too_small");
        return false;
    }

    struct yu_present_key stage_key = src->key;
    stage_key.layer_revision = src->layer_revision;
    stage_key.redraw_seq = src->redraw_seq;
    stage_key.is_pause_redraw = src->is_pause_redraw;

    uint64_t assigned_seq = 0;
    const char *stage_err = NULL;
    if (!yu_output_mgr_stage_present(mgr, &stage_key, &assigned_seq,
                                     b->pure_video_only, &stage_err)) {
        set_err(b, 15, stage_err ? stage_err : "stage_present_rejected");
        return false;
    }

    /* Exact port of tvled_carrier.hlsl pack_reconstructed(). */
    const uint32_t w = src->width;
    const uint32_t h = src->height;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t ia = ((size_t)y * w + x) * 4u;
            size_t ib = ((size_t)y * w + (x ^ 1u)) * 4u;
            const float *a = &src->rgba32f_ro[ia];
            const float *bp = &src->rgba32f_ro[ib];
            uint32_t k = (x & 1u) ? 2u : 1u;

            float fy = a[0] * 4095.0f + 0.5f;
            float fc = (a[k] + bp[k]) * 2047.5f + 0.5f;
            uint32_t vy = (uint32_t)floorf(fy < 0.0f ? 0.0f : (fy > 4095.0f ? 4095.0f : fy));
            uint32_t vc = (uint32_t)floorf(fc < 0.0f ? 0.0f : (fc > 4095.0f ? 4095.0f : fc));

            uint32_t r = y * w + x;
            uint32_t packet = r / 3072u;
            if (packet < packet_count) {
                uint32_t bit = r % 1024u;
                uint32_t byte_idx = packet * 128u + bit / 8u;
                uint32_t data = (packet_bytes[byte_idx] >> (7u - (bit % 8u))) & 1u;
                uint32_t parity = popcount12((vc >> 1u) ^ vy) & 1u;
                vc = (vc & 4094u) | (data ^ parity);
            }

            uint8_t cr = (uint8_t)((vc >> 4u) & 0xFFu);
            uint8_t cg = (uint8_t)((vy >> 4u) & 0xFFu);
            uint8_t cb = (uint8_t)(((vc & 15u) << 4u) | (vy & 15u));

            /* BGRA8 carrier memory layout (matching Kodi/D3D11 B8G8R8A8). */
            out_bgra8[ia + 0] = cb;
            out_bgra8[ia + 1] = cg;
            out_bgra8[ia + 2] = cr;
            out_bgra8[ia + 3] = 255u;
        }
    }

    out_carrier->valid = true;
    out_carrier->packed = true; /* Immutable after pack_reconstructed */
    out_carrier->key = stage_key;
    out_carrier->key.present_seq = assigned_seq;
    out_carrier->width = w;
    out_carrier->height = h;
    out_carrier->packet_count = packet_count;
    out_carrier->bgra8 = out_bgra8;
    out_carrier->bgra8_bytes = needed_bytes;
    b->last_error_code = 0;
    b->last_error[0] = '\0';
    return true;
}

struct yu_present_finish_result yu_tvled_finish_present(
    struct yu_tvled_backend *b,
    struct yu_output_manager *mgr,
    const struct yu_tvled_carrier_surface *carrier,
    int32_t present_hr,
    bool metadata_commit_ok)
{
    struct yu_present_finish_result res = {0};
    if (!b || !mgr || !carrier || !carrier->valid) {
        res.present_result = YU_PRESENT_SKIPPED;
        res.candidate_discarded = true;
        res.reason = "invalid_carrier";
        return res;
    }
    res = yu_output_mgr_finish_present(mgr, &carrier->key, present_hr, metadata_commit_ok);
    if (res.state_mismatch) {
        /* Force backend epoch rebind so old surfaces cannot be reused. */
        b->output_epoch = mgr->output_epoch;
        set_err(b, 20, "presented_state_mismatch");
    }
    return res;
}
