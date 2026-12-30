/*
 * This file is part of mpv (YU Player Core P2 native 4K UI adapter).
 *
 * Bridges the narrow C ABI (player/yu/ui/bridge.h) with MPContext and
 * the dedicated OSDTYPE_YU_UI slot in sub/osd.c + video/out/gpu_next/video.c.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/common.h"
#include "common/msg.h"
#include "misc/dispatch.h"
#include "options/options.h"
#include "player/core.h"
#include "player/yu/ui/bridge.h"
#include "player/yu/yu_worker.h"
#include "sub/osd.h"
#include "sub/osd_state.h"
#include "video/mp_image.h"

struct yu_ui_layer_ref_box {
    yu_ui_handle *ui;
    yu_ui_layer_t layer;
};

static void release_layer_box(void *opaque, uint8_t *data)
{
    (void)data;
    struct yu_ui_layer_ref_box *box = opaque;
    if (!box)
        return;
    if (box->ui && box->layer.release_fn) {
        box->layer.release_fn(box->layer.release_ctx, &box->layer);
    }
    free(box);
}

static void on_ui_post_action(void *user_data, const yu_ui_action_t *action)
{
    struct MPContext *mpctx = user_data;
    if (!mpctx || !mpctx->yu_session || !action)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    yu->ui_last_action_count++;

    // Record app-owned pending actions (fullscreen / persist / back) so Flutter/Runner
    // can confirm them via yu-control ack-action without blocking core.
    const char *app_kind = NULL;
    switch (action->kind) {
    case YU_UI_ACT_TOGGLE_FULLSCREEN: app_kind = "toggle_fullscreen"; break;
    case YU_UI_ACT_BACK:
    case YU_UI_ACT_EMERGENCY_EXIT:    app_kind = "exit_session"; break;
    case YU_UI_ACT_PERSIST_PREFERENCE:
    case YU_UI_ACT_APPLY_SETTING:     app_kind = "persist_preference"; break;
    default: break;
    }
    if (app_kind) {
        MP_TARRAY_GROW(yu, yu->pending_actions, yu->num_pending_actions);
        struct yu_pending_action *pa = &yu->pending_actions[yu->num_pending_actions++];
        memset(pa, 0, sizeof(*pa));
        snprintf(pa->action_id, sizeof(pa->action_id), "op-worker-ui-%" PRIu64,
                 action->sequence ? action->sequence : yu->ui_last_action_count);
        snprintf(pa->kind, sizeof(pa->kind), "%s", app_kind);
        pa->preference_revision = yu->preference_revision;
    }
    mp_wakeup_core(mpctx);
}

static void on_ui_request_redraw(void *user_data, uint64_t deadline_monotonic_us)
{
    (void)deadline_monotonic_us;
    struct MPContext *mpctx = user_data;
    if (!mpctx || !mpctx->yu_session)
        return;
    mp_wakeup_core(mpctx);
}

void yu_ui_mpv_init(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session || !mpctx->yu_session->worker_mode)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;

    yu_ui_config_t cfg = {0};
    cfg.struct_size = sizeof(cfg);
    cfg.abi_version = YU_UI_ABI_VERSION;
#ifdef _WIN32
    cfg.backend = YU_UI_BACKEND_AUTO;
#else
    cfg.backend = YU_UI_BACKEND_SOFTWARE;
#endif
    cfg.max_cache_bytes = YU_UI_DEFAULT_MAX_CACHE_BYTES;
    cfg.canvas_width = YU_UI_CANVAS_WIDTH;
    cfg.canvas_height = YU_UI_CANVAS_HEIGHT;
    cfg.ref_white_nits = YU_UI_DEFAULT_REF_WHITE_NITS;
    cfg.text_scale = 1.0f;
    snprintf(cfg.session_id, sizeof(cfg.session_id), "%s", yu->session_id);
    snprintf(cfg.locale, sizeof(cfg.locale), "%s",
             yu->locale[0] ? yu->locale : "zh-CN");
    cfg.callbacks.user_data = mpctx;
    cfg.callbacks.post_action = on_ui_post_action;
    cfg.callbacks.request_redraw = on_ui_request_redraw;

    yu_ui_handle *h = NULL;
    yu_ui_status_t st = yu_ui_create(&cfg, &h);
    if (st != YU_UI_OK || !h) {
        MP_WARN(mpctx, "yu_ui_create failed (status=%d); continuing without native UI\n", (int)st);
        return;
    }
    yu->ui = h;
    yu_ui_mpv_publish_state(mpctx);
    yu_ui_mpv_sync_osd(mpctx);
}

void yu_ui_mpv_uninit(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session || !mpctx->yu_session->ui)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;

    // Clear OSDTYPE_YU_UI first so OSD/VO drops its mp_image reference and calls
    // release_layer_box -> yu_ui_release_layer before engine teardown.
    if (mpctx->osd) {
        osd_set_bitmaps(mpctx->osd, OSDTYPE_YU_UI, NULL);
    }

    yu_ui_destroy(yu->ui);
    yu->ui = NULL;
}

void yu_ui_mpv_publish_state(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session || !mpctx->yu_session->ui)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;

    yu_ui_state_snapshot_t s = {0};
    s.struct_size = sizeof(s);
    s.abi_version = YU_UI_ABI_VERSION;
    s.timeline_epoch = yu->timeline_epoch;
    s.output_epoch = yu->output_epoch;
    s.revision = yu->revision;
    s.updated_monotonic_us = yu_monotonic_us();
    s.paused = mpctx->opts ? (mpctx->opts->pause ? 1 : 0) : 0;
    s.muted = mpctx->opts ? (mpctx->opts->softvol_mute ? 1 : 0) : 0;
    s.fullscreen = yu->fullscreen_intent ? 1 : 0;
    s.sub_visible = 1;
    s.disc_menu_visible = yu->disc_menu_visible ? 1 : 0;
    s.disc_has_popup = yu->disc_popup_available ? 1 : 0;
    s.disc_input_allowed = (yu->disc_menu_visible || yu->disc_popup_available) ? 1 : 0;
    s.audio_passthrough = yu->audio_passthrough ? 1 : 0;
    s.tv_led_preferred = yu->tv_led_preferred ? 1 : 0;

    double pos = get_playback_time(mpctx);
    if (pos == MP_NOPTS_VALUE || pos < 0 || isnan(pos))
        pos = yu->last_confirmed_position_sec;
    s.position_sec = pos;

    double dur = get_time_length(mpctx);
    s.duration_sec = (dur != MP_NOPTS_VALUE && dur >= 0 && !isnan(dur)) ? dur : 0.0;
    s.volume = mpctx->opts ? mpctx->opts->softvol_volume : 100.0;

    snprintf(s.session_id, sizeof(s.session_id), "%s", yu->session_id);
    snprintf(s.title, sizeof(s.title), "%s", yu->title);
    snprintf(s.source_kind, sizeof(s.source_kind), "%s", yu->source_kind);
    snprintf(s.mapper_name, sizeof(s.mapper_name), "%s", yu->dv_mode);

    yu_ui_publish_state(yu->ui, &s);
}

void yu_ui_mpv_sync_osd(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session || !mpctx->yu_session->ui || !mpctx->osd)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;

    yu_ui_layer_t layer = {0};
    yu_ui_status_t st = yu_ui_acquire_layer(yu->ui, ++yu->ui_frame_key,
                                            (uint64_t)yu->geometry_revision, &layer);
    if (st != YU_UI_OK) {
        return;
    }

    if (layer.layer_revision == yu->ui_last_uploaded_rev) {
        if (layer.release_fn)
            layer.release_fn(layer.release_ctx, &layer);
        return;
    }

    if (layer.visibility == YU_UI_LAYER_CLEAR || layer.visibility == YU_UI_LAYER_UNAVAILABLE ||
        !layer.pixels || layer.src_rect.w <= 0 || layer.src_rect.h <= 0) {
        osd_set_bitmaps(mpctx->osd, OSDTYPE_YU_UI, NULL);
        yu->ui_last_uploaded_rev = layer.layer_revision;
        if (layer.release_fn)
            layer.release_fn(layer.release_ctx, &layer);
        return;
    }

    // Wrap immutable premultiplied BGRA pixels with zero-copy refcount release.
    struct yu_ui_layer_ref_box *box = calloc(1, sizeof(*box));
    if (!box) {
        if (layer.release_fn)
            layer.release_fn(layer.release_ctx, &layer);
        return;
    }
    box->ui = yu->ui;
    box->layer = layer;

    struct mp_image *mpi = mp_image_from_buffer(
        IMGFMT_BGRA, layer.src_rect.w, layer.src_rect.h, 1,
        (uint8_t *)layer.pixels, (int)layer.byte_length,
        box, release_layer_box);
    if (!mpi) {
        release_layer_box(box, NULL);
        return;
    }

    struct sub_bitmap part = {
        .bitmap = mpi->planes[0],
        .stride = mpi->stride[0],
        .w = layer.src_rect.w,
        .h = layer.src_rect.h,
        .x = layer.dst_rect.x,
        .y = layer.dst_rect.y,
        .dw = layer.dst_rect.w > 0 ? layer.dst_rect.w : layer.src_rect.w,
        .dh = layer.dst_rect.h > 0 ? layer.dst_rect.h : layer.src_rect.h,
        .src_x = 0,
        .src_y = 0,
        .bgra = {
            .primaries = PL_COLOR_PRIM_BT_709,
            .transfer = PL_COLOR_TRC_SRGB,
            .max_luma = layer.ref_white_nits > 0.0f ? layer.ref_white_nits : YU_UI_DEFAULT_REF_WHITE_NITS,
            .video_color_space = false,
        },
    };
    struct sub_bitmaps imgs = {
        .render_index = OSDTYPE_YU_UI,
        .format = SUBBITMAP_BGRA,
        .parts = &part,
        .num_parts = 1,
        .packed = mpi,
        .packed_w = layer.src_rect.w,
        .packed_h = layer.src_rect.h,
        .change_id = (int)(layer.layer_revision ? (layer.layer_revision & 0x7FFFFFFF) : 1),
        .video_color_space = false,
    };

    osd_set_bitmaps(mpctx->osd, OSDTYPE_YU_UI, &imgs);
    // osd_set_bitmaps holds its own mp_image ref via sub_bitmaps_copy; drop ours.
    talloc_free(mpi);
    yu->ui_last_uploaded_rev = layer.layer_revision;
}
