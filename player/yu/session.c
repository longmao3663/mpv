/*
 * This file is part of mpv (YU Player Core P1 worker extensions).
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/common.h"
#include "common/msg.h"
#include "misc/hash.h"
#include "misc/json.h"
#include "misc/node.h"
#include "options/options.h"
#include "osdep/timer.h"
#include "player/command.h"
#include "player/core.h"
#include "player/yu/yu_worker.h"
#include "stream/stream.h"

static bool is_safe_id_char(unsigned char c, bool allow_colon)
{
    return isalnum(c) || c == '.' || c == '_' || c == '-' || (allow_colon && c == ':');
}

bool yu_validate_session_id(const char *id)
{
    if (!id || !id[0])
        return false;
    size_t len = strlen(id);
    if (len < 1 || len > 64)
        return false;
    for (size_t i = 0; i < len; i++) {
        if (!is_safe_id_char((unsigned char)id[i], false))
            return false;
    }
    return true;
}

bool yu_validate_operation_id(const char *id)
{
    if (!id || !id[0])
        return false;
    size_t len = strlen(id);
    if (len < 1 || len > 96)
        return false;
    for (size_t i = 0; i < len; i++) {
        if (!is_safe_id_char((unsigned char)id[i], true))
            return false;
    }
    return true;
}

bool yu_validate_local_media_path(const char *path)
{
    if (!path || !path[0])
        return false;
    // REV-017: reject ASCII control chars and protocol-relative URLs ("//host/...").
    for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
        if (*c < 0x20 || *c == 0x7f)
            return false;
    }
    if (path[0] == '/' && path[1] == '/')
        return false;
    // Reject URL schemes except Windows drive letters (e.g. C:\...), P1-safe file://,
    // and P3-safe bd://menu, bd://longest, bd://mpls/XXXXX (exact 5 digits).
    const char *scheme = strstr(path, "://");
    if (scheme) {
        size_t slen = (size_t)(scheme - path);
        if (slen == 4 && strncasecmp(path, "file", 4) == 0) {
            const char *rest = scheme + 3;
            if (!rest[0])
                return false;
            return true;
        }
        if (slen == 2 && strncasecmp(path, "bd", 2) == 0) {
            const char *rest = scheme + 3;
            if (strcmp(rest, "menu") == 0)
                return true;
            if (strcmp(rest, "longest") == 0)
                return true;
            if (strncmp(rest, "mpls/", 5) == 0) {
                const char *p = rest + 5;
                // REV-017: strict 5-digit MPLS rule (bd://mpls/00001..99999).
                for (int i = 0; i < 5; i++) {
                    if (!isdigit((unsigned char)p[i]))
                        return false;
                }
                return p[5] == '\0';
            }
            return false;
        }
        // Reject remote, script, and virtual/unsafe protocols.
        return false;
    }
    // Reject pseudo-protocols without "://" such as ytdl:, avdevice:, memory:, edl:
    const char *colon = strchr(path, ':');
    if (colon) {
        // Allow Windows drive letter like "C:\" or "C:/"
        if (colon == path + 1 && isalpha((unsigned char)path[0]) &&
            (path[2] == '\\' || path[2] == '/'))
            return true;
        // Check known unsafe schemes
        size_t slen = (size_t)(colon - path);
        const char *blocked[] = {
            "ytdl", "avdevice", "edl", "memory", "mf", "archive", "appending",
            "slice", "hex", "fd", "fdclose", "null", "env", "data", NULL
        };
        for (int i = 0; blocked[i]; i++) {
            if (slen == strlen(blocked[i]) && strncasecmp(path, blocked[i], slen) == 0)
                return false;
        }
    }
    return true;
}

const char *yu_lifecycle_name(enum yu_lifecycle lc)
{
    switch (lc) {
    case YU_LIFECYCLE_STARTING:         return "starting";
    case YU_LIFECYCLE_CONNECTING:       return "connecting";
    case YU_LIFECYCLE_OPENING:          return "opening";
    case YU_LIFECYCLE_ACTIVE:           return "active";
    case YU_LIFECYCLE_RECONFIGURING:    return "reconfiguring";
    case YU_LIFECYCLE_CLOSING:          return "closing";
    case YU_LIFECYCLE_RECOVERY_PENDING: return "recovery_pending";
    case YU_LIFECYCLE_CLOSED:           return "closed";
    default:                            return "starting";
    }
}

uint64_t yu_monotonic_us(void)
{
    int64_t ns = mp_time_ns();
    return ns > 0 ? (uint64_t)(ns / 1000) : 0;
}

bool yu_session_is_worker_opts(const struct MPOpts *opts)
{
    return opts && opts->yu_worker_mode;
}

int yu_session_init(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->opts->yu_worker_mode)
        return 0;

    if (mpctx->opts->yu_controller_pid <= 0) {
        MP_ERR(mpctx, "yu-worker-mode requires positive --yu-controller-pid\n");
        return -1;
    }
    if (!yu_validate_session_id(mpctx->opts->yu_session_id)) {
        MP_ERR(mpctx, "yu-worker-mode requires valid --yu-session-id (^[A-Za-z0-9._-]{1,64}$)\n");
        return -1;
    }

    struct yu_session_ctx *yu = talloc_zero(mpctx, struct yu_session_ctx);
    yu->mpctx = mpctx;
    yu->worker_mode = true;
    yu->controller_pid = mpctx->opts->yu_controller_pid;
    {
        int64_t start_ns = mp_time_ns();
        yu->worker_start_time_ns = start_ns > 0 ? (uint64_t)start_ns : 0;
    }
    snprintf(yu->session_id, sizeof(yu->session_id), "%s", mpctx->opts->yu_session_id);
    yu->lifecycle = YU_LIFECYCLE_CONNECTING;
    yu->revision = 1;
    yu->audio_epoch = 1;
    snprintf(yu->source_kind, sizeof(yu->source_kind), "local_file");
    snprintf(yu->dv_mode, sizeof(yu->dv_mode), "auto");
    snprintf(yu->audio_output_device, sizeof(yu->audio_output_device), "auto");
    snprintf(yu->decode_mode, sizeof(yu->decode_mode), "auto");
    snprintf(yu->recovery_phase, sizeof(yu->recovery_phase), "none");
    yu->dpi_scale = 1.0;
    yu->geometry_revision = 1;
    yu->viewport_width_px = 3840;
    yu->viewport_height_px = 2160;

    // P3 Blu-ray defaults (separated state, never conflated with disc-menu-active)
    snprintf(yu->disc_jar_status, sizeof(yu->disc_jar_status), "unknown");
    snprintf(yu->disc_failure_stage, sizeof(yu->disc_failure_stage), "none");
    snprintf(yu->disc_focus_owner, sizeof(yu->disc_focus_owner), "controls");
    snprintf(yu->disc_still_mode, sizeof(yu->disc_still_mode), "none");
    snprintf(yu->disc_dep_source, sizeof(yu->disc_dep_source), "none");
    snprintf(yu->disc_group_confidence, sizeof(yu->disc_group_confidence), "none");
    yu->disc_title = -1;
    yu->disc_mpls = -1;
    yu->disc_play_item = -1;
    yu->disc_clip_index = -1;
    yu->disc_chapter = -1;

    // P4C video defaults (graded catalog + decoupled Q16 preferences)
    dv_param_state_init_defaults(&yu->video_params);
    dv_dual_decode_init(&yu->decode_state);
    yu->video_declared_source = DV_SOURCE_UNKNOWN;
    yu->video_actual_source = DV_SOURCE_UNKNOWN;
    yu->video_bl_transfer = DV_TRC_UNKNOWN;
    yu->video_el_transfer = DV_TRC_UNKNOWN;
    yu->video_pair_key = DV_PAIR_KEY_NONE;
    yu->video_rpu_origin = DV_RPU_MISSING;
    yu->video_el_type = DV_EL_UNKNOWN;
    yu->video_residual_applied_known = false;
    yu->video_residual_applied = false;

    // P4D cinema audio defaults (passthrough off by default, all formats allowed)
    yu_audio_intent_init_default(&yu->audio_intent);
    snprintf(yu->audio_endpoint.endpoint_id, sizeof(yu->audio_endpoint.endpoint_id), "unknown");
    yu->audio_endpoint.endpoint_version = 1;
    yu->audio_endpoint.pcm_available = true;
    yu->audio_endpoint.supported_passthrough_mask = YU_AUDIO_FMT_ALL;
    yu->audio_endpoint.ao_driver = "auto";
    yu->audio_codec = YU_ACODEC_UNKNOWN;
    yu->audio_receipt.audio_epoch = yu->audio_epoch;
    yu->audio_receipt.allowed_formats_mask = yu->audio_intent.allowed_formats_mask;
    snprintf(yu->audio_receipt.endpoint_id, sizeof(yu->audio_receipt.endpoint_id), "unknown");
    snprintf(yu->audio_receipt.ao_driver, sizeof(yu->audio_receipt.ao_driver), "auto");
    snprintf(yu->audio_receipt.channel_layout, sizeof(yu->audio_receipt.channel_layout), "unknown");
    snprintf(yu->audio_receipt.sample_or_spdif_format, sizeof(yu->audio_receipt.sample_or_spdif_format), "unknown");
    yu->audio_receipt.rebuild_stage = YU_AREBUILD_IDLE;
    yu->audio_receipt.sync_state = YU_ASYNC_UNKNOWN;
    yu->audio_receipt.volume_controllable = true;

    // P5A/P5B DisplayOutputManager defaults (mock/offscreen endpoint only; zero real display calls)
    struct yu_display_mode initial_mode = {
        .width = 3840, .height = 2160,
        .refresh_num = 60, .refresh_den = 1,
        .hdr = false, .wcg = false, .vrr = false,
        .color_format = "rgb_full_8b",
    };
    yu_output_mgr_init(&yu->output_mgr, yu->session_id,
                       "mock-sony-a80k", "mock-ep-sony-a80k-hdmi1",
                       &initial_mode, yu->auto_match_source_frame_rate);
    yu->output_epoch = yu->output_mgr.output_epoch;

    // P5C Longplay W-04 telemetry & W-05 decoupled recovery audit
    yu_lp_init(&yu->longplay, yu->session_id, yu->audio_epoch);

    // P6A+P6B Source-domain overlay compose & pause redraw state
    yu_overlay_compose_init(&yu->overlay_compose, yu->session_id,
                            yu->timeline_epoch, yu->output_epoch, 1);

    mp_mutex_init(&yu->ui_action_lock);
    yu->ui_action_lock_init = true;

    mpctx->yu_session = yu;
    yu_session_refresh_video_route(mpctx);
    yu_ui_mpv_init(mpctx);
    MP_VERBOSE(mpctx, "YU Worker mode active: session_id=%s controller_pid=%" PRId64 "\n",
               yu->session_id, yu->controller_pid);
    return 0;
}

void yu_session_uninit(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    yu_ui_mpv_uninit(mpctx);
    if (mpctx->yu_session->ui_action_lock_init) {
        mp_mutex_destroy(&mpctx->yu_session->ui_action_lock);
        mpctx->yu_session->ui_action_lock_init = false;
    }
    mpctx->yu_session->lifecycle = YU_LIFECYCLE_CLOSED;
    talloc_free(mpctx->yu_session);
    mpctx->yu_session = NULL;
}

bool yu_session_is_active_worker(const struct MPContext *mpctx)
{
    return mpctx && mpctx->yu_session && mpctx->yu_session->worker_mode;
}

bool yu_session_is_handshake_done(const struct MPContext *mpctx)
{
    return mpctx && mpctx->yu_session && mpctx->yu_session->handshake_done;
}

bool yu_session_is_closing(const struct MPContext *mpctx)
{
    return mpctx && mpctx->yu_session && mpctx->yu_session->closing;
}

void yu_session_bump_revision(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    mpctx->yu_session->revision++;
    yu_ui_mpv_publish_state(mpctx);
    yu_ui_mpv_sync_osd(mpctx);
    mp_notify_property(mpctx, "yu-session-state");
    mp_notify_property(mpctx, "yu-disc-state");
    mp_notify_property(mpctx, "yu-video-state");
    mp_notify_property(mpctx, "yu-output-state");
}

void yu_session_refresh_video_route(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    struct dv_route_prefs prefs = {0};
    if (strcmp(yu->dv_mode, "native") == 0)
        prefs.ordinary_engine = DV_ENGINE_PREF_NATIVE;
    else if (strcmp(yu->dv_mode, "cb1_sdr") == 0 || strcmp(yu->dv_mode, "cb1Sdr") == 0)
        prefs.ordinary_engine = DV_ENGINE_PREF_CB1_SDR;
    else if (strcmp(yu->dv_mode, "cb1_hdr10") == 0 || strcmp(yu->dv_mode, "cb1Hdr10") == 0)
        prefs.ordinary_engine = DV_ENGINE_PREF_CB1_HDR10;
    else if (strcmp(yu->dv_mode, "hdr210") == 0 || strcmp(yu->dv_mode, "madvrHdr210") == 0)
        prefs.ordinary_engine = DV_ENGINE_PREF_HDR210;
    else
        prefs.ordinary_engine = DV_ENGINE_PREF_AUTO;

    /* Q16: tv_led_preferred is strictly independent of ordinary dv_mode. */
    prefs.tv_led_preferred = yu->tv_led_preferred;
    prefs.auto_match_refresh_rate = yu->auto_match_source_frame_rate;

    struct dv_route_caps caps = {
        .cb1_ref_available = true,
        .cb1_hdr10_available = false, /* Linux host lacks D3D11 HDR10 contract */
        .cb1_master_available = false,
        .hdr210_available = true,
        .hdr210_p5_uhd_supported = true,
        .tv_led_link_admitted = false, /* Zero real physical display switching in QA */
        .hdr10_needs_tone_mapping = false,
    };

    struct dv_route_input in = {
        .declared_source = yu->video_declared_source,
        .actual_frame_source = yu->video_actual_source,
        .bl_transfer = yu->video_bl_transfer,
        .frame_has_rpu = yu->video_rpu_valid,
        .rpu_valid = yu->video_rpu_valid,
        .has_el = (yu->video_el_type == DV_EL_MEL || yu->video_el_type == DV_EL_FEL),
        .layered = (yu->video_declared_source == DV_SOURCE_DV_P7_SINGLE ||
                    yu->video_declared_source == DV_SOURCE_DV_P7_DUAL),
        .hdr10_compatible_bl = (yu->video_declared_source == DV_SOURCE_DV_P8_1),
        .param_revision = yu->video_params.revision,
    };

    yu->render_decision = dv_select_route(&in, &prefs, &caps, &yu->render_decision);
    if (yu->render_decision.degrade_reason && yu->render_decision.degrade_reason[0]) {
        snprintf(yu->video_degrade_reason, sizeof(yu->video_degrade_reason),
                 "%s", yu->render_decision.degrade_reason);
    } else {
        yu->video_degrade_reason[0] = '\0';
    }
}

void yu_session_refresh_audio_state(struct MPContext *mpctx, bool paused)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    struct yu_audio_plan plan = yu_audio_build_plan(
        &yu->audio_intent,
        &yu->audio_endpoint,
        yu->timeline_epoch,
        1,
        yu->audio_codec,
        false);
    struct yu_audio_clock_sample clk = {0};
    yu->audio_receipt.audio_epoch = yu->audio_epoch;
    yu_audio_evaluate_receipt(&yu->audio_intent, &plan, &yu->audio_endpoint,
                              &clk, paused, &yu->audio_retry_guard,
                              &yu->audio_receipt);
    if (yu->audio_receipt.audio_epoch != yu->audio_epoch) {
        yu_lp_record_audio_endpoint_rebuild(&yu->longplay,
                                            yu->audio_receipt.audio_epoch,
                                            0);
    }
    yu->audio_epoch = yu->audio_receipt.audio_epoch;
}

void yu_session_on_loadfile(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    yu->timeline_epoch++;
    if (!yu->closing)
        yu->lifecycle = YU_LIFECYCLE_OPENING;
    yu_session_bump_revision(mpctx);
}

void yu_session_on_seek(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    yu->timeline_epoch++;
    yu_output_mgr_handle_clock_event(&yu->output_mgr, YU_CLK_SEEK, yu_monotonic_us() / 1000);
    yu_overlay_compose_on_seek(&yu->overlay_compose, yu->timeline_epoch);
    yu->output_mgr.layer_revision = yu->overlay_compose.layer_revision;
    yu_lp_mark_seek(&yu->longplay);
    double pos = get_playback_time(mpctx);
    if (pos != MP_NOPTS_VALUE && pos >= 0)
        yu->last_confirmed_position_sec = pos;
    yu_session_bump_revision(mpctx);
}

void yu_session_on_file_loaded(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    if (!yu->closing)
        yu->lifecycle = YU_LIFECYCLE_ACTIVE;
    double pos = get_playback_time(mpctx);
    if (pos != MP_NOPTS_VALUE && pos >= 0)
        yu->last_confirmed_position_sec = pos;
    yu_session_bump_revision(mpctx);
}

void yu_session_on_eof(struct MPContext *mpctx)
{
    if (!mpctx || !mpctx->yu_session)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    uint64_t now_us = yu_monotonic_us();
    yu_output_mgr_handle_clock_event(&yu->output_mgr, YU_CLK_EOF, now_us / 1000);
    yu_lp_mark_eof(&yu->longplay, now_us);
    double pos = get_playback_time(mpctx);
    if (pos != MP_NOPTS_VALUE && pos >= 0)
        yu->last_confirmed_position_sec = pos;
    yu_session_bump_revision(mpctx);
}

void yu_session_sync_disc_state(struct MPContext *mpctx,
                                const struct stream_nav_state *nav,
                                bool menu_visible)
{
    if (!mpctx || !mpctx->yu_session || !nav)
        return;
    struct yu_session_ctx *yu = mpctx->yu_session;
    bool changed = false;

    if (yu->disc_menu_visible != menu_visible) {
        yu->disc_menu_visible = menu_visible;
        changed = true;
    }
    if (yu->disc_popup_available != nav->popup_available) {
        yu->disc_popup_available = nav->popup_available;
        changed = true;
    }
    const char *still_str = "none";
    if (nav->still_active)
        still_str = (nav->still_indefinite || nav->still_length <= 0.0) ? "indefinite" : "timed";
    if (strcmp(yu->disc_still_mode, still_str) != 0) {
        snprintf(yu->disc_still_mode, sizeof(yu->disc_still_mode), "%s", still_str);
        changed = true;
    }
    if (nav->requested_entry[0] &&
        strcmp(yu->disc_requested_entry, nav->requested_entry) != 0) {
        snprintf(yu->disc_requested_entry, sizeof(yu->disc_requested_entry), "%s", nav->requested_entry);
        changed = true;
    }
    if (strcmp(yu->disc_actual_entry, nav->actual_entry) != 0) {
        snprintf(yu->disc_actual_entry, sizeof(yu->disc_actual_entry), "%s", nav->actual_entry);
        changed = true;
    }
    if (strcmp(yu->disc_id, nav->disc_id) != 0) {
        snprintf(yu->disc_id, sizeof(yu->disc_id), "%s", nav->disc_id);
        changed = true;
    }
    if (yu->disc_mpls != nav->playlist || yu->disc_play_item != nav->play_item ||
        yu->disc_clip_index != nav->clip_index || yu->disc_angle != nav->angle ||
        yu->disc_source_segment != nav->source_segment ||
        yu->disc_chapter != nav->chapter) {
        yu->disc_mpls = nav->playlist;
        yu->disc_play_item = nav->play_item;
        yu->disc_clip_index = nav->clip_index;
        yu->disc_angle = nav->angle;
        yu->disc_source_segment = nav->source_segment;
        yu->disc_chapter = nav->chapter;
        changed = true;
    }
    // REV-031: propagate meaningful playlist_time_ms progression to revision
    // so live disc progress never freezes at 0 ms.
    if (nav->playlist_time_ms != yu->disc_playlist_time_ms) {
        if ((yu->disc_playlist_time_ms == 0 && nav->playlist_time_ms > 0) ||
            (nav->playlist_time_ms / 250 != yu->disc_playlist_time_ms / 250)) {
            changed = true;
        }
        yu->disc_playlist_time_ms = nav->playlist_time_ms;
    }
    yu->disc_bdj_detected = nav->bdj_detected;
    yu->disc_libjvm_detected = nav->libjvm_detected;
    yu->disc_bdj_handled = nav->bdj_handled;
    if (nav->jar_status[0])
        snprintf(yu->disc_jar_status, sizeof(yu->disc_jar_status), "%s", nav->jar_status);
    // REV-028: persist actionable menu failure whenever pending OR failure_id changed,
    // even if stage string matches a previous failure.
    if (nav->menu_failure_stage[0] &&
        strcmp(nav->menu_failure_stage, "none") != 0 &&
        (strcmp(yu->disc_failure_stage, nav->menu_failure_stage) != 0 ||
         strcmp(yu->disc_failure_id, nav->menu_failure_id) != 0 ||
         (nav->menu_failure_pending && yu->disc_failure_decided))) {
        snprintf(yu->disc_failure_stage, sizeof(yu->disc_failure_stage), "%s", nav->menu_failure_stage);
        snprintf(yu->disc_failure_id, sizeof(yu->disc_failure_id), "%s", nav->menu_failure_id);
        yu->disc_failure_retryable = nav->menu_retryable;
        yu->disc_failure_can_main_title = nav->menu_can_main_title;
        yu->disc_failure_decided = false;
        yu->disc_failure_winner[0] = '\0';
        changed = true;
    }
    if (changed)
        yu_session_bump_revision(mpctx);
}

static void canonicalize_node(void *ta_ctx, const struct mpv_node *src,
                              struct mpv_node *dst)
{
    if (!src) {
        dst->format = MPV_FORMAT_NONE;
        return;
    }
    switch (src->format) {
    case MPV_FORMAT_NODE_MAP: {
        dst->format = MPV_FORMAT_NODE_MAP;
        if (!src->u.list || src->u.list->num == 0) {
            dst->u.list = talloc_zero(ta_ctx, struct mpv_node_list);
            return;
        }
        int n = src->u.list->num;
        int *order = talloc_array(ta_ctx, int, n);
        for (int i = 0; i < n; i++)
            order[i] = i;
        // Insertion sort avoids global state and is fast for IPC payload maps.
        for (int i = 1; i < n; i++) {
            int key_idx = order[i];
            const char *key = src->u.list->keys[key_idx] ? src->u.list->keys[key_idx] : "";
            int j = i - 1;
            while (j >= 0) {
                const char *cur = src->u.list->keys[order[j]] ? src->u.list->keys[order[j]] : "";
                if (strcmp(cur, key) <= 0)
                    break;
                order[j + 1] = order[j];
                j--;
            }
            order[j + 1] = key_idx;
        }

        struct mpv_node_list *out = talloc_zero(ta_ctx, struct mpv_node_list);
        out->num = n;
        out->keys = talloc_array(out, char *, n);
        out->values = talloc_array(out, struct mpv_node, n);
        for (int i = 0; i < n; i++) {
            int idx = order[i];
            out->keys[i] = talloc_strdup(out, src->u.list->keys[idx] ? src->u.list->keys[idx] : "");
            canonicalize_node(out, &src->u.list->values[idx], &out->values[i]);
        }
        dst->u.list = out;
        talloc_free(order);
        break;
    }
    case MPV_FORMAT_NODE_ARRAY: {
        dst->format = MPV_FORMAT_NODE_ARRAY;
        if (!src->u.list || src->u.list->num == 0) {
            dst->u.list = talloc_zero(ta_ctx, struct mpv_node_list);
            return;
        }
        int n = src->u.list->num;
        struct mpv_node_list *out = talloc_zero(ta_ctx, struct mpv_node_list);
        out->num = n;
        out->values = talloc_array(out, struct mpv_node, n);
        for (int i = 0; i < n; i++)
            canonicalize_node(out, &src->u.list->values[i], &out->values[i]);
        dst->u.list = out;
        break;
    }
    case MPV_FORMAT_STRING:
        dst->format = MPV_FORMAT_STRING;
        dst->u.string = talloc_strdup(ta_ctx, src->u.string ? src->u.string : "");
        break;
    default:
        *dst = *src;
        break;
    }
}

char *yu_compute_canonical_digest(void *ta_ctx,
                                  const char *action,
                                  const struct mpv_node *payload)
{
    void *tmp = talloc_new(NULL);
    struct mpv_node root = {0};
    node_init(&root, MPV_FORMAT_NODE_MAP, NULL);
    talloc_steal(tmp, root.u.list);

    node_map_add_string(&root, "action", action ? action : "");
    struct mpv_node canon_payload = {0};
    canonicalize_node(tmp, payload, &canon_payload);
    struct mpv_node *slot = node_map_badd(&root, bstr0("payload"), MPV_FORMAT_NONE);
    *slot = canon_payload;

    char *json = talloc_strdup(tmp, "");
    json_write(&json, &root);

    bstr hex = mp_hash_to_bstr(ta_ctx, (const uint8_t *)json, strlen(json), "SHA256");
    // Convert to lowercase hex for consistency with contract
    char *out = talloc_strdup(ta_ctx, "");
    out = bstrto0(ta_ctx, hex);
    for (char *p = out; p && *p; p++)
        *p = (char)tolower((unsigned char)*p);

    talloc_free(tmp);
    return out;
}

struct yu_idempotency_entry *yu_idempotency_find(struct yu_session_ctx *yu,
                                                 const char *session_id,
                                                 const char *operation_id)
{
    if (!yu || !session_id || !operation_id)
        return NULL;
    for (size_t i = 0; i < YU_IDEMPOTENCY_CAPACITY; i++) {
        struct yu_idempotency_entry *e = &yu->idempotency[i];
        if (e->used &&
            strcmp(e->session_id, session_id) == 0 &&
            strcmp(e->operation_id, operation_id) == 0)
            return e;
    }
    return NULL;
}

void yu_idempotency_record(struct yu_session_ctx *yu,
                           const char *session_id,
                           const char *operation_id,
                           const char *digest_hex,
                           const char *status,
                           const char *code,
                           const char *message,
                           uint64_t timeline_epoch,
                           uint64_t output_epoch,
                           uint64_t revision,
                           const struct mpv_node *result)
{
    if (!yu || !session_id || !operation_id)
        return;

    struct yu_idempotency_entry *e = yu_idempotency_find(yu, session_id, operation_id);
    if (!e) {
        e = &yu->idempotency[yu->idempotency_next];
        yu->idempotency_next = (yu->idempotency_next + 1) % YU_IDEMPOTENCY_CAPACITY;
        TA_FREEP(&e->result_json);
    } else {
        TA_FREEP(&e->result_json);
    }

    memset(e, 0, sizeof(*e));
    e->used = true;
    snprintf(e->session_id, sizeof(e->session_id), "%s", session_id);
    snprintf(e->operation_id, sizeof(e->operation_id), "%s", operation_id);
    snprintf(e->digest_hex, sizeof(e->digest_hex), "%s", digest_hex ? digest_hex : "");
    snprintf(e->status, sizeof(e->status), "%s", status ? status : "completed");
    snprintf(e->code, sizeof(e->code), "%s", code ? code : "OK");
    snprintf(e->message, sizeof(e->message), "%s", message ? message : "");
    e->timeline_epoch = timeline_epoch;
    e->output_epoch = output_epoch;
    e->revision = revision;

    char *buf;
    if (result && result->format != MPV_FORMAT_NONE) {
        buf = talloc_strdup(yu, "");
        json_write(&buf, (struct mpv_node *)result);
    } else {
        buf = talloc_strdup(yu, "{}");
    }
    e->result_json = buf;

    snprintf(yu->last_op_id, sizeof(yu->last_op_id), "%s", operation_id);
    snprintf(yu->last_op_status, sizeof(yu->last_op_status), "%s", e->status);
    snprintf(yu->last_op_code, sizeof(yu->last_op_code), "%s", e->code);
}
