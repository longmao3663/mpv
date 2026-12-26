/*
 * This file is part of mpv.
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * mpv is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with mpv.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "common/msg.h"
#include "options/m_config.h"
#include "osdep/io.h"
#include "osdep/timer.h"
#include "osdep/windows_utils.h"

#include "video/out/gpu/context.h"
#include "video/mp_image.h"
#include "video/out/gpu/d3d11_helpers.h"
#include "video/out/gpu/spirv.h"
#include "video/out/w32_common.h"
#include "video/out/win32/displayconfig.h"
#include "context.h"
#include "ra_d3d11.h"

#ifdef PL_HAVE_D3D11
#include <libplacebo/d3d11.h>
#endif

struct d3d11_opts {
    int feature_level;
    int warp;
    bool flip;
    int sync_interval;
    char *adapter_name;
    int output_format;
    int color_space;
    bool exclusive_fs;
    int output_mode;
};

#define OPT_BASE_STRUCT struct d3d11_opts
const struct m_sub_options d3d11_conf = {
    .opts = (const struct m_option[]) {
        {"d3d11-warp", OPT_CHOICE(warp,
            {"auto", -1},
            {"no", 0},
            {"yes", 1}),
             .flags = UPDATE_VO,
        },
        {"d3d11-feature-level", OPT_CHOICE(feature_level,
            {"12_1", D3D_FEATURE_LEVEL_12_1},
            {"12_0", D3D_FEATURE_LEVEL_12_0},
            {"11_1", D3D_FEATURE_LEVEL_11_1},
            {"11_0", D3D_FEATURE_LEVEL_11_0},
            {"10_1", D3D_FEATURE_LEVEL_10_1},
            {"10_0", D3D_FEATURE_LEVEL_10_0},
            {"9_3", D3D_FEATURE_LEVEL_9_3},
            {"9_2", D3D_FEATURE_LEVEL_9_2},
            {"9_1", D3D_FEATURE_LEVEL_9_1}),
            .flags = UPDATE_VO,
        },
        {"d3d11-flip", OPT_BOOL(flip), .flags = UPDATE_VO},
        {"d3d11-sync-interval", OPT_INT(sync_interval), M_RANGE(0, 4)},
        {"d3d11-adapter",
            OPT_STRING_VALIDATE(adapter_name, mp_dxgi_validate_adapter),
            .flags = UPDATE_VO,
        },
        {"d3d11-output-format", OPT_CHOICE(output_format,
            {"auto",     DXGI_FORMAT_UNKNOWN},
            {"rgba8",    DXGI_FORMAT_R8G8B8A8_UNORM},
            {"bgra8",    DXGI_FORMAT_B8G8R8A8_UNORM},
            {"rgb10_a2", DXGI_FORMAT_R10G10B10A2_UNORM},
            {"rgba16f",  DXGI_FORMAT_R16G16B16A16_FLOAT}),
            .flags = UPDATE_VO,
        },
        {"d3d11-output-csp", OPT_CHOICE(color_space,
            {"auto", -1},
            {"srgb",    DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709},
            {"linear",  DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709},
            {"pq",      DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020},
            {"bt.2020", DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P2020}),
            .flags = UPDATE_VO,
        },
        {"d3d11-exclusive-fs", OPT_BOOL(exclusive_fs),
            .flags = UPDATE_BUILTIN_SCRIPTS},
        {"d3d11-output-mode", OPT_CHOICE(output_mode,
            {"auto", -1},
            {"window", 0},
            {"composition", 1}),
            .flags = UPDATE_VO,
        },
        {0}
    },
    .defaults = &(const struct d3d11_opts) {
        .feature_level = D3D_FEATURE_LEVEL_12_1,
        .warp = -1,
        .flip = true,
        .sync_interval = 1,
        .adapter_name = NULL,
        .output_format = DXGI_FORMAT_UNKNOWN,
        .color_space = -1,
        .output_mode = -1,
    },
    .size = sizeof(struct d3d11_opts)
};

struct priv {
    struct d3d11_opts *opts;
    struct m_config_cache *opts_cache;

    struct mp_vo_opts *vo_opts;
    struct m_config_cache *vo_opts_cache;

    struct ra_tex *backbuffer;
    ID3D11Device *device;
    IDXGISwapChain *swapchain;
    struct pl_color_space swapchain_csp;
    BOOL fullscreen_state;
    bool trace_present_timing;
    FILE *backbuffer_audit;
    ID3D11Texture2D *backbuffer_staging;
    D3D11_TEXTURE2D_DESC backbuffer_desc;
    unsigned backbuffer_frames;
    double backbuffer_last_pts;

    int64_t perf_freq;
    unsigned last_sync_refresh_count;
    int64_t last_sync_qpc_time;
    int64_t vsync_duration_qpc;

    struct mp_dxgi_factory_ctx dxgi_ctx;
};

static struct ra_tex *get_backbuffer(struct ra_ctx *ctx)
{
    struct priv *p = ctx->priv;
    ID3D11Texture2D *backbuffer = NULL;
    struct ra_tex *tex = NULL;
    HRESULT hr;

    hr = IDXGISwapChain_GetBuffer(p->swapchain, 0, &IID_ID3D11Texture2D,
                                  (void**)&backbuffer);
    if (FAILED(hr)) {
        MP_ERR(ctx, "Couldn't get swapchain image\n");
        goto done;
    }

    tex = ra_d3d11_wrap_tex(ctx->ra, (ID3D11Resource *)backbuffer);
done:
    SAFE_RELEASE(backbuffer);
    return tex;
}

static bool resize(struct ra_ctx *ctx)
{
    struct priv *p = ctx->priv;
    HRESULT hr;

    if (p->backbuffer) {
        MP_ERR(ctx, "Attempt at resizing while a frame was in progress!\n");
        return false;
    }

    hr = IDXGISwapChain_ResizeBuffers(p->swapchain, 0, ctx->vo->dwidth,
        ctx->vo->dheight, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        MP_FATAL(ctx, "Couldn't resize swapchain: %s\n", mp_HRESULT_to_str(hr));
        return false;
    }

    return true;
}

static bool d3d11_reconfig(struct ra_ctx *ctx)
{
    if (ctx->opts.composition) {
        vo_w32_composition_size(ctx->vo);
    } else {
        vo_w32_config(ctx->vo);
    }
    return resize(ctx);
}

static int d3d11_color_depth(struct ra_swapchain *sw)
{
    struct priv *p = sw->priv;

    DXGI_OUTPUT_DESC1 desc1;
    if (!mp_dxgi_output_desc_from_swapchain(&p->dxgi_ctx, p->swapchain, &desc1))
        desc1.BitsPerColor = 0;

    DXGI_SWAP_CHAIN_DESC desc;

    HRESULT hr = IDXGISwapChain_GetDesc(p->swapchain, &desc);
    if (FAILED(hr)) {
        MP_ERR(sw->ctx, "Failed to query swap chain description: %s!\n",
               mp_HRESULT_to_str(hr));
        return desc1.BitsPerColor;
    }

    const struct ra_format *ra_fmt =
        ra_d3d11_get_ra_format(sw->ctx->ra, desc.BufferDesc.Format);
    if (!ra_fmt || !ra_fmt->component_depth[0])
        return desc1.BitsPerColor;

    if (!desc1.BitsPerColor)
        return ra_fmt->component_depth[0];

    return MPMIN(ra_fmt->component_depth[0], desc1.BitsPerColor);
}

static struct pl_color_space d3d11_target_color_space(struct ra_swapchain *sw)
{
    if (sw->ctx->opts.composition)
        return (struct pl_color_space){0};

    struct priv *p = sw->priv;

    DXGI_OUTPUT_DESC1 desc;
    if (mp_dxgi_output_desc_from_hwnd(&p->dxgi_ctx, vo_w32_hwnd(sw->ctx->vo), &desc))
        return mp_dxgi_desc_to_color_space(&desc);

    return (struct pl_color_space){0};
}

static float d3d11_target_ref_luma(struct ra_swapchain *sw)
{
    if (sw->ctx->opts.composition)
        return 0;

    struct priv *p = sw->priv;
    return mp_dxgi_sdr_white_level_from_hwnd(&p->dxgi_ctx, vo_w32_hwnd(sw->ctx->vo));
}

static bool d3d11_start_frame(struct ra_swapchain *sw, struct ra_fbo *out_fbo)
{
    struct priv *p = sw->priv;

    if (!out_fbo)
        return true;

    mp_assert(!p->backbuffer);

    p->backbuffer = get_backbuffer(sw->ctx);
    if (!p->backbuffer)
        return false;

    *out_fbo = (struct ra_fbo) {
        .tex = p->backbuffer,
        .flip = false,
        .color_space = p->swapchain_csp
    };
    return true;
}

static bool d3d11_submit_frame(struct ra_swapchain *sw,
                               const struct vo_frame *frame)
{
    struct priv *p = sw->priv;

    ra_d3d11_flush(sw->ctx->ra);
    ra_tex_free(sw->ctx->ra, &p->backbuffer);
    return true;
}

static int64_t qpc_to_ns(struct ra_swapchain *sw, int64_t qpc)
{
    struct priv *p = sw->priv;

    // Convert QPC units (1/perf_freq seconds) to nanoseconds. This will work
    // without overflow because the QPC value is guaranteed not to roll-over
    // within 100 years, so perf_freq must be less than 2.9*10^9.
    return qpc / p->perf_freq * INT64_C(1000000000) +
        qpc % p->perf_freq * INT64_C(1000000000) / p->perf_freq;
}

static int64_t qpc_ns_now(struct ra_swapchain *sw)
{
    LARGE_INTEGER perf_count;
    QueryPerformanceCounter(&perf_count);
    return qpc_to_ns(sw, perf_count.QuadPart);
}

static bool audit_backbuffer(struct ra_swapchain *sw)
{
    struct priv *p = sw->priv;
    struct mp_image *frame = vo_get_current_frame(sw->ctx->vo);
    if (!frame)
        return false;
    double pts = frame->pts;
    talloc_free(frame);
    if (p->backbuffer_frames && p->backbuffer_last_pts == pts)
        return false;

    ID3D11Texture2D *image = NULL;
    ID3D11DeviceContext *ctx = NULL;
    HRESULT hr = IDXGISwapChain_GetBuffer(p->swapchain, 0, &IID_ID3D11Texture2D,
                                         (void **)&image);
    if (FAILED(hr))
        goto fail;
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D_GetDesc(image, &desc);
    if (desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
        desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
        desc.Format != DXGI_FORMAT_R10G10B10A2_UNORM)
    {
        hr = E_NOTIMPL;
        goto fail;
    }
    if (!p->backbuffer_staging || desc.Width != p->backbuffer_desc.Width ||
        desc.Height != p->backbuffer_desc.Height || desc.Format != p->backbuffer_desc.Format)
    {
        SAFE_RELEASE(p->backbuffer_staging);
        desc.BindFlags = 0;
        desc.MiscFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        desc.Usage = D3D11_USAGE_STAGING;
        hr = ID3D11Device_CreateTexture2D(p->device, &desc, NULL,
                                         &p->backbuffer_staging);
        if (FAILED(hr))
            goto fail;
        p->backbuffer_desc = desc;
    }

    ID3D11Device_GetImmediateContext(p->device, &ctx);
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)p->backbuffer_staging,
                                    (ID3D11Resource *)image);
    D3D11_MAPPED_SUBRESOURCE mapped;
    hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)p->backbuffer_staging,
                                0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
        goto fail;

    size_t row_bytes = (size_t)desc.Width * 4;
    for (unsigned y = 0; y < desc.Height; y++) {
        const uint8_t *row = (const uint8_t *)mapped.pData + (size_t)y * mapped.RowPitch;
        if (fwrite(row, 1, row_bytes, p->backbuffer_audit) != row_bytes) {
            hr = E_FAIL;
            break;
        }
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)p->backbuffer_staging, 0);
    if (FAILED(hr))
        goto fail;

    SAFE_RELEASE(ctx);
    SAFE_RELEASE(image);
    p->backbuffer_last_pts = pts;
    MP_INFO(sw->ctx, "DXGI backbuffer audit frame=%u pts=%.9f size=%ux%u format=%u\n",
            ++p->backbuffer_frames, pts, desc.Width, desc.Height, desc.Format);
    return true;

fail:
    SAFE_RELEASE(ctx);
    SAFE_RELEASE(image);
    SAFE_RELEASE(p->backbuffer_staging);
    fclose(p->backbuffer_audit);
    p->backbuffer_audit = NULL;
    MP_ERR(sw->ctx, "DXGI backbuffer audit stopped: %s\n", mp_HRESULT_to_str(hr));
    return false;
}

static enum ra_present_result d3d11_present_frame(struct ra_swapchain *sw)
{
    struct priv *p = sw->priv;

    m_config_cache_update(p->opts_cache);

    bool audited = p->backbuffer_audit && audit_backbuffer(sw);

    HRESULT hr = IDXGISwapChain_Present(p->swapchain, p->opts->sync_interval, 0);
    if (audited)
        MP_INFO(sw->ctx, "DXGI backbuffer present frame=%u status=0x%08lx\n",
                p->backbuffer_frames, (unsigned long)hr);
    if (hr == S_OK)
        return RA_PRESENT_ACCEPTED;

    // DXGI leaves exclusive fullscreen by itself during Present(), e.g. when the
    // window loses the focus, and returns a status then. The buffers must be
    // resized after that, or the next Present() fails.
    BOOL fullscreen = FALSE;
    IDXGISwapChain_GetFullscreenState(p->swapchain, &fullscreen, NULL);
    if (fullscreen != p->fullscreen_state) {
        MP_VERBOSE(sw->ctx, "Full-screen exclusive mode was %s by DXGI\n",
                   fullscreen ? "enabled" : "disabled");
        p->fullscreen_state = fullscreen;
        resize(sw->ctx);
    }
    if (FAILED(hr)) {
        MP_VERBOSE(sw->ctx, "DXGI Present failed: %s\n", mp_HRESULT_to_str(hr));
        return RA_PRESENT_FAILED;
    }
    // Occlusion/mode changes are not fatal, but cannot confirm this frame.
    return RA_PRESENT_SKIPPED;
}

static void d3d11_swap_buffers(struct ra_swapchain *sw)
{
    d3d11_present_frame(sw);
}

static void d3d11_get_vsync(struct ra_swapchain *sw, struct vo_vsync_info *info)
{
    struct priv *p = sw->priv;
    HRESULT hr;

    m_config_cache_update(p->opts_cache);

    // The calculations below are only valid if mpv presents on every vsync
    if (p->opts->sync_interval != 1)
        return;

    // They're also only valid for flip model swapchains
    DXGI_SWAP_CHAIN_DESC desc;
    hr = IDXGISwapChain_GetDesc(p->swapchain, &desc);
    if (FAILED(hr) || (desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL &&
                       desc.SwapEffect != DXGI_SWAP_EFFECT_FLIP_DISCARD))
    {
        return;
    }

    // GetLastPresentCount returns a sequential ID for the frame submitted by
    // the last call to IDXGISwapChain::Present()
    UINT submit_count;
    hr = IDXGISwapChain_GetLastPresentCount(p->swapchain, &submit_count);
    if (FAILED(hr))
        return;

    // GetFrameStatistics returns two pairs. The first is (PresentCount,
    // PresentRefreshCount) which relates a present ID (on the same timeline as
    // GetLastPresentCount) to the physical vsync it was displayed on. The
    // second is (SyncRefreshCount, SyncQPCTime), which relates a physical vsync
    // to a timestamp on the same clock as QueryPerformanceCounter.
    DXGI_FRAME_STATISTICS stats;
    hr = IDXGISwapChain_GetFrameStatistics(p->swapchain, &stats);
    if (hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
        p->last_sync_refresh_count = 0;
        p->last_sync_qpc_time = 0;
    }
    if (FAILED(hr))
        return;

    if (p->trace_present_timing && stats.PresentCount && stats.SyncQPCTime.QuadPart)
        MP_VERBOSE(sw->ctx, "DXGI timing submitted=%u displayed=%u refresh=%u "
                   "sync_refresh=%u sync_ns=%" PRId64 " backbuffer=%ux%u\n",
                   submit_count, stats.PresentCount, stats.PresentRefreshCount,
                   stats.SyncRefreshCount, qpc_to_ns(sw, stats.SyncQPCTime.QuadPart),
                   desc.BufferDesc.Width, desc.BufferDesc.Height);

    // Detecting skipped vsyncs is possible but not supported yet
    info->skipped_vsyncs = -1;

    // Get the number of physical vsyncs that have passed since the last call.
    // Check for 0 here, since sometimes GetFrameStatistics returns S_OK but
    // with 0s in some (all?) members of DXGI_FRAME_STATISTICS.
    unsigned src_passed = 0;
    if (stats.SyncRefreshCount && p->last_sync_refresh_count)
        src_passed = stats.SyncRefreshCount - p->last_sync_refresh_count;
    p->last_sync_refresh_count = stats.SyncRefreshCount;

    // Get the elapsed time passed between the above vsyncs
    unsigned sqt_passed = 0;
    if (stats.SyncQPCTime.QuadPart && p->last_sync_qpc_time)
        sqt_passed = stats.SyncQPCTime.QuadPart - p->last_sync_qpc_time;
    p->last_sync_qpc_time = stats.SyncQPCTime.QuadPart;

    // The vsync duration estimated from the statistics, the time between
    // their vsyncs over their refresh count, is off for a window presenting
    // below the refresh rate, the refresh count skips the vsyncs DWM did not
    // compose. The VO knows the refresh rate, use its interval and keep the
    // estimate for a VO without one.
    double vsync_ns = vo_get_vsync_interval(sw->ctx->vo);
    if (vsync_ns > 0) {
        p->vsync_duration_qpc = llrint(vsync_ns * p->perf_freq / 1e9);
    } else if (src_passed && sqt_passed) {
        p->vsync_duration_qpc = sqt_passed / src_passed;
    }
    if (p->vsync_duration_qpc)
        info->vsync_duration = qpc_to_ns(sw, p->vsync_duration_qpc);

    // If the physical frame rate is known and the other members of
    // DXGI_FRAME_STATISTICS are non-0, report the vsync of the last displayed
    // present
    if (p->vsync_duration_qpc && stats.PresentCount &&
        stats.PresentRefreshCount && stats.SyncRefreshCount &&
        stats.SyncQPCTime.QuadPart)
    {
        // The statistics time one vsync, SyncRefreshCount. When the present
        // went out on that one, its time is exact. When they time a later
        // one, the present went out as many vsyncs before it as the two
        // refresh counts differ, as far as the counts go: for a window
        // presenting below the refresh rate they skip the vsyncs DWM did not
        // compose.
        int vsyncs_since = stats.SyncRefreshCount - stats.PresentRefreshCount;
        int64_t displayed_qpc = stats.SyncQPCTime.QuadPart - vsyncs_since * p->vsync_duration_qpc;
        info->displayed_time = mp_time_ns() + (qpc_to_ns(sw, displayed_qpc) - qpc_ns_now(sw));
        info->displayed_age = submit_count - stats.PresentCount;
        info->displayed_estimated = vsyncs_since != 0;
    }
}

static bool d3d11_set_fullscreen(struct ra_ctx *ctx)
{
    struct priv *p = ctx->priv;
    HRESULT hr;

    m_config_cache_update(p->opts_cache);

    if (!p->swapchain) {
        MP_ERR(ctx, "Full screen configuration was requested before D3D11 "
                    "swap chain was ready!");
        return false;
    }

    // we only want exclusive FS if we are entering FS and
    // exclusive FS is enabled. Otherwise disable exclusive FS.
    bool enable_exclusive_fs = p->vo_opts->fullscreen &&
                               p->opts->exclusive_fs;

    MP_VERBOSE(ctx, "%s full-screen exclusive mode while %s fullscreen\n",
               enable_exclusive_fs ? "Enabling" : "Disabling",
               ctx->vo->opts->fullscreen ? "entering" : "leaving");

    hr = IDXGISwapChain_SetFullscreenState(p->swapchain,
                                           enable_exclusive_fs, NULL);
    if (FAILED(hr))
        return false;
    p->fullscreen_state = enable_exclusive_fs;

    if (!resize(ctx))
        return false;

    return true;
}

static int d3d11_control(struct ra_ctx *ctx, int *events, int request, void *arg)
{
    struct priv *p = ctx->priv;
    int ret = -1;
    bool fullscreen_switch_needed = false;

    switch (request) {
    case VOCTRL_VO_OPTS_CHANGED: {
        void *changed_option;

        while (m_config_cache_get_next_changed(p->vo_opts_cache,
                                               &changed_option))
        {
            struct mp_vo_opts *vo_opts = p->vo_opts_cache->opts;

            if (changed_option == &vo_opts->fullscreen) {
                fullscreen_switch_needed = true;
            }
        }

        break;
    }
    default:
        break;
    }

    // if leaving full screen, handle d3d11 stuff first, then general
    // windowing
    if (fullscreen_switch_needed && !p->vo_opts->fullscreen) {
        if (!d3d11_set_fullscreen(ctx))
            return VO_FALSE;

        fullscreen_switch_needed = false;
    }

    ret = ctx->opts.composition ? VO_TRUE : vo_w32_control(ctx->vo, events, request, arg);

    // if entering full screen, handle d3d11 after general windowing stuff
    if (fullscreen_switch_needed && p->vo_opts->fullscreen) {
        if (!d3d11_set_fullscreen(ctx))
            return VO_FALSE;

        fullscreen_switch_needed = false;
    }

    if (*events & VO_EVENT_RESIZE) {
        if (!resize(ctx))
            return VO_ERROR;
    }

    if (!ctx->opts.composition && (*events & VO_EVENT_FOCUS) &&
        !p->fullscreen_state && p->vo_opts->fullscreen && p->opts->exclusive_fs)
    {
        bool focused = false;
        int focus_events = 0;
        vo_w32_control(ctx->vo, &focus_events, VOCTRL_GET_FOCUSED, &focused);
        if (focused)
            d3d11_set_fullscreen(ctx);
    }

    return ret;
}

static void d3d11_uninit(struct ra_ctx *ctx)
{
    struct priv *p = ctx->priv;

    IDXGIDebug *debug = NULL;
    IDXGIInfoQueue *iqueue = NULL;
    if (p->device && (ID3D11Device_GetCreationFlags(p->device) & D3D11_CREATE_DEVICE_DEBUG))
        mp_d3d11_get_debug_interfaces(ctx->log, &debug, &iqueue);

    if (p->swapchain)
        IDXGISwapChain_SetFullscreenState(p->swapchain, FALSE, NULL);

    if (ctx->ra)
        ra_tex_free(ctx->ra, &p->backbuffer);
    if (p->backbuffer_audit)
        fclose(p->backbuffer_audit);
    SAFE_RELEASE(p->backbuffer_staging);
    SAFE_RELEASE(p->swapchain);
    if (!ctx->opts.composition) {
        vo_w32_uninit(ctx->vo);
    } else {
        vo_w32_swapchain(ctx->vo, NULL);
    }
    SAFE_RELEASE(p->device);
    mp_dxgi_factory_uninit(&p->dxgi_ctx);

    // Destroy the RA last to prevent objects we hold from showing up in D3D's
    // leak checker
    if (ctx->ra)
        ctx->ra->fns->destroy(ctx->ra);

    if (debug)
        mp_d3d11_report_live_objects(ctx->log, debug, iqueue);
    SAFE_RELEASE(debug);
    SAFE_RELEASE(iqueue);
}

static const struct ra_swapchain_fns d3d11_swapchain = {
    .color_depth  = d3d11_color_depth,
    .target_csp   = d3d11_target_color_space,
    .target_ref_luma = d3d11_target_ref_luma,
    .start_frame  = d3d11_start_frame,
    .submit_frame = d3d11_submit_frame,
    .swap_buffers = d3d11_swap_buffers,
    .present_frame = d3d11_present_frame,
    .get_vsync    = d3d11_get_vsync,
};

static bool d3d11_init(struct ra_ctx *ctx)
{
    struct priv *p = ctx->priv = talloc_zero(ctx, struct priv);
    p->trace_present_timing = getenv("MPV_D3D11_PRESENT_TIMING") != NULL;
    const char *audit_path = getenv("MPV_D3D11_BACKBUFFER_AUDIT");
    if (audit_path && audit_path[0]) {
        p->backbuffer_audit = fopen(audit_path, "wb");
        if (!p->backbuffer_audit)
            MP_ERR(ctx, "Could not open DXGI backbuffer audit file.\n");
    }
    p->opts_cache = m_config_cache_alloc(ctx, ctx->global, &d3d11_conf);
    p->opts = p->opts_cache->opts;

    p->vo_opts_cache = m_config_cache_alloc(ctx, ctx->vo->global, &vo_sub_opts);
    p->vo_opts = p->vo_opts_cache->opts;

    LARGE_INTEGER perf_freq;
    QueryPerformanceFrequency(&perf_freq);
    p->perf_freq = perf_freq.QuadPart;

    struct ra_swapchain *sw = ctx->swapchain = talloc_zero(ctx, struct ra_swapchain);
    sw->priv = p;
    sw->ctx = ctx;
    sw->fns = &d3d11_swapchain;

    struct d3d11_device_opts dopts = {
        .debug = ctx->opts.debug,
        .allow_warp = p->opts->warp != 0,
        .force_warp = p->opts->warp == 1,
        .max_feature_level = p->opts->feature_level,
        .max_frame_latency = ctx->vo->opts->swapchain_depth,
        .adapter_name = p->opts->adapter_name,
    };
    if (!mp_d3d11_create_present_device(ctx->log, &dopts, &p->device))
        goto error;

    if (!spirv_compiler_init(ctx))
        goto error;
    ctx->ra = ra_d3d11_create(p->device, ctx->log, ctx->spirv);
    if (!ctx->ra)
        goto error;

    ctx->opts.composition = p->opts->output_mode == 1;
    if (!ctx->opts.composition && !vo_w32_init(ctx->vo))
        goto error;

    if (ctx->opts.composition && !vo_w32_composition_size(ctx->vo))
        goto error;

    if (!ctx->opts.composition && ctx->opts.want_alpha)
        vo_w32_set_transparency(ctx->vo, ctx->opts.want_alpha);

    UINT usage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT;
    if (ID3D11Device_GetFeatureLevel(p->device) >= D3D_FEATURE_LEVEL_11_0 &&
        p->opts->output_format != DXGI_FORMAT_B8G8R8A8_UNORM)
    {
        usage |= DXGI_USAGE_UNORDERED_ACCESS;
    }

    struct d3d11_swapchain_opts scopts = {
        .window = ctx->opts.composition ? NULL : vo_w32_hwnd(ctx->vo),
        .width = ctx->vo->dwidth,
        .height = ctx->vo->dheight,
        .format = p->opts->output_format,
        .color_space = p->opts->color_space,
        .configured_csp = &p->swapchain_csp,
        .flip = p->opts->flip,
        // Add one frame for the backbuffer
        .length = ctx->vo->opts->swapchain_depth + 1,
        .usage = usage,
    };
    if (!mp_d3d11_create_swapchain(p->device, ctx->log, &scopts, &p->swapchain))
        goto error;

    if (ctx->opts.composition)
        vo_w32_swapchain(ctx->vo, p->swapchain);

    return true;

error:
    d3d11_uninit(ctx);
    return false;
}

static void d3d11_update_render_opts(struct ra_ctx *ctx)
{
    if (ctx->opts.composition)
        return;
    vo_w32_set_transparency(ctx->vo, ctx->opts.want_alpha);
}

IDXGISwapChain *ra_d3d11_ctx_get_swapchain(struct ra_ctx *ra)
{
    if (ra->swapchain->fns != &d3d11_swapchain)
        return NULL;

    struct priv *p = ra->priv;

    IDXGISwapChain_AddRef(p->swapchain);

    return p->swapchain;
}

#ifdef PL_HAVE_D3D11
bool ra_d3d11_ctx_get_output_desc(struct ra_ctx *ra, DXGI_OUTPUT_DESC1 *desc)
{
    struct priv *p = ra->priv;
    return !ra->opts.composition &&
        mp_dxgi_output_desc_from_hwnd(&p->dxgi_ctx, vo_w32_hwnd(ra->vo), desc);
}

bool ra_d3d11_ctx_get_windows_display(struct ra_ctx *ra, struct vo_windows_display *display)
{
    DXGI_OUTPUT_DESC1 desc;
    if (!ra_d3d11_ctx_get_output_desc(ra, &desc))
        return false;

    struct mp_w32_display_timing timing;
    mp_w32_displayconfig_get_target(desc.DeviceName, &timing);
    struct pl_color_space color = mp_dxgi_desc_to_color_space(&desc);
    *display = (struct vo_windows_display){
        .width = timing.width, .height = timing.height, .refresh_hz = timing.refresh_hz,
        .bpc = desc.BitsPerColor, .dxgi_csp = desc.ColorSpace,
        .primaries = color.primaries,
        .transfer = color.transfer == PL_COLOR_TRC_SRGB ? PL_COLOR_TRC_GAMMA22 : color.transfer,
    };
    return true;
}

bool ra_d3d11_ctx_set_output_space(struct ra_ctx *ra, int color_space)
{
    struct priv *p = ra->priv;
    IDXGISwapChain3 *chain = NULL;
    HRESULT hr = IDXGISwapChain_QueryInterface(p->swapchain, &IID_IDXGISwapChain3,
                                              (void **)&chain);
    if (FAILED(hr))
        return false;
    UINT support = 0;
    hr = IDXGISwapChain3_CheckColorSpaceSupport(chain, color_space, &support);
    bool ok = SUCCEEDED(hr) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) &&
        SUCCEEDED(IDXGISwapChain3_SetColorSpace1(chain, color_space));
    SAFE_RELEASE(chain);
    return ok;
}

bool ra_d3d11_ctx_can_request_hdr10(struct ra_ctx *ra)
{
    struct priv *p = ra->priv;
    DXGI_OUTPUT_DESC1 desc;
    return (p->opts->output_format == DXGI_FORMAT_UNKNOWN ||
            p->opts->output_format == DXGI_FORMAT_R10G10B10A2_UNORM) &&
           ra_d3d11_ctx_get_output_desc(ra, &desc) && desc.BitsPerColor >= 10 &&
           desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

/* CB1 is a 10-bit PQ swapchain contract, not an HDMI-wire bit-depth test.
 * Windows HDR may be active on an 8-bit transport (DWM/driver dithering).
 * Keep the display's PQ mode and actual RGB10A2 buffer/Present support as
 * independent proofs. Do not relax MADVR/HDR210's existing admission. */
bool ra_d3d11_ctx_can_request_cb1_hdr10(struct ra_ctx *ra)
{
    if (!ra || !ra->swapchain || ra->swapchain->fns != &d3d11_swapchain)
        return false;
    struct priv *p = ra->priv;
    DXGI_OUTPUT_DESC1 display;
    DXGI_SWAP_CHAIN_DESC buffer;
    if ((p->opts->output_format != DXGI_FORMAT_UNKNOWN &&
         p->opts->output_format != DXGI_FORMAT_R10G10B10A2_UNORM) ||
        !ra_d3d11_ctx_get_output_desc(ra, &display) ||
        display.BitsPerColor < 8 ||
        display.ColorSpace != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 ||
        !p->swapchain ||
        FAILED(IDXGISwapChain_GetDesc(p->swapchain, &buffer)) ||
        buffer.BufferDesc.Format != DXGI_FORMAT_R10G10B10A2_UNORM)
        return false;
    IDXGISwapChain3 *chain = NULL;
    if (FAILED(IDXGISwapChain_QueryInterface(p->swapchain, &IID_IDXGISwapChain3,
                                             (void **)&chain)))
        return false;
    UINT support = 0;
    HRESULT hr = IDXGISwapChain3_CheckColorSpaceSupport(
        chain, DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &support);
    SAFE_RELEASE(chain);
    return SUCCEEDED(hr) &&
        (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT);
}

HRESULT ra_d3d11_ctx_set_hdr10_metadata(struct ra_ctx *ra,
                                       const DXGI_HDR_METADATA_HDR10 *metadata)
{
    struct priv *p = ra->priv;
    IDXGISwapChain4 *chain = NULL;
    HRESULT hr = IDXGISwapChain_QueryInterface(p->swapchain, &IID_IDXGISwapChain4,
                                               (void **)&chain);
    if (SUCCEEDED(hr)) {
        DXGI_HDR_METADATA_HDR10 data = {0};
        if (metadata)
            data = *metadata;
        hr = IDXGISwapChain4_SetHDRMetaData(chain,
            metadata ? DXGI_HDR_METADATA_TYPE_HDR10 : DXGI_HDR_METADATA_TYPE_NONE,
            metadata ? sizeof(data) : 0, metadata ? &data : NULL);
    }
    SAFE_RELEASE(chain);
    return hr;
}

void ra_d3d11_ctx_set_swapchain_params(struct ra_ctx *ra,
                                       struct pl_d3d11_swapchain_params *params)
{
    mp_assert(ra->swapchain->fns == &d3d11_swapchain);

    struct priv *p = ra->priv;
    int fmt = p->opts->output_format;

    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
        params->alpha_bits = 8;
        params->color_bits = 8;
        // This is redundant, as alpha bits would force 8-bit output format,
        // but set it anyway to be explicit.
        params->disable_10bit_sdr = true;
        break;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
        params->alpha_bits = 2;
        params->color_bits = 10;
        break;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        params->alpha_bits = 16;
        params->color_bits = 16;
        break;
    default:
        params->alpha_bits = ra->opts.want_alpha ? 8 : 0;
    };
}
#endif

const struct ra_ctx_fns ra_ctx_d3d11 = {
    .type               = "d3d11",
    .name               = "d3d11",
    .description        = "Direct3D 11",
    .reconfig           = d3d11_reconfig,
    .control            = d3d11_control,
    .update_render_opts = d3d11_update_render_opts,
    .init               = d3d11_init,
    .uninit             = d3d11_uninit,
};
