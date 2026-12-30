/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "config.h"
#include "adapter.h"
#include <stdlib.h>
#include <math.h>
#if HAVE_CB1_D3D11_ADAPTER
#include <libplacebo/d3d11.h>
#include <dvbridge_sdr_d3d11.h>
#include <dvbridge_placebo.h>
#include "common/cb1_native_stack_abi.h"
#else
#include <dlfcn.h>
#include <EGL/egl.h>
#include <libplacebo/opengl.h>
#endif
#include <libplacebo/shaders/colorspace.h>
#include <libavutil/dovi_meta.h>
#include <libavcodec/avcodec.h>
#if !HAVE_CB1_D3D11_ADAPTER
#include <dvbridge_render.h>
#endif
#include <dvbridge_metadata_bounds.h>
#if HAVE_HDR210
#include <hdr210_gpu_common.h>
#endif

struct mp_cb1 {
    pl_gpu gpu;
#if HAVE_CB1_D3D11_ADAPTER
    struct dvbridge_sdr_d3d11 *renderer;
#else
    EGLContext context;
    struct dvbridge_renderer *renderer;
#endif
    struct cb1_host guard;
    struct dvbridge_identity identity;
    pl_tex prepared_target; // non-owning; exact target only
    struct mp_cb1_render_receipt receipt;
    bool failed;
};

#if !HAVE_CB1_D3D11_ADAPTER
static bool matched_provider(void *anchor, const char *marker)
{
    Dl_info info, found;
    if (!dladdr(anchor, &info) || !info.dli_fname)
        return false;
    void *handle = dlopen(info.dli_fname, RTLD_LAZY | RTLD_NOLOAD);
    if (!handle)
        return false;
    uint64_t (*query)(void) = (uint64_t (*)(void))dlsym(handle, marker);
    bool ok = query && dladdr((void *)query, &found) &&
              found.dli_fbase == info.dli_fbase &&
              query() == av_dovi_cb1_metadata_abi_expected();
    dlclose(handle);
    return ok;
}
#endif

bool mp_cb1_stack_abi_supported(void)
{
#if HAVE_CB1_D3D11_ADAPTER
    return mp_cb1_native_stack_abi_supported();
#else
    // Stock libs can share SONAME/version. Both the actual decoder producer
    // and metadata utility provider used by this process must carry the marker.
    bool ff_ok = matched_provider((void *)av_dovi_alloc, "av_dovi_cb1_metadata_abi") &&
                 matched_provider((void *)avcodec_version, "avcodec_dovi_cb1_metadata_abi");
#if HAVE_HDR210
    // HDR210 also passes libplacebo structs across its ABI boundary. Refuse
    // the entire modified-stack player, even in native mode, if its SDK
    // wasn't compiled for the exact layout of the active LP provider.
    const uint64_t hdr210_expected =
        ((uint64_t)sizeof(struct pl_render_params) << 32) |
        ((uint64_t)sizeof(struct pl_dovi_metadata) << 16) |
        sizeof(struct pl_color_map_params);
    if (hdr210_gpu_cb1_libplacebo_abi() != hdr210_expected)
        return false;
#endif
    return ff_ok && pl_cb1_curve_abi() == PL_CB1_CURVE_ABI &&
           pl_cb1_processing_abi() == PL_CB1_PROCESSING_ABI &&
           pl_cb1_chroma_filter_abi() == PL_CB1_CHROMA_FILTER_API &&
           pl_cb1_expert_tone_abi() == PL_CB1_EXPERT_TONE_ABI &&
           pl_cb1_dovi_reference_abi() == PL_CB1_DOVI_REFERENCE_ABI &&
           pl_cb1_fel_filter_abi() == PL_CB1_FEL_FILTER_API;
#endif
}

bool mp_cb1_runtime_supported(pl_gpu gpu)
{
#if HAVE_CB1_D3D11_ADAPTER
    pl_d3d11 device = gpu ? pl_d3d11_get(gpu) : NULL;
    return device && !device->software && mp_cb1_stack_abi_supported() && !pl_gpu_is_failed(gpu);
#else
    return gpu && pl_opengl_get(gpu) && gpu->glsl.gles &&
           mp_cb1_stack_abi_supported() && !pl_gpu_is_failed(gpu);
#endif
}

struct mp_cb1 *mp_cb1_create(pl_gpu gpu, enum mp_cb1_output output)
{
    // Compiled default-off. CB1's default Core build links GLES directly;
    // native GL/Vulkan forwarding or separately created contexts are not admitted.
#if HAVE_CB1_D3D11_ADAPTER
    if ((output != MP_CB1_SDR && output != MP_CB1_HDR10) ||
        dvbridge_d3d11_reference_hdr10_contract()!=1 ||
        dvbridge_d3d11_active_area_contract()!=1 || !mp_cb1_runtime_supported(gpu))
        return NULL;
#else
    if (output != MP_CB1_SDR && output != MP_CB1_HDR10)
        return NULL;
    if (!mp_cb1_runtime_supported(gpu) || eglGetCurrentContext() == EGL_NO_CONTEXT)
        return NULL;
#endif
    struct mp_cb1 *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
#if HAVE_CB1_D3D11_ADAPTER
    s->renderer = dvbridge_sdr_d3d11_create(gpu);
#else
    s->renderer = dvbridge_renderer_create(gpu);
#endif
    if (!s->renderer) {
        free(s);
        return NULL;
    }
    s->gpu = gpu;
#if !HAVE_CB1_D3D11_ADAPTER
    s->context = eglGetCurrentContext();
#endif
    cb1_host_init(&s->guard);
    return s;
}

static bool full_source(const struct pl_frame *f, int *w, int *h)
{
    if (!f || f->num_planes < 1 || f->num_planes > 4 ||
        f->num_overlays || f->rotation || f->icc || f->profile.len || f->lut ||
        f->acquire || f->release)
        return false;
    pl_tex tex = f->planes[0].texture;
    if (!tex)
        return false;
    *w = tex->params.w;
    *h = tex->params.h;
    return *w > 0 && *h > 0 && f->crop.x0 == 0 && f->crop.y0 == 0 &&
           ((f->crop.x1 == *w && f->crop.y1 == *h) ||
            (f->crop.x1 == 0 && f->crop.y1 == 0));
}

const char *mp_cb1_result_reason(enum mp_cb1_result result)
{
    switch (result) {
    case MP_CB1_UNAVAILABLE: return "CB1 context or candidate unavailable";
    case MP_CB1_GPU_LOST: return "CB1 GPU lost";
    case MP_CB1_SOURCE_REJECTED: return "CB1 source geometry, encoding or texture rejected";
    case MP_CB1_METADATA_REJECTED: return "CB1 original RPU metadata rejected";
    case MP_CB1_FEL_REJECTED: return "CB1 requires valid exact FEL association";
    case MP_CB1_TARGET_REJECTED: return "CB1 actual target encoding/range or bit depth rejected";
    case MP_CB1_POLICY_REJECTED: return "CB1 display profile or policy rejected";
    case MP_CB1_HOST_REJECTED: return "CB1 host admission rejected";
    case MP_CB1_RGB_FAILED: return "CB1 RGB reconstruction failed";
    case MP_CB1_RESOLVE_FAILED: return "CB1 output policy resolve failed";
    case MP_CB1_RECEIPT_REJECTED: return "CB1 exact resolved output receipt mismatch";
    case MP_CB1_PREPARED: return "CB1 prepared";
    }
    return "CB1 unknown failure";
}

const char *mp_cb1_layer_name(enum mp_cb1_layer layer)
{
    switch (layer) {
    case MP_CB1_SINGLE: return "single";
    case MP_CB1_MEL: return "MEL";
    case MP_CB1_FEL: return "FEL";
    }
    return "unknown";
}

static enum mp_cb1_result cb1_prepare_mapped(struct mp_cb1 *s, const struct mp_cb1_picture *p,
                                 struct cb1_host_ticket *ticket)
{
    if (!s || s->failed || !p || !ticket || s->prepared_target ||
#if HAVE_CB1_D3D11_ADAPTER
        (p->output != MP_CB1_SDR && p->output != MP_CB1_HDR10) || !mp_cb1_runtime_supported(s->gpu))
#else
        eglGetCurrentContext() != s->context)
#endif
        return MP_CB1_UNAVAILABLE;
    struct dvbridge_policy policy = { .revision = p->revision };
    int w, h, tw, th;
    if (!p->source_encoded || p->native_osd_or_lut ||
        !full_source(p->source, &w, &h) ||
        !full_source(p->target, &tw, &th) || p->target->num_planes != 1 ||
#if HAVE_CB1_D3D11_ADAPTER
        p->dst_x < 0 || p->dst_y < 0 || p->dst_w <= 0 || p->dst_h <= 0 ||
        p->dst_w > tw - p->dst_x || p->dst_h > th - p->dst_y ||
#else
        (int64_t)w * th != (int64_t)h * tw ||
#endif
        p->source->repr.sys != PL_COLOR_SYSTEM_DOLBYVISION ||
        p->source->color.transfer != PL_COLOR_TRC_PQ ||
        !p->source->repr.dovi ||
        !isfinite(p->pts) || !isfinite(p->el_pts) ||
        !p->revision || !isfinite(p->peak_nits) || !isfinite(p->black_nits))
        return MP_CB1_SOURCE_REJECTED;
    if (!p->metadata || !dvbridge_metadata_bounds(p->metadata, p->metadata_size))
        return MP_CB1_METADATA_REJECTED;

    const struct pl_frame *source = p->source;
    // Copy the descriptor, not pixels; the host must hold every imported plane
    // through completion. A matched decoded MEL frame is not an FEL residual.
    struct pl_frame admitted = *source;
    struct pl_frame admitted_el;
    admitted.crop = (pl_rect2df){0, 0, w, h};
    const AVDOVIMetadata *metadata = p->metadata;
    const AVDOVIRpuDataHeader *header = av_dovi_get_header(metadata);
    if (header->disable_residual_flag != 0 && header->disable_residual_flag != 1)
        return MP_CB1_METADATA_REJECTED;
    // Residual-enabled header alone does not imply FEL. MEL uses identity
    // NLQ and requires no residual reconstruction. Use CB1's exact validated
    // metadata predicate, then independently check its mapped NLQ result.
    bool mel = dvbridge_dv_is_mel(metadata);
    bool fel = !header->disable_residual_flag && !mel;
    const bool associated = p->el_matched && source->enhancement_layer;
    bool pair_abi_verified = false;
    if (p->pair_desc) {
        uint32_t reject_code = DVBRIDGE_PAIR_OK;
        if (!dvbridge_pair_validate_desc(p->pair_desc, fel, &reject_code))
            return fel ? MP_CB1_FEL_REJECTED : MP_CB1_SOURCE_REJECTED;
        pair_abi_verified = true;
    }
    int ew = 0, eh = 0;
    if (associated) {
        const struct pl_frame *el = source->enhancement_layer;
        if (el->num_planes > 0 && el->planes[0].texture) {
            ew = el->planes[0].texture->params.w;
            eh = el->planes[0].texture->params.h;
        }
        if (fel && !full_source(el, &ew, &eh))
            return MP_CB1_FEL_REJECTED;
    }
    if (fel && (!p->el_matched || !source->enhancement_layer ||
                (!pair_abi_verified && p->pts != p->el_pts)))
        return MP_CB1_FEL_REJECTED;
    if (fel) {
        // mpv leaves EL crop all-zero (the libplacebo full-raster sentinel).
        // Normalize the descriptor explicitly for CB1; do not mutate the queue.
        admitted_el = *source->enhancement_layer;
        admitted_el.crop = (pl_rect2df){0, 0, ew, eh};
        admitted.enhancement_layer = &admitted_el;
    } else {
        admitted.enhancement_layer = NULL;
    }
    pl_tex dst = p->target->planes[0].texture;
    for (int n = 0; n < admitted.num_planes; n++)
        if (!admitted.planes[n].texture || admitted.planes[n].texture == dst)
            return MP_CB1_SOURCE_REJECTED;
    if (admitted.enhancement_layer)
        for (int n = 0; n < admitted.enhancement_layer->num_planes; n++)
            if (!admitted.enhancement_layer->planes[n].texture ||
                admitted.enhancement_layer->planes[n].texture == dst)
                return MP_CB1_FEL_REJECTED;
    struct dvbridge_color checked;
    if (!dvbridge_map_color(&checked, p->metadata, p->metadata_size, fel) ||
        checked.dovi.nlq_active != fel)
        return MP_CB1_METADATA_REJECTED;

    if (p->target->repr.sys != PL_COLOR_SYSTEM_RGB ||
        p->target->repr.levels != (p->limited ? PL_COLOR_LEVELS_LIMITED : PL_COLOR_LEVELS_FULL))
        return MP_CB1_TARGET_REJECTED;
    switch (p->output) {
    case MP_CB1_HDR10:
        if (p->bits < 10 || p->bits > 16 ||
            p->target->color.primaries != PL_COLOR_PRIM_BT_2020 ||
            p->target->color.transfer != PL_COLOR_TRC_PQ)
            return MP_CB1_TARGET_REJECTED;
#if HAVE_CB1_D3D11_ADAPTER
        if (p->bits!=10 || p->limited) return MP_CB1_TARGET_REJECTED;
        policy.mode = DVBRIDGE_MODE_STANDARD; // source-referenced HDR10, not Expert
#else
        policy.mode = DVBRIDGE_MODE_HDR10_EXPERT;
        if (p->panel != MP_CB1_PANEL_OLED && p->panel != MP_CB1_PANEL_LCD)
            return MP_CB1_POLICY_REJECTED;
        enum dvbridge_gamut gamut = p->gamut == MP_CB1_GAMUT_BT709 ? DVBRIDGE_GAMUT_BT709 :
                                    p->gamut == MP_CB1_GAMUT_P3_D65 ? DVBRIDGE_GAMUT_P3_D65 :
                                    p->gamut == MP_CB1_GAMUT_BT2020 ? DVBRIDGE_GAMUT_BT2020 :
                                    DVBRIDGE_GAMUT_UNSET;
        if (!gamut)
            return MP_CB1_POLICY_REJECTED;
        policy.tv = (struct dvbridge_tv_profile){p->peak_nits,
            p->panel == MP_CB1_PANEL_OLED ? DVBRIDGE_PANEL_OLED : DVBRIDGE_PANEL_LCD, gamut};
        policy.expert_black_nits = p->black_nits;
        policy.expert_output_bits = p->bits;
        policy.expert_output_limited = p->limited;
#endif
        break;
    case MP_CB1_SDR:
        // Restricted explicit 2.2 power-law output. Never relabel sRGB.
        if (p->bits < 8 || p->bits > 16 ||
            p->target->color.primaries != PL_COLOR_PRIM_BT_709 ||
            p->target->color.transfer != PL_COLOR_TRC_GAMMA22)
            return MP_CB1_TARGET_REJECTED;
        policy.mode = DVBRIDGE_MODE_SDR;
        policy.sdr = (struct dvbridge_sdr_profile){.preset=DVBRIDGE_SDR_CUSTOM,
            .peak_nits=p->peak_nits, .gamma=2.2, .black_nits=p->black_nits,
            .gamut=DVBRIDGE_GAMUT_BT709};
        break;
    default:
        return MP_CB1_POLICY_REJECTED;
    }
    if (dvbridge_policy_validate(&policy) != DVBRIDGE_POLICY_VALID ||
#if HAVE_CB1_D3D11_ADAPTER
        (policy.mode != DVBRIDGE_MODE_SDR && policy.mode != DVBRIDGE_MODE_STANDARD))
#else
        !dvbridge_renderer_supports_mode(s->renderer, policy.mode))
#endif
        return MP_CB1_POLICY_REJECTED;
    const struct cb1_host_frame frame = {
        .source=fel ? CB1_HOST_DV_FEL : mel ? CB1_HOST_DV_MEL : CB1_HOST_DV_SINGLE,
        .encoding=CB1_HOST_SOURCE_ENCODED, .valid_rpu=true,
        .matched_el=fel && p->el_matched,
    };
    const struct cb1_host_caps caps = {
        .reference_abi_verified=true,
#if HAVE_CB1_D3D11_ADAPTER
        .reference_fel_supported=fel && mp_cb1_runtime_supported(s->gpu),
#else
        .reference_fel_supported=fel && dvbridge_renderer_supports_mode(s->renderer,
                                                                    DVBRIDGE_MODE_MASTER_REFERENCE),
#endif
    };
    if (cb1_host_prepare(&s->guard, CB1_HOST_REFERENCE, &frame, &caps, ticket) != CB1_HOST_OK)
        return MP_CB1_HOST_REJECTED;
    s->identity = (struct dvbridge_identity){ticket->epoch, ticket->sequence, p->revision};
    struct dvbridge_geometry geometry = {
        .source_width=w, .source_height=h,
#if HAVE_CB1_D3D11_ADAPTER
        .x=p->dst_x, .y=p->dst_y, .width=p->dst_w, .height=p->dst_h,
        .ignore_l5=p->ignore_l5,
#else
        .width=tw, .height=th,
#endif
        .target_width=tw, .target_height=th,
    };
    const double el_pts = (fel && !pair_abi_verified) ? p->el_pts : p->pts;
    const pl_tex tex = p->target->planes[0].texture;
    const bool flip = p->target->planes[0].flipped;
    bool rgb_ok, resolve_ok;
#if HAVE_CB1_D3D11_ADAPTER
    rgb_ok = dvbridge_sdr_d3d11_prepare(s->renderer,&policy,&s->identity,
                 &admitted,p->metadata,p->metadata_size,p->pts,el_pts,geometry);
    resolve_ok = rgb_ok && dvbridge_sdr_d3d11_resolve(s->renderer,tex,flip,p->limited,p->bits);
#else
    if (p->output == MP_CB1_HDR10) {
        rgb_ok = dvbridge_render_hdr10_policy_rgb(s->renderer, &policy, &s->identity,
                 &admitted, p->metadata, p->metadata_size, p->pts, el_pts, geometry);
        resolve_ok = rgb_ok && dvbridge_render_hdr10_policy_resolve(s->renderer, tex, flip, p->limited, p->bits);
    } else {
        rgb_ok = dvbridge_render_sdr_policy_rgb(s->renderer, &policy, &s->identity,
                 &admitted, p->metadata, p->metadata_size, p->pts, el_pts, geometry);
        resolve_ok = rgb_ok && dvbridge_render_sdr_policy_resolve(s->renderer, tex, flip, p->limited, p->bits);
    }
#endif
    // Deliberately synchronous conservative import retirement; no fabricated
    // reusable Vulkan/GL fences and no async texture reuse. A lost device must
    // quarantine the caller-owned targets/imports until graphics teardown.
    pl_gpu_finish(s->gpu);
    if (pl_gpu_is_failed(s->gpu)) {
        s->failed = true;
        cb1_host_finish(&s->guard, *ticket, false);
        return MP_CB1_GPU_LOST;
    }
#if HAVE_CB1_D3D11_ADAPTER
    const struct dvbridge_sdr_d3d11_receipt *out = dvbridge_sdr_d3d11_output(s->renderer);
#else
    const struct dvbridge_hdr10_policy_output *out = dvbridge_render_policy_output(s->renderer);
#endif
    if (!rgb_ok || !resolve_ok || !out ||
#if HAVE_CB1_D3D11_ADAPTER
        out->target != tex || out->surface[0] != tw || out->surface[1] != th ||
        out->video_rect[0] != p->dst_x || out->video_rect[1] != p->dst_y ||
        out->video_rect[2] != p->dst_x + p->dst_w ||
        out->video_rect[3] != p->dst_y + p->dst_h ||
        (out->l5_applied && (!out->l5_present || p->ignore_l5)) ||
        (!out->l5_present && (out->l5_margins[0] || out->l5_margins[1] ||
                              out->l5_margins[2] || out->l5_margins[3])) ||
        (p->output == MP_CB1_SDR && out->container.hdr.max_luma != (float)p->peak_nits) ||
#else
        !out->resolved || out->final_target != tex ||
#endif
        !dvbridge_identity_equal(&out->identity, &s->identity) ||
        out->container.primaries != p->target->color.primaries ||
        out->container.transfer != p->target->color.transfer ||
        out->fel_reconstructed != fel) {
#if HAVE_CB1_D3D11_ADAPTER
        dvbridge_sdr_d3d11_cancel(s->renderer);
#else
        dvbridge_render_policy_cancel(s->renderer);
#endif
        cb1_host_finish(&s->guard, *ticket, false);
        return !rgb_ok ? MP_CB1_RGB_FAILED :
               !resolve_ok ? MP_CB1_RESOLVE_FAILED : MP_CB1_RECEIPT_REJECTED;
    }
    s->receipt = (struct mp_cb1_render_receipt){
        .layer=fel ? MP_CB1_FEL : mel ? MP_CB1_MEL : MP_CB1_SINGLE,
        .el_associated=associated, .fel_reconstructed=out->fel_reconstructed,
        .bl_w=w, .bl_h=h, .el_w=ew, .el_h=eh,
        .metadata_size=p->metadata_size,
#if HAVE_CB1_D3D11_ADAPTER
        .sdr_peak_nits=out->container.hdr.max_luma,
        .l5_present=out->l5_present, .l5_applied=out->l5_applied,
        .l5_margins={out->l5_margins[0], out->l5_margins[1],
                     out->l5_margins[2], out->l5_margins[3]},
#endif
    };
    s->prepared_target = tex;
    return MP_CB1_PREPARED;
}

// CB1's synchronous D3D11 core needs imported original decoded textures,
// not a software copy. Take both render-facing frame leases first, then
// remove callbacks from the temporary descriptors so libplacebo cannot
// acquire either lease again during reconstruction.
enum mp_cb1_result mp_cb1_prepare(struct mp_cb1 *s, const struct mp_cb1_picture *p,
                                 struct cb1_host_ticket *ticket)
{
#if HAVE_CB1_D3D11_ADAPTER
    if (!s || !p || !p->source || !ticket)
        return MP_CB1_UNAVAILABLE;
    struct mp_cb1_picture mapped = *p;
    struct pl_frame bl = *p->source, el = {0};
    mapped.source = &bl;
    bool got_bl = false, got_el = false;
    void (*release_bl)(pl_gpu, struct pl_frame *) = bl.release;
    void (*release_el)(pl_gpu, struct pl_frame *) = NULL;
    enum mp_cb1_result result = MP_CB1_SOURCE_REJECTED;
    if (bl.acquire) {
        if (!release_bl)
            goto done;
        got_bl = true; // failed acquire may still need release
        if (!bl.acquire(s->gpu, &bl))
            goto done;
        bl.acquire = NULL;
        bl.release = NULL;
    }
    if (bl.enhancement_layer && p->el_matched && p->metadata &&
        dvbridge_metadata_bounds(p->metadata, p->metadata_size) &&
        !av_dovi_get_header(p->metadata)->disable_residual_flag &&
        !dvbridge_dv_is_mel(p->metadata)) {
        el = *bl.enhancement_layer;
        bl.enhancement_layer = &el;
        result = MP_CB1_FEL_REJECTED;
        release_el = el.release;
        if (el.acquire) {
            if (!release_el)
                goto done;
            got_el = true;
            if (!el.acquire(s->gpu, &el))
                goto done;
            el.acquire = NULL;
            el.release = NULL;
        }
    }
    result = cb1_prepare_mapped(s, &mapped, ticket);
done:
    // Even rejected partial acquisitions may have queued D3D11 work. Finish
    // before releasing the decoder surfaces; a lost device cannot be reused.
    // A successful cb1_prepare_mapped() already finished GPU work. Only
    // failed/partial admission needs this additional conservative drain.
    if ((got_bl || got_el) && result != MP_CB1_PREPARED)
        pl_gpu_finish(s->gpu);
    if (got_el)
        release_el(s->gpu, &el);
    if (got_bl)
        release_bl(s->gpu, &bl);
    return result;
#else
    return cb1_prepare_mapped(s, p, ticket);
#endif
}

bool mp_cb1_prepared_signal(const struct mp_cb1 *s, struct pl_color_space *color,
                            struct mp_cb1_render_receipt *receipt)
{
    if (!s || !s->prepared_target || !color)
        return false;
#if HAVE_CB1_D3D11_ADAPTER
    const struct dvbridge_sdr_d3d11_receipt *out = dvbridge_sdr_d3d11_output(s->renderer);
#else
    const struct dvbridge_hdr10_policy_output *out = dvbridge_render_policy_output(s->renderer);
#endif
    if (!out ||
#if HAVE_CB1_D3D11_ADAPTER
        out->target != s->prepared_target ||
#else
        !out->resolved || out->final_target != s->prepared_target ||
#endif
        !dvbridge_identity_equal(&out->identity, &s->identity))
        return false;
    *color = out->container;
    if (receipt)
        *receipt = s->receipt;
    // This value is the prepared RGB container, not physical output feedback.
    return true;
}

bool mp_cb1_presented(struct mp_cb1 *s, struct cb1_host_ticket ticket, pl_tex target,
                      bool accepted)
{
    if (!s || !s->prepared_target || target != s->prepared_target ||
        !s->guard.active || ticket.epoch != s->guard.pending.epoch ||
        ticket.sequence != s->guard.pending.sequence || ticket.mode != s->guard.pending.mode)
        return false;
    bool ok = cb1_host_finish(&s->guard, ticket, accepted);
    if (ok)
#if HAVE_CB1_D3D11_ADAPTER
        ok = dvbridge_sdr_d3d11_commit(s->renderer, &s->identity, target);
#else
        ok = dvbridge_render_policy_commit(s->renderer, &s->identity, target);
#endif
    if (!ok)
#if HAVE_CB1_D3D11_ADAPTER
        dvbridge_sdr_d3d11_cancel(s->renderer);
#else
        dvbridge_render_policy_cancel(s->renderer);
#endif
    s->prepared_target = NULL;
    return ok;
}

void mp_cb1_reset(struct mp_cb1 *s)
{
    if (!s || s->failed)
        return;
#if HAVE_CB1_D3D11_ADAPTER
    dvbridge_sdr_d3d11_reset(s->renderer);
#else
    dvbridge_render_policy_cancel(s->renderer);
    dvbridge_renderer_reset(s->renderer);
#endif
    cb1_host_discontinuity(&s->guard);
    s->prepared_target = NULL;
}

void mp_cb1_destroy(struct mp_cb1 *s)
{
    if (!s)
        return;
    // Caller has retained the current original GLES context and completed
    // display retirement (or explicitly torn down the failed device).
#if HAVE_CB1_D3D11_ADAPTER
    dvbridge_sdr_d3d11_destroy(s->renderer);
#else
    dvbridge_renderer_destroy(s->renderer);
#endif
    free(s);
}
