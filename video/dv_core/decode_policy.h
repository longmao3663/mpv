/*
 * Dual-layer independent decode policy, surface pool accounting,
 * and single-layer fault recovery (03 §3.8 / P4D / P4-08).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum dv_decode_pref {
    DV_DEC_PREF_AUTO         = 0,
    DV_DEC_PREF_SOFTWARE     = 1,
    DV_DEC_PREF_D3D11VA      = 2,
    DV_DEC_PREF_D3D11VA_COPY = 3,
};

enum dv_actual_decoder {
    DV_ACTUAL_DEC_NONE         = 0,
    DV_ACTUAL_DEC_UNKNOWN      = 1,
    DV_ACTUAL_DEC_SOFTWARE     = 2,
    DV_ACTUAL_DEC_D3D11VA      = 3,
    DV_ACTUAL_DEC_D3D11VA_COPY = 4,
    DV_ACTUAL_DEC_VAAPI        = 5,
    DV_ACTUAL_DEC_VAAPI_COPY   = 6,
};

enum dv_surface_transfer {
    DV_XFER_NONE           = 0,
    DV_XFER_UNKNOWN        = 1,
    DV_XFER_CPU            = 2,
    DV_XFER_NATIVE_SURFACE = 3,
    DV_XFER_COPYBACK       = 4,
};

struct dv_layer_decode_caps {
    bool d3d11va_supported;
    bool d3d11va_copy_supported;
    bool surface_budget_ok;
    bool format_and_crop_ok;
    bool same_device_sync_ok;
};

struct dv_layer_decode_state {
    enum dv_decode_pref requested;
    enum dv_actual_decoder actual;
    enum dv_surface_transfer transfer;
    uint64_t decode_gen;
    const char *reason;
};

struct dv_dual_decode_state {
    struct dv_layer_decode_state bl;
    struct dv_layer_decode_state el;
    bool el_present;
    bool mixed_combo_valid;
    bool device_lost;
};

/* Surface pool accounting with shared-surface deduplication. */
#define DV_MAX_POOL_SURFACES 64

struct dv_surface_ref {
    uint64_t surface_id;
    uint32_t owner_mask; /* bit 0: ref_frames, bit 1: reorder, bit 2: pair_q, bit 3: gpu_inflight, bit 4: redraw */
};

struct dv_surface_pool_report {
    uint32_t unique_surfaces;
    uint32_t raw_references;
    uint32_t budget_limit;
    bool within_budget;
};

void dv_dual_decode_init(struct dv_dual_decode_state *st);
void dv_dual_decode_plan(struct dv_dual_decode_state *st,
                         enum dv_decode_pref bl_req,
                         enum dv_decode_pref el_req,
                         bool el_present,
                         const struct dv_layer_decode_caps *bl_caps,
                         const struct dv_layer_decode_caps *el_caps);

/* Single-layer fault rebuild increments ONLY the affected layer's decode_gen. */
void dv_dual_decode_handle_layer_fault(struct dv_dual_decode_state *st,
                                       bool is_el,
                                       bool copyback_ok,
                                       const char *reason);

/* Device loss invalidates both layers and bumps both decode_gen counters. */
void dv_dual_decode_handle_device_loss(struct dv_dual_decode_state *st);

struct dv_surface_pool_report dv_surface_pool_account(
    const struct dv_surface_ref *refs,
    size_t count,
    uint32_t budget_limit);

const char *dv_decode_pref_name(enum dv_decode_pref p);
const char *dv_actual_decoder_name(enum dv_actual_decoder d);
const char *dv_surface_transfer_name(enum dv_surface_transfer t);

#ifdef __cplusplus
}
#endif
