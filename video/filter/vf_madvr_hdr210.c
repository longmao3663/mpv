/* mpv adapter for the libmadvr HDR210 graph and Windows legacy worker. */
#include "config.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <d3d11.h>
#include <libavutil/hwcontext_d3d11va.h>
#include "video/d3d.h"
#endif
#include <math.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include "common/common.h"
#include "common/msg.h"
#include "misc/path_utils.h"
#include "options/m_config.h"
#include "options/path.h"
#include "osdep/timer.h"
#include "filters/f_autoconvert.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "sub/osd.h"
#include "video/mp_image.h"
#include "video/mp_image_pool.h"
#include "video/fmt-conversion.h"
#include "video/hwdec.h"
#include "video/out/gpu/video.h"
#ifdef _WIN32
#include <hdr210_gpu.h>
#else
#include <hdr210_gpu_common.h>
#endif
#if HAVE_HDR210_VULKAN
#include <libavutil/hwcontext_vulkan.h>
#include <hdr210_gpu_vk.h>
#endif
#if HAVE_HDR210_VULKAN && HAVE_VAAPI && HAVE_DRM && defined(__linux__)
#include <drm_fourcc.h>
#include <libavutil/hwcontext_drm.h>
#define HDR210_VAAPI_MAP 1
#endif
#include "video/hdr210_smooth_motion.h"
#include "video/filter/hdr210_dovi.h"

#define IMGFMT_420P10 pixfmt2imgfmt(AV_PIX_FMT_YUV420P10LE)

#define INPUT_BYTES (3840 * 2160 * 3)
struct options {
    int port;
    char *token, *profile;
    bool native_gpu;
    bool vaapi_map;
    int presentation;
    int target_gamut;
    bool linear_output;
    int smooth_motion;
    bool presentation_limited;
    struct hdr210_gpu_options gpu;
};

#ifdef _WIN32
struct wire { uint32_t magic, a, b, c; uint64_t frame; double x, y; };
_Static_assert(sizeof(struct wire) == 40, "HDR210 wire layout");
#endif

struct priv {
    uint64_t compare_generation, compare_native_generation, compare_sequence;
    struct options *opts;
    struct mp_pin *in;
    bool failed;
#ifdef _WIN32
    SOCKET socket;
    bool winsock, reset;
    uint64_t sequence;
    uint8_t *packet;
#endif
    bool native_gpu, native_dovi_fallback, native_dovi_missing;
    bool other_dovi_warned;
    struct hdr210_gpu *graph;
    AVBufferRef *native_device_ref, *native_pool;
    int pool_w, pool_h;
    struct m_config_cache *hwdec_opts;
    bool use_vulkan, pq16;
#if HAVE_HDR210_VULKAN
    VkDevice vk_device;
    struct { VkImage image; VkImageView view; } vk_out_views[64];
    int vk_out_view_count;
    VkImageView vk_in_prev[2];
    struct mp_image *vk_in_prev_image;
#endif
};

static bool native_dovi_supported(const struct mp_image *in)
{
    struct mp_rect crop = in->params.crop;
    return !in->dovi_layered && in->dolby_vision_profile == 5 && in->params.repr.dovi &&
           !in->enhancement_layer && hdr210_dovi_dimensions_supported(in->w, in->h) &&
           crop.x0 == 0 && crop.y0 == 0 && crop.x1 == in->w && crop.y1 == in->h;
}

static bool preserve_native_dovi(const struct mp_image *in)
{
    bool has_dovi = in->dovi || in->params.repr.dovi;
    for (int i = 0; !has_dovi && i < in->num_ff_side_data; i++) {
        enum AVFrameSideDataType type = in->ff_side_data[i].type;
        has_dovi = type == AV_FRAME_DATA_DOVI_METADATA ||
                   type == AV_FRAME_DATA_DOVI_RPU_BUFFER;
    }
    bool track_declared_dovi = (in->dolby_vision_profile != 0) ||
                               in->dovi_el_expected || in->dovi_layered;
    bool segment_dovi_protected = in->dovi_layered || in->dovi_el_expected ||
                                  in->dolby_vision_profile == 7 ||
                                  in->dolby_vision_profile == 8;
    return hdr210_dovi_native_required_ctx(in->dolby_vision_profile,
                                           track_declared_dovi,
                                           in->dolby_vision_profile,
                                           segment_dovi_protected,
                                           has_dovi,
                                           in->enhancement_layer != NULL,
                                           in->dovi_layered);
}

static void native_dovi_clear_metadata(struct mp_image *out)
{
    out->params.repr.dovi = NULL;
    av_buffer_unref(&out->dovi);
    out->dolby_vision_profile = 0;
    int count = 0;
    for (int i = 0; i < out->num_ff_side_data; i++) {
        struct mp_ff_side_data *data = &out->ff_side_data[i];
        switch (data->type) {
        case AV_FRAME_DATA_DOVI_METADATA:
        case AV_FRAME_DATA_DOVI_RPU_BUFFER:
        case AV_FRAME_DATA_MASTERING_DISPLAY_METADATA:
        case AV_FRAME_DATA_CONTENT_LIGHT_LEVEL:
        case AV_FRAME_DATA_DYNAMIC_HDR_PLUS:
            av_buffer_unref(&data->buf);
            break;
        default:
            out->ff_side_data[count++] = *data;
            break;
        }
    }
    out->num_ff_side_data = count;
}

static void native_log(void *context, int level, const char *message)
{
    struct mp_filter *f = context;
    const int levels[] = {MSGL_ERR, MSGL_WARN, MSGL_INFO, MSGL_V, MSGL_TRACE};
    mp_msg(f->log, levels[level], "%s", message);
}

static const char *native_cache_prefix(struct mp_filter *f)
{
    struct gl_video_opts *opts = mp_get_config_group(f, f->global, &gl_video_conf);
    char *dir = NULL;
    if (opts->shader_cache) {
        dir = opts->shader_cache_dir && opts->shader_cache_dir[0]
            ? mp_get_user_path(opts, f->global, opts->shader_cache_dir)
            : mp_find_user_file(opts, f->global, "cache", "");
    }
    char *prefix = NULL;
    if (dir && dir[0]) {
        mp_mkdirp(dir);
        prefix = mp_path_join(f, dir, "hdr210-dovi-");
    }
    talloc_free(opts);
    return prefix;
}

static bool smooth_motion_output(const struct options *opts)
{
    return opts->smooth_motion && opts->presentation && !opts->gpu.compare;
}

#if HAVE_HDR210_VULKAN
static void vk_lock_queue_cb(void *ctx, uint32_t qf, uint32_t idx)
{
#if LIBAVUTIL_VERSION_MAJOR < 62
    AVHWDeviceContext *avctx = ctx;
    AVVulkanDeviceContext *vk = avctx->hwctx;
    AV_NOWARN_DEPRECATED(if (vk->lock_queue) vk->lock_queue(avctx, qf, idx);)
#else
    (void)ctx; (void)qf; (void)idx;
#endif
}

static void vk_unlock_queue_cb(void *ctx, uint32_t qf, uint32_t idx)
{
#if LIBAVUTIL_VERSION_MAJOR < 62
    AVHWDeviceContext *avctx = ctx;
    AVVulkanDeviceContext *vk = avctx->hwctx;
    AV_NOWARN_DEPRECATED(if (vk->unlock_queue) vk->unlock_queue(avctx, qf, idx);)
#else
    (void)ctx; (void)qf; (void)idx;
#endif
}

static VkImageView vk_make_view(struct priv *p, VkImage image, VkFormat format,
                                VkImageAspectFlags aspect, VkImageUsageFlags usage)
{
    VkImageViewUsageCreateInfo view_usage = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
        .usage = usage,
    };
    VkImageViewCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .pNext = &view_usage,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = {.aspectMask = aspect, .levelCount = 1, .layerCount = 1},
    };
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(p->vk_device, &ci, NULL, &view) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return view;
}

static void vk_destroy_view(struct priv *p, VkImageView view)
{
    if (view)
        vkDestroyImageView(p->vk_device, view, NULL);
}

// Output views are referenced by cached framebuffers inside libmadvr, so they
// live as long as the output pool. Callers guarantee the graph has released them.
static void vk_clear_views(struct priv *p)
{
    if (!p->vk_device)
        return;
    vkDeviceWaitIdle(p->vk_device);
    for (int i = 0; i < p->vk_out_view_count; i++)
        vk_destroy_view(p, p->vk_out_views[i].view);
    p->vk_out_view_count = 0;
    for (int i = 0; i < 2; i++) {
        vk_destroy_view(p, p->vk_in_prev[i]);
        p->vk_in_prev[i] = VK_NULL_HANDLE;
    }
    mp_image_unrefp(&p->vk_in_prev_image);
}

static void native_init_vulkan(struct mp_filter *f, struct mp_stream_info *info)
{
    struct priv *p = f->priv;
    struct hwdec_imgfmt_request request = {.imgfmt = IMGFMT_VULKAN, .probing = true};
    hwdec_devices_request_for_img_fmt(info->hwdec_devs, &request);
    struct mp_hwdec_ctx *hw = hwdec_devices_get_by_imgfmt_and_type(
        info->hwdec_devs, IMGFMT_VULKAN, AV_HWDEVICE_TYPE_VULKAN);
    if (!hw || !hw->av_device_ref)
        return;
    AVBufferRef *ref = av_buffer_ref(hw->av_device_ref);
    if (!ref)
        return;
    AVHWDeviceContext *avctx = (void *)ref->data;
    AVVulkanDeviceContext *vk = avctx->hwctx;
    uint32_t qf = UINT32_MAX;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(59, 34, 100)
    for (int i = 0; i < vk->nb_qf; i++) {
        if (vk->qf[i].flags & VK_QUEUE_GRAPHICS_BIT) {
            qf = (uint32_t)vk->qf[i].idx;
            break;
        }
    }
#else
    if (vk->nb_graphics_queues > 0 && vk->queue_family_index >= 0)
        qf = (uint32_t)vk->queue_family_index;
#endif
    VkQueue queue = VK_NULL_HANDLE;
    if (qf != UINT32_MAX) {
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(60, 32, 100)
        VkDeviceQueueInfo2 qi = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2,
            .flags = vk->queue_flags,
            .queueFamilyIndex = qf,
            .queueIndex = 0,
        };
        vkGetDeviceQueue2(vk->act_dev, &qi, &queue);
#else
        vkGetDeviceQueue(vk->act_dev, qf, 0, &queue);
#endif
    }
    if (!queue) {
        av_buffer_unref(&ref);
        return;
    }
    struct hdr210_gpu_vk_create_params params = {
        .abi_version = HDR210_GPU_VK_ABI_VERSION,
        .instance = vk->inst,
        .physical_device = vk->phys_dev,
        .device = vk->act_dev,
        .get_instance_proc_addr = vk->get_proc_addr,
        .queue = queue,
        .queue_family_index = qf,
        .queue_index = 0,
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(60, 32, 100)
        .queue_flags = vk->queue_flags,
#endif
        .lock_queue = vk_lock_queue_cb,
        .unlock_queue = vk_unlock_queue_cb,
        .queue_ctx = avctx,
        .device_extensions = vk->enabled_dev_extensions,
        .num_device_extensions = vk->nb_enabled_dev_extensions,
        .device_features = &vk->device_features,
        .options = p->opts->gpu,
        .assets = {
            .profile = p->opts->profile && p->opts->profile[0] ? p->opts->profile :
                getenv("MPV_HDR210_PROFILE"),
        },
        .dovi_cache_prefix = native_cache_prefix(f),
        .log = native_log,
        .log_context = f,
    };
    if (smooth_motion_output(p->opts))
        params.options.recovered_finalstep = false;
    p->graph = hdr210_gpu_vk_create(&params);
    if (!p->graph) {
        av_buffer_unref(&ref);
        return;
    }
    p->native_device_ref = ref;
    p->vk_device = vk->act_dev;
    p->use_vulkan = true;
}
#endif

#ifdef _WIN32
static bool native_init_d3d11(struct mp_filter *f, struct mp_stream_info *info)
{
    struct priv *p = f->priv;
    struct hwdec_imgfmt_request request = {.imgfmt = IMGFMT_D3D11, .probing = false};
    hwdec_devices_request_for_img_fmt(info->hwdec_devs, &request);
    struct mp_hwdec_ctx *hw = hwdec_devices_get_by_imgfmt_and_type(
        info->hwdec_devs, IMGFMT_D3D11, AV_HWDEVICE_TYPE_D3D11VA);
    if (!hw || !hw->av_device_ref)
        return false;
    p->native_device_ref = av_buffer_ref(hw->av_device_ref);
    if (!p->native_device_ref)
        return false;
    AVHWDeviceContext *avctx = (void *)p->native_device_ref->data;
    AVD3D11VADeviceContext *d3d = avctx->hwctx;
    p->hwdec_opts = m_config_cache_alloc(f, f->global, &d3d11va_conf);
    struct hdr210_gpu_create_params params = {
        .abi_version = HDR210_GPU_ABI_VERSION,
        .device = d3d->device,
        .options = p->opts->gpu,
        .assets = {
            .profile = p->opts->profile && p->opts->profile[0] ? p->opts->profile :
                getenv("MPV_HDR210_PROFILE"),
        },
        .dovi_cache_prefix = native_cache_prefix(f),
        .log = native_log,
        .log_context = f,
    };
    // The frame-mixing presenter must receive samples before ordered dithering.
    if (smooth_motion_output(p->opts))
        params.options.recovered_finalstep = false;
    p->graph = hdr210_gpu_create(&params);
    return p->graph != NULL;
}
#endif

static bool native_init(struct mp_filter *f)
{
    struct priv *p = f->priv;
    struct mp_stream_info *info = mp_filter_find_stream_info(f);
    if (!info || !info->hwdec_devs)
        return false;
#if HAVE_HDR210_VULKAN
    native_init_vulkan(f, info);
#endif
#ifdef _WIN32
    if (!p->graph && !native_init_d3d11(f, info))
        return false;
#else
    if (!p->graph)
        return false;
#endif
    if (p->graph && p->opts->target_gamut != HDR210_GPU_BT709 &&
        (p->opts->presentation != MP_HDR210_PRESENT_DISPLAY ||
         !hdr210_gpu_set_target_gamut(p->graph, p->opts->target_gamut))) {
        MP_ERR(f, "Wide gamut requires HDR210 display presentation and a supported mapping graph.\n");
        hdr210_gpu_destroy(p->graph);
        p->graph = NULL;
    }
    if (p->graph && p->opts->linear_output) {
        bool ok = false;
        if (p->opts->presentation == MP_HDR210_PRESENT_DISPLAY) {
            if (!p->use_vulkan) {
                ok = hdr210_gpu_set_linear_output(p->graph, true);
            } else {
#if HAVE_HDR210_VULKAN && defined(HDR210_GPU_VK_PQ16)
                // FFmpeg 6.1 cannot allocate RGBA16F Vulkan frames. The SDK
                // retains its FP16 picture path and emits absolute PQ in a
                // declared UNORM16 texture instead of mislabeled linear RGB.
                ok = hdr210_gpu_vk_set_pq_output(p->graph);
                p->pq16 = ok;
#endif
            }
        }
        if (!ok) {
            MP_ERR(f, "HDR210 mapped HDR requires display presentation, a supported "
                      "picture graph and a compatible output SDK.\n");
            hdr210_gpu_destroy(p->graph);
            p->graph = NULL;
        }
    }
    return p->graph != NULL;
}

static int native_output_format(const struct priv *p)
{
    // FFmpeg's Vulkan frames context does not support the packed X2BGR10 or
    // half-float RGBA formats on this device. RGBA64 maps to the supported
    // VK_FORMAT_R16G16B16A16_UNORM output accepted by libmadvr. Keep the
    // existing packed 10-bit and float choices for Windows D3D11.
    return p->use_vulkan ? IMGFMT_RGBA64 :
        p->opts->linear_output || smooth_motion_output(p->opts) ? IMGFMT_RGBAF16 : IMGFMT_X2BGR10;
}

struct output_request {
    struct priv *priv;
    struct mp_image *image;
#if HAVE_HDR210_VULKAN
    AVHWFramesContext *out_hwfc;
    AVVkFrame *out_vkf;
#endif
};

struct hdr210_render_frame {
    int w, h;
    int chroma_location, levels;
    float max_luma, max_cll, max_pq_y, avg_pq_y;
    double pts, pkt_duration, nominal_fps, pkt_timebase, seek_preroll_end;
    const struct pl_dovi_metadata *dovi;
    bool dovi_zero_copy, follows_missing_dovi;
    bool allow_window_follow, have_window;
    int window_width, window_height;
};

static int native_hw_imgfmt(const struct priv *p)
{
#if HAVE_HDR210_VULKAN
    if (p->use_vulkan)
        return IMGFMT_VULKAN;
#endif
#ifdef _WIN32
    return IMGFMT_D3D11;
#else
    return IMGFMT_VULKAN;
#endif
}

#if HAVE_HDR210_VULKAN
static bool vk_update_output_pool(struct priv *p, int width, int height)
{
    const enum AVPixelFormat sw = imgfmt2pixfmt(native_output_format(p));
    if (p->native_pool) {
        AVHWFramesContext *old = (void *)p->native_pool->data;
        if (old->width == width && old->height == height && old->sw_format == sw)
            return true;
        // A size change already made libmadvr drop its cached framebuffers.
        vk_clear_views(p);
        av_buffer_unref(&p->native_pool);
    }
    AVBufferRef *pool = av_hwframe_ctx_alloc(p->native_device_ref);
    if (!pool)
        return false;
    AVHWFramesContext *hwfc = (void *)pool->data;
    hwfc->format = AV_PIX_FMT_VULKAN;
    hwfc->sw_format = sw;
    hwfc->width = width;
    hwfc->height = height;
    AVVulkanFramesContext *vkfc = hwfc->hwctx;
    vkfc->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (av_hwframe_ctx_init(pool) < 0) {
        av_buffer_unref(&pool);
        return false;
    }
    p->native_pool = pool;
    return true;
}

static VkImageView vk_output_view(struct priv *p, VkImage image, VkFormat format)
{
    for (int i = 0; i < p->vk_out_view_count; i++)
        if (p->vk_out_views[i].image == image)
            return p->vk_out_views[i].view;
    if (p->vk_out_view_count >= MP_ARRAY_SIZE(p->vk_out_views))
        return VK_NULL_HANDLE;
    VkImageView view = vk_make_view(p, image, format, VK_IMAGE_ASPECT_COLOR_BIT,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT);
    if (!view)
        return VK_NULL_HANDLE;
    p->vk_out_views[p->vk_out_view_count].image = image;
    p->vk_out_views[p->vk_out_view_count].view = view;
    p->vk_out_view_count++;
    return view;
}

static bool native_acquire_output_vk(void *context, int width, int height,
                                     struct hdr210_gpu_vk_output *out)
{
    struct output_request *request = context;
    struct priv *p = request->priv;
    if (!vk_update_output_pool(p, width, height))
        return false;
    AVFrame *frame = av_frame_alloc();
    if (frame && av_hwframe_get_buffer(p->native_pool, frame, 0) >= 0)
        request->image = mp_image_from_av_frame(frame);
    av_frame_free(&frame);
    if (!request->image)
        return false;
    AVHWFramesContext *hwfc = (void *)request->image->hwctx->data;
    const AVVulkanFramesContext *vkfc = hwfc->hwctx;
    AVVkFrame *vkf = (AVVkFrame *)request->image->planes[0];
    const VkFormat *fmts = av_vkfmt_from_pixfmt(hwfc->sw_format);
    if (!fmts)
        return false;
    VkImageView view = vk_output_view(p, vkf->img[0], fmts[0]);
    if (!view)
        return false;
    vkfc->lock_frame(hwfc, vkf);
    request->out_hwfc = hwfc;
    request->out_vkf = vkf;
    *out = (struct hdr210_gpu_vk_output){
        .image = vkf->img[0],
        .view = view,
        .format = fmts[0],
        .initial_layout = vkf->layout[0],
        .final_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        .wait_sem = vkf->sem[0],
        .wait_value = vkf->sem_value[0],
        .signal_sem = vkf->sem[0],
        .signal_value = vkf->sem_value[0] + 1,
    };
    return true;
}

static bool vk_input_views(struct priv *p, struct mp_image *in, bool allow_crop_copy,
                           VkImageView views[2])
{
    if (!in->hwctx || !in->planes[0])
        return false;
    AVHWFramesContext *hwfc = (void *)in->hwctx->data;
    const AVVulkanFramesContext *vkfc = hwfc->hwctx;
    AVVkFrame *vkf = (AVVkFrame *)in->planes[0];
    const VkFormat *fmts = av_vkfmt_from_pixfmt(hwfc->sw_format);
    if (!fmts || !fmts[1] || !vkf->img[0] || !vkf->sem[0] ||
        (vkf->img[1] && !vkf->sem[1]) || hwfc->width < in->w ||
        hwfc->height < in->h || !(vkfc->usage & VK_IMAGE_USAGE_SAMPLED_BIT) ||
        (allow_crop_copy && (hwfc->width != in->w || hwfc->height != in->h) &&
         !(vkfc->usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)))
        return false;
    bool multiplane = !vkf->img[1];
    views[0] = vk_make_view(p, vkf->img[0], fmts[0],
                           multiplane ? VK_IMAGE_ASPECT_PLANE_0_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                           VK_IMAGE_USAGE_SAMPLED_BIT);
    views[1] = vk_make_view(p, vkf->img[multiplane ? 0 : 1], fmts[1],
                           multiplane ? VK_IMAGE_ASPECT_PLANE_1_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                           VK_IMAGE_USAGE_SAMPLED_BIT);
    return views[0] && views[1];
}

#ifdef HDR210_VAAPI_MAP
struct vk_p010_map {
    struct priv *hdr210;
    AVBufferRef *pool;
    AVBufferRef *failed_source;
    bool timing;
    bool reported;
};

static struct mp_image *vk_map_vaapi(struct mp_filter *f, struct mp_image *in)
{
    struct vk_p010_map *m = f->priv;
    struct priv *p = m->hdr210;
    AVHWFramesContext *src_fc = (void *)in->hwctx->data;
    AVFrame *src = mp_image_to_av_frame(in);
    AVFrame *drm = av_frame_alloc();
    AVFrame *vk = av_frame_alloc();
    struct mp_image *out = NULL;
    const int flags = AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT;
    const char *stage = "VAAPI DRM export";
    int err = AVERROR(ENOMEM);
    if (!src || !drm || !vk)
        goto done;
    drm->format = AV_PIX_FMT_DRM_PRIME;
    // The VAAPI READ map synchronizes the decode surface before exporting it.
    err = av_hwframe_map(drm, src, flags);
    if (err < 0)
        goto done;

    stage = "DRM P010 layers";
    err = AVERROR(ENOSYS);
    const AVDRMFrameDescriptor *desc = (const void *)drm->data[0];
    if (!desc || desc->nb_layers != 2 || desc->nb_objects < 1 ||
        desc->nb_objects > AV_DRM_MAX_PLANES ||
        desc->layers[0].format != DRM_FORMAT_R16 ||
        desc->layers[1].format != DRM_FORMAT_GR1616)
        goto done;
    uint64_t modifier = desc->objects[0].format_modifier;
    if (modifier == DRM_FORMAT_MOD_INVALID)
        goto done;
    for (int n = 0; n < 2; n++) {
        const AVDRMLayerDescriptor *layer = &desc->layers[n];
        const AVDRMPlaneDescriptor *plane = &layer->planes[0];
        int obj = plane->object_index;
        int min_pitch = n == 0 ? src_fc->width * 2 : ((src_fc->width + 1) / 2) * 4;
        if (layer->nb_planes != 1 || obj < 0 || obj >= desc->nb_objects ||
            plane->pitch < min_pitch || plane->offset < 0 ||
            (size_t)plane->offset >= desc->objects[obj].size ||
            desc->objects[obj].format_modifier != modifier)
            goto done;
    }

    stage = "Vulkan P010 pool";
    if (!mp_update_av_hw_frames_pool(&m->pool, p->native_device_ref, IMGFMT_VULKAN,
                                     IMGFMT_P010, src_fc->width, src_fc->height, false))
        goto done;
    // FFmpeg sizes the imported VkImages from the DRM frame dimensions.
    // Preserve the aligned extent here and restore the visible size below.
    drm->width = src_fc->width;
    drm->height = src_fc->height;
    vk->format = AV_PIX_FMT_VULKAN;
    vk->hw_frames_ctx = av_buffer_ref(m->pool);
    if (!vk->hw_frames_ctx)
        goto done;
    stage = "Vulkan DRM import";
    err = av_hwframe_map(vk, drm, flags);
    if (err < 0)
        goto done;

    stage = "sampled Vulkan P010 views";
    err = AVERROR(ENOSYS);
    out = mp_image_from_av_frame(vk);
    if (!out)
        goto done;
    mp_image_set_size(out, in->w, in->h);
    mp_image_copy_attributes(out, in);
    VkImageView views[2] = {0};
    AVVkFrame *vkf = (AVVkFrame *)out->planes[0];
    bool ok = vkf && vkf->tiling == VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT &&
              vkf->img[1] && !vkf->img[2] && vk_input_views(p, out, true, views);
    for (int n = 0; n < 2; n++)
        vk_destroy_view(p, views[n]);
    if (!ok) {
        mp_image_unrefp(&out);
        goto done;
    }
    if (!m->reported) {
        MP_INFO(f, "HDR210 input: VAAPI P010 direct DMA-BUF import, R16/GR1616 "
                "modifier=0x%" PRIx64 " pitch=%td/%td visible=%dx%d extent=%dx%d\n",
                modifier, desc->layers[0].planes[0].pitch, desc->layers[1].planes[0].pitch,
                in->w, in->h, src_fc->width, src_fc->height);
        m->reported = true;
    }

done:
    if (!out)
        MP_INFO(f, "HDR210 input: %s failed (%s); using CPU download and Vulkan upload.\n",
                stage, av_err2str(err));
    av_frame_free(&vk);
    av_frame_free(&drm);
    av_frame_free(&src);
    return out;
}

static void vk_p010_map_process(struct mp_filter *f)
{
    struct vk_p010_map *m = f->priv;
    if (!mp_pin_can_transfer_data(f->ppins[1], f->ppins[0]))
        return;
    struct mp_frame frame = mp_pin_out_read(f->ppins[0]);
    if (frame.type == MP_FRAME_VIDEO) {
        struct mp_image *in = frame.data;
        if (m->failed_source && (!in->hwctx || m->failed_source->data != in->hwctx->data))
            av_buffer_unref(&m->failed_source);
        if (in->imgfmt == IMGFMT_VAAPI && in->params.hw_subfmt == IMGFMT_P010 &&
            in->hwctx && !m->failed_source) {
            int64_t start = m->timing ? mp_time_ns() : 0;
            struct mp_image *mapped = vk_map_vaapi(f, in);
            if (m->timing)
                MP_INFO(f, "HDR210 input timing: map-%s pts=%.6f cpu_ms=%.3f\n",
                        mapped ? "direct" : "failed", in->pts, (mp_time_ns() - start) / 1e6);
            if (mapped) {
                mp_frame_unref(&frame);
                frame = MAKE_FRAME(MP_FRAME_VIDEO, mapped);
            } else {
                // Avoid retrying an unsupported modifier or import on every frame.
                m->failed_source = av_buffer_ref(in->hwctx);
            }
        }
    }
    mp_pin_in_write(f->ppins[1], frame);
}

static void vk_p010_map_destroy(struct mp_filter *f)
{
    struct vk_p010_map *m = f->priv;
    av_buffer_unref(&m->pool);
    av_buffer_unref(&m->failed_source);
}

static const struct mp_filter_info vk_p010_map_filter = {
    .name = "hdr210-vaapi-map",
    .priv_size = sizeof(struct vk_p010_map),
    .process = vk_p010_map_process,
    .destroy = vk_p010_map_destroy,
};
#endif

static bool native_render_vulkan(struct priv *p, struct mp_image *in,
                                 const struct hdr210_render_frame *f,
                                 struct output_request *request,
                                 struct hdr210_gpu_result *result)
{
    VkImageView views[2] = {0};
    struct mp_image *image_ref = NULL;
    if (!vk_input_views(p, in, !f->dovi, views) || !(image_ref = mp_image_new_ref(in))) {
        for (int n = 0; n < 2; n++)
            vk_destroy_view(p, views[n]);
        return false;
    }
    AVHWFramesContext *hwfc = (void *)in->hwctx->data;
    const AVVulkanFramesContext *vkfc = hwfc->hwctx;
    AVVkFrame *vkf = (AVVkFrame *)in->planes[0];
    const VkFormat *fmts = av_vkfmt_from_pixfmt(hwfc->sw_format);
    const bool multiplane = vkf->img[1] == VK_NULL_HANDLE;
    const int uv_index = multiplane ? 0 : 1;
    const VkImageAspectFlags y_aspect = multiplane ? VK_IMAGE_ASPECT_PLANE_0_BIT
                                                   : VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageAspectFlags uv_aspect = multiplane ? VK_IMAGE_ASPECT_PLANE_1_BIT
                                                    : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageLayout y_final = VK_IMAGE_LAYOUT_UNDEFINED, uv_final = VK_IMAGE_LAYOUT_UNDEFINED;
    struct hdr210_gpu_vk_frame vf = {
        .y_image = vkf->img[0], .y_view = views[0], .y_aspect = y_aspect, .y_format = fmts[0],
        .uv_image = vkf->img[uv_index], .uv_view = views[1], .uv_aspect = uv_aspect,
        .uv_format = fmts[1],
        .w = f->w, .h = f->h,
        .image_width = hwfc->width, .image_height = hwfc->height,
        .chroma_location = f->chroma_location, .levels = f->levels,
        .max_luma = f->max_luma, .max_cll = f->max_cll,
        .max_pq_y = f->max_pq_y, .avg_pq_y = f->avg_pq_y,
        .pts = f->pts, .pkt_duration = f->pkt_duration,
        .nominal_fps = f->nominal_fps, .pkt_timebase = f->pkt_timebase,
        .seek_preroll_end = f->seek_preroll_end,
        .dovi = f->dovi, .dovi_zero_copy = f->dovi_zero_copy,
        .follows_missing_dovi = f->follows_missing_dovi,
        .allow_window_follow = f->allow_window_follow, .have_window = f->have_window,
        .window_width = f->window_width, .window_height = f->window_height,
        .y_final_layout_out = &y_final, .uv_final_layout_out = &uv_final,
    };
    vkfc->lock_frame(hwfc, vkf);
    vf.y_layout = vkf->layout[0];
    vf.uv_layout = vkf->layout[uv_index];
    vf.y_wait_sem = vkf->sem[0];
    vf.y_wait_value = vkf->sem_value[0];
    vf.y_signal_value = vkf->sem_value[0] + 1;
    if (!multiplane) {
        vf.uv_wait_sem = vkf->sem[1];
        vf.uv_wait_value = vkf->sem_value[1];
        vf.uv_signal_value = vkf->sem_value[1] + 1;
    }

    bool ok = hdr210_gpu_vk_render(p->graph, &vf, native_acquire_output_vk, request, result);

    if (ok) {
        vkf->layout[0] = y_final;
        vkf->access[0] = 0;
        vkf->sem_value[0]++;
        if (!multiplane) {
            vkf->layout[1] = uv_final;
            vkf->access[1] = 0;
            vkf->sem_value[1]++;
        }
    }
    vkfc->unlock_frame(hwfc, vkf);
    if (request->out_vkf) {
        if (ok) {
            request->out_vkf->layout[0] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            request->out_vkf->access[0] = 0;
            request->out_vkf->sem_value[0]++;
        }
        const AVVulkanFramesContext *out_fc = request->out_hwfc->hwctx;
        out_fc->unlock_frame(request->out_hwfc, request->out_vkf);
        request->out_vkf = NULL;
    }

    if (ok) {
        // The render call waited for the previous frame, so its views are idle.
        for (int i = 0; i < 2; i++) {
            vk_destroy_view(p, p->vk_in_prev[i]);
            p->vk_in_prev[i] = views[i];
        }
        mp_image_unrefp(&p->vk_in_prev_image);
        p->vk_in_prev_image = image_ref;
    } else {
        vkDeviceWaitIdle(p->vk_device);
        vk_destroy_view(p, views[0]);
        vk_destroy_view(p, views[1]);
        mp_image_unrefp(&image_ref);
    }
    return ok;
}
#endif

#ifdef _WIN32
static bool native_acquire_output(void *context, int width, int height,
                                  ID3D11Texture2D **texture, UINT *slice)
{
    struct output_request *request = context;
    struct priv *p = request->priv;
    if (p->pool_w != width || p->pool_h != height) {
        av_buffer_unref(&p->native_pool);
        p->pool_w = width;
        p->pool_h = height;
    }
    if (!p->native_pool && !mp_update_av_hw_frames_pool(
            &p->native_pool, p->native_device_ref, IMGFMT_D3D11,
            native_output_format(p),
            width, height, false))
        return false;
    AVFrame *frame = av_frame_alloc();
    if (frame && av_hwframe_get_buffer(p->native_pool, frame, 0) >= 0)
        request->image = mp_image_from_av_frame(frame);
    av_frame_free(&frame);
    if (!request->image)
        return false;
    *texture = (void *)request->image->planes[0];
    *slice = (UINT)(uintptr_t)request->image->planes[1];
    return true;
}
#endif

static struct mp_image *native_render(struct mp_filter *f, struct mp_image *in)
{
    struct priv *p = f->priv;
    const bool dovi = in->params.repr.sys == PL_COLOR_SYSTEM_DOLBYVISION;
    if (in->imgfmt != native_hw_imgfmt(p) || in->params.hw_subfmt != IMGFMT_P010 ||
        in->params.color.transfer != PL_COLOR_TRC_PQ ||
        in->params.color.primaries != PL_COLOR_PRIM_BT_2020 ||
        (dovi ? !native_dovi_supported(in) : in->params.repr.sys != PL_COLOR_SYSTEM_BT_2020_NC) ||
        (in->params.repr.levels != PL_COLOR_LEVELS_LIMITED &&
         in->params.repr.levels != PL_COLOR_LEVELS_FULL))
        return NULL;
    struct mp_stream_info *info = mp_filter_find_stream_info(f);
    struct hdr210_render_frame frame = {
        .w = in->w, .h = in->h,
        .chroma_location = in->params.chroma_location, .levels = in->params.repr.levels,
        .max_luma = in->params.color.hdr.max_luma, .max_cll = in->params.color.hdr.max_cll,
        .max_pq_y = in->params.color.hdr.max_pq_y, .avg_pq_y = in->params.color.hdr.avg_pq_y,
        .pts = in->pts, .pkt_duration = in->pkt_duration,
        .nominal_fps = in->nominal_fps, .pkt_timebase = in->pkt_timebase,
        .seek_preroll_end = info && info->seek_preroll_end != MP_NOPTS_VALUE ?
            info->seek_preroll_end : NAN,
        .dovi = dovi ? in->params.repr.dovi : NULL,
        .follows_missing_dovi = p->native_dovi_missing,
    };
    if (dovi && !p->use_vulkan) {
#ifdef _WIN32
        m_config_cache_update(p->hwdec_opts);
        const struct d3d11va_opts *opts = p->hwdec_opts->opts;
        frame.dovi_zero_copy = opts->zero_copy;
#endif
    }
    if (p->opts->gpu.follow_window) {
        const struct mp_rect crop = in->params.crop;
        const bool full = !mp_image_crop_valid(&in->params) ||
            (!crop.x0 && !crop.y0 && crop.x1 == in->w && crop.y1 == in->h);
        frame.allow_window_follow = full && in->params.p_w == in->params.p_h && !in->params.rotate;
        if (info && info->osd) {
            const struct mp_osd_res window = osd_get_vo_res(info->osd);
            frame.have_window = true;
            if (window.ml >= 0 && window.mr >= 0 && window.mt >= 0 && window.mb >= 0) {
                frame.window_width = window.w - window.ml - window.mr;
                frame.window_height = window.h - window.mt - window.mb;
            }
        }
    }

    struct output_request request = {.priv = p};
    struct hdr210_gpu_result result;
    bool rendered;
#if HAVE_HDR210_VULKAN
    if (p->use_vulkan)
        rendered = native_render_vulkan(p, in, &frame, &request, &result);
    else
#endif
#ifdef _WIN32
    {
        struct hdr210_gpu_frame d3d_frame = {
            .texture = (void *)in->planes[0],
            .slice = (UINT)(uintptr_t)in->planes[1],
            .w = frame.w, .h = frame.h,
            .chroma_location = frame.chroma_location, .levels = frame.levels,
            .max_luma = frame.max_luma, .max_cll = frame.max_cll,
            .max_pq_y = frame.max_pq_y, .avg_pq_y = frame.avg_pq_y,
            .pts = frame.pts, .pkt_duration = frame.pkt_duration,
            .nominal_fps = frame.nominal_fps, .pkt_timebase = frame.pkt_timebase,
            .seek_preroll_end = frame.seek_preroll_end,
            .dovi = frame.dovi, .dovi_zero_copy = frame.dovi_zero_copy,
            .follows_missing_dovi = frame.follows_missing_dovi,
            .allow_window_follow = frame.allow_window_follow,
            .have_window = frame.have_window,
            .window_width = frame.window_width, .window_height = frame.window_height,
        };
        rendered = hdr210_gpu_render(p->graph, &d3d_frame, native_acquire_output,
                                     &request, &result);
    }
#else
        rendered = false;
#endif
    if (!rendered) {
        talloc_free(request.image);
        return NULL;
    }
    struct mp_image *out = request.image;
    mp_image_copy_attributes(out, in);
    out->params.imgfmt = native_hw_imgfmt(p);
    out->params.hw_subfmt = native_output_format(p);
    out->params.w = out->w = result.width;
    out->params.h = out->h = result.height;
    out->params.crop = (struct mp_rect){.x1 = result.width, .y1 = result.height};
    static const enum pl_color_primaries mapping_primaries[] = {
        [HDR210_GPU_BT709] = PL_COLOR_PRIM_BT_709,
        [HDR210_GPU_P3_D65] = PL_COLOR_PRIM_DISPLAY_P3,
        [HDR210_GPU_DCI_P3] = PL_COLOR_PRIM_DCI_P3,
        [HDR210_GPU_BT2020] = PL_COLOR_PRIM_BT_2020,
    };
    out->params.color.primaries = mapping_primaries[p->opts->target_gamut];
    out->params.color.transfer = p->opts->linear_output ? PL_COLOR_TRC_LINEAR :
        result.gamma == 2.2f ? PL_COLOR_TRC_GAMMA22 : PL_COLOR_TRC_BT_1886;
    out->params.color.hdr = pl_hdr_metadata_empty;
    out->params.light = MP_CSP_LIGHT_DISPLAY;
    out->params.repr.sys = PL_COLOR_SYSTEM_RGB;
    out->params.repr.levels = result.limited ? PL_COLOR_LEVELS_LIMITED : PL_COLOR_LEVELS_FULL;
    out->hdr210_finalstep = result.finalstep;
    out->hdr210_mapping_primaries = out->params.color.primaries;
    out->hdr210_pq_encoded = p->pq16;
    if (p->pq16) {
        out->params.color.primaries = PL_COLOR_PRIM_BT_2020;
        out->params.color.transfer = PL_COLOR_TRC_PQ;
        out->params.color.hdr = (struct pl_hdr_metadata){
            .prim = *pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020),
            .max_luma = result.peak_nits,
        };
        out->hdr10_static = pl_hdr_metadata_empty;
    }
    out->hdr210_sdr_peak = result.peak_nits;
    hdr210_gpu_get_work_size(p->graph, &out->hdr210_work_w, &out->hdr210_work_h);
    out->hdr210_presentation = p->opts->presentation;
    out->hdr210_presentation_limited = p->opts->presentation_limited;
    // The existing SDR frame mixer interprets codes as a power-law signal.
    // Do not feed PQ codes into it; this carrier keeps original frame timing.
    out->hdr210_smooth_motion = !p->pq16 && smooth_motion_output(p->opts)
        ? p->opts->smooth_motion : 0;
    if (out->hdr210_presentation != MP_HDR210_PRESENT_LEGACY) {
        // Compare mode keeps the source geometry in the VO. Use the same
        // display size when the mapped texture is the only video frame.
        mp_image_params_get_dsize(&in->params, &out->params.hdr210_display_w,
                                  &out->params.hdr210_display_h);
        if (mp_image_crop_valid(&in->params)) {
            struct mp_rect crop = in->params.crop;
            out->params.crop = (struct mp_rect){
                .x0 = lround((double)crop.x0 * result.width / in->w),
                .y0 = lround((double)crop.y0 * result.height / in->h),
                .x1 = lround((double)crop.x1 * result.width / in->w),
                .y1 = lround((double)crop.y1 * result.height / in->h),
            };
        }
    }
    out->params.repr.alpha = PL_ALPHA_NONE;
    out->params.repr.bits = p->pq16 ? (struct pl_bit_encoding){16, 16, 0} :
        p->opts->linear_output ? (struct pl_bit_encoding){0} :
                                                      (struct pl_bit_encoding){10, 10, 0};
    out->params.chroma_location = PL_CHROMA_UNKNOWN;
    out->params.primaries_orig = out->params.color.primaries;
    out->params.transfer_orig = out->params.color.transfer;
    out->params.sys_orig = PL_COLOR_SYSTEM_RGB;
    out->params.no_dovi = out->params.no_enhancement_layer = true;
    if (dovi)
        native_dovi_clear_metadata(out);
    out->pts = in->pts;
    out->pkt_duration = in->pkt_duration;
    return out;
}

#ifdef _WIN32
static bool transfer(SOCKET s, void *data, size_t size, bool writing)
{
    char *ptr = data;
    while (size) {
        int n = writing ? send(s, ptr, (int)size, 0) : recv(s, ptr, (int)size, 0);
        if (n <= 0) return false;
        ptr += n;
        size -= n;
    }
    return true;
}
#endif

static void destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->native_gpu) {
        hdr210_gpu_destroy(p->graph);
#if HAVE_HDR210_VULKAN
        vk_clear_views(p);
#endif
        av_buffer_unref(&p->native_pool);
        av_buffer_unref(&p->native_device_ref);
        return;
    }
#ifdef _WIN32
    if (p->socket != INVALID_SOCKET) closesocket(p->socket);
    if (p->winsock) WSACleanup();
#endif
}

static void reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->native_gpu) {
        if (p->opts->gpu.compare)
            p->failed = false;
        hdr210_gpu_reset(p->graph);
        p->native_dovi_fallback = p->native_dovi_missing = p->other_dovi_warned = false;
        // Vulkan keeps its pool: libmadvr caches framebuffers for the pool's images.
        if (!p->use_vulkan) {
            av_buffer_unref(&p->native_pool);
            p->pool_w = p->pool_h = 0;
        }
        return;
    }
#ifdef _WIN32
    p->reset = true;
#endif
}

static bool drop_invalid_dovi_frame(struct mp_filter *f, struct mp_frame *frame)
{
    struct priv *p = f->priv;
    struct mp_image *in = frame->data;
    if (in->dolby_vision_profile != 5 ||
        (in->params.repr.sys == PL_COLOR_SYSTEM_DOLBYVISION &&
         in->params.repr.dovi && !in->params.no_dovi))
        return false;

    if (!p->native_dovi_missing) {
        MP_WARN(f, "HDR210: Dolby Vision Profile 5 frame has no reconstruction metadata; suppressing invalid picture.\n");
        p->native_dovi_missing = true;
        hdr210_gpu_discontinuity(p->graph);
    }
    mp_frame_unref(frame);
    mp_filter_wakeup(f);
    return true;
}

static void process_compare(struct mp_filter *f)
{
    static atomic_uint_fast64_t next_generation = 1;
    struct priv *p = f->priv;
    if (!mp_pin_can_transfer_data(f->ppins[1], p->in))
        return;
    struct mp_frame frame = mp_pin_out_read(p->in);
    if (frame.type == MP_FRAME_VIDEO) {
        if (drop_invalid_dovi_frame(f, &frame))
            return;
        struct mp_image *in = frame.data;
        mp_image_unrefp(&in->hdr210_compare);
        if (preserve_native_dovi(in)) {
            if (!p->other_dovi_warned)
                MP_WARN(f, "HDR210: keeping native Dolby Vision/EL path; no comparison image produced.\n");
            p->other_dovi_warned = true;
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
        if (!p->failed)
            in->hdr210_compare = native_render(f, in);
        p->native_dovi_missing = false;
        if (!in->hdr210_compare && !p->failed) {
            MP_WARN(f, "HDR210 comparison failed; passing the original frame to mpv.\n");
            p->failed = true;
        }
        uint64_t generation = hdr210_gpu_generation(p->graph);
        if (!p->compare_generation || p->compare_native_generation != generation) {
            p->compare_generation = atomic_fetch_add_explicit(&next_generation, 1,
                                                              memory_order_relaxed);
            p->compare_native_generation = generation;
        }
        in->hdr210_generation = p->compare_generation;
        in->hdr210_sequence = ++p->compare_sequence;
        in->hdr210_finalstep = p->opts->gpu.recovered_finalstep;
        if (in->hdr210_compare) {
            in->hdr210_compare->hdr210_generation = in->hdr210_generation;
            in->hdr210_compare->hdr210_sequence = in->hdr210_sequence;
        }
    }
    mp_pin_in_write(f->ppins[1], frame);
}

static void process(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->opts->gpu.compare) {
        process_compare(f);
        return;
    }
    if (p->native_gpu) {
        if (p->failed) {
            if (mp_pin_in_needs_data(f->ppins[1]))
                mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
            return;
        }
        if (!mp_pin_can_transfer_data(f->ppins[1], p->in)) return;
        struct mp_frame frame = mp_pin_out_read(p->in);
        if (mp_frame_is_signaling(frame)) {
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
        if (frame.type != MP_FRAME_VIDEO) goto native_error;
        if (drop_invalid_dovi_frame(f, &frame))
            return;
        struct mp_image *in = frame.data;
        if (preserve_native_dovi(in)) {
            if (!p->other_dovi_warned)
                MP_WARN(f, "HDR210: preserving native Dolby Vision/EL instead of remapping as HDR10.\n");
            p->other_dovi_warned = true;
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
        bool dovi = in->params.repr.sys == PL_COLOR_SYSTEM_DOLBYVISION;
        struct mp_image *out = dovi && p->native_dovi_fallback ? NULL : native_render(f, in);
        p->native_dovi_missing = false;
        if (!out && dovi) {
            if (!p->native_dovi_fallback)
                MP_WARN(f, "HDR210: Dolby Vision reconstruction unavailable in filter; forwarding to gpu-next.\n");
            p->native_dovi_fallback = true;
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
        if (!out) goto native_error;
        mp_frame_unref(&frame);
        mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO, out));
        return;
native_error:
        mp_frame_unref(&frame);
        MP_ERR(f, "native-gpu: HDR10 P010 frame rejected or render failed.\n");
        p->failed = true;
        mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
        return;
    }
#ifdef _WIN32
    if (p->failed) {
        if (mp_pin_in_needs_data(f->ppins[1]))
            mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
        return;
    }
    if (!mp_pin_can_transfer_data(f->ppins[1], p->in)) return;
    struct mp_frame frame = mp_pin_out_read(p->in);
    struct mp_image *out = NULL;
    if (mp_frame_is_signaling(frame)) {
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    if (frame.type != MP_FRAME_VIDEO) goto error;
    struct mp_image *in = frame.data;
    if (preserve_native_dovi(in) ||
        in->w != 3840 || in->h != 2160 || in->imgfmt != IMGFMT_420P10 ||
        in->params.color.transfer != PL_COLOR_TRC_PQ ||
        in->params.color.primaries != PL_COLOR_PRIM_BT_2020 ||
        in->params.repr.sys != PL_COLOR_SYSTEM_BT_2020_NC ||
        in->params.repr.levels != PL_COLOR_LEVELS_LIMITED ||
        !isfinite(in->pts) || in->pts == MP_NOPTS_VALUE ||
        !isfinite(in->pkt_duration) || in->pkt_duration <= 0 || in->pkt_duration > 1) {
        MP_ERR(f, "Requires 3840x2160 limited BT.2020-NCL PQ with valid PTS/duration.\n");
        goto error;
    }
    size_t offset = 0;
    for (int plane = 0; plane < 3; plane++) {
        int width = plane ? 1920 : 3840, height = plane ? 1080 : 2160;
        for (int y = 0; y < height; y++) {
            memcpy(p->packet + offset, in->planes[plane] + y * (ptrdiff_t)in->stride[plane], width * 2);
            offset += width * 2;
        }
    }
    struct wire request = {0x30313248, 2, p->reset, INPUT_BYTES, ++p->sequence, in->pts, in->pkt_duration};
    struct wire reply;
    if (!transfer(p->socket, &request, sizeof(request), true) ||
        !transfer(p->socket, p->packet, INPUT_BYTES, true) ||
        !transfer(p->socket, &reply, sizeof(reply), false) ||
        reply.magic != 0x30313253 || reply.a != 0 || reply.b != 1589 || reply.c != 894 ||
        reply.frame != p->sequence || !isfinite(reply.x) || reply.x < 50 || reply.x > 500 ||
        (reply.y != 2.2 && reply.y != 2.4)) goto error;
    out = mp_image_alloc(IMGFMT_X2BGR10, reply.b, reply.c);
    if (!out) goto error;
    for (int y = 0; y < out->h; y++)
        if (!transfer(p->socket, out->planes[0] + y * out->stride[0], out->w * 4, false)) goto error;
    // Start with a fresh SDR image so HDR/Dolby Vision side data cannot survive.
    out->pts = in->pts;
    out->pkt_duration = in->pkt_duration;
    out->params.color.primaries = PL_COLOR_PRIM_BT_709;
    out->params.color.transfer = reply.y == 2.4 ? PL_COLOR_TRC_BT_1886 : PL_COLOR_TRC_GAMMA22;
    out->params.repr.sys = PL_COLOR_SYSTEM_RGB;
    out->params.repr.levels = PL_COLOR_LEVELS_FULL;
    out->params.repr.alpha = PL_ALPHA_NONE;
    out->params.repr.bits = (struct pl_bit_encoding) {10, 10, 0};
    out->params.primaries_orig = out->params.color.primaries;
    out->params.transfer_orig = out->params.color.transfer;
    out->params.sys_orig = PL_COLOR_SYSTEM_RGB;
    out->params.no_dovi = out->params.no_enhancement_layer = true;
    out->params.rotate = in->params.rotate;
    out->params.vflip = in->params.vflip;
    int dw, dh;
    mp_image_params_get_dsize(&in->params, &dw, &dh);
    mp_image_params_set_dsize(&out->params, dw, dh);
    p->reset = false;
    MP_VERBOSE(f, "SDR frame=%"PRIu64" pts=%.6f peak=%.0f gamma=%.1f\n", p->sequence, out->pts, reply.x, reply.y);
    mp_frame_unref(&frame);
    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO, out));
    return;
error:
    MP_ERR(f, "HDR210 processing failed; no fallback frame produced.\n");
    talloc_free(out);
    mp_frame_unref(&frame);
    // mpv normally bypasses a failed user filter. End this video stream
    // instead so an SDR run cannot silently continue with HDR frames.
    p->failed = true;
    shutdown(p->socket, SD_BOTH);
    mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
#else
    if (mp_pin_in_needs_data(f->ppins[1]))
        mp_pin_in_write(f->ppins[1], MP_EOF_FRAME);
#endif
}

static bool command(struct mp_filter *f, struct mp_filter_command *cmd)
{
    struct priv *p = f->priv;
    if (cmd->type != MP_FILTER_COMMAND_TEXT || strcmp(cmd->cmd, "resize") || !p->graph)
        return false;
    int w, h;
    char trailing;
    return sscanf(cmd->arg, "%4dx%4d%c", &w, &h, &trailing) == 2 &&
           hdr210_gpu_resize(p->graph, w, h);
}

static const struct mp_filter_info filter = {
    .name = "madvr-hdr210", .priv_size = sizeof(struct priv),
    .process = process, .reset = reset, .destroy = destroy, .command = command,
};

static struct mp_filter *create(struct mp_filter *parent, void *options)
{
    struct mp_filter *f = mp_filter_create(parent, &filter);
    if (!f) { talloc_free(options); return NULL; }
    struct priv *p = f->priv;
#ifdef _WIN32
    p->socket = INVALID_SOCKET;
#endif
    p->opts = talloc_steal(p, options);
    p->native_gpu = p->opts->native_gpu;
    if (p->opts->gpu.compare && !p->native_gpu) {
        MP_ERR(f, "HDR210 comparison requires native-gpu.\n");
        goto error;
    }
    if (!p->native_gpu && (p->opts->gpu.recovered_controller || p->opts->gpu.recovered_picture ||
                           p->opts->gpu.recovered_detail || p->opts->gpu.recovered_mode1 ||
                           p->opts->gpu.recovered_finalstep || p->opts->gpu.ictcp_frontend_probe ||
                           p->opts->gpu.recovered_ictcp)) {
        MP_ERR(f, "Recovered HDR210 modes require native-gpu.\n");
        talloc_free(f);
        return NULL;
    }
    if (p->native_gpu) {
        mp_filter_add_pin(f, MP_PIN_IN, "in");
        mp_filter_add_pin(f, MP_PIN_OUT, "out");
        if (!native_init(f)) {
            MP_ERR(f, "native-gpu: could not initialize the Vulkan or D3D11 path.\n");
            talloc_free(f);
            return NULL;
        }
        struct mp_pin *input = f->ppins[0];
#if HAVE_HDR210_VULKAN
        if (p->use_vulkan) {
#ifdef HDR210_VAAPI_MAP
            if (p->opts->vaapi_map) {
                struct mp_filter *map = mp_filter_create(f, &vk_p010_map_filter);
                if (!map) {
                    talloc_free(f);
                    return NULL;
                }
                struct vk_p010_map *m = map->priv;
                m->hdr210 = p;
                m->timing = !!getenv("MPV_HDR210_INPUT_TIMING");
                mp_filter_add_pin(map, MP_PIN_IN, "in");
                mp_filter_add_pin(map, MP_PIN_OUT, "out");
                mp_pin_connect(map->pins[0], input);
                input = map->pins[1];
            }
#endif
            // FFmpeg's Vulkan uploader can negotiate the software
            // yuv420p10 representation, which creates a three-plane Vulkan
            // image and fails on this device. Convert software input to
            // semiplanar P010 first, then upload that exact format.
            struct mp_autoconvert *swconv = mp_autoconvert_create(f);
            if (!swconv) { talloc_free(f); return NULL; }
            mp_autoconvert_add_imgfmt(swconv, IMGFMT_P010, 0);
            mp_autoconvert_add_imgfmt(swconv, IMGFMT_VULKAN, IMGFMT_P010);
            mp_pin_connect(swconv->f->pins[0], input);
            input = swconv->f->pins[1];
        }
#endif
        struct mp_autoconvert *conv = mp_autoconvert_create(f);
        if (!conv) { talloc_free(f); return NULL; }
        // The native Vulkan path consumes two-plane P010 surfaces.  Leaving
        // the subformat unspecified lets autoconvert select yuv420p10, which
        // creates an incompatible three-plane Vulkan frame and can fail while
        // allocating the upload surface.
        mp_autoconvert_add_imgfmt(conv, native_hw_imgfmt(p), IMGFMT_P010);
        mp_pin_connect(conv->f->pins[0], input);
        p->in = conv->f->pins[1];
        MP_VERBOSE(f, "Native HDR210 GPU path (%s) for HDR10 and Dolby Vision Profile 5.\n",
                   p->use_vulkan ? "Vulkan" : "D3D11");
        return f;
    }
#ifndef _WIN32
    MP_ERR(f, "The legacy HDR210 worker requires Windows; use native-gpu on Linux.\n");
    goto error;
#else
    if (!p->opts->token || strlen(p->opts->token) != 32) goto error;
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) goto error;
    p->winsock = true;
    p->socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (p->socket == INVALID_SOCKET) goto error;
    DWORD timeout = 60000;
    setsockopt(p->socket, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof(timeout));
    setsockopt(p->socket, SOL_SOCKET, SO_SNDTIMEO, (char *)&timeout, sizeof(timeout));
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(p->opts->port)};
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(p->socket, (struct sockaddr *)&address, sizeof(address)) ||
        !transfer(p->socket, p->opts->token, 32, true)) goto error;
    p->packet = talloc_size(p, INPUT_BYTES);
    p->reset = true;
    mp_filter_add_pin(f, MP_PIN_IN, "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");
    struct mp_autoconvert *conv = mp_autoconvert_create(f);
    if (!conv) goto error;
    mp_autoconvert_add_imgfmt(conv, IMGFMT_420P10, 0);
    mp_pin_connect(conv->f->pins[0], f->ppins[0]);
    p->in = conv->f->pins[1];
    MP_WARN(f, "Experimental fixed-profile HDR210 SDR bridge; not realtime.\n");
    return f;
#endif
error:
    MP_ERR(f, "Cannot connect to local HDR210 worker.\n");
    talloc_free(f);
    return NULL;
}

#define OPT_BASE_STRUCT struct options
const struct mp_user_filter_entry vf_madvr_hdr210 = {
    .desc = {.name = "madvr-hdr210", .description = "recovered HDR210 + new SDR output (experimental)",
        .priv_size = sizeof(struct options),
        .options = (const struct m_option[]) {
            {"port", OPT_INT(port), M_RANGE(1, 65535)},
            {"token", OPT_STRING(token)},
            {"profile", OPT_STRING(profile)},
            {"native-gpu", OPT_BOOL(native_gpu)},
            {"vaapi-map", OPT_BOOL(vaapi_map)},
            {"compare", OPT_BOOL(gpu.compare)},
            {"presentation", OPT_CHOICE(presentation,
                {"legacy", MP_HDR210_PRESENT_LEGACY},
                {"display", MP_HDR210_PRESENT_DISPLAY},
                {"sdr-reference", MP_HDR210_PRESENT_SDR_REFERENCE})},
            {"presentation-limited", OPT_BOOL(presentation_limited)},
            {"linear-output", OPT_BOOL(linear_output)},
            {"target-gamut", OPT_CHOICE(target_gamut, {"bt709", HDR210_GPU_BT709},
                {"p3-d65", HDR210_GPU_P3_D65}, {"dci-p3", HDR210_GPU_DCI_P3},
                {"bt2020", HDR210_GPU_BT2020})},
            {"smooth-motion", OPT_CHOICE(smooth_motion,
                {"off", HDR210_SMOOTH_OFF}, {"avoidJudder", HDR210_SMOOTH_AVOID_JUDDER},
                {"almostAlways", HDR210_SMOOTH_ALMOST_ALWAYS}, {"always", HDR210_SMOOTH_ALWAYS})},
            {"native-dynamic-lut", OPT_BOOL(gpu.native_dynamic_lut), OPTDEF_INT(1)},
            {"recovered-controller", OPT_BOOL(gpu.recovered_controller)},
            {"recovered-picture", OPT_BOOL(gpu.recovered_picture)},
            {"recovered-mode1", OPT_BOOL(gpu.recovered_mode1)},
            {"recovered-ictcp", OPT_BOOL(gpu.recovered_ictcp)},
            {"recovered-finalstep", OPT_BOOL(gpu.recovered_finalstep)},
            {"finalstep-limited", OPT_BOOL(gpu.finalstep_limited)},
            {"finalstep-depth", OPT_CHOICE(gpu.finalstep_depth, {"8", 8}, {"10", 10}), OPTDEF_INT(8)},
            {"recovered-detail", OPT_BOOL(gpu.recovered_detail)},
            {"ictcp-frontend-probe", OPT_BOOL(gpu.ictcp_frontend_probe)},
            {"hdr-highlight-recovery", OPT_INT(gpu.hdr_highlight_recovery), M_RANGE(0, 5), OPTDEF_INT(5)},
            {"hdr-highlight-recovery-strength", OPT_INT(gpu.hdr_highlight_recovery_strength),
             M_RANGE(0, 100000), OPTDEF_INT(100)},
            {"baked-in-desat", OPT_INT(gpu.baked_in_desat), M_RANGE(0, 200), OPTDEF_INT(5)},
            {"highlight-sat", OPT_INT(gpu.highlight_sat), M_RANGE(0, 200), OPTDEF_INT(4)},
            {"ictcp-degamma", OPT_FLOAT(gpu.display_degamma), M_RANGE(1, 4)},
            {"out-w", OPT_INT(gpu.out_w), M_RANGE(0, 8192)},
            {"out-h", OPT_INT(gpu.out_h), M_RANGE(0, 8192)},
            {"native-work-4k", OPT_BOOL(gpu.native_work_4k)},
            {"follow-window", OPT_BOOL(gpu.follow_window)},
            {"luma-down-linear", OPT_BOOL(gpu.luma_down_linear)},
            {"luma-down-antiring", OPT_CHOICE(gpu.luma_down_antiring,
                                         {"off", 0}, {"strict", 1}, {"soft", 2})},
            {"ssim-antibloat", OPT_INT(gpu.ssim_antibloat), M_RANGE(0, 150)},
            {"luma-down", OPT_CHOICE(gpu.luma_down, {"3", 3}, {"6", 6}, {"7", 7}, {"8", 8},
                                    {"9", 9}, {"10", 10}, {"11", 11}, {"12", 12},
                                    {"13", 13}, {"14", 14}, {"15", 15}, {"16", 16},
                                    {"17", 17}, {"18", 18}, {"19", 19}, {"20", 20},
                                    {"21", 21}, {"22", HDR210_LUMA_JINC3},
                                    {"64", HDR210_LUMA_SSIM_1D}, {"65", 65}, {"66", 66}, {"67", 67},
                                    {"68", HDR210_LUMA_SSIM_2D}, {"69", 69}, {"70", 70},
                                    {"71", HDR210_LUMA_SSIM_LAST}), OPTDEF_INT(11)},
            {"peak-nits", OPT_FLOAT(gpu.peak_nits), M_RANGE(1, 10000)},
            {"measure-peak-nits", OPT_FLOAT(gpu.measure_peak_nits), M_RANGE(50, 500)},
            {"source-peak-limit-nits", OPT_INT(gpu.source_peak_limit_nits),
             M_RANGE(1, 10000), OPTDEF_INT(4000)},
            {"controller-base-nits", OPT_INT(gpu.controller_base_nits), M_RANGE(50, 500)},
            {"controller-minimum-nits", OPT_INT(gpu.controller_minimum_nits), M_RANGE(1, 10000)},
            {"controller-target-multiplier", OPT_INT(gpu.controller_target_multiplier),
             M_RANGE(0, 1000), OPTDEF_INT(-1)},
            {"controller-temporal-ms", OPT_INT(gpu.controller_temporal_ms), M_RANGE(0, 1000)},
            {"shadow-recovery", OPT_INT(gpu.shadow_recovery), M_RANGE(0, 6), OPTDEF_INT(-1)},
            {"shadow-adaptive", OPT_INT(gpu.shadow_adaptive), M_RANGE(0, 1), OPTDEF_INT(-1)},
            {"shadow-adaptive-percent", OPT_INT(gpu.shadow_adaptive_percent), M_RANGE(0, 10000),
             OPTDEF_INT(-1)},
            {"shadow-adaptive-nits", OPT_INT(gpu.shadow_adaptive_nits), M_RANGE(0, 10000),
             OPTDEF_INT(-1)},
            {"contrast-recovery", OPT_INT(gpu.contrast_recovery), M_RANGE(0, 16), OPTDEF_INT(-1)},
            {"contrast-limit-enabled", OPT_INT(gpu.contrast_limit_enabled), M_RANGE(0, 1),
             OPTDEF_INT(-1)},
            {"contrast-limit-min", OPT_INT(gpu.contrast_limit_min), M_RANGE(0, 10000), OPTDEF_INT(-1)},
            {"contrast-limit-max", OPT_INT(gpu.contrast_limit_max), M_RANGE(0, 10000), OPTDEF_INT(-1)},
            {"curve-peak-nits", OPT_FLOAT(gpu.curve_peak_nits), M_RANGE(1, 10000)},
            {"gamma", OPT_FLOAT(gpu.gamma), M_RANGE(1, 4)},
            {"sat-hue-selector", OPT_INT(gpu.sat_hue_selector), M_RANGE(0, 1)},
            {"saturation-delta", OPT_INT(gpu.saturation_delta), M_RANGE(-100, 200)},
            {"hue-degrees", OPT_INT(gpu.hue_degrees), M_RANGE(-180, 180)}, {0}}},
    .create = create,
};
