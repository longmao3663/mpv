/*
 * YU Player Core P6A+P6B source-domain overlay composition, pause redraw,
 * independent 4:2:2 carrier unpack verifier, and mode transition state machine.
 *
 * Pure C11, ZERO real OS display mode switching calls.
 */

#include "player/yu/overlay_compose.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy_str(char *dst, size_t dst_sz, const char *src)
{
    if (!dst || dst_sz == 0)
        return;
    snprintf(dst, dst_sz, "%s", src ? src : "");
}

const char *yu_layer_kind_name(enum yu_layer_kind kind)
{
    switch (kind) {
    case YU_LAYER_VIDEO_BG:        return "video_bg";
    case YU_LAYER_SUBTITLE_ASS:    return "subtitle_ass";
    case YU_LAYER_SUBTITLE_PGS:    return "subtitle_pgs";
    case YU_LAYER_DISC_HDMV_IG:    return "disc_hdmv_ig";
    case YU_LAYER_DISC_BDJ_ARGB:   return "disc_bdj_argb";
    case YU_LAYER_DISC_STILL:      return "disc_still";
    case YU_LAYER_NATIVE_CONTROLS: return "native_controls";
    case YU_LAYER_MODAL_PANEL:     return "modal_panel";
    case YU_LAYER_DIAGNOSTICS:     return "diagnostics";
    default:                       return "unknown";
    }
}

bool yu_parse_layer_kind(const char *name, enum yu_layer_kind *out_kind)
{
    if (!name || !out_kind)
        return false;
    for (int i = 0; i < YU_LAYER_COUNT; i++) {
        if (strcmp(name, yu_layer_kind_name((enum yu_layer_kind)i)) == 0) {
            *out_kind = (enum yu_layer_kind)i;
            return true;
        }
    }
    return false;
}

bool yu_layer_is_disc(enum yu_layer_kind kind)
{
    return kind == YU_LAYER_DISC_HDMV_IG ||
           kind == YU_LAYER_DISC_BDJ_ARGB ||
           kind == YU_LAYER_DISC_STILL;
}

bool yu_layer_is_subtitle(enum yu_layer_kind kind)
{
    return kind == YU_LAYER_SUBTITLE_ASS || kind == YU_LAYER_SUBTITLE_PGS;
}

bool yu_layer_is_ui(enum yu_layer_kind kind)
{
    return kind == YU_LAYER_NATIVE_CONTROLS ||
           kind == YU_LAYER_MODAL_PANEL ||
           kind == YU_LAYER_DIAGNOSTICS;
}

float yu_layer_default_ref_white(enum yu_layer_kind kind)
{
    if (yu_layer_is_disc(kind))
        return YU_REF_WHITE_DISC_DEFAULT_NITS;
    if (yu_layer_is_subtitle(kind))
        return YU_REF_WHITE_SUB_DEFAULT_NITS;
    return YU_REF_WHITE_UI_DEFAULT_NITS;
}

uint32_t yu_crc32_ieee(const uint8_t *data, size_t len)
{
    /* Standard IEEE 802.3 CRC-32 matching FFmpeg AV_CRC_32_IEEE (reflected poly). */
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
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

static void write_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void write_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static float clamp01(float v)
{
    if (!isfinite(v) || v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

void yu_overlay_compose_init(struct yu_overlay_compose_ctx *ctx,
                             const char *session_id,
                             uint64_t timeline_epoch,
                             uint64_t output_epoch,
                             uint64_t source_segment)
{
    if (!ctx)
        return;
    memset(ctx, 0, sizeof(*ctx));
    copy_str(ctx->session_id, sizeof(ctx->session_id), session_id);
    ctx->timeline_epoch = timeline_epoch;
    ctx->output_epoch = output_epoch;
    ctx->source_segment = source_segment;
    ctx->geometry_revision = 1;
    ctx->post_pack_draw_forbidden = true;
    ctx->disc_inherits_ui_ref_white = false;
    ctx->subtitles_preserved = true;
    ctx->controls_preserved = true;
    ctx->user_prefs_preserved = true;

    struct yu_rect full4k = { 0, 0, 3840, 2160 };
    ctx->geometries.source_crop = full4k;
    ctx->geometries.disc_coords = (struct yu_rect){ 0, 0, 1920, 1080 };
    ctx->geometries.subtitle_safe_rect = (struct yu_rect){ 192, 108, 3456, 1944 };
    ctx->geometries.output_viewport = full4k;

    for (int i = 0; i < YU_LAYER_COUNT; i++) {
        ctx->live_layers[i].kind = (enum yu_layer_kind)i;
        ctx->live_layers[i].visible = (i == YU_LAYER_VIDEO_BG);
        ctx->live_layers[i].alpha_mode = YU_ALPHA_PREMULTIPLIED;
        ctx->live_layers[i].ref_white_nits = yu_layer_default_ref_white((enum yu_layer_kind)i);
        ctx->live_layers[i].inherits_ui_ref_white = false;
    }
}

bool yu_overlay_compose_set_layer(struct yu_overlay_compose_ctx *ctx,
                                  const struct yu_layer_desc *desc,
                                  bool bdj_carries_pg)
{
    if (!ctx || !desc || desc->kind < 0 || desc->kind >= YU_LAYER_COUNT)
        return false;

    struct yu_layer_desc sanitized = *desc;
    if (sanitized.ref_white_nits <= 0.0f || !isfinite(sanitized.ref_white_nits))
        sanitized.ref_white_nits = yu_layer_default_ref_white(sanitized.kind);

    /* Hard invariant (02 §2.4, P6AB-contract-v1 §2.3):
     * Disc graphic planes NEVER inherit player control reference white. */
    if (yu_layer_is_disc(sanitized.kind)) {
        if (sanitized.inherits_ui_ref_white) {
            sanitized.inherits_ui_ref_white = false;
            sanitized.ref_white_nits = YU_REF_WHITE_DISC_DEFAULT_NITS;
        }
        ctx->disc_inherits_ui_ref_white = false;
    }

    if (sanitized.kind == YU_LAYER_DISC_BDJ_ARGB)
        ctx->bdj_carries_pg = sanitized.visible && bdj_carries_pg;

    ctx->live_layers[sanitized.kind] = sanitized;
    ctx->layer_revision++;

    /* Coalesce into at most 1 pending layer snapshot (05 §5.6). */
    ctx->has_pending_snapshot = yu_overlay_snapshot_layers(ctx, &ctx->pending_snapshot);
    return true;
}

bool yu_overlay_compose_clear_layer(struct yu_overlay_compose_ctx *ctx,
                                    enum yu_layer_kind kind)
{
    if (!ctx || kind < 0 || kind >= YU_LAYER_COUNT)
        return false;
    ctx->live_layers[kind].visible = false;
    ctx->live_layers[kind].pixels_rgba32f = NULL;
    ctx->live_layers[kind].pixels_width = 0;
    ctx->live_layers[kind].pixels_height = 0;
    if (kind == YU_LAYER_DISC_BDJ_ARGB)
        ctx->bdj_carries_pg = false;
    /* P6AB-contract-v1 §2.4: Clearing a layer ALWAYS bumps layer_revision. */
    ctx->layer_revision++;
    ctx->has_pending_snapshot = yu_overlay_snapshot_layers(ctx, &ctx->pending_snapshot);
    return true;
}

void yu_overlay_compose_clear_all(struct yu_overlay_compose_ctx *ctx)
{
    if (!ctx)
        return;
    for (int i = 1; i < YU_LAYER_COUNT; i++) {
        ctx->live_layers[i].visible = false;
        ctx->live_layers[i].pixels_rgba32f = NULL;
        ctx->live_layers[i].pixels_width = 0;
        ctx->live_layers[i].pixels_height = 0;
    }
    ctx->bdj_carries_pg = false;
    /* Always bump layer_revision on clear_all. */
    ctx->layer_revision++;
    ctx->has_pending_snapshot = yu_overlay_snapshot_layers(ctx, &ctx->pending_snapshot);
}

void yu_overlay_compose_set_geometries(struct yu_overlay_compose_ctx *ctx,
                                       const struct yu_overlay_geometries *geom)
{
    if (!ctx || !geom)
        return;
    ctx->geometries = *geom;
    ctx->geometry_revision++;
}

static void invalidate_source_cache(struct yu_overlay_compose_ctx *ctx)
{
    memset(&ctx->source_cache, 0, sizeof(ctx->source_cache));
    ctx->has_pending_commit = false;
}

void yu_overlay_compose_on_seek(struct yu_overlay_compose_ctx *ctx,
                                uint64_t new_timeline_epoch)
{
    if (!ctx)
        return;
    ctx->timeline_epoch = new_timeline_epoch;
    /* Clear transient layers (subtitles, disc, still, popup/modal). */
    ctx->live_layers[YU_LAYER_SUBTITLE_ASS].visible = false;
    ctx->live_layers[YU_LAYER_SUBTITLE_PGS].visible = false;
    ctx->live_layers[YU_LAYER_DISC_HDMV_IG].visible = false;
    ctx->live_layers[YU_LAYER_DISC_BDJ_ARGB].visible = false;
    ctx->live_layers[YU_LAYER_DISC_STILL].visible = false;
    ctx->live_layers[YU_LAYER_MODAL_PANEL].visible = false;
    ctx->bdj_carries_pg = false;
    ctx->layer_revision++;
    invalidate_source_cache(ctx);
    ctx->has_pending_snapshot = yu_overlay_snapshot_layers(ctx, &ctx->pending_snapshot);
}

void yu_overlay_compose_on_segment_change(struct yu_overlay_compose_ctx *ctx,
                                          uint64_t new_segment)
{
    if (!ctx)
        return;
    ctx->source_segment = new_segment;
    /* Clear disc / still / popup layers on PlayItem switch. */
    ctx->live_layers[YU_LAYER_DISC_HDMV_IG].visible = false;
    ctx->live_layers[YU_LAYER_DISC_BDJ_ARGB].visible = false;
    ctx->live_layers[YU_LAYER_DISC_STILL].visible = false;
    ctx->live_layers[YU_LAYER_MODAL_PANEL].visible = false;
    ctx->bdj_carries_pg = false;
    ctx->layer_revision++;
    invalidate_source_cache(ctx);
    ctx->has_pending_snapshot = yu_overlay_snapshot_layers(ctx, &ctx->pending_snapshot);
}

void yu_overlay_compose_on_output_epoch_change(struct yu_overlay_compose_ctx *ctx,
                                               uint64_t new_output_epoch)
{
    if (!ctx)
        return;
    ctx->output_epoch = new_output_epoch;
    invalidate_source_cache(ctx);
    ctx->has_pending_snapshot = false;
}

bool yu_overlay_snapshot_layers(struct yu_overlay_compose_ctx *ctx,
                                struct yu_layer_snapshot *out_snap)
{
    if (!ctx || !out_snap)
        return false;
    memset(out_snap, 0, sizeof(*out_snap));
    out_snap->valid = true;
    copy_str(out_snap->session_id, sizeof(out_snap->session_id), ctx->session_id);
    out_snap->timeline_epoch = ctx->timeline_epoch;
    out_snap->output_epoch = ctx->output_epoch;
    out_snap->source_segment = ctx->source_segment;
    out_snap->layer_revision = ctx->layer_revision;
    out_snap->geometry_revision = ctx->geometry_revision;
    out_snap->redraw_seq = ctx->redraw_seq;
    out_snap->geometries = ctx->geometries;
    out_snap->bdj_carries_pg = ctx->bdj_carries_pg;

    for (int i = 0; i < YU_LAYER_COUNT; i++) {
        out_snap->layers[i] = ctx->live_layers[i];
        /* Enforce disc non-inheritance in every emitted snapshot. */
        if (yu_layer_is_disc((enum yu_layer_kind)i))
            out_snap->layers[i].inherits_ui_ref_white = false;
    }

    /* Single-source PG deduplication: if BD-J ARGB carries PG, suppress demux PGS. */
    if (ctx->bdj_carries_pg && out_snap->layers[YU_LAYER_SUBTITLE_PGS].visible) {
        out_snap->layers[YU_LAYER_SUBTITLE_PGS].visible = false;
        out_snap->pg_demux_suppressed = true;
        ctx->pg_dedup_dropped_count++;
    }

    /* Emit strict Z-order active list (skipping VIDEO_BG for overlay visibility). */
    for (int i = 0; i < YU_LAYER_COUNT; i++) {
        if (!out_snap->layers[i].visible)
            continue;
        out_snap->active_z_order[out_snap->active_layer_count++] = (enum yu_layer_kind)i;
        if (i != YU_LAYER_VIDEO_BG)
            out_snap->any_overlay_visible = true;
    }
    out_snap->popup_active =
        out_snap->layers[YU_LAYER_DISC_HDMV_IG].visible ||
        out_snap->layers[YU_LAYER_DISC_BDJ_ARGB].visible;
    return true;
}

bool yu_overlay_cache_confirmed_source(struct yu_overlay_compose_ctx *ctx,
                                       uint64_t picture_id,
                                       int64_t source_pts_us,
                                       uint32_t width,
                                       uint32_t height,
                                       const uint32_t l5_margins[4],
                                       float *rgba32f_ro,
                                       size_t rgba32f_floats,
                                       bool is_new_fel_reconstruct)
{
    if (!ctx || picture_id == 0 || width == 0 || height == 0 || (width & 1u))
        return false;
    /* Single reusable source cache slot (05 §5.6). */
    ctx->source_cache.valid = true;
    copy_str(ctx->source_cache.session_id, sizeof(ctx->source_cache.session_id), ctx->session_id);
    ctx->source_cache.timeline_epoch = ctx->timeline_epoch;
    ctx->source_cache.output_epoch = ctx->output_epoch;
    ctx->source_cache.source_segment = ctx->source_segment;
    ctx->source_cache.picture_id = picture_id;
    ctx->source_cache.source_pts_us = source_pts_us;
    ctx->source_cache.width = width;
    ctx->source_cache.height = height;
    if (l5_margins) {
        memcpy(ctx->source_cache.source_l5_margins, l5_margins, sizeof(uint32_t) * 4u);
        memcpy(ctx->source_l5_margins, l5_margins, sizeof(uint32_t) * 4u);
    } else {
        memset(ctx->source_cache.source_l5_margins, 0, sizeof(uint32_t) * 4u);
        memset(ctx->source_l5_margins, 0, sizeof(uint32_t) * 4u);
    }
    ctx->source_cache.rgba32f_ro = rgba32f_ro;
    ctx->source_cache.rgba32f_floats = rgba32f_floats;

    ctx->has_confirmed_frame = true;
    ctx->last_confirmed_picture_id = picture_id;
    ctx->last_confirmed_pts_us = source_pts_us;
    if (is_new_fel_reconstruct)
        ctx->fel_reconstruct_count++;
    return true;
}

bool yu_overlay_build_l5_packets(const uint32_t source_margins[4],
                                 bool overlay_visible,
                                 bool refresh_flag,
                                 uint8_t packet_id,
                                 uint8_t out_packets[128],
                                 uint32_t *out_packet_count)
{
    if (!out_packets || !out_packet_count)
        return false;
    memset(out_packets, 0, 128);

    uint8_t payload[96];
    memset(payload, 0, sizeof(payload));
    payload[1] = refresh_flag ? 1u : 0u;
    payload[60] = 12u;
    payload[62] = 1u;
    payload[63] = 1u;
    write_be16(payload + 50, 65535u);
    write_be16(payload + 66, 3079u);
    payload[70] = 1u; /* 1 extension block: L5 */

    uint32_t at = 71u;
    write_be32(payload + at, 8u);
    payload[at + 4u] = 5u; /* Level 5 */
    for (int i = 0; i < 4; i++) {
        uint16_t m = 0u;
        if (!overlay_visible && source_margins)
            m = (uint16_t)(source_margins[i] & 0x0FFFu);
        write_be16(payload + at + 5u + (uint32_t)i * 2u, m);
    }
    uint32_t payload_size = at + 5u + 8u; /* 84 bytes, fits in 1 packet (max 119) */

    out_packets[0] = 0u; /* Single packet type 0 */
    out_packets[1] = (uint8_t)(((packet_id & 0xFu) << 4) | (packet_id & 0xFu));
    write_be16(out_packets + 3, (uint16_t)payload_size);
    memcpy(out_packets + 5, payload, payload_size);
    uint32_t crc = yu_crc32_ieee(out_packets, 124u);
    write_be32(out_packets + 124u, crc);
    *out_packet_count = 1u;
    return true;
}

static bool point_in_rect(int32_t x, int32_t y, const struct yu_rect *r)
{
    if (!r || r->width <= 0 || r->height <= 0)
        return true; /* Empty rect means full raster for synthetic layers */
    return x >= r->x && x < (r->x + r->width) &&
           y >= r->y && y < (r->y + r->height);
}

bool yu_overlay_compose_source_domain(const struct yu_layer_snapshot *snap,
                                      const float *bare_src_rgba32f,
                                      uint32_t width,
                                      uint32_t height,
                                      const uint32_t source_l5_margins[4],
                                      float *out_rgba32f)
{
    if (!snap || !bare_src_rgba32f || !out_rgba32f || width == 0 || height == 0 || (width & 1u))
        return false;

    const uint32_t left_m   = source_l5_margins ? source_l5_margins[0] : 0u;
    const uint32_t right_m  = source_l5_margins ? source_l5_margins[1] : 0u;
    const uint32_t top_m    = source_l5_margins ? source_l5_margins[2] : 0u;
    const uint32_t bottom_m = source_l5_margins ? source_l5_margins[3] : 0u;

    /* Fast path: zero visible overlays -> exact copy of masked bare source. */
    const size_t total_px = (size_t)width * (size_t)height;
    if (!snap->any_overlay_visible && left_m == 0 && right_m == 0 && top_m == 0 && bottom_m == 0) {
        memcpy(out_rgba32f, bare_src_rgba32f, total_px * 4u * sizeof(float));
        return true;
    }

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            size_t idx = ((size_t)y * width + x) * 4u;
            bool inactive = (x < left_m) || (x >= width - right_m) ||
                            (y < top_m) || (y >= height - bottom_m);
            float r = inactive ? 0.0f : clamp01(bare_src_rgba32f[idx + 0]);
            float g = inactive ? 0.0f : clamp01(bare_src_rgba32f[idx + 1]);
            float b = inactive ? 0.0f : clamp01(bare_src_rgba32f[idx + 2]);

            /* Composite active overlay layers strictly in Z-order (skip VIDEO_BG). */
            for (uint32_t li = 0; li < snap->active_layer_count; li++) {
                enum yu_layer_kind kind = snap->active_z_order[li];
                if (kind == YU_LAYER_VIDEO_BG)
                    continue;
                const struct yu_layer_desc *ld = &snap->layers[kind];
                if (!ld->visible)
                    continue;
                if (!point_in_rect((int32_t)x, (int32_t)y, &ld->rect))
                    continue;

                float lr = 0.0f, lg = 0.0f, lb = 0.0f, la = 0.0f;
                if (ld->pixels_rgba32f && ld->pixels_width > 0 && ld->pixels_height > 0) {
                    int32_t lx = (int32_t)x - (ld->rect.width > 0 ? ld->rect.x : 0);
                    int32_t ly = (int32_t)y - (ld->rect.height > 0 ? ld->rect.y : 0);
                    if (lx < 0 || ly < 0 ||
                        (uint32_t)lx >= ld->pixels_width ||
                        (uint32_t)ly >= ld->pixels_height)
                        continue;
                    size_t lidx = ((size_t)ly * ld->pixels_width + (uint32_t)lx) * 4u;
                    lr = ld->pixels_rgba32f[lidx + 0];
                    lg = ld->pixels_rgba32f[lidx + 1];
                    lb = ld->pixels_rgba32f[lidx + 2];
                    la = clamp01(ld->pixels_rgba32f[lidx + 3]);
                } else {
                    lr = ld->color_rgba[0];
                    lg = ld->color_rgba[1];
                    lb = ld->color_rgba[2];
                    la = clamp01(ld->color_rgba[3]);
                }

                /* Zero-alpha pixel leaves bare source value completely untouched. */
                if (la <= 0.0f)
                    continue;

                /* Un-premultiply safely when alpha > 0. */
                float sr, sg, sb;
                if (ld->alpha_mode == YU_ALPHA_PREMULTIPLIED) {
                    sr = clamp01(lr / la);
                    sg = clamp01(lg / la);
                    sb = clamp01(lb / la);
                } else {
                    sr = clamp01(lr);
                    sg = clamp01(lg);
                    sb = clamp01(lb);
                }

                /* Layered reference white gain (disc never inherits UI ref white). */
                float white_scale = clamp01(ld->ref_white_nits / YU_REF_WHITE_UI_DEFAULT_NITS);
                if (white_scale <= 0.0f)
                    white_scale = 0.5f;
                r = clamp01(sr * white_scale * la + r * (1.0f - la));
                g = clamp01(sg * white_scale * la + g * (1.0f - la));
                b = clamp01(sb * white_scale * la + b * (1.0f - la));
            }

            out_rgba32f[idx + 0] = r;
            out_rgba32f[idx + 1] = g;
            out_rgba32f[idx + 2] = b;
            out_rgba32f[idx + 3] = 1.0f;
        }
    }
    return true;
}

bool yu_carrier_pack_422(const float *src_rgba32f,
                         uint32_t width,
                         uint32_t height,
                         const uint8_t *packet_bytes,
                         uint32_t packet_count,
                         uint8_t *out_bgra8,
                         size_t out_bgra8_bytes)
{
    if (!src_rgba32f || !packet_bytes || !out_bgra8)
        return false;
    if (width == 0 || height == 0 || (width & 1u))
        return false;
    if (packet_count < 1u || packet_count > 5u)
        return false;
    uint64_t pixels = (uint64_t)width * (uint64_t)height;
    if (pixels < (uint64_t)packet_count * 3072u)
        return false;
    if (out_bgra8_bytes < (size_t)pixels * 4u)
        return false;

    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            size_t ia = ((size_t)y * width + x) * 4u;
            size_t ib = ((size_t)y * width + (x ^ 1u)) * 4u;
            const float *a = &src_rgba32f[ia];
            const float *bp = &src_rgba32f[ib];
            uint32_t k = (x & 1u) ? 2u : 1u;

            float fy = clamp01(a[0]) * 4095.0f + 0.5f;
            float fc = (clamp01(a[k]) + clamp01(bp[k])) * 2047.5f + 0.5f;
            uint32_t vy = (uint32_t)floorf(fy > 4095.0f ? 4095.0f : fy);
            uint32_t vc = (uint32_t)floorf(fc > 4095.0f ? 4095.0f : fc);

            uint32_t r = y * width + x;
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

            out_bgra8[ia + 0] = cb;
            out_bgra8[ia + 1] = cg;
            out_bgra8[ia + 2] = cr;
            out_bgra8[ia + 3] = 255u;
        }
    }
    return true;
}

static void unpack_bgra8_word(const uint8_t *px, uint32_t *out_vy, uint32_t *out_vc)
{
    uint32_t cb = px[0];
    uint32_t cg = px[1];
    uint32_t cr = px[2];
    *out_vc = (cr << 4u) | ((cb >> 4u) & 0xFu);
    *out_vy = (cg << 4u) | (cb & 0xFu);
}

struct yu_carrier_verify_result yu_carrier_unpack_and_verify(
    const uint8_t *bgra8,
    uint32_t width,
    uint32_t height,
    const uint8_t *expected_packets,
    uint32_t packet_count)
{
    struct yu_carrier_verify_result res = {0};
    res.packet_count = packet_count;

    if (!bgra8 || !expected_packets || width == 0 || height == 0 || (width & 1u) ||
        packet_count < 1u || packet_count > 5u) {
        res.error = "invalid_unpack_args";
        return res;
    }
    if ((uint64_t)width * (uint64_t)height < (uint64_t)packet_count * 3072u) {
        res.error = "insufficient_raster_for_packets";
        return res;
    }

    res.crc_ok = true;
    res.packet_bytes_exact = true;
    res.parity_ok = true;
    res.chroma_pairs_legal = true;

    for (uint32_t pkt = 0; pkt < packet_count; pkt++) {
        /* ETSI GS CCM 001 repeats each 1024-bit packet 3x inside a 3072-pixel slot. */
        uint8_t recovered[128];
        memset(recovered, 0, sizeof(recovered));
        for (uint32_t rep = 0; rep < 3u; rep++) {
            uint8_t rep_bytes[128];
            memset(rep_bytes, 0, sizeof(rep_bytes));
            for (uint32_t bit = 0; bit < 1024u; bit++) {
                uint32_t r = pkt * 3072u + rep * 1024u + bit;
                size_t ia = (size_t)r * 4u;
                uint32_t vy = 0, vc = 0;
                unpack_bgra8_word(&bgra8[ia], &vy, &vc);
                uint32_t parity = popcount12((vc >> 1u) ^ vy) & 1u;
                uint32_t data = (vc & 1u) ^ parity;
                rep_bytes[bit / 8u] |= (uint8_t)(data << (7u - (bit % 8u)));
            }
            if (rep == 0)
                memcpy(recovered, rep_bytes, sizeof(recovered));
            else if (memcmp(recovered, rep_bytes, sizeof(recovered)) != 0)
                res.parity_ok = false;
        }

        uint32_t expected_crc =
            ((uint32_t)recovered[124] << 24) |
            ((uint32_t)recovered[125] << 16) |
            ((uint32_t)recovered[126] << 8) |
            (uint32_t)recovered[127];
        uint32_t calc_crc = yu_crc32_ieee(recovered, 124u);
        if (calc_crc != expected_crc) {
            res.crc_ok = false;
            res.crc_failures++;
        }
        if (memcmp(recovered, expected_packets + (size_t)pkt * 128u, 128u) != 0) {
            res.packet_bytes_exact = false;
            res.packet_byte_mismatches++;
        }
    }

    /* Check alpha channel stays 255 across the carrier (never altered by UI alpha). */
    size_t total_px = (size_t)width * (size_t)height;
    for (size_t i = 0; i < total_px; i++) {
        if (bgra8[i * 4u + 3u] != 255u) {
            res.chroma_pairs_legal = false;
            res.chroma_pair_violations++;
            break;
        }
    }

    res.ok = res.crc_ok && res.packet_bytes_exact && res.parity_ok && res.chroma_pairs_legal;
    if (!res.ok && !res.error) {
        if (!res.crc_ok) res.error = "carrier_crc_mismatch";
        else if (!res.packet_bytes_exact) res.error = "carrier_packet_mismatch";
        else if (!res.parity_ok) res.error = "carrier_parity_mismatch";
        else res.error = "carrier_chroma_or_alpha_violation";
    }
    return res;
}

bool yu_carrier_compare_non_packet_pixels(const uint8_t *a_bgra8,
                                          const uint8_t *b_bgra8,
                                          uint32_t width,
                                          uint32_t height,
                                          uint32_t packet_count,
                                          uint32_t *out_diff_pixels)
{
    if (!a_bgra8 || !b_bgra8 || width == 0 || height == 0)
        return false;
    uint32_t diffs = 0;
    uint32_t total_px = width * height;
    for (uint32_t r = 0; r < total_px; r++) {
        if (r / 3072u < packet_count)
            continue;
        if (memcmp(a_bgra8 + (size_t)r * 4u, b_bgra8 + (size_t)r * 4u, 4u) != 0)
            diffs++;
    }
    if (out_diff_pixels)
        *out_diff_pixels = diffs;
    return diffs == 0;
}

bool yu_overlay_reject_post_pack_draw(struct yu_overlay_compose_ctx *ctx,
                                      const char *op_name)
{
    (void)op_name;
    if (ctx)
        ctx->post_pack_draw_rejected++;
    return false; /* Post-pack draws are unconditionally forbidden. */
}

bool yu_overlay_execute_pause_redraw(struct yu_overlay_compose_ctx *ctx,
                                     struct yu_output_manager *mgr,
                                     uint64_t swapchain_id,
                                     const float *bare_src_rgba32f,
                                     uint32_t width,
                                     uint32_t height,
                                     const char **out_err)
{
    if (!ctx || !mgr || !bare_src_rgba32f || width == 0 || height == 0 || (width & 1u)) {
        if (out_err) *out_err = "invalid_pause_redraw_args";
        return false;
    }
    if (!ctx->has_confirmed_frame || !ctx->source_cache.valid) {
        if (out_err) *out_err = "no_confirmed_source_frame";
        return false;
    }
    if (ctx->source_cache.timeline_epoch != ctx->timeline_epoch ||
        ctx->source_cache.output_epoch != ctx->output_epoch) {
        if (out_err) *out_err = "stale_source_cache_epoch";
        return false;
    }
    if (ctx->has_pending_commit) {
        if (out_err) *out_err = "pending_commit_limit_reached";
        return false;
    }

    size_t floats = (size_t)width * (size_t)height * 4u;
    size_t bytes = (size_t)width * (size_t)height * 4u;
    float *composed = (float *)malloc(floats * sizeof(float));
    uint8_t *carrier = (uint8_t *)malloc(bytes);
    if (!composed || !carrier) {
        free(composed);
        free(carrier);
        if (out_err) *out_err = "oom_compose_buffers";
        return false;
    }

    ctx->redraw_seq++;
    struct yu_layer_snapshot snap;
    if (!yu_overlay_snapshot_layers(ctx, &snap)) {
        free(composed);
        free(carrier);
        if (out_err) *out_err = "snapshot_layers_failed";
        return false;
    }

    bool overlay_vis = snap.any_overlay_visible;
    bool refresh_edge = (overlay_vis != ctx->overlay_presented_visible);

    uint8_t pkt[128];
    uint32_t pkt_count = 0;
    if (!yu_overlay_build_l5_packets(ctx->source_l5_margins, overlay_vis, refresh_edge,
                                     (uint8_t)(ctx->redraw_seq & 0xFu), pkt, &pkt_count)) {
        free(composed);
        free(carrier);
        if (out_err) *out_err = "l5_packet_build_failed";
        return false;
    }

    if (!yu_overlay_compose_source_domain(&snap, bare_src_rgba32f, width, height,
                                          ctx->source_l5_margins, composed)) {
        free(composed);
        free(carrier);
        if (out_err) *out_err = "source_domain_compose_failed";
        return false;
    }

    if (!yu_carrier_pack_422(composed, width, height, pkt, pkt_count, carrier, bytes)) {
        free(composed);
        free(carrier);
        if (out_err) *out_err = "carrier_pack_failed";
        return false;
    }

    struct yu_carrier_verify_result vr =
        yu_carrier_unpack_and_verify(carrier, width, height, pkt, pkt_count);
    ctx->last_carrier_unpack_ok = vr.ok;
    free(composed);
    free(carrier);

    if (!vr.ok) {
        yu_overlay_fail_to_ordinary(ctx, mgr, vr.error ? vr.error : "carrier_verify_failed");
        if (out_err) *out_err = vr.error ? vr.error : "carrier_verify_failed";
        return false;
    }

    struct yu_present_key key = {0};
    copy_str(key.session_id, sizeof(key.session_id), ctx->session_id);
    key.timeline_epoch = ctx->timeline_epoch;
    key.output_epoch = mgr->output_epoch;
    key.picture_id = ctx->last_confirmed_picture_id;
    key.swapchain_id = swapchain_id ? swapchain_id : 1u;
    key.source_pts_us = ctx->last_confirmed_pts_us; /* UNCHANGED on pause redraw! */
    key.layer_revision = ctx->layer_revision;
    key.redraw_seq = ctx->redraw_seq;
    key.is_pause_redraw = true;

    ctx->has_pending_commit = true;
    uint64_t assigned_seq = 0;
    const char *stage_err = NULL;
    if (!yu_output_mgr_stage_present(mgr, &key, &assigned_seq, false, &stage_err)) {
        ctx->has_pending_commit = false;
        if (out_err) *out_err = stage_err ? stage_err : "stage_present_rejected";
        return false;
    }
    key.present_seq = assigned_seq;
    struct yu_present_finish_result pr =
        yu_output_mgr_finish_present(mgr, &key, 0, true);
    ctx->has_pending_commit = false;
    if (!pr.ok) {
        if (out_err) *out_err = pr.reason ? pr.reason : "finish_present_failed";
        return false;
    }

    ctx->overlay_presented_visible = overlay_vis;
    ctx->l5_full_canvas_active = overlay_vis;
    ctx->l5_refresh_flag = refresh_edge;
    if (overlay_vis) {
        memset(ctx->active_l5_margins, 0, sizeof(ctx->active_l5_margins));
    } else {
        memcpy(ctx->active_l5_margins, ctx->source_l5_margins, sizeof(ctx->active_l5_margins));
    }
    ctx->pause_redraw_count++;
    mgr->layer_revision = ctx->layer_revision;
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_overlay_popup_toggle(struct yu_overlay_compose_ctx *ctx,
                             struct yu_output_manager *mgr,
                             bool visible,
                             const char **out_err)
{
    if (!ctx || !mgr) {
        if (out_err) *out_err = "invalid_popup_args";
        return false;
    }
    uint64_t prev_epoch = mgr->output_epoch;
    if (visible) {
        struct yu_layer_desc popup = {
            .kind = YU_LAYER_DISC_HDMV_IG,
            .visible = true,
            .alpha_mode = YU_ALPHA_PREMULTIPLIED,
            .ref_white_nits = YU_REF_WHITE_DISC_DEFAULT_NITS,
            .inherits_ui_ref_white = false,
            .rect = { 0, 0, 0, 0 },
            .color_rgba = { 0.8f, 0.8f, 0.9f, 0.5f },
        };
        yu_overlay_compose_set_layer(ctx, &popup, false);
    } else {
        yu_overlay_compose_clear_layer(ctx, YU_LAYER_DISC_HDMV_IG);
    }
    /* Popup MUST NEVER switch display mode or bump output_epoch! */
    if (mgr->output_epoch != prev_epoch) {
        ctx->mode_switch_count++;
    }
    mgr->layer_revision = ctx->layer_revision;
    if (out_err) *out_err = NULL;
    return true;
}

bool yu_overlay_fail_to_ordinary(struct yu_overlay_compose_ctx *ctx,
                                 struct yu_output_manager *mgr,
                                 const char *reason)
{
    if (!ctx || !mgr)
        return false;
    ctx->has_pending_commit = false;
    ctx->ordinary_fallback_active = true;
    copy_str(ctx->overlay_fallback_reason, sizeof(ctx->overlay_fallback_reason),
             reason ? reason : "overlay_compose_failed");
    /* Preserve subtitles, 4K native controls, and user preferences! */
    ctx->subtitles_preserved = true;
    ctx->controls_preserved = true;
    ctx->user_prefs_preserved = true;

    copy_str(mgr->fallback_reason, sizeof(mgr->fallback_reason),
             ctx->overlay_fallback_reason);
    if (mgr->tx_state == YU_OUT_ACTIVE || mgr->tx_state == YU_OUT_APPLYING) {
        const char *err = NULL;
        struct yu_display_mode ord = mgr->last_ordinary_mode;
        yu_output_mgr_leave_dedicated(mgr, &ord, &err);
        ctx->output_epoch = mgr->output_epoch;
    } else if (mgr->tx_state == YU_OUT_PREFLIGHT) {
        mgr->tx_state = YU_OUT_ORDINARY;
    }
    return true;
}

bool yu_overlay_verify_no_overlay_byte_exact(struct yu_overlay_compose_ctx *ctx,
                                             const float *bare_src_rgba32f,
                                             uint32_t width,
                                             uint32_t height,
                                             const uint32_t source_l5_margins[4])
{
    if (!ctx || !bare_src_rgba32f || width == 0 || height == 0 || (width & 1u))
        return false;
    size_t floats = (size_t)width * (size_t)height * 4u;
    size_t bytes = (size_t)width * (size_t)height * 4u;
    float *composed = (float *)malloc(floats * sizeof(float));
    uint8_t *p5_carrier = (uint8_t *)malloc(bytes);
    uint8_t *p6_carrier = (uint8_t *)malloc(bytes);
    if (!composed || !p5_carrier || !p6_carrier) {
        free(composed);
        free(p5_carrier);
        free(p6_carrier);
        return false;
    }

    struct yu_layer_snapshot empty_snap;
    memset(&empty_snap, 0, sizeof(empty_snap));
    empty_snap.valid = true;
    empty_snap.any_overlay_visible = false;

    uint8_t pkt[128];
    uint32_t pkt_count = 0;
    yu_overlay_build_l5_packets(source_l5_margins, false, true, 0u, pkt, &pkt_count);

    /* P5 pure-video reference: direct pack of bare source with no overlays. */
    bool ok = yu_carrier_pack_422(bare_src_rgba32f, width, height, pkt, pkt_count,
                                  p5_carrier, bytes);
    /* P6 zero-overlay path: compose with empty snapshot then pack identical metadata. */
    uint32_t zero_margins[4] = {0};
    const uint32_t *m = source_l5_margins ? source_l5_margins : zero_margins;
    ok = ok && yu_overlay_compose_source_domain(&empty_snap, bare_src_rgba32f,
                                                width, height, m, composed);
    ok = ok && yu_carrier_pack_422(composed, width, height, pkt, pkt_count,
                                   p6_carrier, bytes);
    bool exact = ok && (memcmp(p5_carrier, p6_carrier, bytes) == 0);
    ctx->byte_exact_no_overlay = exact;

    free(composed);
    free(p5_carrier);
    free(p6_carrier);
    return exact;
}
