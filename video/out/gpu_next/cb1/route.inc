/* SPDX-License-Identifier: GPL-2.0-or-later
 * Single-frame, opaque original-DV, GLES-only native swapchain adapter.
 * Included by video.c to retain ownership of the existing frame queue.
 */
static bool cb1_reject(struct mppl_video *p, const char *reason)
{
    if (p->cb1_error != reason)
        MP_ERR(p, "Requested CB1 Reference unavailable: %s (not native/MADVR)\n", reason);
    p->cb1_error = reason;
    return false;
}

static void cb1_route_reset(struct mppl_video *p)
{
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
        p->cb1_assume_gamma22 == opts->cb1_assume_gamma22)
        return;
    cb1_route_destroy(p);
    p->cb1_mode = opts->cb1_reference;
    p->cb1_peak = opts->cb1_peak;
    p->cb1_black = opts->cb1_black;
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
        cb1_reject(p, "matched FFmpeg/CB1 ABI, current GLES context or native swapchain not available");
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

static void cb1_route_submitted(struct mppl_video *p, bool accepted)
{
    if (!p->cb1_pending)
        return;
    p->cb1_cached = mp_cb1_presented(p->cb1, p->cb1_ticket,
                                     p->cb1_pending_target, accepted);
    if (p->cb1_cached) {
        const struct mp_cb1_render_receipt *r = &p->cb1_render_receipt;
        MP_VERBOSE(p, "CB1 Reference %s submitted epoch=%" PRIu64 " picture=%" PRIu64
                      " layer=%s el-associated=%d fel-reconstructed=%d"
                      " BL=%dx%d EL=%dx%d metadata-bytes=%zu\n",
                   p->cb1_mode == MP_CB1_HDR10 ? "HDR10" : "SDR",
                   p->cb1_ticket.epoch, p->cb1_ticket.sequence,
                   mp_cb1_layer_name(r->layer), r->el_associated, r->fel_reconstructed,
                   r->bl_w, r->bl_h, r->el_w, r->el_h, r->metadata_size);
    } else {
        cb1_reject(p, "resolved candidate was not accepted by swapchain/commit");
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
        return cb1_reject(p, "matched native GLES adapter not available");
    if (p->cb1_pending)
        return cb1_reject(p, "previous CB1 candidate was not submitted");
    if (p->want_seek_reset) {
        MP_VERBOSE(p, "CB1 Reference waiting for first decoded frame after seek/EOF\n");
        return false;
    }
    if (interpolate || mix->num_frames != 1 || params->num_hooks ||
        native_target->num_overlays || native_target->lut || native_target->icc ||
        native_target->profile.len)
        return cb1_reject(p, "single frame without interpolation, OSD, shader or ICC/LUT required");
    const struct pl_frame *image = mix->frames[0];
    struct mp_image *mpi = image->user_data;
    if (!mpi || !frame->current || mpi->pts != frame->current->pts ||
        mpi->dovi_au_id != frame->current->dovi_au_id ||
        mpi->params.no_dovi || mpi->hdr210_generation || mpi->hdr210_compare ||
        mpi->hdr210_pq_encoded || mpi->hdr210_finalstep ||
        mpi->dovi_pair_corrupt)
        return cb1_reject(p, "current original Dolby Vision decoder frame required");
    struct mp_image *el = mpi->enhancement_layer;
    bool paired = el && !mpi->params.no_enhancement_layer &&
                  !el->dovi_pair_corrupt &&
                  (mpi->dovi_split_au ?
                   mpi->dovi_au_id && mpi->dovi_au_id == el->dovi_au_id :
                   mpi->dovi_pair_pts_valid && el->dovi_pair_pts_valid &&
                   fabs(mpi->dovi_pair_pts - el->dovi_pair_pts) <= 1e-6);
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
        !output->params.format || p->dst.x0 != 0 || p->dst.y0 != 0 ||
        p->dst.x1 != output->params.w || p->dst.y1 != output->params.h)
        return cb1_reject(p, "full-raster, blit-capable actual swapchain target required");
    actual.crop = (pl_rect2df){0, 0, output->params.w, output->params.h};
    if (p->cb1_mode == MP_CB1_HDR10) {
        if (target_unknown || display->transfer != PL_COLOR_TRC_PQ ||
            actual.color.transfer != PL_COLOR_TRC_PQ ||
            actual.color.primaries != PL_COLOR_PRIM_BT_2020)
            return cb1_reject(p, "HDR10 not negotiated on this native GLES display");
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
            p->cb1_flip != actual.planes[0].flipped ||
            !pl_color_space_equal(&p->cb1_surface_color, &actual.color) ||
            !pl_color_repr_equal(&p->cb1_surface_repr, &actual.repr))
            return cb1_reject(p, "paused redraw geometry/signal changed; resume or seek to reconfigure");
        pl_tex_blit(p->gpu, pl_tex_blit_params(.src=p->cb1_cache, .dst=output,
                                             .sample_mode=PL_TEX_SAMPLE_NEAREST));
        if (pl_gpu_is_failed(p->gpu))
            return cb1_reject(p, "GPU lost during encoded redraw");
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
            .blit_src=true, .blit_dst=true)))
        return cb1_reject(p, "could not reserve same-format encoded redraw cache");

    const struct mp_cb1_picture picture = {
        .source=image, .target=&actual, .metadata=metadata->data,
        .metadata_size=metadata->size, .pts=mpi->pts, .el_pts=paired ? el->pts : mpi->pts,
        .source_encoded=true, .el_matched=paired,
        .output=p->cb1_mode, .bits=actual.repr.bits.color_depth,
        .limited=actual.repr.levels == PL_COLOR_LEVELS_LIMITED,
        .peak_nits=p->cb1_peak, .black_nits=p->cb1_black,
        .panel=p->cb1_panel, .gamut=p->cb1_gamut, .revision=p->cb1_revision,
    };
    // pl_queue owns the mapped source and EL until the synchronous adapter
    // completes. Acquire/release-managed hardware images are not admitted.
    enum mp_cb1_result status = mp_cb1_prepare(p->cb1, &picture, &p->cb1_ticket);
    if (status != MP_CB1_PREPARED)
        return cb1_reject(p, mp_cb1_result_reason(status));
    struct pl_color_space receipt;
    if (!mp_cb1_prepared_signal(p->cb1, &receipt, &p->cb1_render_receipt) ||
        (p->cb1_mode == MP_CB1_HDR10 &&
         !pl_hdr_metadata_equal(&receipt.hdr, &actual.color.hdr))) {
        // No surface recreation or transfer change after resolution. Until
        // backend metadata binding is implemented, reject a mismatched receipt.
        mp_cb1_presented(p->cb1, p->cb1_ticket, output, false);
        return cb1_reject(p, "prepared HDR metadata not accepted by this swapchain");
    }
    pl_tex_blit(p->gpu, pl_tex_blit_params(.src=output, .dst=p->cb1_cache,
                                         .sample_mode=PL_TEX_SAMPLE_NEAREST));
    if (pl_gpu_is_failed(p->gpu)) {
        mp_cb1_presented(p->cb1, p->cb1_ticket, output, false);
        return cb1_reject(p, "GPU lost during encoded cache copy");
    }
    p->cb1_pending_target = output;
    p->cb1_pending = true;
    p->cb1_picture_id = frame->frame_id;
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
