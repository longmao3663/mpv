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

#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>

#include <libavutil/pixfmt.h>

#include "common/common.h"
#include "options/m_config.h"
#include "osdep/windows_utils.h"
#include "video/fmt-conversion.h"
#include "video/img_format.h"
#include "video/hwdec.h"
#include "video/d3d.h"
#include "video/out/d3d11/ra_d3d11.h"
#include "video/out/gpu/hwdec.h"

static const struct d3d11_format {
    enum AVPixelFormat pixfmt;
    DXGI_FORMAT dxfmt;
    const char *planes[4];
} d3d11_formats[] = {
    {AV_PIX_FMT_NV12,    DXGI_FORMAT_NV12,               {"r8", "rg8"}},
    {AV_PIX_FMT_P010,    DXGI_FORMAT_P010,               {"r16", "rg16"}},
    {AV_PIX_FMT_P012,    DXGI_FORMAT_P016,               {"r16", "rg16"}},
    {AV_PIX_FMT_P016,    DXGI_FORMAT_P016,               {"r16", "rg16"}},
    {AV_PIX_FMT_VUYX,    DXGI_FORMAT_AYUV,               {"rgba8"}},
    {AV_PIX_FMT_XV30,    DXGI_FORMAT_Y410,               {"rgb10_a2"}},
    {AV_PIX_FMT_XV36,    DXGI_FORMAT_Y416,               {"rgba16"}},
#ifdef AV_PIX_FMT_XV48 // Added in 8.0
    {AV_PIX_FMT_XV48,    DXGI_FORMAT_Y416,               {"rgba16"}},
#endif
    {AV_PIX_FMT_BGRA,    DXGI_FORMAT_B8G8R8A8_UNORM,     {"bgra8"}},
    {AV_PIX_FMT_X2BGR10, DXGI_FORMAT_R10G10B10A2_UNORM,  {"rgb10_a2"}},
    {AV_PIX_FMT_RGBAF16, DXGI_FORMAT_R16G16B16A16_FLOAT, {"rgba16hf"}},
};

static const struct d3d11_format *d3d11_format_for_imgfmt(int imgfmt)
{
    for (int i = 0; i < MP_ARRAY_SIZE(d3d11_formats); i++) {
        if (pixfmt2imgfmt(d3d11_formats[i].pixfmt) == imgfmt)
            return &d3d11_formats[i];
    }
    return NULL;
}

#define OPT_BASE_STRUCT struct d3d11va_opts
const struct m_sub_options d3d11va_conf = {
    .opts = (const struct m_option[]) {
        {"d3d11va-zero-copy", OPT_BOOL(zero_copy)},
        {0}
    },
    .defaults = &(const struct d3d11va_opts) {0},
    .size = sizeof(struct d3d11va_opts)
};

struct priv_owner {
    struct d3d11va_opts *opts;

    struct mp_hwdec_ctx hwctx;
    ID3D11Device *device;
    ID3D11Device1 *device1;

    int supported_fmts[MP_ARRAY_SIZE(d3d11_formats) + 1];
};

struct priv {
    // 1-copy path
    ID3D11DeviceContext1 *ctx;
    ID3D11Texture2D *copy_tex;

    // zero-copy path
    int num_planes;
    const struct ra_format *fmt[4];
};

static void uninit(struct ra_hwdec *hw)
{
    struct priv_owner *p = hw->priv;
    hwdec_devices_remove(hw->devs, &p->hwctx);
    av_buffer_unref(&p->hwctx.av_device_ref);
    SAFE_RELEASE(p->device);
    SAFE_RELEASE(p->device1);
}

static int init(struct ra_hwdec *hw)
{
    struct priv_owner *p = hw->priv;
    HRESULT hr;

    if (!ra_is_d3d11(hw->ra_ctx->ra))
        return -1;
    p->device = ra_d3d11_get_device(hw->ra_ctx->ra);
    if (!p->device)
        return -1;

    p->opts = mp_get_config_group(hw->priv, hw->global, &d3d11va_conf);

    // D3D11VA requires Direct3D 11.1, so this should always succeed
    hr = ID3D11Device_QueryInterface(p->device, &IID_ID3D11Device1,
                                     (void**)&p->device1);
    if (FAILED(hr)) {
        MP_ERR(hw, "Failed to get D3D11.1 interface: %s\n",
               mp_HRESULT_to_str(hr));
        return -1;
    }

    ID3D10Multithread *multithread;
    hr = ID3D11Device_QueryInterface(p->device, &IID_ID3D10Multithread,
                                     (void **)&multithread);
    if (FAILED(hr)) {
        MP_ERR(hw, "Failed to get Multithread interface: %s\n",
               mp_HRESULT_to_str(hr));
        return -1;
    }
    ID3D10Multithread_SetMultithreadProtected(multithread, TRUE);
    ID3D10Multithread_Release(multithread);

    int num_fmts = 0;
    for (int i = 0; i < MP_ARRAY_SIZE(d3d11_formats); i++) {
        UINT support = 0;
        hr = ID3D11Device_CheckFormatSupport(p->device, d3d11_formats[i].dxfmt,
                                             &support);
        if (SUCCEEDED(hr) && (support & D3D11_FORMAT_SUPPORT_TEXTURE2D))
            p->supported_fmts[num_fmts++] = pixfmt2imgfmt(d3d11_formats[i].pixfmt);
    }
    p->supported_fmts[num_fmts] = 0;

    p->hwctx = (struct mp_hwdec_ctx){
        .driver_name = hw->driver->name,
        .av_device_ref = d3d11_wrap_device_ref(p->device),
        .supported_formats = p->supported_fmts,
        .hw_imgfmt = IMGFMT_D3D11,
    };

    if (!p->hwctx.av_device_ref) {
        MP_VERBOSE(hw, "Failed to create hwdevice_ctx\n");
        return -1;
    }

    hwdec_devices_add(hw->devs, &p->hwctx);
    return 0;
}

static void mapper_uninit(struct ra_hwdec_mapper *mapper)
{
    struct priv *p = mapper->priv;
    for (int i = 0; i < 4; i++)
        ra_tex_free(mapper->ra, &mapper->tex[i]);
    SAFE_RELEASE(p->copy_tex);
    SAFE_RELEASE(p->ctx);
}

static int mapper_create_copy(struct ra_hwdec_mapper *mapper);

static int mapper_init(struct ra_hwdec_mapper *mapper)
{
    struct priv_owner *o = mapper->owner->priv;
    struct priv *p = mapper->priv;

    mapper->dst_params = mapper->src_params;
    mapper->dst_params.imgfmt = mapper->src_params.hw_subfmt;
    mapper->dst_params.hw_subfmt = 0;

    const struct d3d11_format *fmt =
        d3d11_format_for_imgfmt(mapper->dst_params.imgfmt);
    if (!fmt) {
        MP_ERR(mapper, "Unsupported surface format: %s\n",
               mp_imgfmt_to_name(mapper->dst_params.imgfmt));
        return -1;
    }

    p->num_planes = 0;
    for (int i = 0; i < MP_ARRAY_SIZE(fmt->planes) && fmt->planes[i]; i++) {
        p->fmt[i] = ra_find_named_format(mapper->ra, fmt->planes[i]);
        if (!p->fmt[i]) {
            MP_ERR(mapper, "Could not find RA format '%s'\n", fmt->planes[i]);
            return -1;
        }
        p->num_planes++;
    }

    // In the zero-copy path, we create the ra_tex objects in the map operation,
    // so storing the per-plane formats above is all that's needed.
    // Even-sized semiplanar destinations are required both by direct
    // admission and by the optional GPU-only staging fallback.
    if (p->num_planes == 2) {
        mapper->dst_params.w = MP_ALIGN_UP(mapper->dst_params.w, 2);
        mapper->dst_params.h = MP_ALIGN_UP(mapper->dst_params.h, 2);
    }
    if (o->opts->zero_copy)
        return 0;
    return mapper_create_copy(mapper);
}

static int mapper_create_copy(struct ra_hwdec_mapper *mapper)
{
    struct priv_owner *o = mapper->owner->priv;
    struct priv *p = mapper->priv;
    const struct d3d11_format *fmt = d3d11_format_for_imgfmt(mapper->dst_params.imgfmt);
    HRESULT hr;
    if (!fmt)
        return -1;

    // Only the semiplanar 4:2:0 textures require even dimensions. Packed RGB
    // frames from hardware filters can have an unpadded, odd-sized texture.
    if (p->num_planes == 2) {
        mapper->dst_params.w = MP_ALIGN_UP(mapper->dst_params.w, 2);
        mapper->dst_params.h = MP_ALIGN_UP(mapper->dst_params.h, 2);
    }

    struct mp_image layout = {0};
    mp_image_set_params(&layout, &mapper->dst_params);

    D3D11_TEXTURE2D_DESC copy_desc = {
        .Width = mapper->dst_params.w,
        .Height = mapper->dst_params.h,
        .MipLevels = 1,
        .ArraySize = 1,
        .SampleDesc.Count = 1,
        .Format = fmt->dxfmt,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE,
    };
    hr = ID3D11Device_CreateTexture2D(o->device, &copy_desc, NULL,
                                      &p->copy_tex);
    if (FAILED(hr)) {
        MP_FATAL(mapper, "Could not create shader resource texture\n");
        return -1;
    }

    for (int i = 0; i < p->num_planes; i++) {
        mapper->tex[i] = ra_d3d11_wrap_tex_video(mapper->ra, p->copy_tex,
            mp_image_plane_w(&layout, i), mp_image_plane_h(&layout, i), 0,
            p->fmt[i]);
        if (!mapper->tex[i]) {
            MP_FATAL(mapper, "Could not create RA texture view\n");
            mapper_uninit(mapper);
            return -1;
        }
    }

    // A ref to the immediate context is needed for CopySubresourceRegion
    ID3D11Device1_GetImmediateContext1(o->device1, &p->ctx);

    return 0;
}

static int mapper_map(struct ra_hwdec_mapper *mapper)
{
    struct priv *p = mapper->priv;
    ID3D11Texture2D *tex = (void *)mapper->src->planes[0];
    struct priv_owner *o = mapper->owner->priv;
    intptr_t subresource = (intptr_t)mapper->src->planes[1];
    const struct d3d11_format *fmt = d3d11_format_for_imgfmt(mapper->dst_params.imgfmt);
    if (!tex || !fmt || subresource < 0)
        return -1;
    ID3D11Device *source_device = NULL;
    ID3D11Texture2D_GetDevice(tex, &source_device);
    bool same_device = source_device == o->device;
    SAFE_RELEASE(source_device);
    D3D11_TEXTURE2D_DESC desc2d;
    ID3D11Texture2D_GetDesc(tex, &desc2d);
    if (!same_device || desc2d.Format != fmt->dxfmt || desc2d.MipLevels != 1 ||
        desc2d.SampleDesc.Count != 1 || (uint64_t)subresource >= desc2d.ArraySize ||
        desc2d.Width < mapper->dst_params.w || desc2d.Height < mapper->dst_params.h) {
        MP_ERR(mapper, "D3D11 decoded texture device/format/slice/extent mismatch.\n");
        return -1;
    }

    // A padded decoder surface cannot be interpreted as a full-raster CB1
    // source. If it or its SRV is incompatible, fall back only to same-device
    // GPU staging, never to a CPU download. Retain that mapper's copy texture.
    if (!p->copy_tex) {
        bool direct = (desc2d.BindFlags & D3D11_BIND_SHADER_RESOURCE) &&
            (!mapper->require_exact_extent ||
             (desc2d.Width == mapper->dst_params.w && desc2d.Height == mapper->dst_params.h));
        if (direct) {
            for (int i = 0; i < p->num_planes; i++) {
                int div = i >= 1 ? 2 : 1;
                mapper->tex[i] = ra_d3d11_wrap_tex_video(mapper->ra, tex,
                    desc2d.Width / div, desc2d.Height / div, subresource, p->fmt[i]);
                if (!mapper->tex[i]) {
                    direct = false;
                    break;
                }
            }
            if (direct) {
                mapper->transfer = RA_HWDEC_TRANSFER_D3D11_DIRECT;
                return 0;
            }
        }
        MP_VERBOSE(mapper, "D3D11 native mapping requires GPU staging: surface=%ux%u visible=%dx%d bind=0x%x exact=%d.\n",
                   (unsigned)desc2d.Width, (unsigned)desc2d.Height,
                   mapper->dst_params.w, mapper->dst_params.h,
                   (unsigned)desc2d.BindFlags, mapper->require_exact_extent);
        for (int i = 0; i < p->num_planes; i++)
            ra_tex_free(mapper->ra, &mapper->tex[i]);
        if (mapper_create_copy(mapper) < 0)
            return -1;
    }

    if (p->copy_tex) {
        if (desc2d.Width < mapper->dst_params.w || desc2d.Height < mapper->dst_params.h) {
            MP_ERR(mapper, "D3D11 source texture %ux%u is smaller than copy region %dx%d.\n",
                   desc2d.Width, desc2d.Height, mapper->dst_params.w, mapper->dst_params.h);
            return -1;
        }
        ID3D11DeviceContext1_CopySubresourceRegion1(p->ctx,
            (ID3D11Resource *)p->copy_tex, 0, 0, 0, 0,
            (ID3D11Resource *)tex, subresource, (&(D3D11_BOX) {
                .left = 0,
                .top = 0,
                .front = 0,
                .right = mapper->dst_params.w,
                .bottom = mapper->dst_params.h,
                .back = 1,
            }), D3D11_COPY_DISCARD);

        // Copy ordered on the same multithread-protected immediate context.
        // The mapper owns independent shader-resource storage for this role.
        mapper->transfer = RA_HWDEC_TRANSFER_D3D11_GPU_COPY;
        mp_image_unrefp(&mapper->src);
    }

    return 0;
}

static void mapper_unmap(struct ra_hwdec_mapper *mapper)
{
    struct priv *p = mapper->priv;
    if (p->copy_tex)
        return;
    for (int i = 0; i < 4; i++)
        ra_tex_free(mapper->ra, &mapper->tex[i]);
}

const struct ra_hwdec_driver ra_hwdec_d3d11va = {
    .name = "d3d11va",
    .priv_size = sizeof(struct priv_owner),
    .imgfmts = {IMGFMT_D3D11, 0},
    .device_type = AV_HWDEVICE_TYPE_D3D11VA,
    .init = init,
    .uninit = uninit,
    .mapper = &(const struct ra_hwdec_mapper_driver){
        .priv_size = sizeof(struct priv),
        .init = mapper_init,
        .uninit = mapper_uninit,
        .map = mapper_map,
        .unmap = mapper_unmap,
    },
};
