/* SPDX-License-Identifier: GPL-2.0-or-later
 * Single-frame, opaque original-DV, native swapchain adapter.
 * Included by video.c to retain ownership of the existing frame queue.
 */
#if HAVE_CB1_D3D11_ADAPTER
#include "placement.h"
static DXGI_HDR_METADATA_HDR10 hdr210_pack_metadata(const struct pl_hdr_metadata *hdr);
static void cb1_clear_hdr10(struct mppl_video *p) {
    if (p->cb1_sent_hdr10 && p->ra_ctx && ra_is_d3d11(p->ra_ctx->ra)) {
        ra_d3d11_ctx_set_hdr10_metadata(p->ra_ctx, NULL);
        p->cb1_sent_hdr10=false;
    }
}
// Confirm display, buffer and metadata independently of the requested target.
static bool cb1_bind_hdr10(struct mppl_video *p, const struct pl_color_space *color)
{
    if (!p->ra_ctx || !ra_is_d3d11(p->ra_ctx->ra) ||
        !ra_d3d11_ctx_can_request_cb1_hdr10(p->ra_ctx) ||
        color->transfer!=PL_COLOR_TRC_PQ || color->primaries!=PL_COLOR_PRIM_BT_2020 ||
        !(color->hdr.max_luma>=1 && color->hdr.max_luma<=10000) ||
        !pl_primaries_valid(&color->hdr.prim)) return false;
    IDXGISwapChain *sc=ra_d3d11_ctx_get_swapchain(p->ra_ctx);
    DXGI_SWAP_CHAIN_DESC d;
    bool actual=sc && SUCCEEDED(IDXGISwapChain_GetDesc(sc,&d)) &&
        d.BufferDesc.Format==DXGI_FORMAT_R10G10B10A2_UNORM;
    SAFE_RELEASE(sc);
    if (!actual || !ra_d3d11_ctx_set_output_space(p->ra_ctx,DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020))
        return false;
    DXGI_HDR_METADATA_HDR10 meta=hdr210_pack_metadata(&color->hdr);
    if (!meta.MaxMasteringLuminance || ra_d3d11_ctx_set_hdr10_metadata(p->ra_ctx,&meta)!=S_OK)
        return false;
    p->cb1_sent_hdr10=true;
    return true;
}
#endif
static bool cb1_reject(struct mppl_video *p, const char *reason)
{
#if HAVE_CB1_D3D11_ADAPTER
    cb1_clear_hdr10(p);
#endif
    // An explicit error frame cannot advertise an earlier committed image.
    p->cb1_cached = false;
    if (p->cb1_error != reason)
        MP_ERR(p, "Requested CB1 Reference unavailable: %s (not native/MADVR)\n", reason);
    p->cb1_error = reason;
    return false;
}

static void cb1_route_reset(struct mppl_video *p)
{
#if HAVE_CB1_D3D11_ADAPTER
    cb1_clear_hdr10(p);
#endif
    if (p->cb1)
        mp_cb1_reset(p->cb1);
    p->cb1_cached = false;
    p->cb1_pending = false;
    p->cb1_pending_target = NULL;
    p->cb1_picture_id = 0;
    p->cb1_error = NULL;
}

static void cb1_route_destroy(struct mppl_video *p)
{
    cb1_route_reset(p);
    if (p->cb1)
        mp_cb1_destroy(p->cb1);
    p->cb1 = NULL;
    p->cb1_attempted = false;
    pl_tex_destroy(p->gpu, &p->cb1_cache);
}

static void cb1_route_update(struct mppl_video *p)
{
    struct gl_next_opts *opts = p->next_opts;
    if (p->cb1_mode == opts->cb1_reference &&
        p->cb1_peak == opts->cb1_peak && p->cb1_black == opts->cb1_black &&
        p->cb1_panel == opts->cb1_panel && p->cb1_gamut == opts->cb1_gamut &&
#if HAVE_CB1_D3D11_ADAPTER
        p->cb1_active_area == opts->cb1_active_area &&
#endif
        p->cb1_assume_gamma22 == opts->cb1_assume_gamma22)
        return;
    cb1_route_destroy(p);
    p->cb1_mode = opts->cb1_reference;
    p->cb1_peak = opts->cb1_peak;
    p->cb1_black = opts->cb1_black;
#if HAVE_CB1_D3D11_ADAPTER
    p->cb1_active_area = opts->cb1_active_area;
#endif
    p->cb1_panel = opts->cb1_panel;
    p->cb1_gamut = opts->cb1_gamut;
    p->cb1_assume_gamma22 = opts->cb1_assume_gamma22;
    if (p->cb1_revision == UINT64_MAX) {
        cb1_reject(p, "policy identity exhausted");
        return;
    }
    p->cb1_revision++;
    if (p->cb1_mode != MP_CB1_OFF && p->hdr210_vo) {
        p->cb1_attempted = true;
        p->cb1 = mp_cb1_create(p->gpu, p->cb1_mode);
    }
    if (!p->cb1 && p->cb1_mode != MP_CB1_OFF)
        cb1_reject(p, "matched FFmpeg/CB1 ABI, compatible native GPU context or swapchain not available");
}

static AVBufferRef *cb1_original_metadata(struct mp_image *img)
{
    if (!img)
        return NULL;
    for (int i = 0; i < img->num_ff_side_data; i++)
        if (img->ff_side_data[i].type == AV_FRAME_DATA_DOVI_METADATA)
            return img->ff_side_data[i].buf;
    return NULL;
}

static void cb1_route_submitted(struct mppl_video *p, bool accepted, bool retry)
{
    if (!p->cb1_pending)
        return;
    p->cb1_cached = mp_cb1_presented(p->cb1, p->cb1_ticket,
                                     p->cb1_pending_target, accepted);
    if (p->cb1_cached) {
        const struct mp_cb1_render_receipt *r = &p->cb1_render_receipt;
        MP_VERBOSE(p, "CB1 Reference %s submitted epoch=%" PRIu64 " picture=%" PRIu64
                      " layer=%s el-associated=%d fel-reconstructed=%d"
                      " BL=%dx%d EL=%dx%d metadata-bytes=%zu"
#if HAVE_CB1_D3D11_ADAPTER
                      " %s=%.9g%s active-area=%s l5-present=%d l5-applied=%d"
                      " l5-margins=%u,%u,%u,%u video-rect=%d,%d,%d,%d surface=%dx%d"
#endif
                      "\n",
                   p->cb1_mode == MP_CB1_HDR10 ? "HDR10" : "SDR",
                   p->cb1_ticket.epoch, p->cb1_ticket.sequence,
                   mp_cb1_layer_name(r->layer), r->el_associated, r->fel_reconstructed,
                   r->bl_w, r->bl_h, r->el_w, r->el_h, r->metadata_size
#if HAVE_CB1_D3D11_ADAPTER
                   , p->cb1_mode==MP_CB1_HDR10?"hdr-peak-nits":"sdr-peak-nits",
                     (double)r->sdr_peak_nits,
                     p->cb1_mode==MP_CB1_HDR10?" transfer=pq primaries=bt.2020 bits=10 format=rgb10a2 metadata=accepted present=S_OK":"",
                     p->cb1_active_area ? "off" : "l5", r->l5_present, r->l5_applied,
                     r->l5_margins[0], r->l5_margins[1], r->l5_margins[2], r->l5_margins[3],
                     p->cb1_cached_dst.x0, p->cb1_cached_dst.y0,
                     p->cb1_cached_dst.x1, p->cb1_cached_dst.y1,
                     p->cb1_receipt.w, p->cb1_receipt.h
#endif
                   );
    } else if (retry) {
        MP_VERBOSE(p, "CB1 Reference presentation deferred by swapchain\n");
    } else {
        cb1_reject(p, "resolved candidate was not accepted by swapchain/present/commit");
    }
    p->cb1_pending = false;
    p->cb1_pending_target = NULL;
}

// A wrapped GL framebuffer reports a synthetic "fbo" format, not an
// allocatable texture format. Query the GPU format catalog for an identical
// fixed-point RGB(A) layout. LP's blit contract additionally requires equal
// internal_size. Do not quantize to a smaller format or promote missing alpha.
static pl_fmt cb1_cache_format(pl_gpu gpu, pl_fmt surface)
{
    if (!surface || surface->type != PL_FMT_UNORM ||
        surface->num_components < 3 || surface->num_components > 4)
        return NULL;
    const enum pl_fmt_caps need = PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_BLITTABLE;
#if HAVE_CB1_D3D11_ADAPTER
    // Identical native format only: D3D11 CopySubresourceRegion must not
    // enter libplacebo's scaling or format-conversion fallback. BGRA storage
    // is acceptable because sampled/host component order is preserved.
    if (surface->opaque || surface->num_planes || surface->num_components != 4 ||
        surface->texel_size != 4 || (surface->caps & need) != need)
        return NULL;
    if (!strcmp(surface->name,"rgb10a2") &&
        surface->component_depth[0]==10 && surface->component_depth[1]==10 &&
        surface->component_depth[2]==10 && surface->component_depth[3]==2)
        return surface;
    for (int c=0;c<4;c++)
        if (surface->component_depth[c] != 8 || surface->host_bits[c] != 8)
            return NULL;
    return surface;
#else
    pl_fmt transfer_emulated = NULL;
    for (int i = 0; i < gpu->num_formats; i++) {
        pl_fmt fmt = gpu->formats[i];
        if (fmt->opaque || fmt->type != PL_FMT_UNORM ||
            fmt->num_components != surface->num_components ||
            fmt->internal_size != surface->internal_size ||
            (fmt->caps & need) != need || fmt->num_planes ||
            memcmp(fmt->component_depth, surface->component_depth,
                   sizeof(fmt->component_depth)) ||
            !pl_fmt_is_ordered(fmt))
            continue;
        if (!fmt->emulated)
            return fmt;
        // Some GL RGB formats emulate host upload only. We never transfer to
        // host here; actual renderable + blittable texture capabilities apply.
        if (!transfer_emulated)
            transfer_emulated = fmt;
    }
    return transfer_emulated;
#endif
}

// Copy actual resolved RGB codes to the accepted native framebuffer. Check
// the GL operation explicitly rather than assuming that a non-lost GPU
// implies that the framebuffer blit worked.
static bool cb1_blit_to_output(struct mppl_video *p, pl_tex cache, pl_tex output)
{
    if (pl_gpu_is_failed(p->gpu))
        return false;
#if HAVE_CB1_D3D11_ADAPTER
    if (!mp_cb1_runtime_supported(p->gpu) || !cache || !output || cache==output ||
        cache->params.format!=output->params.format || !cache->params.blit_src ||
        !output->params.blit_dst || cache->params.w!=output->params.w ||
        cache->params.h!=output->params.h)
        return false;
    const pl_rect3d rc={.x1=cache->params.w,.y1=cache->params.h,.z1=1};
    pl_tex_blit(p->gpu,pl_tex_blit_params(.src=cache,.dst=output,.src_rc=rc,.dst_rc=rc));
    pl_gpu_finish(p->gpu);
    return !pl_gpu_is_failed(p->gpu);
#else
    GLuint src = 0, dst = 0;
    pl_opengl_unwrap(p->gpu, cache, NULL, NULL, &src);
    pl_opengl_unwrap(p->gpu, output, NULL, NULL, &dst);
    if (!src || cache->params.w != output->params.w ||
        cache->params.h != output->params.h)
        return false;
    GLint old_read, old_draw;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
    GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
    GLint src_encoding = 0, dst_encoding = 0;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                          GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING,
                                          &src_encoding);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,
                                          dst ? GL_COLOR_ATTACHMENT0 : GL_BACK,
                                          GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING,
                                          &dst_encoding);
    bool ok = src_encoding == GL_LINEAR && dst_encoding == GL_LINEAR &&
              glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
              glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (ok)
        glBlitFramebuffer(0, 0, cache->params.w, cache->params.h,
                          0, 0, output->params.w, output->params.h,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
    GLenum err = glGetError();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, old_read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
    if (scissor)
        glEnable(GL_SCISSOR_TEST);
    return ok && err == GL_NO_ERROR && glGetError() == GL_NO_ERROR &&
           !pl_gpu_is_failed(p->gpu);
#endif
}

static bool cb1_route_draw(struct mppl_video *p, struct vo_frame *frame,
                           const struct pl_frame_mix *mix,
                           const struct pl_frame *native_target,
                           const struct pl_swapchain_frame *swframe,
                           const struct pl_render_params *params,
                           bool interpolate, bool target_unknown,
                           const struct pl_color_space *display,
                           struct mp_image_params *target_params)
{
    if (!p->cb1 || !p->hdr210_vo)
        return cb1_reject(p, "matched native CB1 adapter not available");
    if (p->cb1_pending)
        return cb1_reject(p, "previous CB1 candidate was not submitted");
    if (p->want_seek_reset) {
        p->cb1_cached = false;
        MP_VERBOSE(p, "CB1 Reference waiting for first decoded frame after seek/EOF\n");
        return false;
    }
    if (interpolate || params->num_hooks ||
        native_target->num_overlays || native_target->lut || native_target->icc ||
        native_target->profile.len)
        return cb1_reject(p, "single frame without interpolation, OSD, shader or ICC/LUT required");
    // A non-interpolated/still frame can coexist with neighboring mapped
    // frames after seek. Select only the exact original current VO ID,
    // decoder PTS and split AU identity. Never use a neighbor or mix weights.
    const struct pl_frame *image = NULL;
    const struct mp_image *current = frame->current;
    if (!current || !frame->frame_id)
        return cb1_reject(p, "current original VO identity unavailable");
    for (int i = 0; i < mix->num_frames; i++) {
        const struct pl_frame *candidate = mix->frames[i];
        const struct mp_image *m = candidate ? candidate->user_data : NULL;
        const struct frame_priv *fp = m ? m->priv : NULL;
        if (!fp || fp->p != p || fp->vo_frame_id != frame->frame_id ||
            m->pts != current->pts || m->dovi_split_au != current->dovi_split_au ||
            m->dovi_au_id != current->dovi_au_id ||
            (m->dovi_split_au && !m->dovi_au_id))
            continue;
        if (image)
            return cb1_reject(p, "ambiguous exact current frame in render queue");
        image = candidate;
    }
    if (!image)
        return cb1_reject(p, "exact current frame not mapped after queue update");
    if (mix->num_frames > 1)
        MP_VERBOSE(p, "CB1 selected exact VO frame=%" PRIu64 " PTS=%.6f from %d mapped frames (no interpolation)\n",
                   frame->frame_id, current->pts, mix->num_frames);
    struct mp_image *mpi = image->user_data;
    if (mpi->params.no_dovi || mpi->hdr210_generation || mpi->hdr210_compare ||
        mpi->hdr210_pq_encoded || mpi->hdr210_finalstep ||
        mpi->dovi_pair_corrupt)
        return cb1_reject(p, "current original Dolby Vision decoder frame required");
    struct mp_image *el = mpi->enhancement_layer;
    bool paired = false;
    struct dvbridge_pair_desc pair_desc;
    const struct dvbridge_pair_desc *pair_desc_ptr = NULL;
    if (mpi->dv_pair_valid) {
        memset(&pair_desc, 0, sizeof(pair_desc));
        pair_desc.struct_size = sizeof(pair_desc);
        pair_desc.abi_version = DVBRIDGE_PAIR_ABI_VERSION;
        pair_desc.key_kind = mpi->dv_pair.key_kind;
        pair_desc.anchor_kind = mpi->dv_pair.anchor_kind;
        pair_desc.health_flags = mpi->dv_pair.health_flags;
        pair_desc.reason_code = mpi->dv_pair.reason_code;
        pair_desc.unified_bl_pts = mpi->dv_pair.unified_bl_pts;
        pair_desc.shift = mpi->dv_pair.shift;
        pair_desc.bl.session_id = mpi->dv_pair.bl.session_id;
        pair_desc.bl.timeline_epoch = mpi->dv_pair.bl.timeline_epoch;
        pair_desc.bl.source_segment = mpi->dv_pair.bl.source_segment;
        pair_desc.bl.stream_group_revision = mpi->dv_pair.bl.stream_group_revision;
        pair_desc.bl.decode_gen = mpi->dv_pair.bl.decode_gen;
        pair_desc.bl.au_id = mpi->dv_pair.bl.au_id;
        pair_desc.bl.raw_pts = mpi->dv_pair.bl.raw_pts;
        pair_desc.bl.position = mpi->dv_pair.bl.position;
        pair_desc.bl.timebase_num = mpi->dv_pair.bl.timebase_num;
        pair_desc.bl.timebase_den = mpi->dv_pair.bl.timebase_den;
        pair_desc.bl.poc = mpi->dv_pair.bl.poc;
        pair_desc.bl.layer_role = mpi->dv_pair.bl.layer_role;
        pair_desc.bl.flags = mpi->dv_pair.bl.flags;
        pair_desc.el.session_id = mpi->dv_pair.el.session_id;
        pair_desc.el.timeline_epoch = mpi->dv_pair.el.timeline_epoch;
        pair_desc.el.source_segment = mpi->dv_pair.el.source_segment;
        pair_desc.el.stream_group_revision = mpi->dv_pair.el.stream_group_revision;
        pair_desc.el.decode_gen = mpi->dv_pair.el.decode_gen;
        pair_desc.el.au_id = mpi->dv_pair.el.au_id;
        pair_desc.el.raw_pts = mpi->dv_pair.el.raw_pts;
        pair_desc.el.position = mpi->dv_pair.el.position;
        pair_desc.el.timebase_num = mpi->dv_pair.el.timebase_num;
        pair_desc.el.timebase_den = mpi->dv_pair.el.timebase_den;
        pair_desc.el.poc = mpi->dv_pair.el.poc;
        pair_desc.el.layer_role = mpi->dv_pair.el.layer_role;
        pair_desc.el.flags = mpi->dv_pair.el.flags;
        pair_desc_ptr = &pair_desc;
        paired = el && !mpi->params.no_enhancement_layer &&
                 !el->dovi_pair_corrupt && mpi->dv_pair.paired &&
                 dvbridge_pair_validate_desc(pair_desc_ptr, true, NULL);
    } else {
        paired = el && !mpi->params.no_enhancement_layer &&
                 !el->dovi_pair_corrupt &&
                 (mpi->dovi_split_au ?
                  mpi->dovi_au_id && mpi->dovi_au_id == el->dovi_au_id :
                  mpi->dovi_pair_pts_valid && el->dovi_pair_pts_valid &&
                  fabs(mpi->dovi_pair_pts - el->dovi_pair_pts) <= 1e-6);
    }
    AVBufferRef *metadata = cb1_original_metadata(mpi);
    if (!metadata && paired)
        metadata = cb1_original_metadata(el);
    if (!metadata || !mpi->dovi)
        return cb1_reject(p, "validated original decoder AVDOVIMetadata unavailable");
    // Start with the actual swapchain instead of the native target color
    // overrides. Match full-raster placement, supported native encoded format.
    struct pl_frame actual;
    pl_frame_from_swapchain(&actual, swframe);
    const pl_tex output = swframe->fbo;
    if (!output || !output->params.blit_src || !output->params.blit_dst ||
        !output->params.format)
        return cb1_reject(p, "blit-capable actual swapchain target required");
#if HAVE_CB1_D3D11_ADAPTER
    // aspect.c has already fitted the displayed source (including SAR) into
    // physical swapchain pixels. Keep BL/EL at their native sampling grids.
    // This reference path does not implement cropping, rotation, or stretch.
    int dw, dh;
    mp_image_params_get_dsize(&mpi->params, &dw, &dh);
    double par = p->osd_res.display_par;
    int vw = mp_rect_w(p->dst), vh = mp_rect_h(p->dst);
    const struct mp_rect full = {0, 0, mpi->w, mpi->h};
    if (!mp_cb1_fitted_extent(vw, vh, dw, dh, par) ||
        mpi->params.rotate || !mp_rect_equals(&p->src, &full) ||
        p->dst.x0 < 0 || p->dst.y0 < 0 || p->dst.x1 > output->params.w ||
        p->dst.y1 > output->params.h)
        return cb1_reject(p, "uncropped, aspect-preserving D3D11 placement required");
#else
    if (p->dst.x0 || p->dst.y0 ||
        p->dst.x1 != output->params.w || p->dst.y1 != output->params.h)
        return cb1_reject(p, "full-raster target required on this adapter");
#endif
    actual.crop = (pl_rect2df){0, 0, output->params.w, output->params.h};
    if (p->cb1_mode == MP_CB1_HDR10) {
        if (
#if HAVE_CB1_D3D11_ADAPTER
            !ra_d3d11_ctx_can_request_cb1_hdr10(p->ra_ctx) ||
            actual.repr.bits.color_depth!=10 || actual.repr.levels!=PL_COLOR_LEVELS_FULL ||
#else
            target_unknown || display->transfer != PL_COLOR_TRC_PQ ||
#endif
            actual.color.transfer != PL_COLOR_TRC_PQ ||
            actual.color.primaries != PL_COLOR_PRIM_BT_2020)
            return cb1_reject(p, "HDR10 not negotiated on this native display");
    } else if (actual.color.transfer == PL_COLOR_TRC_SRGB &&
               p->cb1_assume_gamma22) {
        // Deliberate calibrated/unmanaged desktop gamma assumption, not
        // piecewise-sRGB conversion or proof of the monitor's physical EOTF.
        actual.color.transfer = PL_COLOR_TRC_GAMMA22;
    }
    if (actual.repr.bits.color_depth <= 0)
        return cb1_reject(p, "actual output bit depth unknown");
    pl_fmt cache_fmt = cb1_cache_format(p->gpu, output->params.format);
    if (!cache_fmt)
        return cb1_reject(p, "no matching UNORM RGB(A) framebuffer cache format");
    // Retain already-resolved bytes for pause/repeat, never run mapping and
    // commit again on the same frame. No color conversion in this copy.
    if (p->cb1_cached && p->cb1_picture_id == frame->frame_id) {
        if (!p->cb1_cache || p->cb1_cache->params.w != output->params.w ||
            p->cb1_cache->params.h != output->params.h ||
            p->cb1_cache->params.format != cache_fmt ||
#if HAVE_CB1_D3D11_ADAPTER
            !mp_rect_equals(&p->cb1_cached_dst, &p->dst) ||
#endif
            p->cb1_flip != actual.planes[0].flipped ||
            !pl_color_space_equal(&p->cb1_surface_color, &actual.color) ||
            !pl_color_repr_equal(&p->cb1_surface_repr, &actual.repr))
            return cb1_reject(p, "paused redraw geometry/signal changed; resume or seek to reconfigure");
#if HAVE_CB1_D3D11_ADAPTER
        if (p->cb1_mode==MP_CB1_HDR10 && !cb1_bind_hdr10(p,&p->cb1_receipt.color))
            return cb1_reject(p,"HDR10 redraw signal rejected by DXGI");
#endif
        if (!cb1_blit_to_output(p, p->cb1_cache, output))
            return cb1_reject(p, "exact framebuffer copy failed during encoded redraw");
        *target_params = p->cb1_receipt;
        return true;
    }
    p->cb1_cached = false;
    if (!p->cb1_cache || p->cb1_cache->params.format != cache_fmt)
        MP_VERBOSE(p, "CB1 framebuffer %s %d/%d/%d/%d bits cache=%s\n",
                   output->params.format->name,
                   output->params.format->component_depth[0],
                   output->params.format->component_depth[1],
                   output->params.format->component_depth[2],
                   output->params.format->component_depth[3], cache_fmt->name);
    if (!pl_tex_recreate(p->gpu, &p->cb1_cache, pl_tex_params(
            .w=output->params.w, .h=output->params.h, .format=cache_fmt,
            .blit_src=true, .blit_dst=true, .renderable=true,
#if HAVE_CB1_D3D11_ADAPTER
            .host_readable=true,
#endif
            )))
        return cb1_reject(p, "could not reserve same-format encoded redraw cache");

    // Resolve directly into a renderable matching texture. The wrapped
    // default framebuffer is only a presentation target, not a persistent
    // render surface for the CB1 core's transactional output.
    struct pl_frame resolved_target = actual;
    resolved_target.planes[0].texture = p->cb1_cache;
    const struct mp_cb1_picture picture = {
        .source=image, .target=&resolved_target, .metadata=metadata->data,
        .metadata_size=metadata->size, .pts=mpi->pts, .el_pts=paired ? el->pts : mpi->pts,
        .source_encoded=true, .el_matched=paired, .pair_desc=pair_desc_ptr,
        .output=p->cb1_mode, .bits=actual.repr.bits.color_depth,
        .limited=actual.repr.levels == PL_COLOR_LEVELS_LIMITED,
#if HAVE_CB1_D3D11_ADAPTER
        .dst_x=p->dst.x0, .dst_y=p->dst.y0, .dst_w=vw, .dst_h=vh,
        .ignore_l5=!!p->cb1_active_area,
#endif
        .peak_nits=p->cb1_peak, .black_nits=p->cb1_black,
        .panel=p->cb1_panel, .gamut=p->cb1_gamut, .revision=p->cb1_revision,
    };
    // pl_queue owns both source images until the synchronous adapter finishes.
    // On D3D11 the adapter acquires and releases BL/EL independently.
    enum mp_cb1_result status = mp_cb1_prepare(p->cb1, &picture, &p->cb1_ticket);
    if (status != MP_CB1_PREPARED)
        return cb1_reject(p, mp_cb1_result_reason(status));
    struct pl_color_space receipt;
    if (!mp_cb1_prepared_signal(p->cb1, &receipt, &p->cb1_render_receipt) ||
        (p->cb1_mode == MP_CB1_HDR10 &&
#if HAVE_CB1_D3D11_ADAPTER
         !cb1_bind_hdr10(p,&receipt))) {
#else
         !pl_hdr_metadata_equal(&receipt.hdr, &actual.color.hdr))) {
#endif
        // No surface recreation or transfer change after resolution. Until
        // backend metadata binding is implemented, reject a mismatched receipt.
        mp_cb1_presented(p->cb1, p->cb1_ticket, p->cb1_cache, false);
        return cb1_reject(p, "prepared HDR metadata not accepted by this swapchain");
    }
    if (!cb1_blit_to_output(p, p->cb1_cache, output)) {
        mp_cb1_presented(p->cb1, p->cb1_ticket, p->cb1_cache, false);
        return cb1_reject(p, "exact framebuffer copy failed after CB1 resolve");
    }
    // Core commits the exact resolved texture identity only after the
    // duplicate accepted framebuffer is submitted.
    p->cb1_pending_target = p->cb1_cache;
    p->cb1_pending = true;
    p->cb1_picture_id = frame->frame_id;
#if HAVE_CB1_D3D11_ADAPTER
    p->cb1_cached_dst = p->dst;
#endif
    p->cb1_flip = actual.planes[0].flipped;
    p->cb1_surface_color = actual.color;
    p->cb1_surface_repr = actual.repr;
    *target_params = p->cb1_receipt = (struct mp_image_params){
        .imgfmt_name=output->params.format->name, .w=output->params.w, .h=output->params.h,
        .color=receipt, .repr=actual.repr,
    };
    p->cb1_error = NULL;
    return true;
}

// The cache holds actual RGB codes from the committed output resolve. Read its
// framebuffer directly rather than re-rendering from pl_queue. Normalized
// 8-bit GLES readback is RGBA/UNSIGNED_BYTE; RGB8 cache's absent alpha is one.
// For PQ10 use a true implementation-supported packed 10-bit readback and
// round each code to an equivalent 16-bit UNORM sample (injective mapping).
// Unsupported readback combinations reject; never silently read an 8-bit
// approximation or invoke another color transform.
static void cb1_route_screenshot(struct mppl_video *p, struct voctrl_screenshot *args)
{
    if (!args->scaled || !args->native_csp || !p->cb1_cached ||
        p->cb1_pending || !p->cb1_cache || !p->cb1 ||
        p->next_opts->cb1_reference != p->cb1_mode ||
        !mp_cb1_runtime_supported(p->gpu)) {
        MP_ERR(p, "CB1 window screenshot: no committed output cache available.\n");
        return;
    }
    pl_tex tex = p->cb1_cache;
    pl_fmt fmt = tex->params.format;
    int w = tex->params.w, h = tex->params.h;
    const int bits = fmt->component_depth[0];
    bool hdr = p->cb1_mode == MP_CB1_HDR10;
    if (fmt->type != PL_FMT_UNORM || fmt->num_components < 3 ||
        fmt->component_depth[1] != bits || fmt->component_depth[2] != bits ||
        (hdr ? bits != 10 || !args->high_bit_depth : bits != 8) ||
        p->cb1_surface_repr.levels != PL_COLOR_LEVELS_FULL ||
        p->cb1_receipt.color.transfer != (hdr ? PL_COLOR_TRC_PQ : PL_COLOR_TRC_GAMMA22)) {
        // PNG's RGB path assumes full range. Do not reinterpret limited
        // codes as full, nor lose PQ depth or replace the actual EOTF.
        MP_ERR(p, "CB1 window screenshot: exact range, transfer or bit depth not supported by tagged PNG capture.\n");
        return;
    }
#if HAVE_CB1_D3D11_ADAPTER
    if (fmt->num_components != 4 || fmt->texel_size != 4 ||
        !tex->params.host_readable || w <= 0 || h <= 0 ||
        (size_t)w > SIZE_MAX / 4 / (size_t)h)
        return;
    // A D3D11 rgb10a2 cache is DXGI R10G10B10A2_UNORM, one LE word
    // per pixel. Read the exact committed codes, not a new render.
    if (hdr && (strcmp(fmt->name, "rgb10a2") || fmt->component_depth[3] != 2))
        return;
    if (!hdr)
        for (int c = 0; c < 4; c++) {
            if (fmt->host_bits[c] != 8 || fmt->sample_order[c] < 0 ||
                fmt->sample_order[c] > 3)
                return;
        }
    struct mp_image *image = mp_image_alloc(hdr ? IMGFMT_RGBA64 : IMGFMT_RGB0, w, h);
    if (!image)
        return;
    uint32_t *packed = hdr ? talloc_array(NULL, uint32_t, (size_t)w*h) : NULL;
    if ((hdr && !packed) || !pl_tex_download(p->gpu, pl_tex_transfer_params(.tex=tex,
            .ptr=hdr ? (void *)packed : image->planes[0],
            .row_pitch=hdr ? (size_t)w*4 : (size_t)image->stride[0]))) {
        talloc_free(packed);
        talloc_free(image);
        return;
    }
    for (int y = 0; y < h; y++) {
        uint8_t *row = image->planes[0] + y * image->stride[0];
        for (int x = 0; x < w; x++) {
            if (hdr) {
                uint32_t v = packed[(size_t)y*w+x];
                uint16_t *px = (uint16_t *)row + 4*x;
                for (int c = 0; c < 3; c++)
                    px[c] = (((v >> (10*c)) & 1023u) * 65535u + 511u) / 1023u;
                px[3] = 65535;
            } else {
                uint8_t host[4], rgb[4] = {0, 0, 0, 255};
                memcpy(host, row+4*x, 4);
                for (int c = 0; c < 4; c++)
                    rgb[fmt->sample_order[c]] = host[c];
                memcpy(row+4*x, rgb, 4);
            }
        }
    }
    talloc_free(packed);
#else
    GLuint fbo = 0;
    pl_opengl_unwrap(p->gpu, tex, NULL, NULL, &fbo);
    if (!fbo) {
        MP_ERR(p, "CB1 window screenshot: cached framebuffer unavailable.\n");
        return;
    }
    int outfmt = hdr ? IMGFMT_RGBA64 : IMGFMT_RGB0;
    struct mp_image *image = mp_image_alloc(outfmt, w, h);
    if (!image)
        return;
    // Read into the allocated image (or packed 10-bit staging storage).
    if (w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / sizeof(uint32_t) / (size_t)h) {
        talloc_free(image);
        return;
    }
    uint32_t *packed = hdr ? talloc_array(NULL, uint32_t, (size_t)w * h) : NULL;
    if (hdr && !packed) {
        talloc_free(image);
        return;
    }
    GLint prev_fbo, prev_pbo, prev_align, prev_row, prev_skip_rows, prev_skip_pixels;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prev_fbo);
    glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prev_pbo);
    glGetIntegerv(GL_PACK_ALIGNMENT, &prev_align);
    glGetIntegerv(GL_PACK_ROW_LENGTH, &prev_row);
    glGetIntegerv(GL_PACK_SKIP_ROWS, &prev_skip_rows);
    glGetIntegerv(GL_PACK_SKIP_PIXELS, &prev_skip_pixels);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ROW_LENGTH, hdr ? w : image->stride[0] / 4);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    bool ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (hdr) {
        GLint read_fmt = 0, read_type = 0;
        glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &read_fmt);
        glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &read_type);
        ok = ok && read_fmt == GL_RGBA && read_type == GL_UNSIGNED_INT_2_10_10_10_REV;
    }
    if (ok)
        glReadPixels(0, 0, w, h, GL_RGBA, hdr ? GL_UNSIGNED_INT_2_10_10_10_REV :
                     GL_UNSIGNED_BYTE, hdr ? (void *)packed : image->planes[0]);
    GLenum error = glGetError();
    glPixelStorei(GL_PACK_SKIP_PIXELS, prev_skip_pixels);
    glPixelStorei(GL_PACK_SKIP_ROWS, prev_skip_rows);
    glPixelStorei(GL_PACK_ROW_LENGTH, prev_row);
    glPixelStorei(GL_PACK_ALIGNMENT, prev_align);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, prev_pbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, prev_fbo);
    ok = ok && error == GL_NO_ERROR && glGetError() == GL_NO_ERROR;
    if (!ok) {
        MP_ERR(p, "CB1 window screenshot: actual %d-bit framebuffer readback failed (GL %#x).\n",
               bits, error);
        talloc_free(packed);
        talloc_free(image);
        return;
    }
    if (hdr) {
        for (int y = 0; y < h; y++) {
            uint16_t *dst = (uint16_t *)(image->planes[0] + image->stride[0] * y);
            const uint32_t *src = packed + (size_t)y * w;
            for (int x = 0; x < w; x++) {
                for (int c = 0; c < 3; c++)
                    dst[4*x+c] = (((src[x] >> (10*c)) & 1023u) * 65535u + 511u) / 1023u;
                dst[4*x+3] = 65535;
            }
        }
    }
    talloc_free(packed);
#endif
    // Readback rows are in framebuffer coordinate order; reuse the exact
    // resolved target orientation, not the original decoder orientation.
    if (p->cb1_flip)
        mp_image_vflip(image);
    image->params.color = p->cb1_receipt.color;
    image->params.repr.sys = PL_COLOR_SYSTEM_RGB;
    image->params.repr.levels = PL_COLOR_LEVELS_FULL;
    image->params.repr.bits = (struct pl_bit_encoding){
        .sample_depth = hdr ? 16 : 8, .color_depth = hdr ? 16 : 8,
    };
    image->params.p_w = image->params.p_h = 1;
    args->res = image;
    MP_VERBOSE(p, "CB1 window screenshot: exact committed %d-bit RGB cache, %dx%d, epoch=%" PRIu64 " picture=%" PRIu64 "\n",
               bits, w, h, p->cb1_ticket.epoch, p->cb1_ticket.sequence);
}
