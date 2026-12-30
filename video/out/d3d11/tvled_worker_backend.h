/*
 * Worker pure-video TV-led offscreen backend contract (P5A / P5-01 / R09).
 *
 * Splits processing into:
 *   1. yu_tvled_prepare_source     (CB1 Master paired RGBA32F read-only source)
 *   2. yu_tvled_pack_reconstructed (pure-video no-overlay carrier packing)
 *   3. yu_tvled_finish_present     (single Present fence + metadata commit/discard)
 *
 * Portable C11 offscreen implementation; Windows D3D11 glue compiles under _WIN32.
 * ZERO real OS display mode switching calls anywhere in this module.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "player/yu/output_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

enum yu_tvled_surface_format {
    YU_TVLED_FMT_UNSUPPORTED = 0,
    YU_TVLED_FMT_D3D11_P010,
    YU_TVLED_FMT_CPU_P010,
    YU_TVLED_FMT_YUV420P10LE,
};

struct yu_tvled_paired_input {
    char session_id[96];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t swapchain_id;
    uint64_t picture_id;
    int64_t source_pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t bl_width;
    uint32_t bl_height;
    enum yu_tvled_surface_format format;
    bool paired_verified;
    bool rpu_valid;
    uint32_t packet_count;        /* must be in [1, 5] */
    const uint8_t *packet_bytes;  /* packet_count * 128 bytes */
    const float *rgba32f_override;/* optional deterministic source-domain test input */
    size_t rgba32f_floats;
};

struct yu_tvled_source_frame {
    bool valid;
    struct yu_present_key key;
    uint32_t width;
    uint32_t height;
    enum yu_tvled_surface_format format;
    bool read_only;
    bool has_overlay;             /* P5A pure-video: false; P6 source-domain compose: allowed */
    bool is_pause_redraw;         /* P6A same-frame pause redraw */
    uint64_t layer_revision;
    uint64_t redraw_seq;
    const float *rgba32f_ro;
    size_t rgba32f_floats;
};

struct yu_tvled_carrier_surface {
    bool valid;
    struct yu_present_key key;
    uint32_t width;
    uint32_t height;
    uint32_t packet_count;
    bool packed;                  /* true once pack_reconstructed completes; post-pack draws forbidden */
    uint8_t *bgra8;               /* caller-owned or backend-managed buffer */
    size_t bgra8_bytes;
};

struct yu_tvled_backend {
    uint64_t output_epoch;
    uint64_t swapchain_id;
    bool pure_video_only;         /* P5A true: rejects same-PTS duplicate submits */
    bool allow_source_domain_overlay; /* P6 true: pre-pack source-domain compose + pause redraw */
    bool post_pack_draw_forbidden;/* ALWAYS true: forbids scaling/blend/ICC/dither/OSD on carrier */
    uint64_t post_pack_draw_rejected;
    uint32_t last_error_code;
    char last_error[96];
};

void yu_tvled_backend_init(struct yu_tvled_backend *b,
                           uint64_t output_epoch,
                           uint64_t swapchain_id);

/* Enable P6 pre-pack source-domain overlay & same-frame pause redraw mode.
 * Post-pack draws on the packed tvled_carrier.hlsl texture remain strictly forbidden. */
void yu_tvled_backend_enable_p6_overlay(struct yu_tvled_backend *b, bool enable);

/* Explicit contract guard: rejects any scaling, blending, ICC, dither, or ordinary OSD
 * draw attempted on an already-packed carrier surface. */
bool yu_tvled_carrier_allow_post_pack_draw(struct yu_tvled_backend *b,
                                           const struct yu_tvled_carrier_surface *carrier,
                                           const char *op_name);

void yu_tvled_backend_rebind_epoch(struct yu_tvled_backend *b,
                                   uint64_t new_output_epoch,
                                   uint64_t new_swapchain_id);

bool yu_tvled_format_supported(enum yu_tvled_surface_format fmt);

bool yu_tvled_prepare_source(struct yu_tvled_backend *b,
                             const struct yu_tvled_paired_input *in,
                             struct yu_tvled_source_frame *out_src,
                             float *scratch_rgba32f,
                             size_t scratch_floats);

bool yu_tvled_pack_reconstructed(struct yu_tvled_backend *b,
                                 struct yu_output_manager *mgr,
                                 const struct yu_tvled_source_frame *src,
                                 const uint8_t *packet_bytes,
                                 uint32_t packet_count,
                                 struct yu_tvled_carrier_surface *out_carrier,
                                 uint8_t *out_bgra8,
                                 size_t out_bgra8_bytes);

struct yu_present_finish_result yu_tvled_finish_present(
    struct yu_tvled_backend *b,
    struct yu_output_manager *mgr,
    const struct yu_tvled_carrier_surface *carrier,
    int32_t present_hr,
    bool metadata_commit_ok);

#ifdef __cplusplus
}
#endif
