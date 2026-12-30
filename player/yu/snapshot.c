/*
 * This file is part of mpv (YU Player Core P1 worker extensions).
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "audio/out/ao.h"
#include "common/common.h"
#include "misc/node.h"
#include "options/m_option.h"
#include "options/m_property.h"
#include "options/options.h"
#include "player/core.h"
#include "player/yu/yu_worker.h"

static void add_common_header(struct mpv_node *out,
                              struct yu_session_ctx *yu,
                              bool available)
{
    node_init(out, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(out, "schema", 1);
    node_map_add_flag(out, "available", available);
    node_map_add_string(out, "session_id", yu ? yu->session_id : "");
    node_map_add_int64(out, "timeline_epoch", yu ? (int64_t)yu->timeline_epoch : 0);
    node_map_add_int64(out, "output_epoch", yu ? (int64_t)yu->output_epoch : 0);
    node_map_add_int64(out, "revision", yu ? (int64_t)yu->revision : 0);
    node_map_add_int64(out, "updated_monotonic_us", (int64_t)yu_monotonic_us());
}

static void add_null_field(struct mpv_node *map, const char *key)
{
    node_map_add(map, key, MPV_FORMAT_NONE);
}

void yu_build_session_state_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    add_common_header(out, yu, yu != NULL);
    if (!yu) {
        node_map_add_string(out, "reason", "yu_worker_mode_disabled");
        return;
    }

    node_map_add_string(out, "lifecycle", yu_lifecycle_name(yu->lifecycle));
    node_map_add_flag(out, "handshake_done", yu->handshake_done);
    node_map_add_flag(out, "paused", mpctx->opts ? mpctx->opts->pause : false);

    double pos = get_playback_time(mpctx);
    if (pos == MP_NOPTS_VALUE || pos < 0 || isnan(pos))
        pos = yu->last_confirmed_position_sec;
    node_map_add_double(out, "position_sec", pos);

    double dur = get_time_length(mpctx);
    node_map_add_double(out, "duration_sec",
                        (dur != MP_NOPTS_VALUE && dur >= 0 && !isnan(dur)) ? dur : 0.0);

    node_map_add_double(out, "volume", mpctx->opts ? mpctx->opts->softvol_volume : 100.0);
    node_map_add_flag(out, "mute", mpctx->opts ? mpctx->opts->softvol_mute : false);
    bool eof = mpctx->playback_initialized &&
               mpctx->video_status == STATUS_EOF &&
               mpctx->audio_status == STATUS_EOF;
    node_map_add_flag(out, "eof", eof);

    if (yu->error_stage[0])
        node_map_add_string(out, "error_stage", yu->error_stage);
    else
        add_null_field(out, "error_stage");

    if (yu->error_code[0])
        node_map_add_string(out, "error_code", yu->error_code);
    else
        add_null_field(out, "error_code");

    struct mpv_node *caps = node_map_add(out, "capabilities", MPV_FORMAT_NODE_ARRAY);
    const char *cap_names[] = {
        "session_state_v1", "json_ipc_whitelist_v1", "pid_auth_v1",
        "guardian_mock_v1", "native_ui_4k_v1", "disc_nav_v1", NULL
    };
    for (int i = 0; cap_names[i]; i++) {
        struct mpv_node *el = node_array_add(caps, MPV_FORMAT_NONE);
        el->format = MPV_FORMAT_STRING;
        el->u.string = talloc_strdup(caps->u.list, cap_names[i]);
    }

    node_map_add_int64(out, "business_revision", yu->business_revision);
    node_map_add_int64(out, "preference_revision", yu->preference_revision);

    struct mpv_node *pending = node_map_add(out, "pending_actions", MPV_FORMAT_NODE_ARRAY);
    for (int i = 0; i < yu->num_pending_actions; i++) {
        if (yu->pending_actions[i].acked)
            continue;
        struct mpv_node *act = node_array_add(pending, MPV_FORMAT_NODE_MAP);
        node_map_add_string(act, "action_id", yu->pending_actions[i].action_id);
        node_map_add_string(act, "kind", yu->pending_actions[i].kind);
    }

    // Audio sub-snapshot: av_delta_ms MUST be null when no reliable audio reading exists.
    struct mpv_node *audio = node_map_add(out, "audio", MPV_FORMAT_NODE_MAP);
    node_map_add_int64(audio, "audio_epoch", (int64_t)yu->audio_epoch);
    const char *ao_driver = (mpctx->ao && ao_get_name(mpctx->ao)) ? ao_get_name(mpctx->ao) : "auto";
    node_map_add_string(audio, "ao_driver", ao_driver);
    node_map_add_string(audio, "endpoint_id", "unknown");
    node_map_add_string(audio, "format", "unknown");
    node_map_add_flag(audio, "passthrough_active", false);
    if (mpctx->ao && mpctx->audio_status == STATUS_PLAYING &&
        mpctx->video_status == STATUS_PLAYING &&
        !isnan(mpctx->last_av_difference) &&
        fabs(mpctx->last_av_difference) < 60.0) {
        node_map_add_double(audio, "av_delta_ms", mpctx->last_av_difference * 1000.0);
        node_map_add_string(audio, "sync_state", "tracking");
    } else {
        add_null_field(audio, "av_delta_ms");
        node_map_add_string(audio, "sync_state", "unknown");
    }

    if (yu->last_op_id[0]) {
        struct mpv_node *last_op = node_map_add(out, "last_operation", MPV_FORMAT_NODE_MAP);
        node_map_add_string(last_op, "operation_id", yu->last_op_id);
        node_map_add_string(last_op, "status", yu->last_op_status);
        node_map_add_string(last_op, "code", yu->last_op_code);
    } else {
        add_null_field(out, "last_operation");
    }
}

void yu_build_disc_state_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    add_common_header(out, yu, yu != NULL);
    if (!yu) {
        node_map_add_string(out, "reason", "yu_worker_mode_disabled");
        return;
    }

    node_map_add_string(out, "requested_entry", yu->disc_requested_entry);
    node_map_add_string(out, "actual_entry", yu->disc_actual_entry);

    struct mpv_node *rt = node_map_add(out, "runtime_status", MPV_FORMAT_NODE_MAP);
    node_map_add_flag(rt, "bdj_detected", yu->disc_bdj_detected);
    node_map_add_flag(rt, "libjvm_detected", yu->disc_libjvm_detected);
    node_map_add_flag(rt, "bdj_handled", yu->disc_bdj_handled);
    node_map_add_string(rt, "jar_status", yu->disc_jar_status[0] ? yu->disc_jar_status : "unknown");
    node_map_add_string(rt, "failure_stage",
                        yu->disc_failure_stage[0] ? yu->disc_failure_stage : "none");
    node_map_add_string(rt, "failure_id", yu->disc_failure_id);
    node_map_add_flag(rt, "retryable", yu->disc_failure_retryable);
    struct mpv_node *acts = node_map_add(rt, "available_actions", MPV_FORMAT_NODE_ARRAY);
    if (yu->disc_failure_stage[0] && strcmp(yu->disc_failure_stage, "none") != 0) {
        if (yu->disc_failure_retryable) {
            struct mpv_node *e = node_array_add(acts, MPV_FORMAT_NONE);
            e->format = MPV_FORMAT_STRING;
            e->u.string = talloc_strdup(acts->u.list, "retry");
        }
        if (yu->disc_failure_can_main_title) {
            struct mpv_node *e = node_array_add(acts, MPV_FORMAT_NONE);
            e->format = MPV_FORMAT_STRING;
            e->u.string = talloc_strdup(acts->u.list, "main_title");
        }
        struct mpv_node *ec = node_array_add(acts, MPV_FORMAT_NONE);
        ec->format = MPV_FORMAT_STRING;
        ec->u.string = talloc_strdup(acts->u.list, "cancel");
    }

    node_map_add_flag(out, "menu_visible", yu->disc_menu_visible);
    node_map_add_flag(out, "popup_available", yu->disc_popup_available);
    node_map_add_string(out, "focus_owner",
                        yu->disc_focus_owner[0] ? yu->disc_focus_owner : "controls");
    node_map_add_string(out, "still_mode",
                        yu->disc_still_mode[0] ? yu->disc_still_mode : "none");
    node_map_add_string(out, "disc_id", yu->disc_id);
    node_map_add_int64(out, "title", yu->disc_title);
    node_map_add_int64(out, "mpls", yu->disc_mpls);
    node_map_add_int64(out, "play_item", yu->disc_play_item);
    node_map_add_int64(out, "clip_index", yu->disc_clip_index);
    node_map_add_int64(out, "angle", yu->disc_angle);
    node_map_add_int64(out, "chapter", yu->disc_chapter);
    node_map_add_int64(out, "playlist_time_ms", yu->disc_playlist_time_ms);

    struct mpv_node *sg = node_map_add(out, "stream_group", MPV_FORMAT_NODE_MAP);
    node_map_add_int64(sg, "stream_group_revision", (int64_t)yu->disc_group_rev);
    node_map_add_int64(sg, "source_segment", (int64_t)yu->disc_source_segment);
    node_map_add_int64(sg, "bl_pid", yu->disc_bl_pid);
    node_map_add_int64(sg, "el_pid", yu->disc_el_pid);
    node_map_add_string(sg, "dependency_source",
                        yu->disc_dep_source[0] ? yu->disc_dep_source : "none");
    node_map_add_string(sg, "confidence",
                        yu->disc_group_confidence[0] ? yu->disc_group_confidence : "none");
    node_map_add_flag(sg, "selected_confirmed", yu->disc_selected_confirmed);

    struct mpv_node *lim = node_map_add(out, "limitations", MPV_FORMAT_NODE_ARRAY);
    (void)lim;
    if (yu->disc_degrade_reason[0])
        node_map_add_string(out, "degrade_reason", yu->disc_degrade_reason);
    else
        add_null_field(out, "degrade_reason");
}

void yu_build_placeholder_state_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    add_common_header(out, yu, false);
    node_map_add_string(out, "reason", "not_implemented_in_phase_p1");
}

void yu_build_four_domain_snapshot_node(struct MPContext *mpctx, struct mpv_node *out)
{
    node_init(out, MPV_FORMAT_NODE_MAP, NULL);

    struct mpv_node session = {0};
    yu_build_session_state_node(mpctx, &session);
    talloc_steal(out->u.list, session.u.list);
    *node_map_add(out, "yu-session-state", MPV_FORMAT_NONE) = session;

    struct mpv_node disc = {0};
    yu_build_disc_state_node(mpctx, &disc);
    talloc_steal(out->u.list, disc.u.list);
    *node_map_add(out, "yu-disc-state", MPV_FORMAT_NONE) = disc;

    struct mpv_node video = {0};
    yu_build_placeholder_state_node(mpctx, &video);
    talloc_steal(out->u.list, video.u.list);
    *node_map_add(out, "yu-video-state", MPV_FORMAT_NONE) = video;

    struct mpv_node output = {0};
    yu_build_placeholder_state_node(mpctx, &output);
    talloc_steal(out->u.list, output.u.list);
    *node_map_add(out, "yu-output-state", MPV_FORMAT_NONE) = output;
}

static int prop_readonly_node(struct MPContext *mpctx, int action, void *arg,
                              void (*builder)(struct MPContext *, struct mpv_node *))
{
    switch (action) {
    case M_PROPERTY_GET_TYPE:
        *(struct m_option *)arg = (struct m_option){.type = CONF_TYPE_NODE};
        return M_PROPERTY_OK;
    case M_PROPERTY_GET:
    case M_PROPERTY_GET_NODE: {
        struct mpv_node node = {0};
        builder(mpctx, &node);
        *(struct mpv_node *)arg = node;
        return M_PROPERTY_OK;
    }
    case M_PROPERTY_SET:
    case M_PROPERTY_SET_NODE:
    case M_PROPERTY_SET_STRING:
        return M_PROPERTY_NOT_IMPLEMENTED;
    default:
        return M_PROPERTY_NOT_IMPLEMENTED;
    }
}

int yu_property_session_state(void *ctx, struct m_property *prop, int action, void *arg)
{
    return prop_readonly_node(ctx, action, arg, yu_build_session_state_node);
}

int yu_property_disc_state(void *ctx, struct m_property *prop, int action, void *arg)
{
    return prop_readonly_node(ctx, action, arg, yu_build_disc_state_node);
}

int yu_property_video_state(void *ctx, struct m_property *prop, int action, void *arg)
{
    return prop_readonly_node(ctx, action, arg, yu_build_placeholder_state_node);
}

int yu_property_output_state(void *ctx, struct m_property *prop, int action, void *arg)
{
    return prop_readonly_node(ctx, action, arg, yu_build_placeholder_state_node);
}
