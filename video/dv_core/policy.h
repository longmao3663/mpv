/*
 * DV Core mutually-exclusive mapping & TV-led routing policy (03 §3.7).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "video/dv_core/identity.h"

#ifdef __cplusplus
extern "C" {
#endif

enum dv_mapper_kind {
    DV_MAPPER_NONE       = 0,
    DV_MAPPER_NATIVE     = 1,
    DV_MAPPER_CB1_REF    = 2,
    DV_MAPPER_HDR210     = 3,
    DV_MAPPER_CB1_MASTER = 4,
    DV_MAPPER_SUPPRESS   = 5,
};

enum dv_route_mode {
    DV_ROUTE_AUTO          = 0,
    DV_ROUTE_MANUAL        = 1,
    DV_ROUTE_SPLIT         = 2,
    DV_ROUTE_FALLBACK      = 3,
    DV_ROUTE_TV_LED_INTENT = 4,
};

enum dv_ordinary_engine_pref {
    DV_ENGINE_PREF_AUTO        = 0,
    DV_ENGINE_PREF_NATIVE      = 1,
    DV_ENGINE_PREF_CB1_SDR     = 2,
    DV_ENGINE_PREF_CB1_HDR10   = 3,
    DV_ENGINE_PREF_HDR210      = 4,
};

enum dv_transfer_kind {
    DV_TRC_UNKNOWN = 0,
    DV_TRC_SDR     = 1,
    DV_TRC_PQ      = 2,
    DV_TRC_HLG     = 3,
};

/* User preferences are strictly decoupled (Q16). */
struct dv_route_prefs {
    enum dv_ordinary_engine_pref ordinary_engine;
    bool tv_led_preferred;
    bool split_screen;
    bool auto_match_refresh_rate; /* Never implicitly enabled by route selection. */
};

struct dv_route_caps {
    bool cb1_ref_available;
    bool cb1_hdr10_available;
    bool cb1_master_available;
    bool hdr210_available;
    bool hdr210_p5_uhd_supported;
    bool tv_led_link_admitted;
    bool hdr10_needs_tone_mapping;
};

struct dv_route_input {
    enum dv_source_kind declared_source;
    enum dv_source_kind actual_frame_source;
    enum dv_transfer_kind bl_transfer;
    bool frame_has_rpu;
    bool rpu_valid;
    bool has_el;
    bool layered;
    bool hdr10_compatible_bl;
    bool input_already_mapped_by_hdr210; /* Guard: must NEVER feed CB1 Master. */
    bool popup_only_change;
    bool dynamic_content_switch;
    bool is_hdr_display_target;
    uint64_t param_revision;
};

/* Preserved user playback state across dynamic content switch. */
struct dv_preserved_playback_state {
    bool paused;
    int audio_track_id;
    bool muted;
    double volume;
    int subtitle_track_id;
};

struct dv_render_decision {
    enum dv_mapper_kind mapper;
    enum dv_route_mode route_mode;
    enum dv_transfer_kind output_transfer;
    bool suppress_picture;
    bool tv_led_source_domain_intent;
    bool reset_stale_metadata;
    bool keep_previous_route;
    bool mutual_exclusion_ok;
    bool allow_hdr210_prefilter;
    bool force_pq_disallowed;
    bool auto_refresh_rate_touched;
    bool tv_led_pref_preserved;
    bool ordinary_pref_preserved;
    const char *degrade_reason;
};

struct dv_render_decision dv_select_route(const struct dv_route_input *in,
                                          const struct dv_route_prefs *prefs,
                                          const struct dv_route_caps *caps,
                                          const struct dv_render_decision *prev);

bool dv_route_assert_exclusive(const struct dv_render_decision *d,
                               bool input_already_mapped_by_hdr210);

const char *dv_mapper_kind_name(enum dv_mapper_kind m);
const char *dv_route_mode_name(enum dv_route_mode m);
const char *dv_ordinary_engine_pref_name(enum dv_ordinary_engine_pref p);
const char *dv_transfer_kind_name(enum dv_transfer_kind t);

#ifdef __cplusplus
}
#endif
