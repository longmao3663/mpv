/*
 * YU Player Core P6A+P6B source-domain overlay composition, pause redraw,
 * independent 4:2:2 carrier unpack verifier, and mode transition state machine.
 *
 * Pure C11, zero mpv-internal dependencies so it is independently unit-testable
 * under -std=c11 -O2 -Wall -Wextra -Werror.
 * ZERO real OS display mode switching calls anywhere in this module.
 */
#ifndef MPV_PLAYER_YU_OVERLAY_COMPOSE_H
#define MPV_PLAYER_YU_OVERLAY_COMPOSE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "player/yu/output_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

#define YU_OVERLAY_MAX_PENDING_COMMITS    1u
#define YU_OVERLAY_MAX_SOURCE_CACHE       1u
#define YU_OVERLAY_MAX_PENDING_SNAPSHOTS  1u

#define YU_REF_WHITE_UI_DEFAULT_NITS      203.0f
#define YU_REF_WHITE_SUB_DEFAULT_NITS     160.0f
#define YU_REF_WHITE_DISC_DEFAULT_NITS    100.0f

/* Strict Z-order (bottom to top; 05 §5.5, 02 §2.3, 04 §4.4). */
enum yu_layer_kind {
    YU_LAYER_VIDEO_BG = 0,       /* Background / confirmed bare video source */
    YU_LAYER_SUBTITLE_ASS,       /* Text subtitle (ASS) */
    YU_LAYER_SUBTITLE_PGS,       /* Bitmap subtitle (PGS - single-source deduped) */
    YU_LAYER_DISC_HDMV_IG,       /* HDMV Interactive Graphics / Popup */
    YU_LAYER_DISC_BDJ_ARGB,      /* BD-J ARGB graphic plane */
    YU_LAYER_DISC_STILL,         /* Disc still frame overlay */
    YU_LAYER_NATIVE_CONTROLS,    /* 4K native control bar */
    YU_LAYER_MODAL_PANEL,        /* Modal panel / confirmation */
    YU_LAYER_DIAGNOSTICS,        /* Read-only diagnostics overlay */
    YU_LAYER_COUNT
};

enum yu_alpha_mode {
    YU_ALPHA_PREMULTIPLIED = 0,
    YU_ALPHA_STRAIGHT = 1,
};

struct yu_rect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
};

/* Four strictly separated geometries (P6AB-contract-v1 §2.2). */
struct yu_overlay_geometries {
    struct yu_rect source_crop;
    struct yu_rect disc_coords;
    struct yu_rect subtitle_safe_rect;
    struct yu_rect output_viewport;
};

struct yu_layer_desc {
    enum yu_layer_kind kind;
    bool visible;
    bool required;
    enum yu_alpha_mode alpha_mode;
    float ref_white_nits;
    bool inherits_ui_ref_white;  /* ALWAYS false for disc layers */
    struct yu_rect rect;         /* Layer rect in its domain coordinates */
    /* Optional solid RGBA test color (for deterministic CPU reference compose) */
    float color_rgba[4];
    /* Optional full-rect pixel buffer (straight or premul RGBA32F, width*height*4) */
    const float *pixels_rgba32f;
    uint32_t pixels_width;
    uint32_t pixels_height;
};

/* Immutable read-only snapshot produced by snapshot_layers. */
struct yu_layer_snapshot {
    bool valid;
    char session_id[96];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t source_segment;
    uint64_t layer_revision;
    uint64_t geometry_revision;
    uint64_t redraw_seq;
    bool any_overlay_visible;
    bool popup_active;
    bool bdj_carries_pg;
    bool pg_demux_suppressed;
    struct yu_overlay_geometries geometries;
    struct yu_layer_desc layers[YU_LAYER_COUNT];
    uint32_t active_layer_count;
    enum yu_layer_kind active_z_order[YU_LAYER_COUNT];
};

struct yu_source_cache_meta {
    bool valid;
    char session_id[96];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t source_segment;
    uint64_t picture_id;
    int64_t source_pts_us;
    uint32_t width;
    uint32_t height;
    uint32_t source_l5_margins[4]; /* left, right, top, bottom */
    float *rgba32f_ro;             /* Optional cached pixel buffer (caller-owned or NULL) */
    size_t rgba32f_floats;
};

struct yu_carrier_verify_result {
    bool ok;
    bool crc_ok;
    bool packet_bytes_exact;
    bool chroma_pairs_legal;
    bool parity_ok;
    uint32_t packet_count;
    uint32_t crc_failures;
    uint32_t packet_byte_mismatches;
    uint32_t chroma_pair_violations;
    const char *error;
};

struct yu_overlay_compose_ctx {
    char session_id[96];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t source_segment;

    uint64_t layer_revision;
    uint64_t geometry_revision;
    uint64_t redraw_seq;
    uint64_t pause_redraw_count;
    uint64_t mode_switch_count;
    uint64_t pg_dedup_dropped_count;
    uint64_t post_pack_draw_rejected;
    uint64_t fel_reconstruct_count;

    bool bdj_carries_pg;
    bool overlay_presented_visible;
    bool l5_full_canvas_active;
    bool l5_refresh_flag;
    uint32_t active_l5_margins[4];
    uint32_t source_l5_margins[4];

    bool byte_exact_no_overlay;
    bool last_carrier_unpack_ok;
    bool post_pack_draw_forbidden; /* ALWAYS true */
    bool disc_inherits_ui_ref_white; /* ALWAYS false */

    bool ordinary_fallback_active;
    char overlay_fallback_reason[96];
    bool subtitles_preserved;
    bool controls_preserved;
    bool user_prefs_preserved;

    /* Resource cap tracking (max 1 each) */
    bool has_pending_commit;
    bool has_pending_snapshot;

    struct yu_overlay_geometries geometries;
    struct yu_layer_desc live_layers[YU_LAYER_COUNT];
    struct yu_layer_snapshot pending_snapshot;
    struct yu_source_cache_meta source_cache;

    /* Last confirmed media frame identity (unchanged by pause redraws) */
    bool has_confirmed_frame;
    uint64_t last_confirmed_picture_id;
    int64_t last_confirmed_pts_us;
};

const char *yu_layer_kind_name(enum yu_layer_kind kind);
bool yu_parse_layer_kind(const char *name, enum yu_layer_kind *out_kind);
bool yu_layer_is_disc(enum yu_layer_kind kind);
bool yu_layer_is_subtitle(enum yu_layer_kind kind);
bool yu_layer_is_ui(enum yu_layer_kind kind);
float yu_layer_default_ref_white(enum yu_layer_kind kind);

uint32_t yu_crc32_ieee(const uint8_t *data, size_t len);

void yu_overlay_compose_init(struct yu_overlay_compose_ctx *ctx,
                             const char *session_id,
                             uint64_t timeline_epoch,
                             uint64_t output_epoch,
                             uint64_t source_segment);

/* Layer mutations: clearing ANY layer strictly bumps layer_revision. */
bool yu_overlay_compose_set_layer(struct yu_overlay_compose_ctx *ctx,
                                  const struct yu_layer_desc *desc,
                                  bool bdj_carries_pg);
bool yu_overlay_compose_clear_layer(struct yu_overlay_compose_ctx *ctx,
                                    enum yu_layer_kind kind);
void yu_overlay_compose_clear_all(struct yu_overlay_compose_ctx *ctx);

void yu_overlay_compose_set_geometries(struct yu_overlay_compose_ctx *ctx,
                                       const struct yu_overlay_geometries *geom);

/* Lifecycle invalidation hooks (P6AB-contract-v1 §2.4). */
void yu_overlay_compose_on_seek(struct yu_overlay_compose_ctx *ctx,
                                uint64_t new_timeline_epoch);
void yu_overlay_compose_on_segment_change(struct yu_overlay_compose_ctx *ctx,
                                          uint64_t new_segment);
void yu_overlay_compose_on_output_epoch_change(struct yu_overlay_compose_ctx *ctx,
                                               uint64_t new_output_epoch);

/* Snapshot immutable layer set in strict Z-order with PG single-source dedup. */
bool yu_overlay_snapshot_layers(struct yu_overlay_compose_ctx *ctx,
                                struct yu_layer_snapshot *out_snap);

/* Confirmed no-overlay source image cache (max 1 entry, never double-FEL). */
bool yu_overlay_cache_confirmed_source(struct yu_overlay_compose_ctx *ctx,
                                       uint64_t picture_id,
                                       int64_t source_pts_us,
                                       uint32_t width,
                                       uint32_t height,
                                       const uint32_t l5_margins[4],
                                       float *rgba32f_ro,
                                       size_t rgba32f_floats,
                                       bool is_new_fel_reconstruct);

/* Build ETSI GS CCM 001 CRC-protected metadata packets with L5 overlay control. */
bool yu_overlay_build_l5_packets(const uint32_t source_margins[4],
                                 bool overlay_visible,
                                 bool refresh_flag,
                                 uint8_t packet_id,
                                 uint8_t out_packets[128],
                                 uint32_t *out_packet_count);

/* Reference source-domain alpha composition (strict Z-order, premul/straight,
 * layered ref white, source L5 mask on video only, overlay visible in bars). */
bool yu_overlay_compose_source_domain(const struct yu_layer_snapshot *snap,
                                      const float *bare_src_rgba32f,
                                      uint32_t width,
                                      uint32_t height,
                                      const uint32_t source_l5_margins[4],
                                      float *out_rgba32f);

/* Exact 4:2:2 horizontal pixel-pair carrier pack (mirrors tvled_carrier.hlsl). */
bool yu_carrier_pack_422(const float *src_rgba32f,
                         uint32_t width,
                         uint32_t height,
                         const uint8_t *packet_bytes,
                         uint32_t packet_count,
                         uint8_t *out_bgra8,
                         size_t out_bgra8_bytes);

/* Independent carrier unpack & integrity verifier:
 * - Unpacks 12-bit (Y, C) words from BGRA8
 * - Extracts packet bits via parity XOR and checks IEEE CRC-32 == 0
 * - Verifies exact byte match vs expected packet_bytes
 * - Verifies 4:2:2 horizontal pixel-pair chroma legality */
struct yu_carrier_verify_result yu_carrier_unpack_and_verify(
    const uint8_t *bgra8,
    uint32_t width,
    uint32_t height,
    const uint8_t *expected_packets,
    uint32_t packet_count);

/* Compare non-packet pixels against bare carrier (for post-hide restoration check). */
bool yu_carrier_compare_non_packet_pixels(const uint8_t *a_bgra8,
                                          const uint8_t *b_bgra8,
                                          uint32_t width,
                                          uint32_t height,
                                          uint32_t packet_count,
                                          uint32_t *out_diff_pixels);

/* Explicitly reject any post-pack draw attempt on a packed carrier. */
bool yu_overlay_reject_post_pack_draw(struct yu_overlay_compose_ctx *ctx,
                                      const char *op_name);

/* Execute a full pause same-frame redraw against the cached confirmed source:
 * snapshot -> L5 metadata -> source-domain compose -> 4:2:2 pack ->
 * independent unpack verify -> DisplayOutputManager stage/finish (no PTS advance). */
bool yu_overlay_execute_pause_redraw(struct yu_overlay_compose_ctx *ctx,
                                     struct yu_output_manager *mgr,
                                     uint64_t swapchain_id,
                                     const float *bare_src_rgba32f,
                                     uint32_t width,
                                     uint32_t height,
                                     const char **out_err);

/* P6B mode transition helpers. */
bool yu_overlay_popup_toggle(struct yu_overlay_compose_ctx *ctx,
                             struct yu_output_manager *mgr,
                             bool visible,
                             const char **out_err);

bool yu_overlay_fail_to_ordinary(struct yu_overlay_compose_ctx *ctx,
                                 struct yu_output_manager *mgr,
                                 const char *reason);

bool yu_overlay_verify_no_overlay_byte_exact(struct yu_overlay_compose_ctx *ctx,
                                             const float *bare_src_rgba32f,
                                             uint32_t width,
                                             uint32_t height,
                                             const uint32_t source_l5_margins[4]);

#ifdef __cplusplus
}
#endif

#endif /* MPV_PLAYER_YU_OVERLAY_COMPOSE_H */
