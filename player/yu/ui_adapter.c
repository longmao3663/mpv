/*
 * This file is part of mpv (YU Player Core P2 native 4K UI adapter).
 *
 * Bridges the narrow C ABI (player/yu/ui/bridge.h) with MPContext and
 * the dedicated OSDTYPE_YU_UI slot in sub/osd.c + video/out/gpu_next/video.c.
 *
 * Batch 1 fixes:
 * - REV-005: release_layer_box never dereferences handle/ui after destroy.
 * - REV-006: thread-safe core action queue + yu_ui_mpv_drain_actions executes
 *   playback (pause, seek, mute, volume, aid, sid, sub-visibility) and discnav
 *   actions with explicit status feedback.
 * - REV-048: validates 64-byte alignment and 32-line aligned height before
 *   wrapping pixels in mp_image_from_buffer and reports failures explicitly.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/common.h"
#include "common/msg.h"
#include "demux/demux.h"
#include "demux/stheader.h"
#include "misc/dispatch.h"
#include "options/m_property.h"
#include "options/options.h"
#include "player/command.h"
#include "player/core.h"
#include "player/yu/ui/bridge.h"
#include "player/yu/yu_worker.h"
#include "stream/stream.h"
#include "sub/osd.h"
#include "sub/osd_state.h"
#include "video/mp_image.h"
#include "video/out/vo.h"

struct yu_ui_layer_ref_box {
    yu_ui_layer_t layer;
};

static void release_layer_box(void *opaque, uint8_t *data)
{
    (void)data;
    struct yu_ui_layer_ref_box *box = opaque;
    if (!box)
        return;
    // REV-005: release_fn/release_ctx are self-contained shared_ptr tokens;
    // never touch MPContext or yu_ui_handle here.
    if (box->layer.release_fn) {
        box->layer.release_fn(box->layer.release_ctx, &box->layer);
    }
    free(box);
}

static int parse_disc_nav_action(const char *s)
{
    if (!s || !s[0])
        return -1;
    if (strcmp(s, "up") == 0)     return STREAM_NAV_UP;
    if (strcmp(s, "down") == 0)   return STREAM_NAV_DOWN;
    if (strcmp(s, "left") == 0)   return STREAM_NAV_LEFT;
    if (strcmp(s, "right") == 0)  return STREAM_NAV_RIGHT;
    if (strcmp(s, "menu") == 0)   return STREAM_NAV_MENU_ROOT;
    if (strcmp(s, "title") == 0)  return STREAM_NAV_MENU_TITLE;
    if (strcmp(s, "select") == 0) return STREAM_NAV_SELECT;
    if (strcmp(s, "prev") == 0)   return STREAM_NAV_PREV_MENU;
    if (strcmp(s, "popup") == 0)  return STREAM_NAV_MENU_POPUP;
    if (strcmp(s, "go_up") == 0)  return STREAM_NAV_GO_UP;
    if (strcmp(s, "red") == 0)    return STREAM_NAV_KEY_RED;
    if (strcmp(s, "green") == 0)  return STREAM_NAV_KEY_GREEN;
    if (strcmp(s, "yellow") == 0) return STREAM_NAV_KEY_YELLOW;
    if (strcmp(s, "blue") == 0)   return STREAM_NAV_KEY_BLUE;
    return -1;
}

static const char *ui_action_kind_name(uint32_t kind)
{
    switch (kind) {
    case YU_UI_ACT_TOGGLE_PAUSE:          return "toggle_pause";
    case YU_UI_ACT_SEEK_ABSOLUTE:         return "seek_absolute";
    case YU_UI_ACT_SEEK_RELATIVE:         return "seek_relative";
    case YU_UI_ACT_SET_VOLUME:            return "set_volume";
    case YU_UI_ACT_TOGGLE_MUTE:           return "toggle_mute";
    case YU_UI_ACT_SELECT_AUDIO_TRACK:    return "select_audio_track";
    case YU_UI_ACT_SELECT_SUB_TRACK:      return "select_sub_track";
    case YU_UI_ACT_TOGGLE_SUB_VISIBILITY: return "toggle_sub_visibility";
    case YU_UI_ACT_TOGGLE_FULLSCREEN:     return "toggle_fullscreen";
    case YU_UI_ACT_DISC_NAV:              return "disc_nav";
    case YU_UI_ACT_DISC_MOUSE:            return "disc_mouse";
    case YU_UI_ACT_RETURN_DISC_FOCUS:     return "return_disc_focus";
    case YU_UI_ACT_BACK:                  return "back";
    case YU_UI_ACT_EMERGENCY_EXIT:        return "emergency_exit";
    case YU_UI_ACT_APPLY_SETTING:         return "apply_setting";
    case YU_UI_ACT_PERSIST_PREFERENCE:    return "persist_preference";
    default:                              return "none";
    }
}

static bool is_core_executable_action(uint32_t kind)
{
    switch (kind) {
    case YU_UI_ACT_TOGGLE_PAUSE:
    case YU_UI_ACT_SEEK_ABSOLUTE:
    case YU_UI_ACT_SEEK_RELATIVE:
    case YU_UI_ACT_SET_VOLUME:
    case YU_UI_ACT_TOGGLE_MUTE:
    case YU_UI_ACT_SELECT_AUDIO_TRACK:
    case YU_UI_ACT_SELECT_SUB_TRACK:
    case YU_UI_ACT_TOGGLE_SUB_VISIBILITY:
    case YU_UI_ACT_DISC_NAV:
    case YU_UI_ACT_DISC_MOUSE:
    case YU_UI_ACT_RETURN_DISC_FOCUS:
        return true;
    default:
        return false;
    }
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

    // REV-006: enqueue core-owned playback & disc-navigation actions for real execution.
    if (is_core_executable_action(action->kind) && yu->ui_action_lock_init) {
        mp_mutex_lock(&yu->ui_action_lock);
        if (yu->ui_action_count < YU_UI_ACTION_QUEUE_CAP) {
            struct yu_queued_ui_action *q = &yu->ui_action_queue[yu->ui_action_tail];
            memset(q, 0, sizeof(*q));
            q->sequence = action->sequence ? action->sequence : yu->ui_last_action_count;
            q->kind = action->kind;
            q->int_arg = action->int_arg;
            q->value = action->value;
            q->x = action->x;
            q->y = action->y;
            snprintf(q->key, sizeof(q->key), "%s", action->key);
            snprintf(q->str_arg, sizeof(q->str_arg), "%s", action->str_arg);
            yu->ui_action_tail = (yu->ui_action_tail + 1) % YU_UI_ACTION_QUEUE_CAP;
            yu->ui_action_count++;
        } else {
            yu->ui_actions_dropped++;
        }
        mp_mutex_unlock(&yu->ui_action_lock);
    }

    mp_wakeup_core(mpctx);
}

static bool execute_single_ui_action(struct MPContext *mpctx,
                                     const struct yu_queued_ui_action *act)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    switch (act->kind) {
    case YU_UI_ACT_TOGGLE_PAUSE: {
        struct m_property_switch_arg sarg = { .inc = 1, .wrap = true };
        int r = mp_property_do("pause", M_PROPERTY_SWITCH, &sarg, mpctx);
        return r == M_PROPERTY_OK;
    }
    case YU_UI_ACT_SEEK_RELATIVE: {
        if (!mpctx->demuxer)
            return false;
        queue_seek(mpctx, MPSEEK_RELATIVE, act->value, MPSEEK_DEFAULT, 0);
        return true;
    }
    case YU_UI_ACT_SEEK_ABSOLUTE: {
        if (!mpctx->demuxer)
            return false;
        double target = act->value < 0.0 ? 0.0 : act->value;
        queue_seek(mpctx, MPSEEK_ABSOLUTE, target, MPSEEK_EXACT, 0);
        return true;
    }
    case YU_UI_ACT_TOGGLE_MUTE: {
        struct m_property_switch_arg sarg = { .inc = 1, .wrap = true };
        int r = mp_property_do("mute", M_PROPERTY_SWITCH, &sarg, mpctx);
        return r == M_PROPERTY_OK;
    }
    case YU_UI_ACT_SET_VOLUME: {
        double vol = act->value;
        if (vol < 0.0) vol = 0.0;
        if (vol > 130.0) vol = 130.0;
        int r = mp_property_do("volume", M_PROPERTY_SET, &vol, mpctx);
        return r == M_PROPERTY_OK;
    }
    case YU_UI_ACT_SELECT_AUDIO_TRACK: {
        int64_t aid = act->int_arg;
        int r = mp_property_do("aid", M_PROPERTY_SET, &aid, mpctx);
        return r == M_PROPERTY_OK;
    }
    case YU_UI_ACT_SELECT_SUB_TRACK: {
        int64_t sid = act->int_arg;
        int r = mp_property_do("sid", M_PROPERTY_SET, &sid, mpctx);
        return r == M_PROPERTY_OK;
    }
    case YU_UI_ACT_TOGGLE_SUB_VISIBILITY: {
        struct m_property_switch_arg sarg = { .inc = 1, .wrap = true };
        int r = mp_property_do("sub-visibility", M_PROPERTY_SWITCH, &sarg, mpctx);
        return r == M_PROPERTY_OK;
    }
    case YU_UI_ACT_RETURN_DISC_FOCUS: {
        snprintf(yu->disc_focus_owner, sizeof(yu->disc_focus_owner), "disc");
        return true;
    }
    case YU_UI_ACT_DISC_NAV: {
        int nav_act = parse_disc_nav_action(act->str_arg);
        if (nav_act < 0)
            return false;
        struct stream *s = disc_nav_get_stream(mpctx);
        if (!s)
            return false;
        struct stream_nav_cmd nc = { .action = nav_act };
        if (stream_control(s, STREAM_CTRL_NAV_CMD, &nc) < 1)
            return false;
        if (mpctx->demuxer && stream_nav_action_activates(nav_act))
            demux_drive_nav(mpctx->demuxer);
        return true;
    }
    case YU_UI_ACT_DISC_MOUSE: {
        struct stream *s = disc_nav_get_stream(mpctx);
        if (!s)
            return false;
        struct stream_nav_state pre = {0};
        stream_control(s, STREAM_CTRL_GET_NAV_STATE, &pre);
        if (pre.src_w <= 0 || pre.src_h <= 0)
            return false;
        int nav_act = (strcmp(act->str_arg, "click") == 0)
            ? STREAM_NAV_MOUSE_CLICK : STREAM_NAV_MOUSE_MOVE;
        struct stream_nav_cmd nc = {
            .action = nav_act,
            .x = (int)(act->x * pre.src_w),
            .y = (int)(act->y * pre.src_h),
        };
        if (stream_control(s, STREAM_CTRL_NAV_CMD, &nc) < 1)
            return false;
        if (mpctx->demuxer && stream_nav_action_activates(nav_act))
            demux_drive_nav(mpctx->demuxer);
        return true;
    }
    default:
        return false;
    }
}

void yu_ui_mpv_drain_actions(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session || !mpctx->yu_session->ui_action_lock_init)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    struct yu_queued_ui_action batch[YU_UI_ACTION_QUEUE_CAP];
    int count = 0;

    mp_mutex_lock(&yu->ui_action_lock);
    while (yu->ui_action_count > 0 && count < YU_UI_ACTION_QUEUE_CAP) {
        batch[count++] = yu->ui_action_queue[yu->ui_action_head];
        yu->ui_action_head = (yu->ui_action_head + 1) % YU_UI_ACTION_QUEUE_CAP;
        yu->ui_action_count--;
    }
    mp_mutex_unlock(&yu->ui_action_lock);

    if (count == 0)
        return;

    for (int i = 0; i < count; i++) {
        bool ok = execute_single_ui_action(mpctx, &batch[i]);
        snprintf(yu->ui_last_executed_action, sizeof(yu->ui_last_executed_action),
                 "%s", ui_action_kind_name(batch[i].kind));
        if (ok) {
            yu->ui_actions_executed++;
            snprintf(yu->ui_last_action_status, sizeof(yu->ui_last_action_status), "executed");
        } else {
            yu->ui_actions_failed++;
            snprintf(yu->ui_last_action_status, sizeof(yu->ui_last_action_status), "failed");
            MP_WARN(mpctx, "yu-ui action '%s' (seq=%" PRIu64 ") failed\n",
                    yu->ui_last_executed_action, batch[i].sequence);
        }
    }
    yu_session_bump_revision(mpctx);
}

static void on_ui_request_redraw(void *user_data, uint64_t deadline_monotonic_us)
{
    (void)deadline_monotonic_us;
    struct MPContext *mpctx = user_data;
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    // REV-022: mark dirty so playloop consumes the latest async layer & wakes VO redraw.
    if (yu->ui_action_lock_init) {
        mp_mutex_lock(&yu->ui_action_lock);
        yu->ui_layer_dirty = true;
        mp_mutex_unlock(&yu->ui_action_lock);
    }
    mp_wakeup_core(mpctx);
}

void yu_ui_mpv_consume_pending_layer(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session || !mpctx->yu_session->ui_action_lock_init)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    bool dirty = false;
    mp_mutex_lock(&yu->ui_action_lock);
    dirty = yu->ui_layer_dirty;
    yu->ui_layer_dirty = false;
    mp_mutex_unlock(&yu->ui_action_lock);
    if (!dirty)
        return;
    uint64_t prev_rev = yu->ui_last_uploaded_rev;
    yu_ui_mpv_sync_osd(mpctx);
    if (yu->ui_last_uploaded_rev != prev_rev && mpctx->video_out) {
        vo_redraw(mpctx->video_out);
    }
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
    // release_layer_box -> self_contained_layer_release before engine teardown.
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
    s.sub_visible = (mpctx->opts && mpctx->opts->subs_shared)
        ? (mpctx->opts->subs_shared->sub_visibility[0] ? 1 : 0) : 1;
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

    // REV-041: populate real audio/subtitle tracks, chapters & P4CD diagnostics.
    s.chapter_count = mpctx->num_chapters > 0 ? mpctx->num_chapters : 0;
    s.chapter_index = get_current_chapter(mpctx);
    s.video_src_w = (int32_t)yu->viewport_width_px;
    s.video_src_h = (int32_t)yu->viewport_height_px;
    for (int i = 0; i < mpctx->num_tracks; i++) {
        struct track *t = mpctx->tracks[i];
        if (!t)
            continue;
        if (t->type == STREAM_AUDIO && s.num_audio_tracks < YU_UI_MAX_TRACKS) {
            yu_ui_track_info_t *dst = &s.audio_tracks[s.num_audio_tracks++];
            dst->id = t->user_tid;
            dst->selected = t->selected ? 1 : 0;
            dst->is_bitmap = 0;
            if (t->lang)
                snprintf(dst->lang, sizeof(dst->lang), "%s", t->lang);
            if (t->title)
                snprintf(dst->title, sizeof(dst->title), "%s", t->title);
        } else if (t->type == STREAM_SUB && s.num_sub_tracks < YU_UI_MAX_TRACKS) {
            yu_ui_track_info_t *dst = &s.sub_tracks[s.num_sub_tracks++];
            dst->id = t->user_tid;
            dst->selected = t->selected ? 1 : 0;
            dst->is_bitmap = (t->stream && t->stream->codec &&
                              t->stream->codec->codec &&
                              (strcmp(t->stream->codec->codec, "hdmv_pgs_subtitle") == 0 ||
                               strcmp(t->stream->codec->codec, "dvd_subtitle") == 0)) ? 1 : 0;
            if (t->lang)
                snprintf(dst->lang, sizeof(dst->lang), "%s", t->lang);
            if (t->title)
                snprintf(dst->title, sizeof(dst->title), "%s", t->title);
        }
    }

    snprintf(s.session_id, sizeof(s.session_id), "%s", yu->session_id);
    snprintf(s.title, sizeof(s.title), "%s", yu->title);
    snprintf(s.source_kind, sizeof(s.source_kind), "%s", yu->source_kind);
    snprintf(s.mapper_name, sizeof(s.mapper_name), "%s", yu->dv_mode);
    snprintf(s.degrade_reason, sizeof(s.degrade_reason), "%s", yu->video_degrade_reason);
    snprintf(s.audio_format, sizeof(s.audio_format), "%s",
             yu->audio_receipt.sample_or_spdif_format[0]
                 ? yu->audio_receipt.sample_or_spdif_format : "unknown");
    snprintf(s.output_device, sizeof(s.output_device), "%s",
             yu->audio_output_device[0] ? yu->audio_output_device : "auto");
    snprintf(s.dv_declared, sizeof(s.dv_declared), "%s",
             yu->video_declared_source == DV_SOURCE_UNKNOWN ? "unknown" : "dv");
    snprintf(s.dv_rpu_status, sizeof(s.dv_rpu_status), "%s",
             yu->video_rpu_valid ? "valid" : "none");
    snprintf(s.dv_bl_el, sizeof(s.dv_bl_el), "%s",
             yu->video_el_type == DV_EL_FEL ? "BL+FEL" :
             yu->video_el_type == DV_EL_MEL ? "BL+MEL" : "BL");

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
        // REV-023: clear OSD on stale geometry so old frame never lingers after resize.
        if (st == YU_UI_ERR_STALE_GEOMETRY) {
            osd_set_bitmaps(mpctx->osd, OSDTYPE_YU_UI, NULL);
            if (mpctx->video_out)
                vo_redraw(mpctx->video_out);
        }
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

    // REV-048: verify buffer meets mp_image_get_alloc_size (32-line align + stride_align).
    int align = layer.byte_align > 0 ? (int)layer.byte_align : YU_UI_BUFFER_BYTE_ALIGN;
    int req_size = mp_image_get_alloc_size(IMGFMT_BGRA, layer.src_rect.w, layer.src_rect.h, align);
    if (req_size < 0 || layer.byte_length < (uint64_t)req_size) {
        MP_ERR(mpctx, "yu-ui layer %dx%d buffer too small (got=%" PRIu64 " need=%d align=%d)\n",
               layer.src_rect.w, layer.src_rect.h, layer.byte_length, req_size, align);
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
    box->layer = layer;

    struct mp_image *mpi = mp_image_from_buffer(
        IMGFMT_BGRA, layer.src_rect.w, layer.src_rect.h, align,
        (uint8_t *)layer.pixels, (int)layer.byte_length,
        box, release_layer_box);
    if (!mpi) {
        MP_ERR(mpctx, "mp_image_from_buffer failed for yu-ui %dx%d (bytes=%" PRIu64 " align=%d)\n",
               layer.src_rect.w, layer.src_rect.h, layer.byte_length, align);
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
