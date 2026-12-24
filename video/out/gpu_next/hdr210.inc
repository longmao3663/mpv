// HDR210 comparison stays on the same GPU and swapchain as normal playback.
static char hdr210_divider_section[] = "hdr210_demo_divider";
enum { HDR210_SPLIT_MIN = 5, HDR210_SPLIT_MAX = 95 };

static int hdr210_divider_x(struct mppl_video *p)
{
    int width = mp_rect_w(p->dst);
    int offset = lround(width * (0.5 + p->hdr210.split_offset));
    int min_x = (width * HDR210_SPLIT_MIN + 99) / 100;
    int max_x = width * HDR210_SPLIT_MAX / 100;
    return p->dst.x0 + MPCLAMP(offset, min_x, max_x);
}

static bool hdr210_is_vulkan(struct mppl_video *p)
{
#if HAVE_VULKAN
    return p->ra_ctx && ra_vk_ctx_get(p->ra_ctx);
#else
    return false;
#endif
}

static bool hdr210_backend_supported(struct mppl_video *p)
{
    if (!p->hdr210_vo)
        return false;
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
    if (ra_is_d3d11(p->ra_ctx->ra))
        return true;
#endif
    return hdr210_is_vulkan(p);
}

#if HAVE_VULKAN
static pl_vulkan hdr210_get_vulkan(struct mppl_video *p)
{
    struct mpvk_ctx *ctx = p->ra_ctx ? ra_vk_ctx_get(p->ra_ctx) : NULL;
    return ctx ? ctx->vulkan : NULL;
}

static bool hdr210_vulkan_hdr_metadata_available(struct mppl_video *p)
{
    pl_vulkan vk = hdr210_get_vulkan(p);
    if (!vk)
        return false;

    for (int i = 0; i < vk->num_extensions; i++) {
        if (strcmp(vk->extensions[i], VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0)
            return true;
    }
    return false;
}

static int hdr210_format_bpc(pl_fmt fmt)
{
    if (!fmt)
        return 0;

    int bits = 0;
    for (int i = 0; i < fmt->num_components; i++)
        bits = MPMAX(bits, fmt->component_depth[i]);
    return bits;
}

static bool hdr210_vulkan_surface_hdr10(const struct pl_swapchain_frame *frame)
{
    if (!frame || !frame->fbo || frame->fbo->params.format->type != PL_FMT_UNORM)
        return false;

    return frame->color_space.primaries == PL_COLOR_PRIM_BT_2020 &&
           frame->color_space.transfer == PL_COLOR_TRC_PQ &&
           hdr210_format_bpc(frame->fbo->params.format) >= 10;
}
#endif

static void hdr210_labels(struct mppl_video *p, int labels)
{
    struct hdr210_compare *c = &p->hdr210;
    if (!p->next_opts->hdr210_show_labels)
        labels = 0;
    int x = hdr210_divider_x(p);
    if (labels == c->labels &&
        (!labels || (x == c->labels_x && mp_rect_equals(&c->dst, &p->dst) &&
                     osd_res_equals(c->osd, p->osd_res))))
        return;

    bool was_active = c->labels == 1;
    c->labels = labels;
    c->labels_x = x;
    c->dst = p->dst;
    c->osd = p->osd_res;
    char ass[768] = {0};
    int y = p->dst.y0;
    int fs = MPCLAMP(p->osd_res.h / 36, 12, 64);
    int pad = fs / 2;
    if (labels == 1) {
        int narrow = MPMIN(x - p->dst.x0, p->dst.x1 - x);
        int label_fs = MPCLAMP(narrow / 8, 8, fs);
        int label_pad = label_fs / 2;
        int hit = MPCLAMP(p->osd_res.h / 42, 9, 24);
        mp_input_set_section_mouse_area(p->hdr210_vo->input_ctx, hdr210_divider_section,
            MPMAX(p->dst.x0, x - hit), y, MPMIN(p->dst.x1, x + hit), p->dst.y1);
        if (!was_active)
            mp_input_enable_section(p->hdr210_vo->input_ctx, hdr210_divider_section,
                                    MP_INPUT_ON_TOP | MP_INPUT_ALLOW_HIDE_CURSOR);
        snprintf(ass, sizeof(ass),
                 "{\\an7\\pos(%d,%d)\\bord2\\shad0\\fs%d}mpv 原生映射\n"
                 "{\\an9\\pos(%d,%d)\\bord2\\shad0\\fs%d}madVR HDR210\n"
                 "{\\an7\\pos(%d,%d)\\bord0\\shad0\\1c&HFFFFFF&\\p1}"
                 "m 0 0 l 2 0 2 %d 0 %d{\\p0}\n"
                 "{\\an5\\pos(%d,%d)\\bord3\\shad0\\fs%d}↔",
                 p->dst.x0 + label_pad, y + label_pad, label_fs,
                 p->dst.x1 - label_pad, y + label_pad, label_fs,
                 x - 1, y, mp_rect_h(p->dst), mp_rect_h(p->dst),
                 x, (p->dst.y0 + p->dst.y1) / 2, fs + 4);
    } else if (labels == 2) {
        snprintf(ass, sizeof(ass),
                 "{\\an7\\pos(%d,%d)\\bord2\\shad0\\fs%d}"
                 "HDR210 分屏不可用 · mpv 播放", p->dst.x0 + pad, y + pad, fs);
    }
    if (labels != 1 && was_active)
        mp_input_disable_section(p->hdr210_vo->input_ctx, hdr210_divider_section);
    osd_set_external(p->osd, &(struct osd_external_ass) {
        .owner = c, .format = labels ? 1 : 0, .data = ass,
        .res_x = p->osd_res.w, .res_y = p->osd_res.h,
    });
}

static void hdr210_smooth_clear(struct hdr210_compare *c)
{
    mp_image_unrefp(&c->smooth_past);
    mp_image_unrefp(&c->smooth_current);
    c->smooth_id = 0;
}

static void hdr210_compare_clear(struct mppl_video *p)
{
    struct hdr210_compare *c = &p->hdr210;
    hdr210_labels(p, 0);
    if (p->gpu) {
        pl_tex_destroy(p->gpu, &c->left);
        pl_tex_destroy(p->gpu, &c->left_native);
        pl_tex_destroy(p->gpu, &c->right);
        pl_tex_destroy(p->gpu, &c->combined);
    }
    hdr210_smooth_clear(c);
    for (int i = 0; i < HDR210_SMOOTH_MAX_INPUTS; i++)
        slot_uninit(p, &c->smooth_slots[i]);
    if (p->gpu)
        pl_tex_destroy(p->gpu, &c->smooth_tex);
    pl_dispatch_destroy(&c->smooth_dispatch);
    pl_shader_obj_destroy(&c->output_dither);
    pl_renderer_destroy(&c->right_renderer);
    pl_renderer_destroy(&c->compositor);
    slot_uninit(p, &c->hwdec);
    *c = (struct hdr210_compare){0};
}

static struct vo_hdr210_output hdr210_surface(struct mppl_video *p,
                                               const struct pl_swapchain_frame *frame,
                                               bool display_follow)
{
    struct vo_hdr210_output out = {
        .swapchain_csp = -1, .monitor_csp = -1,
        .buffer_w = frame->fbo->params.w, .buffer_h = frame->fbo->params.h,
        .swapchain_format = frame->fbo->params.format->name,
        .view_mode = "native",
        .processing_path = "native", .signal_fallback = "", .metadata_state = "native",
    };
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
    if (!ra_is_d3d11(p->ra_ctx->ra))
        goto vulkan;

    const struct pl_color_space *color = &frame->color_space;
    int full, studio = -1;
    if (color->transfer == PL_COLOR_TRC_PQ) {
        full = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        studio = DXGI_COLOR_SPACE_RGB_STUDIO_G2084_NONE_P2020;
    } else if (color->transfer == PL_COLOR_TRC_SCRGB) {
        full = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    } else if (color->primaries == PL_COLOR_PRIM_BT_2020) {
        full = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020;
        studio = DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P2020;
    } else {
        full = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        studio = DXGI_COLOR_SPACE_RGB_STUDIO_G22_NONE_P709;
    }
    const struct gl_next_opts *opts = p->next_opts;
    pl_fmt fmt = frame->fbo->params.format;
    int bits = fmt->component_depth[0];
    out.swapchain_bpc = bits;
    if (color->primaries != PL_COLOR_PRIM_UNKNOWN)
        out.swapchain_primaries = m_opt_choice_str(pl_csp_prim_names, color->primaries);
    if (color->transfer != PL_COLOR_TRC_UNKNOWN) {
        enum pl_color_transfer transfer = color->transfer == PL_COLOR_TRC_SRGB ?
            PL_COLOR_TRC_GAMMA22 : color->transfer;
        out.swapchain_transfer = m_opt_choice_str(pl_csp_trc_names, transfer);
    }
    out.requested_bits = display_follow ? opts->hdr210_bits : 0;
    out.requested_levels = display_follow ? opts->hdr210_levels : PL_COLOR_LEVELS_UNKNOWN;
    out.effective_bits = fmt->type == PL_FMT_UNORM ? bits : 0;

    // libplacebo negotiates the transfer and owns format changes. Override
    // only the range after negotiation and only when DXGI accepts STUDIO.
    bool request_studio = out.requested_levels == PL_COLOR_LEVELS_LIMITED && studio >= 0;
    if (p->hdr210_range_set && (p->hdr210_range_base != full ||
                                p->hdr210_range_depth != bits))
        p->hdr210_range_set = false;
    if (request_studio) {
        DXGI_OUTPUT_DESC1 desc;
        HMONITOR monitor = ra_d3d11_ctx_get_output_desc(p->ra_ctx, &desc) ? desc.Monitor : NULL;
        if (!p->hdr210_range_attempted || p->hdr210_range_monitor != monitor ||
            p->hdr210_range_base != full || p->hdr210_range_depth != bits) {
            p->hdr210_range_attempted = true;
            p->hdr210_range_monitor = monitor;
            p->hdr210_range_base = full;
            p->hdr210_range_depth = bits;
            if (ra_d3d11_ctx_set_output_space(p->ra_ctx, studio)) {
                p->hdr210_range_set = true;
            } else {
                if (p->hdr210_range_set && ra_d3d11_ctx_set_output_space(p->ra_ctx, full))
                    p->hdr210_range_set = false;
                MP_WARN(p, "DXGI rejected HDR210 STUDIO RGB (space %d).\n", studio);
            }
        }
    } else {
        p->hdr210_range_attempted = false;
        if (p->hdr210_range_set && ra_d3d11_ctx_set_output_space(p->ra_ctx, full))
            p->hdr210_range_set = false;
    }
    out.swapchain_csp = p->hdr210_range_set ? studio : full;
    out.effective_levels = p->hdr210_range_set ? PL_COLOR_LEVELS_LIMITED : PL_COLOR_LEVELS_FULL;
#endif
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
vulkan:
#endif
#if HAVE_VULKAN
    if (hdr210_is_vulkan(p)) {
        const struct pl_color_space *color = &frame->color_space;
        pl_fmt fmt = frame->fbo->params.format;
        int bits = hdr210_format_bpc(fmt);
        out.swapchain_bpc = bits;
        out.effective_bits = fmt && fmt->type == PL_FMT_UNORM ? bits : 0;
        if (color->primaries != PL_COLOR_PRIM_UNKNOWN)
            out.swapchain_primaries = m_opt_choice_str(pl_csp_prim_names, color->primaries);
        if (color->transfer != PL_COLOR_TRC_UNKNOWN) {
            enum pl_color_transfer transfer = color->transfer == PL_COLOR_TRC_SRGB ?
                PL_COLOR_TRC_GAMMA22 : color->transfer;
            out.swapchain_transfer = m_opt_choice_str(pl_csp_trc_names, transfer);
        }
        out.requested_bits = display_follow ? p->next_opts->hdr210_bits : 0;
        out.requested_levels = display_follow ? p->next_opts->hdr210_levels : PL_COLOR_LEVELS_UNKNOWN;
        out.hdr10_capable = hdr210_vulkan_surface_hdr10(frame);
    }
#endif
    return out;
}

static bool hdr210_get_output(struct mppl_video *p, struct vo_hdr210_output *out)
{
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
    if (ra_is_d3d11(p->ra_ctx->ra)) {
        *out = p->hdr210_output;
        out->hdr10_capable = ra_d3d11_ctx_can_request_hdr10(p->ra_ctx);
        if (!out->swapchain_bpc)
            out->swapchain_csp = -1;
        DXGI_OUTPUT_DESC1 display;
        if (ra_d3d11_ctx_get_output_desc(p->ra_ctx, &display)) {
            out->monitor_bpc = display.BitsPerColor;
            out->monitor_csp = display.ColorSpace;
        } else {
            out->monitor_csp = -1;
        }
        IDXGISwapChain *chain = ra_d3d11_ctx_get_swapchain(p->ra_ctx);
        DXGI_SWAP_CHAIN_DESC desc;
        if (chain && SUCCEEDED(IDXGISwapChain_GetDesc(chain, &desc)))
            out->format = desc.BufferDesc.Format;
        SAFE_RELEASE(chain);
        return true;
    }
#endif
#if HAVE_VULKAN
    if (hdr210_is_vulkan(p)) {
        *out = p->hdr210_output;
        return true;
    }
#endif
    return false;
}

static bool hdr210_can_request_hdr10(struct mppl_video *p)
{
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
    if (ra_is_d3d11(p->ra_ctx->ra))
        return ra_d3d11_ctx_can_request_hdr10(p->ra_ctx);
#endif
#if HAVE_VULKAN
    // A Vulkan color-space request must be possible while an SDR surface
    // is active. The actual surface and metadata capabilities are separate.
    return hdr210_is_vulkan(p);
#else
    return false;
#endif
}

static bool hdr210_passthrough_source(const struct mp_image *image)
{
    return image && !image->dovi_layered &&
           image->dolby_vision_profile <= 0 && !image->params.repr.dovi &&
           image->params.repr.sys == PL_COLOR_SYSTEM_BT_2020_NC &&
           image->params.color.primaries == PL_COLOR_PRIM_BT_2020 &&
           image->params.color.transfer == PL_COLOR_TRC_PQ;
}

static struct pl_color_space hdr210_mapped_hdr10(float peak)
{
    struct pl_color_space color = pl_color_space_hdr10;
    color.hdr = (struct pl_hdr_metadata) {
        .prim = *pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020),
        .max_luma = peak,
    };
    return color;
}

#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
static unsigned hdr210_metadata_code(float value, float max, float scale)
{
    return isfinite(value) && value > 0 ? lroundf(fminf(value, max) * scale) : 0;
}

static DXGI_HDR_METADATA_HDR10 hdr210_pack_metadata(const struct pl_hdr_metadata *hdr)
{
    DXGI_HDR_METADATA_HDR10 data = {0};
    if (pl_primaries_valid(&hdr->prim)) {
        const struct pl_cie_xy xy[] = {hdr->prim.red, hdr->prim.green,
                                      hdr->prim.blue, hdr->prim.white};
        UINT16 *const points[] = {data.RedPrimary, data.GreenPrimary,
                                 data.BluePrimary, data.WhitePoint};
        for (int i = 0; i < MP_ARRAY_SIZE(points); i++) {
            points[i][0] = hdr210_metadata_code(xy[i].x, 1, 50000);
            points[i][1] = hdr210_metadata_code(xy[i].y, 1, 50000);
        }
    }
    data.MaxMasteringLuminance = hdr210_metadata_code(hdr->max_luma, 10000, 1);
    data.MinMasteringLuminance = hdr210_metadata_code(hdr->min_luma, 10000, 10000);
    data.MaxContentLightLevel = hdr210_metadata_code(hdr->max_cll, 10000, 1);
    data.MaxFrameAverageLightLevel = hdr210_metadata_code(hdr->max_fall, 10000, 1);
    return data;
}
#endif

static void hdr210_release_metadata(struct mppl_video *p)
{
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
    if (p->hdr210_metadata_managed) {
        ra_d3d11_ctx_set_hdr10_metadata(p->ra_ctx, NULL);
        p->hdr210_metadata_managed = false;
        p->hdr210_metadata_valid = false;
    }
#endif
#if HAVE_VULKAN
    (void)p;
#endif
}

static void hdr210_submit_metadata(struct mppl_video *p, struct vo_hdr210_output *out,
                                   const struct pl_hdr_metadata *hdr, const char *state)
{
#if HAVE_D3D11 && defined(PL_HAVE_D3D11)
    if (ra_is_d3d11(p->ra_ctx->ra)) {
    const DXGI_HDR_METADATA_HDR10 empty = {0};
    DXGI_HDR_METADATA_HDR10 data = hdr ? hdr210_pack_metadata(hdr) : empty;
    bool send = memcmp(&data, &empty, sizeof(data)) != 0;
    if (hdr && !send)
        state = "source-unavailable";
    if (!p->hdr210_metadata_valid || p->hdr210_metadata_csp != out->swapchain_csp ||
        p->hdr210_metadata_bpc != out->swapchain_bpc ||
        memcmp(&data, &p->hdr210_metadata, sizeof(data)) != 0) {
        p->hdr210_metadata_hr = ra_d3d11_ctx_set_hdr10_metadata(p->ra_ctx, send ? &data : NULL);
        p->hdr210_metadata_valid = true;
        p->hdr210_metadata_csp = out->swapchain_csp;
        p->hdr210_metadata_bpc = out->swapchain_bpc;
        p->hdr210_metadata = data;
        MP_VERBOSE(p, "HDR210 DXGI metadata %s hr=0x%08lx mastering=%u/%u cll=%u fall=%u "
                   "xy=%u,%u;%u,%u;%u,%u;%u,%u\n",
                   send ? state : "clear", (unsigned long)p->hdr210_metadata_hr,
                   (unsigned)data.MaxMasteringLuminance, (unsigned)data.MinMasteringLuminance,
                   data.MaxContentLightLevel, data.MaxFrameAverageLightLevel,
                   data.RedPrimary[0], data.RedPrimary[1], data.GreenPrimary[0],
                   data.GreenPrimary[1], data.BluePrimary[0], data.BluePrimary[1],
                   data.WhitePoint[0], data.WhitePoint[1]);
    }
    p->hdr210_metadata_managed = true;
    bool success = SUCCEEDED(p->hdr210_metadata_hr);
    out->metadata_state = success ? state : "dxgi-rejected";
    if (success && send) {
        out->metadata_peak = data.MaxMasteringLuminance;
        out->metadata_cll = data.MaxContentLightLevel;
        out->metadata_fall = data.MaxFrameAverageLightLevel;
    }
    return;
    }
#endif
#if HAVE_VULKAN
    if (!hdr210_is_vulkan(p))
        return;
    bool metadata_supported = hdr210_vulkan_hdr_metadata_available(p);
    bool send = hdr && out->hdr10_capable && metadata_supported;
    if (out->hdr10_capable && out->hdr_requested && hdr && !metadata_supported)
        out->metadata_state = "vulkan-metadata-unsupported";
    else if (!out->hdr10_capable && out->hdr_requested)
        out->metadata_state = "vulkan-unavailable";
    else if (out->hdr_requested &&
             (!hdr || !pl_hdr_metadata_contains(hdr, PL_HDR_METADATA_HDR10)))
        out->metadata_state = strcmp(state, "split-unspecified") == 0 ?
                                  state : "vulkan-defaulted";
    else if (send) {
        out->metadata_state = "vulkan-requested";
        out->metadata_peak = hdr->max_luma;
        out->metadata_cll = hdr->max_cll;
        out->metadata_fall = hdr->max_fall;
    } else {
        out->metadata_state = state;
    }
    (void)state;
#endif
}

struct hdr210_gamma_pass {
    int curve;
    float gamma, calibration;
    bool applied, linear;
};

static struct pl_hook_res hdr210_apply_gamma(void *priv, const struct pl_hook_params *params)
{
    struct hdr210_gamma_pass *pass = priv;
    struct pl_shader_var vars[] = {
        {.var = pl_var_float("target_gamma"), .data = &pass->gamma, .dynamic = true},
        {.var = pl_var_float("calibration_gamma"), .data = &pass->calibration, .dynamic = true},
    };
    // Codes are already in the mapped SDR representation. Evaluate the
    // desired luminance and invert the declared display EOTF. Keep the
    // renderer's baseline SDR encoding and its color/range declarations.
    const char *body = pass->curve == 1 ?
        "color.rgb = pow(clamp(color.rgb, 0.0, 1.0), vec3(target_gamma / calibration_gamma));" :
        "vec3 v = clamp(color.rgb, 0.0, 1.0);"
        "vec3 lin = mix(pow((v + 0.099) / 1.099, vec3(1.0 / 0.45)), v / 4.5,"
        "               lessThan(v, vec3(0.081)));"
        "color.rgb = pow(lin, vec3(1.0 / calibration_gamma));";
    if (pass->linear && pass->curve == 2) {
        // Reproduce the SDR Gamma operation on a linear frame during HDR fallback.
        body = "vec3 v = pow(clamp(color.rgb, 0.0, 1.0), vec3(1.0 / 2.2));"
               "vec3 lin = mix(pow((v + 0.099) / 1.099, vec3(1.0 / 0.45)), v / 4.5,"
               "               lessThan(v, vec3(0.081)));"
               "color.rgb = pow(lin, vec3(2.2 / calibration_gamma));";
    }
    if (!pl_shader_custom(params->sh, &(struct pl_custom_shader){
            .description = "HDR210 SDR Gamma", .body = body,
            .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
            .variables = vars, .num_variables = MP_ARRAY_SIZE(vars),
        }))
        return (struct pl_hook_res){.failed = true};
    pass->applied = true;
    // The hook edits the shader in place and does not replace the image.
    return (struct pl_hook_res){0};
}

struct hdr210_encode_pass {
    float peak, sdr_headroom;
    pl_matrix3x3 gamut;
    bool linear, pq, from_pq, applied;
};

static struct pl_hook_res hdr210_encode_output(void *priv, const struct pl_hook_params *params)
{
    struct hdr210_encode_pass *pass = priv;
    const struct pl_shader_var variables[] = {
        {.var = pl_var_float("peak"), .data = &pass->peak, .dynamic = true},
        {.var = pl_var_vec3("row_r"), .data = pass->gamut.m[0]},
        {.var = pl_var_vec3("row_g"), .data = pass->gamut.m[1]},
        {.var = pl_var_vec3("row_b"), .data = pass->gamut.m[2]},
        {.var = pl_var_float("sdr_headroom"), .data = &pass->sdr_headroom},
    };
    // The direct HDR path reaches this hook after spatial and temporal
    // sampling, in full-range relative linear light. The output encoder
    // below libplacebo's hook applies the negotiated RGB range.
    const char *body;
    if (pass->from_pq) {
        // The carrier has already been tone-mapped. On an SDR swapchain,
        // invert PQ and normalize by the same peak used by the SDK. Do not
        // ask libplacebo to tone-map the PQ frame again.
        body = "vec3 p = pow(clamp(color.rgb, 0.0, 1.0), vec3(32.0 / 2523.0));"
               "vec3 lin = pow(max(p - 3424.0 / 4096.0, 0.0) / "
               "               (2413.0 / 128.0 - (2392.0 / 128.0) * p),"
               "               vec3(16384.0 / 2610.0)) * (10000.0 / peak);"
               "lin = vec3(dot(row_r, lin), dot(row_g, lin), dot(row_b, lin));"
               "color.rgb = pow(clamp(lin * sdr_headroom, 0.0, 1.0), vec3(1.0 / 2.2));";
    } else if (pass->pq) {
        body = "vec3 lin = clamp(color.rgb, 0.0, 1.0);"
               "lin = vec3(dot(row_r, lin), dot(row_g, lin), dot(row_b, lin));"
               "vec3 p = pow(clamp(lin * (peak / 10000.0), 0.0, 1.0), vec3(2610.0 / 16384.0));"
               "color.rgb = pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) /"
               "                (1.0 + (2392.0 / 128.0) * p), vec3(2523.0 / 32.0));";
    } else if (pass->linear) {
        body = "vec3 lin = clamp(color.rgb, 0.0, 1.0);"
               "lin = vec3(dot(row_r, lin), dot(row_g, lin), dot(row_b, lin));"
               "color.rgb = pow(clamp(lin * sdr_headroom, 0.0, 1.0), vec3(1.0 / 2.2));";
    } else {
        body = "vec3 lin = pow(clamp(color.rgb, 0.0, 1.0), vec3(2.2));"
               "lin = vec3(dot(row_r, lin), dot(row_g, lin), dot(row_b, lin));"
               "color.rgb = pow(clamp(lin * sdr_headroom, 0.0, 1.0), vec3(1.0 / 2.2));";
    }
    if (!pl_shader_custom(params->sh, &(struct pl_custom_shader) {
        .description = pass->pq ? "HDR210 direct PQ" : "HDR210 SDR output encoding",
        .body = body,
        .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        .variables = variables, .num_variables = MP_ARRAY_SIZE(variables),
    }))
        return (struct pl_hook_res){.failed = true};
    pass->applied = true;
    return (struct pl_hook_res){0};
}

struct hdr210_quantize_pass {
    pl_shader_obj *dither;
    bool studio, applied;
};

static struct pl_hook_res hdr210_quantize(void *priv, const struct pl_hook_params *params)
{
    struct hdr210_quantize_pass *pass = priv;
    // STUDIO 8-bit codes occupy every fourth code of a 10-bit surface.
    // FULL instead scales the endpoints from 0..255 to 0..1023.
    if (pass->studio && !pl_shader_custom(params->sh, &(struct pl_custom_shader){
            .body = "color.rgb *= 1023.0 / 1020.0;",
            .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        }))
        return (struct pl_hook_res){.failed = true};
    pl_shader_dither(params->sh, 8, pass->dither, NULL);
    if (pass->studio && !pl_shader_custom(params->sh, &(struct pl_custom_shader){
            .body = "color.rgb *= 1020.0 / 1023.0;",
            .input = PL_SHADER_SIG_COLOR, .output = PL_SHADER_SIG_COLOR,
        }))
        return (struct pl_hook_res){.failed = true};
    pass->applied = true;
    return (struct pl_hook_res){0};
}

static bool hdr210_render_side(struct mppl_video *p, struct mp_image *mpi,
                              struct pl_frame *target, struct pl_render_params *params,
                              pl_renderer renderer, bool right, pl_tex smooth_tex,
                              bool passthrough)
{
    struct mp_image *ref = mp_image_new_ref(mpi);
    struct frame_priv *fp = talloc_zero(ref, struct frame_priv);
    ref->priv = fp;
    fp->p = p;
    fp->hwdec_slot = right ? &p->hdr210.hwdec : &p->hwdec;
    struct pl_source_frame source = {.pts = mpi->pts, .frame_data = ref};
    struct pl_frame image;
    pl_tex tex[4] = {0};
    if (!map_frame(p->gpu, tex, &source, &image))
        return false; // map_frame already released the reference

    const struct mp_image_params *par = &p->image_params;
    apply_crop(&image, p->src, par->w, par->h);
    if (passthrough) {
        // Equal BT.2020/PQ spaces with the complete PQ range prevent
        // libplacebo from applying source mastering/content limits.
        image.color = target->color;
        image.lut = NULL;
        image.profile = (struct pl_icc_profile){0};
    }
    if (right) {
        float sx = (float) mpi->w / par->w, sy = (float) mpi->h / par->h;
        image.crop.x0 *= sx;
        image.crop.x1 *= sx;
        image.crop.y0 *= sy;
        image.crop.y1 *= sy;
        // Use equal luminance bounds for the already-mapped picture and
        // the relative-light render target before the output encoding hook.
        float peak = mpi->hdr210_sdr_peak > 0
            ? mpi->hdr210_sdr_peak : PL_COLOR_SDR_WHITE;
        if (!pl_color_transfer_is_hdr(target->color.transfer)) {
            // SDR output uses relative RGB codes. Retain the right path's
            // white and contrast independently of mpv's peak/black controls.
            target->color.hdr = (struct pl_hdr_metadata){
                .max_luma = peak, .min_luma = peak / PL_COLOR_SDR_CONTRAST,
            };
        }
        if (mpi->hdr210_pq_encoded) {
            // Identical tagged PQ input and intermediate output; avoid
            // libplacebo adjusting mapped levels before the output hook.
            target->color.hdr = image.color.hdr;
        } else {
            image.color.hdr = (struct pl_hdr_metadata){
                .max_luma = peak, .min_luma = peak / PL_COLOR_SDR_CONTRAST,
            };
        }
        image.lut = NULL;
        image.profile = (struct pl_icc_profile){0};
    }
    struct pl_frame mixed = image;
    if (smooth_tex) {
        mixed.acquire = NULL;
        mixed.release = NULL;
        mixed.planes[0].texture = smooth_tex;
    }
    bool ok = pl_render_image(renderer, &mixed, target, params);
    unmap_frame(p->gpu, &image, &source);
    for (int i = 0; i < MP_ARRAY_SIZE(tex); i++)
        pl_tex_destroy(p->gpu, &tex[i]);
    return ok;
}

static bool hdr210_render_passthrough(struct mppl_video *p, struct mp_image *image,
                                     struct pl_frame *target, struct vo_hdr210_output *out)
{
    struct hdr210_compare *c = &p->hdr210;
    struct hdr210_quantize_pass quantization = {
        .dither = &c->output_dither, .studio = target->repr.levels == PL_COLOR_LEVELS_LIMITED,
    };
    const struct pl_hook hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR,
        .priv = &quantization, .hook = hdr210_quantize,
    };
    const struct pl_hook *hooks[] = {&hook};
    struct pl_render_params params = pl_render_fast_params;
    if (out->requested_bits == 8 && out->effective_bits == 10) {
        params.hooks = hooks;
        params.num_hooks = MP_ARRAY_SIZE(hooks);
        params.dither_params = NULL;
    }
    if (!c->compositor)
        c->compositor = pl_renderer_create(p->pllog, p->gpu);
    apply_crop(target, p->dst, target->planes[0].texture->params.w,
               target->planes[0].texture->params.h);
    update_overlays(p, p->osd_res, 0, PL_OVERLAY_COORDS_DST_FRAME, &p->osd_state,
                    target, image, 0, get_ref_luma(p));
    bool ok = hdr210_render_side(p, image, target, &params, c->compositor, false, NULL, true);
    if (ok && quantization.applied &&
        !(pl_renderer_get_errors(c->compositor).errors & PL_RENDER_ERR_HOOKS))
        out->effective_bits = 8;
    return ok;
}

#include "hdr210_motion.inc"

// Render both sides into a canonical identity-order RGB texture. A Vulkan
// BGRA swapchain is a render target, not a semantic description of a sampled
// image. Sampling a copy via the RGB target mapping would exchange R and B.
static pl_fmt hdr210_composite_format(pl_gpu gpu, pl_fmt backbuffer)
{
    bool canonical = true;
    for (int n = 0; n < backbuffer->num_components; n++)
        canonical &= backbuffer->sample_order[n] == n;
    if (canonical)
        return backbuffer;

    const enum pl_fmt_caps required = PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE |
                                      PL_FMT_CAP_BLITTABLE;
    for (int i = 0; i < gpu->num_formats; i++) {
        pl_fmt candidate = gpu->formats[i];
        if (candidate->type != backbuffer->type ||
            candidate->num_components != backbuffer->num_components ||
            (candidate->caps & required) != required)
            continue;
        canonical = true;
        for (int n = 0; n < candidate->num_components; n++)
            canonical &= candidate->sample_order[n] == n &&
                         candidate->component_depth[n] == backbuffer->component_depth[n];
        if (canonical)
            return candidate;
    }
    return NULL;
}

static bool hdr210_compose(struct mppl_video *p, struct mp_image *mpi, pl_tex fbo,
                          struct pl_frame *target, struct pl_render_params params,
                          const struct pl_frame *native_target, bool split, bool pq_swapchain,
                          const struct vo_frame *frame, struct vo_hdr210_output *output)
{
    struct hdr210_compare *c = &p->hdr210;
    struct mp_image *right = split ? mpi->hdr210_compare : mpi;
    if (!right || (split && (mpi->hdr210_generation != right->hdr210_generation ||
                            mpi->hdr210_sequence != right->hdr210_sequence || mpi->pts != right->pts)) ||
        mp_rect_w(p->dst) < 4 || mp_rect_h(p->dst) < 2)
        return false;
    if (!hdr210_backend_supported(p))
        return false;
    pl_fmt composite_fmt = fbo->params.format;
    if (hdr210_is_vulkan(p)) {
        composite_fmt = hdr210_composite_format(p->gpu, composite_fmt);
        if (!composite_fmt)
            return false;
    }

    const struct gl_video_opts *opts = p->opts_cache->opts;
    const struct gl_next_opts *next = p->next_opts;
    bool display_follow = right->hdr210_presentation == MP_HDR210_PRESENT_DISPLAY;
    bool linear = right->params.color.transfer == PL_COLOR_TRC_LINEAR;
    bool pq_surface = pq_swapchain && target->color.transfer == PL_COLOR_TRC_PQ &&
                      target->color.primaries == PL_COLOR_PRIM_BT_2020 &&
                      next->hdr210_signal == HDR210_SIGNAL_HDR10 && output->swapchain_bpc >= 10;
    bool pq_carrier = right->hdr210_pq_encoded;
    bool encode_pq = linear && pq_surface;
    bool pq_to_sdr = pq_carrier && !pl_color_transfer_is_hdr(target->color.transfer);
    if (pq_carrier && !pq_surface && !pq_to_sdr)
        return false;
    // HDR10 is always carried at >=10 bits. A preset's optional SDR
    // quantization must not silently discard the PQ code precision.
    bool quantize = display_follow && !pq_surface &&
                    output->requested_bits == 8 && output->effective_bits == 10;
    struct hdr210_gamma_pass gamma = {
        .curve = next->hdr210_gamma_curve, .gamma = next->hdr210_target_gamma,
        .calibration = next->hdr210_calibration_gamma, .linear = linear,
    };
    const struct pl_hook gamma_hook = {
        .stages = PL_HOOK_RGB, .input = PL_HOOK_SIG_COLOR,
        .priv = &gamma, .hook = hdr210_apply_gamma,
    };
    const struct pl_hook *gamma_hooks[] = {&gamma_hook};
    bool correct_gamma = display_follow && !pq_carrier && gamma.curve &&
                         !pl_color_transfer_is_hdr(target->color.transfer);
    struct pl_frame display = *target;
    display.num_overlays = 0;
    apply_crop(&display, p->dst, fbo->params.w, fbo->params.h);

    if (!c->right_renderer) {
        c->right_renderer = pl_renderer_create(p->pllog, p->gpu);
        if (!c->compositor)
            c->compositor = pl_renderer_create(p->pllog, p->gpu);
    }
    if (c->generation != mpi->hdr210_generation) {
        pl_renderer_reset(c->right_renderer);
        c->generation = mpi->hdr210_generation;
        c->sequence = 0;
    }
    bool reuse = split && c->active && !c->render_dirty &&
                 c->sequence == mpi->hdr210_sequence &&
                 mp_rect_equals(&c->src, &p->src) && mp_rect_equals(&c->dst, &p->dst) &&
                 c->left->params.w == fbo->params.w && c->left->params.h == fbo->params.h &&
                 c->left->params.format == composite_fmt &&
                 pl_color_space_equal(&c->composite.color, &display.color) &&
                 pl_color_repr_equal(&c->composite.repr, &display.repr);
    if (!reuse) {
        struct pl_tex_params tex = {
            .w = fbo->params.w, .h = fbo->params.h, .format = composite_fmt,
            .sampleable = true, .renderable = true, .blit_src = true, .blit_dst = true,
        };
        if (!pl_tex_recreate(p->gpu, &c->right, &tex))
            return false;
        if (split) {
            if (!pl_tex_recreate(p->gpu, &c->left, &tex) ||
                !pl_tex_recreate(p->gpu, &c->combined, &tex))
                return false;
            params.frame_mixer = NULL;
            if (quantize)
                params.dither_params = NULL;
            params.skip_caching_single_frame = true;
            for (int i = 0; i < params.num_hooks; i++)
                update_hook_opts_dynamic(p, p->hooks[i], mpi);
            struct pl_frame left = *native_target;
            left.crop = display.crop;
            left.num_overlays = 0;
            bool convert = left.color.primaries != display.color.primaries ||
                           left.color.transfer != display.color.transfer ||
                           left.repr.levels != display.repr.levels;
            if (convert && !pl_tex_recreate(p->gpu, &c->left_native, &tex))
                return false;
            left.planes[0].texture = convert ? c->left_native : c->left;
            if (!hdr210_render_side(p, mpi, &left, &params, p->rr, false, NULL, false))
                return false;
            if (convert) {
                struct pl_frame converted = display;
                converted.planes[0].texture = c->left;
                left.lut = NULL;
                left.icc = NULL;
                if (!pl_render_image(c->compositor, &left, &converted, &pl_render_fast_params))
                    return false;
            }
        }

        // Common display calibration is part of the output target. Video
        // hooks, equalizer, scaling and tone mapping from mpv stay on the left.
        struct pl_render_params right_params = pl_render_default_params;
        right_params.peak_detect_params = NULL;
        enum pl_color_primaries mapping = right->params.color.primaries;
        bool wide_sdr = pl_color_primaries_is_wide_gamut(mapping) && display_follow &&
                        next->hdr210_signal == HDR210_SIGNAL_SDR &&
                        target->color.primaries == PL_COLOR_PRIM_BT_2020 &&
                        target->color.transfer == PL_COLOR_TRC_GAMMA22;
        bool linear_sdr = linear && target->color.transfer == PL_COLOR_TRC_GAMMA22;
        bool encode_signal = encode_pq || pq_to_sdr || linear_sdr || wide_sdr;
        struct hdr210_encode_pass encode = {
            .peak = right->hdr210_sdr_peak, .linear = linear, .pq = encode_pq,
            .sdr_headroom = 1, .from_pq = pq_to_sdr,
        };
        if (encode_signal) {
            enum pl_color_primaries signal_gamut = target->color.primaries;
            // Absolute conversion retains the calibrated white, including DCI-P3.
            encode.gamut = pl_get_color_mapping_matrix(pl_raw_primaries_get(mapping),
                pl_raw_primaries_get(signal_gamut), PL_INTENT_ABSOLUTE_COLORIMETRIC);
            if (!encode_pq && !pq_to_sdr && signal_gamut == PL_COLOR_PRIM_BT_2020) {
                float highest = 1;
                for (int row = 0; row < 3; row++) {
                    const float *components = encode.gamut.m[row];
                    highest = fmaxf(highest, fmaxf(components[0], 0) +
                                             fmaxf(components[1], 0) + fmaxf(components[2], 0));
                }
                encode.sdr_headroom = 1 / highest;
            }
        }
        const struct pl_hook encode_hook = {
            .stages = PL_HOOK_PRE_OUTPUT, .input = PL_HOOK_SIG_COLOR,
            .priv = &encode, .hook = hdr210_encode_output,
        };
        const struct pl_hook *encode_hooks[] = {&gamma_hook, &encode_hook};
        if (right->hdr210_finalstep || quantize)
            right_params.dither_params = NULL;
        right_params.hooks = encode_signal ? encode_hooks + !correct_gamma : gamma_hooks;
        right_params.num_hooks = (int)correct_gamma + (int)encode_signal;
        struct pl_frame mapped = display;
        if (encode_signal || (pq_carrier && pq_surface))
            mapped.color = right->params.color;
        if (hdr210_limited_finalstep(right))
            mapped.repr.levels = PL_COLOR_LEVELS_FULL;
        mapped.planes[0].texture = c->right;
        pl_tex smooth_tex = NULL;
        if (!split && frame->hdr210_smooth_motion && !frame->still && !p->paused)
            smooth_tex = hdr210_smooth_render(p, frame);
        else if (c->smooth_current)
            hdr210_smooth_clear(c);
        if (!hdr210_render_side(p, right, &mapped, &right_params, c->right_renderer, true,
                                smooth_tex, false) ||
            (encode_signal && (!encode.applied ||
                           (pl_renderer_get_errors(c->right_renderer).errors & PL_RENDER_ERR_HOOKS))))
            return false;
        output->smooth_motion_applied = smooth_tex != NULL;

        // Both textures already contain display-encoded samples. Do not
        // apply the display LUT or ICC profile again during composition.
        display.planes[0].texture = split ? c->combined : c->right;
        display.crop = (struct pl_rect2df){0, 0, tex.w, tex.h};
        display.lut = NULL;
        display.icc = NULL;
        c->composite = display;
        c->render_dirty = false;
        c->pts = mpi->pts;
        c->src = p->src;
        c->sequence = mpi->hdr210_sequence;
        if (!split) {
            MP_TRACE(p, "HDR210 single present pts=%.9f peak=%.3f\n",
                     mpi->pts, right->hdr210_sdr_peak);
        } else MP_VERBOSE(p, "hdr210-demo pair generation=%" PRIu64 " left=%" PRIu64
                   " right=%" PRIu64 " pts=%.9f right-pts=%.9f image=%dx%d "
                   "filter=%dx%d swapchain=%dx%d format=%s mpv-target-peak=%.3f "
                   "hdr210-peak=%.3f\n",
                   c->generation, c->sequence, right->hdr210_sequence, mpi->pts, right->pts,
                   mpi->w, mpi->h, right->w, right->h, tex.w, tex.h, tex.format->name,
                   (double)opts->target_peak, right->hdr210_sdr_peak);
    }

    int x = hdr210_divider_x(p);
    if (split && (!reuse || c->composed_x != x)) {
        pl_rect3d left_region = {0, 0, 0, x, fbo->params.h, 1};
        pl_rect3d right_region = {x, 0, 0, fbo->params.w, fbo->params.h, 1};
        pl_tex_blit(p->gpu, pl_tex_blit_params(
            .src = c->left, .dst = c->combined, .src_rc = left_region, .dst_rc = left_region,
        ));
        pl_tex_blit(p->gpu, pl_tex_blit_params(
            .src = c->right, .dst = c->combined, .src_rc = right_region, .dst_rc = right_region,
        ));
        c->composed_x = x;
        if (reuse) {
            MP_VERBOSE(p, "hdr210-demo divider x=%d generation=%" PRIu64
                       " pair=%" PRIu64 " pts=%.9f\n",
                       x, c->generation, c->sequence, c->pts);
        }
    }

    target->crop = c->composite.crop;
    struct pl_frame present = *target;
    present.lut = NULL;
    present.icc = NULL;
    hdr210_labels(p, split ? 1 : 0);
    update_overlays(p, p->osd_res, 0, PL_OVERLAY_COORDS_DST_FRAME, &p->osd_state,
                    &present, mpi, 0, get_ref_luma(p));
    struct hdr210_quantize_pass quantization = {
        .dither = &c->output_dither, .studio = present.repr.levels == PL_COLOR_LEVELS_LIMITED,
    };
    const struct pl_hook quantize_hook = {
        .stages = PL_HOOK_OUTPUT, .input = PL_HOOK_SIG_COLOR,
        .priv = &quantization, .hook = hdr210_quantize,
    };
    const struct pl_hook *quantize_hooks[] = {&quantize_hook};
    struct pl_render_params final_params = pl_render_fast_params;
    if (quantize) {
        final_params.hooks = quantize_hooks;
        final_params.num_hooks = MP_ARRAY_SIZE(quantize_hooks);
        final_params.dither_params = NULL;
    }
    if (!pl_render_image(c->compositor, &c->composite, &present, &final_params))
        return false;
    if (quantization.applied && !(pl_renderer_get_errors(c->compositor).errors & PL_RENDER_ERR_HOOKS))
        output->effective_bits = 8;
    output->direct_pq = encode_pq || (pq_carrier && pq_surface);
    output->gamma_failed = correct_gamma &&
        (pl_renderer_get_errors(c->right_renderer).errors & PL_RENDER_ERR_HOOKS);
    output->gamma_applied = correct_gamma && !output->gamma_failed &&
        (gamma.applied || (reuse && p->hdr210_output.gamma_applied));
    output->gamma_curve = !output->gamma_applied ? "off" : gamma.curve == 1 ? "power" : "bt709";
    output->gamma_target = output->gamma_applied && gamma.curve == 1 ? gamma.gamma : 0;
    return true;
}
