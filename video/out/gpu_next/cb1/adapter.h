/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <libplacebo/renderer.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <dv_host.h>
#include <dvbridge_pair_abi.h>

struct mp_cb1;
enum mp_cb1_panel { MP_CB1_PANEL_UNSET, MP_CB1_PANEL_OLED, MP_CB1_PANEL_LCD };
enum mp_cb1_gamut { MP_CB1_GAMUT_UNSET, MP_CB1_GAMUT_BT709, MP_CB1_GAMUT_P3_D65, MP_CB1_GAMUT_BT2020 };
enum mp_cb1_output { MP_CB1_OFF, MP_CB1_SDR, MP_CB1_HDR10 };
enum mp_cb1_result {
    MP_CB1_UNAVAILABLE, MP_CB1_PREPARED, MP_CB1_GPU_LOST,
    MP_CB1_SOURCE_REJECTED, MP_CB1_METADATA_REJECTED, MP_CB1_FEL_REJECTED,
    MP_CB1_TARGET_REJECTED, MP_CB1_POLICY_REJECTED, MP_CB1_HOST_REJECTED,
    MP_CB1_RGB_FAILED, MP_CB1_RESOLVE_FAILED, MP_CB1_RECEIPT_REJECTED,
};
enum mp_cb1_layer { MP_CB1_SINGLE, MP_CB1_MEL, MP_CB1_FEL };
struct mp_cb1_render_receipt {
    enum mp_cb1_layer layer;
    bool el_associated, fel_reconstructed;
    int bl_w, bl_h, el_w, el_h;
    size_t metadata_size;
    // Nominal Windows SDR mapping target from the resolved frame, not display nits.
    float sdr_peak_nits;
    bool l5_present, l5_applied;
    unsigned l5_margins[4]; // source raster pixels in left, right, top, bottom order
};
const char *mp_cb1_result_reason(enum mp_cb1_result result);
const char *mp_cb1_layer_name(enum mp_cb1_layer layer);

struct mp_cb1_picture {
    const struct pl_frame *source, *target; // original planes, actual swapchain target
    const void *metadata; // original aligned AVDOVIMetadata, not pl_dovi_metadata
    size_t metadata_size;
    double pts, el_pts;
    bool source_encoded, el_matched; // verified by decoder/host, not container declaration
    const struct dvbridge_pair_desc *pair_desc; // optional versioned pair identity (preferred)
    int dst_x, dst_y, dst_w, dst_h; // physical output rectangle, not decoded crop
    bool ignore_l5;
    bool native_osd_or_lut; // any active overlay/processing unsupported in first stage
    enum mp_cb1_output output;
    unsigned bits;
    bool limited;
    double peak_nits, black_nits;
    enum mp_cb1_panel panel; // explicit user/display profile, never inferred
    enum mp_cb1_gamut gamut;
    uint64_t revision;
};

// Required before initialization of any CB1-stack player, even native mode.
bool mp_cb1_stack_abi_supported(void);
// Runtime FFmpeg provider is checked by the explicit CB1 ABI marker.
bool mp_cb1_runtime_supported(pl_gpu gpu);
struct mp_cb1 *mp_cb1_create(pl_gpu gpu, enum mp_cb1_output output);
bool mp_cb1_prepared_signal(const struct mp_cb1 *, struct pl_color_space *color,
                            struct mp_cb1_render_receipt *receipt);
enum mp_cb1_result mp_cb1_prepare(struct mp_cb1 *, const struct mp_cb1_picture *,
                                 struct cb1_host_ticket *ticket);
bool mp_cb1_presented(struct mp_cb1 *, struct cb1_host_ticket, pl_tex target,
                      bool accepted);
void mp_cb1_reset(struct mp_cb1 *);
void mp_cb1_destroy(struct mp_cb1 *);
