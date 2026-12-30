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
        "guardian_mock_v1", "native_ui_4k_v1", "disc_nav_v1",
        "dv_video_state_v1", "cinema_audio_v1", "display_output_v1",
        "longplay_telemetry_v1", NULL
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

    // P4D full cinema_audio_v1 sub-snapshot: av_delta_ms MUST be null without reliable clock.
    struct mpv_node *audio = node_map_add(out, "audio", MPV_FORMAT_NODE_MAP);
    node_map_add_int64(audio, "audio_epoch", (int64_t)yu->audio_epoch);
    const char *ao_driver = (mpctx->ao && ao_get_name(mpctx->ao))
        ? ao_get_name(mpctx->ao)
        : (yu->audio_receipt.ao_driver[0] ? yu->audio_receipt.ao_driver : "auto");
    node_map_add_string(audio, "ao_driver", ao_driver);
    node_map_add_string(audio, "endpoint_id",
                        yu->audio_receipt.endpoint_id[0] ? yu->audio_receipt.endpoint_id : "unknown");
    node_map_add_int64(audio, "endpoint_version", (int64_t)yu->audio_receipt.endpoint_version);
    node_map_add_string(audio, "codec", yu_audio_codec_name(yu->audio_codec));
    node_map_add_int64(audio, "sample_rate", yu->audio_receipt.sample_rate);
    node_map_add_string(audio, "channel_layout",
                        yu->audio_receipt.channel_layout[0] ? yu->audio_receipt.channel_layout : "unknown");
    const char *fmt_str = yu->audio_receipt.sample_or_spdif_format[0]
        ? yu->audio_receipt.sample_or_spdif_format : "unknown";
    node_map_add_string(audio, "sample_or_spdif_format", fmt_str);
    node_map_add_string(audio, "format", fmt_str); // P1–P3 backward compatibility alias
    node_map_add_flag(audio, "passthrough_requested", yu->audio_intent.passthrough_enabled);
    node_map_add_flag(audio, "passthrough_active", yu->audio_receipt.passthrough_active);

    struct mpv_node *allowed = node_map_add(audio, "passthrough_formats_allowed", MPV_FORMAT_NODE_ARRAY);
    static const struct { uint32_t bit; const char *name; } kFmtList[] = {
        { YU_AUDIO_FMT_AC3, "ac3" },
        { YU_AUDIO_FMT_EAC3, "eac3" },
        { YU_AUDIO_FMT_DTS, "dts" },
        { YU_AUDIO_FMT_DTS_HD, "dts-hd" },
        { YU_AUDIO_FMT_TRUEHD, "truehd" },
    };
    for (size_t i = 0; i < sizeof(kFmtList) / sizeof(kFmtList[0]); i++) {
        if (yu->audio_intent.allowed_formats_mask & kFmtList[i].bit) {
            struct mpv_node *el = node_array_add(allowed, MPV_FORMAT_NONE);
            el->format = MPV_FORMAT_STRING;
            el->u.string = talloc_strdup(allowed->u.list, kFmtList[i].name);
        }
    }

    if (yu->audio_receipt.fallback_reason && yu->audio_receipt.fallback_reason[0])
        node_map_add_string(audio, "fallback_reason", yu->audio_receipt.fallback_reason);
    else
        add_null_field(audio, "fallback_reason");

    if (mpctx->ao && mpctx->audio_status == STATUS_PLAYING &&
        mpctx->video_status == STATUS_PLAYING &&
        !isnan(mpctx->last_av_difference) &&
        fabs(mpctx->last_av_difference) < 60.0) {
        node_map_add_double(audio, "av_delta_ms", mpctx->last_av_difference * 1000.0);
        node_map_add_string(audio, "sync_state",
                            yu->audio_receipt.passthrough_active ? "passthrough_master" : "tracking");
    } else if (yu->audio_receipt.has_av_delta) {
        node_map_add_double(audio, "av_delta_ms", yu->audio_receipt.av_delta_ms);
        node_map_add_string(audio, "sync_state",
                            yu_audio_sync_state_name(yu->audio_receipt.sync_state));
    } else {
        add_null_field(audio, "av_delta_ms");
        node_map_add_string(audio, "sync_state",
                            yu_audio_sync_state_name(yu->audio_receipt.sync_state));
    }
    node_map_add_string(audio, "rebuild_stage",
                        yu_audio_rebuild_stage_name(yu->audio_receipt.rebuild_stage));
    node_map_add_flag(audio, "volume_controllable", yu->audio_receipt.volume_controllable);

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

static const char *pair_key_str(enum dv_pair_key_kind k)
{
    switch (k) {
    case DV_PAIR_KEY_SPLIT_AU:        return "split_au";
    case DV_PAIR_KEY_INDEPENDENT_PTS: return "independent_pts";
    case DV_PAIR_KEY_POC_ANCHORED:    return "poc_anchored";
    case DV_PAIR_KEY_NONE:
    default:                          return "none";
    }
}

void yu_build_video_state_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    add_common_header(out, yu, yu != NULL);
    if (!yu) {
        node_map_add_string(out, "reason", "yu_worker_mode_disabled");
        return;
    }

    node_map_add_int64(out, "picture_id", (int64_t)yu->video_picture_id);
    node_map_add_int64(out, "stream_group_revision", (int64_t)yu->video_stream_group_rev);
    node_map_add_string(out, "declared_profile", dv_source_kind_name(yu->video_declared_source));
    node_map_add_string(out, "actual_frame_type", dv_source_kind_name(yu->video_actual_source));
    node_map_add_string(out, "bl_decoder", dv_actual_decoder_name(yu->decode_state.bl.actual));
    node_map_add_string(out, "el_decoder", dv_actual_decoder_name(yu->decode_state.el.actual));
    node_map_add_string(out, "bl_transfer", dv_surface_transfer_name(yu->decode_state.bl.transfer));
    node_map_add_string(out, "el_transfer", dv_surface_transfer_name(yu->decode_state.el.transfer));
    node_map_add_flag(out, "paired", yu->video_paired);
    node_map_add_string(out, "pair_key", pair_key_str(yu->video_pair_key));
    node_map_add_flag(out, "rpu_valid", yu->video_rpu_valid);
    node_map_add_string(out, "rpu_source", dv_rpu_origin_name(yu->video_rpu_origin));
    node_map_add_string(out, "el_type_signaled", dv_el_type_name(yu->video_el_type));
    node_map_add_flag(out, "residual_submitted", yu->video_residual_submitted);
    if (yu->video_residual_applied_known)
        node_map_add_flag(out, "residual_applied", yu->video_residual_applied);
    else
        add_null_field(out, "residual_applied");
    node_map_add_string(out, "mapper", dv_mapper_kind_name(yu->render_decision.mapper));
    node_map_add_string(out, "route_mode", dv_route_mode_name(yu->render_decision.route_mode));
    node_map_add_flag(out, "split_screen",
                      yu->render_decision.route_mode == DV_ROUTE_SPLIT);
    if (yu->video_degrade_reason[0])
        node_map_add_string(out, "degrade_reason", yu->video_degrade_reason);
    else
        add_null_field(out, "degrade_reason");
    node_map_add_int64(out, "param_revision", (int64_t)yu->video_params.revision);
}

static void add_display_mode_map(struct mpv_node *parent,
                                 const char *key,
                                 const struct yu_display_mode *m,
                                 bool include_tvled_pref,
                                 bool tvled_pref)
{
    struct mpv_node *node = node_map_add(parent, key, MPV_FORMAT_NODE_MAP);
    node_map_add_int64(node, "width", m->width);
    node_map_add_int64(node, "height", m->height);
    node_map_add_int64(node, "refresh_num", m->refresh_num);
    node_map_add_int64(node, "refresh_den", m->refresh_den);
    node_map_add_flag(node, "hdr", m->hdr);
    if (include_tvled_pref) {
        node_map_add_flag(node, "tv_led_preferred", tvled_pref);
    } else {
        node_map_add_flag(node, "wcg", m->wcg);
        node_map_add_flag(node, "vrr", m->vrr);
        node_map_add_string(node, "color_format",
                            m->color_format[0] ? m->color_format : "rgb_full_8b");
    }
}

void yu_build_output_state_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    add_common_header(out, yu, yu != NULL);
    if (!yu) {
        node_map_add_string(out, "reason", "yu_worker_mode_disabled");
        return;
    }

    const struct yu_output_manager *m = &yu->output_mgr;
    node_map_add_string(out, "device_id", m->device_id);
    node_map_add_string(out, "endpoint_fingerprint", m->endpoint_fingerprint);
    add_display_mode_map(out, "preferred_mode", &m->preferred_mode, true, yu->tv_led_preferred);
    add_display_mode_map(out, "actual_mode", &m->actual_mode, false, false);
    node_map_add_string(out, "transaction_state", yu_output_tx_state_name(m->tx_state));
    node_map_add_flag(out, "refresh_auto_match_enabled", m->refresh_auto_match_enabled);
    node_map_add_int64(out, "refresh_source_fps_num", m->source_fps.num);
    node_map_add_int64(out, "refresh_source_fps_den", m->source_fps.den);
    node_map_add_int64(out, "refresh_current_hz_num", m->actual_mode.refresh_num);
    node_map_add_int64(out, "refresh_current_hz_den", m->actual_mode.refresh_den);
    node_map_add_int64(out, "refresh_match_set_count", (int64_t)m->refresh_match_set_count);
    node_map_add_int64(out, "refresh_restore_set_count", (int64_t)m->refresh_restore_set_count);
    node_map_add_int64(out, "signal_handshake_count", (int64_t)m->signal_handshake_count);
    node_map_add_int64(out, "geometry_revision", (int64_t)m->geometry_revision);
    node_map_add_int64(out, "layer_revision", (int64_t)m->layer_revision);
    uint64_t pic_id = m->fence.has_pending
        ? m->fence.pending.picture_id
        : m->fence.last_committed_picture_id;
    uint64_t pseq = m->fence.has_pending
        ? m->fence.pending.present_seq
        : (m->fence.next_present_seq > 1 ? m->fence.next_present_seq - 1 : 0);
    node_map_add_int64(out, "picture_id", (int64_t)pic_id);
    node_map_add_int64(out, "present_seq", (int64_t)pseq);
    node_map_add_string(out, "present_result", yu_present_result_name(m->present_result));
    node_map_add_string(out, "lease_id", m->lease_id);
    node_map_add_int64(out, "lease_seq", (int64_t)m->lease_seq);
    node_map_add_string(out, "lease_state", yu_lease_state_name(m->lease_state));
    node_map_add_string(out, "recovery_state", yu_recovery_state_name(m->recovery_state));
    if (m->fallback_reason[0])
        node_map_add_string(out, "fallback_reason", m->fallback_reason);
    else
        add_null_field(out, "fallback_reason");
    /* Without physical receiver evidence, receiver_confirmed MUST remain "unknown". */
    node_map_add_string(out, "receiver_confirmed",
                        m->receiver_confirmed[0] ? m->receiver_confirmed : "unknown");
    node_map_add_flag(out, "initial_snapshot_latched", m->initial_snapshot_latched);
    add_display_mode_map(out, "initial_snapshot", &m->initial_snapshot, false, false);
    node_map_add_string(out, "single_clock_owner", "mpv");
    node_map_add_int64(out, "resync_count", (int64_t)m->resync_count);
    node_map_add_int64(out, "dropped_late_frames", (int64_t)m->dropped_late_frames);
    node_map_add_flag(out, "refresh_pending_next_open", m->refresh_pending_next_open);
    if (m->last_probe.valid) {
        struct mpv_node *pr = node_map_add(out, "rate_probe", MPV_FORMAT_NODE_MAP);
        node_map_add_int64(pr, "probe_seq", (int64_t)m->last_probe.probe_seq);
        node_map_add_string(pr, "endpoint_fingerprint", m->last_probe.endpoint_fingerprint);
        node_map_add_int64(pr, "output_epoch", (int64_t)m->last_probe.output_epoch);
        node_map_add_int64(pr, "preference_revision", m->last_probe.preference_revision);
        node_map_add_int64(pr, "source_segment", (int64_t)m->last_probe.source_segment);
        node_map_add_int64(pr, "source_fps_num", m->last_probe.source_fps.num);
        node_map_add_int64(pr, "source_fps_den", m->last_probe.source_fps.den);
    } else {
        add_null_field(out, "rate_probe");
    }

    /* P6A+P6B incremental overlay compose & mode transition fields. */
    const struct yu_overlay_compose_ctx *oc = &yu->overlay_compose;
    struct yu_layer_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    /* Build read-only view without mutating dedup counter on snapshot polling. */
    bool any_vis = false;
    bool popup_act = oc->live_layers[YU_LAYER_DISC_HDMV_IG].visible ||
                     oc->live_layers[YU_LAYER_DISC_BDJ_ARGB].visible;
    node_map_add_int64(out, "pause_redraw_count", (int64_t)oc->pause_redraw_count);
    node_map_add_int64(out, "redraw_seq", (int64_t)oc->redraw_seq);
    struct mpv_node *layers_arr = node_map_add(out, "active_layers", MPV_FORMAT_NODE_ARRAY);
    for (int i = 1; i < YU_LAYER_COUNT; i++) {
        if (!oc->live_layers[i].visible)
            continue;
        if (i == YU_LAYER_SUBTITLE_PGS && oc->bdj_carries_pg)
            continue;
        any_vis = true;
        struct mpv_node *item = node_array_add(layers_arr, MPV_FORMAT_NONE);
        item->format = MPV_FORMAT_STRING;
        item->u.string = talloc_strdup(layers_arr->u.list, yu_layer_kind_name((enum yu_layer_kind)i));
    }
    node_map_add_flag(out, "overlay_visible", any_vis);
    node_map_add_flag(out, "l5_full_canvas_active", oc->l5_full_canvas_active);
    node_map_add_flag(out, "l5_refresh_flag", oc->l5_refresh_flag);
    node_map_add_flag(out, "popup_active", popup_act);
    node_map_add_int64(out, "mode_switch_count", (int64_t)oc->mode_switch_count);
    node_map_add_flag(out, "byte_exact_no_overlay", oc->byte_exact_no_overlay);
    if (oc->overlay_fallback_reason[0])
        node_map_add_string(out, "overlay_fallback_reason", oc->overlay_fallback_reason);
    else
        add_null_field(out, "overlay_fallback_reason");
    node_map_add_int64(out, "pg_dedup_dropped_count", (int64_t)oc->pg_dedup_dropped_count);
    node_map_add_flag(out, "post_pack_draw_forbidden", true);
    node_map_add_flag(out, "subtitles_preserved", oc->subtitles_preserved);
    node_map_add_flag(out, "controls_preserved", oc->controls_preserved);
    node_map_add_flag(out, "user_prefs_preserved", oc->user_prefs_preserved);
    node_map_add_flag(out, "disc_inherits_ui_ref_white", false);
    node_map_add_int64(out, "resource_pending_commits", oc->has_pending_commit ? 1 : 0);
    node_map_add_int64(out, "resource_source_cache_count", oc->source_cache.valid ? 1 : 0);
    node_map_add_int64(out, "resource_pending_snapshots", oc->has_pending_snapshot ? 1 : 0);
    node_map_add_int64(out, "last_confirmed_media_pts_us", oc->last_confirmed_pts_us);
    node_map_add_flag(out, "last_carrier_unpack_ok", oc->last_carrier_unpack_ok);
}

void yu_build_placeholder_state_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    add_common_header(out, yu, false);
    node_map_add_string(out, "reason", "not_implemented_in_phase_p1");
}

static void add_lp_bucket_map(struct mpv_node *parent, const char *key,
                              const struct yu_lp_bucket_stats *b)
{
    struct mpv_node *m = node_map_add(parent, key, MPV_FORMAT_NODE_MAP);
    node_map_add_int64(m, "frames", (int64_t)b->frames);
    node_map_add_int64(m, "dropped_frames", (int64_t)b->dropped_frames);
    node_map_add_int64(m, "audio_deadline_errors", (int64_t)b->audio_deadline_errors);
    node_map_add_double(m, "max_abs_av_delta_ms", b->max_abs_av_delta_ms);
    node_map_add_double(m, "over_40ms_duration_ms", b->over_40ms_duration_ms);
}

static void add_w05_trace_map(struct mpv_node *parent, const struct yu_w05_trace *t)
{
    struct mpv_node *tm = node_map_add(parent, "w05_trace", MPV_FORMAT_NODE_MAP);
    node_map_add_flag(tm, "active", t->active);
    node_map_add_string(tm, "media_exit_outcome",
                        yu_media_exit_outcome_name(t->media_exit_outcome));
    node_map_add_string(tm, "desktop_recovery_verdict",
                        yu_desktop_recovery_verdict_name(t->desktop_recovery_verdict));
    node_map_add_string(tm, "recovery_owner",
                        t->recovery_owner[0] ? t->recovery_owner : "none");
    struct mpv_node *steps = node_map_add(tm, "steps", MPV_FORMAT_NODE_ARRAY);
    for (int i = 0; i < YU_W05_STEP_COUNT; i++) {
        const struct yu_w05_step_record *rec = &t->steps[i];
        struct mpv_node *sm = node_array_add(steps, MPV_FORMAT_NODE_MAP);
        node_map_add_string(sm, "step", yu_w05_step_name((enum yu_w05_step)i));
        node_map_add_int64(sm, "start_monotonic_us", (int64_t)rec->start_monotonic_us);
        node_map_add_int64(sm, "end_monotonic_us", (int64_t)rec->end_monotonic_us);
        node_map_add_flag(sm, "ok", rec->recorded && rec->ok);
        if (rec->failure_reason[0])
            node_map_add_string(sm, "failure_reason", rec->failure_reason);
        else
            add_null_field(sm, "failure_reason");
    }
}

void yu_build_longplay_telemetry_node(struct MPContext *mpctx,
                                      bool include_frames,
                                      size_t max_frames,
                                      struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    node_init(out, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(out, "schema", 1);
    node_map_add_string(out, "session_id", yu ? yu->session_id : "");
    if (!yu) {
        add_null_field(out, "av_delta_p50_ms");
        add_null_field(out, "av_delta_p95_ms");
        add_null_field(out, "av_delta_p99_ms");
        return;
    }

    const struct yu_longplay_telemetry *lp = &yu->longplay;
    node_map_add_int64(out, "play_run_index", (int64_t)lp->play_run_index);
    node_map_add_int64(out, "ring_capacity", YU_LP_RING_CAPACITY);
    node_map_add_int64(out, "ring_count", (int64_t)lp->ring_count);
    node_map_add_int64(out, "total_frames", (int64_t)lp->total_frames);
    node_map_add_int64(out, "dropped_frames", (int64_t)lp->dropped_frames);
    node_map_add_int64(out, "repeated_frames", (int64_t)lp->repeated_frames);
    node_map_add_int64(out, "audio_underrun_count", (int64_t)lp->audio_underrun_count);
    node_map_add_int64(out, "audio_deadline_errors", (int64_t)lp->audio_deadline_errors);
    node_map_add_int64(out, "unrecoverable_drift_count", (int64_t)lp->unrecoverable_drift_count);
    node_map_add_int64(out, "w04_checkpoint_frame", YU_LP_W04_CHECKPOINT_FRAME);
    node_map_add_flag(out, "passed_w04_8660_checkpoint", lp->passed_w04_8660_checkpoint);
    node_map_add_flag(out, "w04_clean", lp->w04_clean);
    node_map_add_flag(out, "tolerance_relaxed", lp->tolerance_relaxed);
    node_map_add_double(out, "max_allowed_av_delta_ms", lp->max_allowed_av_delta_ms);
    node_map_add_double(out, "audio_deadline_budget_ms", lp->audio_deadline_budget_ms);

    node_map_add_int64(out, "av_delta_samples", (int64_t)lp->av_delta_samples);
    if (lp->av_delta_samples > 0) {
        node_map_add_double(out, "av_delta_p50_ms", yu_lp_hist_percentile(&lp->av_delta_hist, 0.50));
        node_map_add_double(out, "av_delta_p95_ms", yu_lp_hist_percentile(&lp->av_delta_hist, 0.95));
        node_map_add_double(out, "av_delta_p99_ms", yu_lp_hist_percentile(&lp->av_delta_hist, 0.99));
    } else {
        add_null_field(out, "av_delta_p50_ms");
        add_null_field(out, "av_delta_p95_ms");
        add_null_field(out, "av_delta_p99_ms");
    }
    node_map_add_double(out, "max_abs_av_delta_ms", lp->max_abs_av_delta_ms);
    node_map_add_int64(out, "over_40ms_frames", (int64_t)lp->over_40ms_frames);
    node_map_add_double(out, "over_40ms_duration_ms", lp->over_40ms_duration_ms);

    add_lp_bucket_map(out, "pre_seek", &lp->pre_seek);
    add_lp_bucket_map(out, "post_seek", &lp->post_seek);

    struct mpv_node *segs = node_map_add(out, "segments", MPV_FORMAT_NODE_ARRAY);
    for (size_t i = 0; i < lp->segment_count; i++) {
        if (!lp->segments[i].used)
            continue;
        struct mpv_node *sm = node_array_add(segs, MPV_FORMAT_NODE_MAP);
        node_map_add_int64(sm, "segment_index", (int64_t)lp->segments[i].segment_index);
        node_map_add_int64(sm, "frames", (int64_t)lp->segments[i].stats.frames);
        node_map_add_int64(sm, "dropped_frames", (int64_t)lp->segments[i].stats.dropped_frames);
        node_map_add_int64(sm, "audio_deadline_errors",
                           (int64_t)lp->segments[i].stats.audio_deadline_errors);
        node_map_add_double(sm, "max_abs_av_delta_ms",
                            lp->segments[i].stats.max_abs_av_delta_ms);
        node_map_add_double(sm, "over_40ms_duration_ms",
                            lp->segments[i].stats.over_40ms_duration_ms);
    }

    struct mpv_node *ts = node_map_add(out, "timing_stats", MPV_FORMAT_NODE_MAP);
    node_map_add_double(ts, "io_wait_p95_us", yu_lp_hist_percentile(&lp->io_wait_hist, 0.95));
    node_map_add_double(ts, "reconstruct_p95_us", yu_lp_hist_percentile(&lp->reconstruct_hist, 0.95));
    node_map_add_double(ts, "gpu_fence_p95_us", yu_lp_hist_percentile(&lp->gpu_fence_hist, 0.95));
    node_map_add_double(ts, "present_p95_us", yu_lp_hist_percentile(&lp->present_hist, 0.95));
    node_map_add_int64(ts, "late_max_us", (int64_t)lp->late_max_us);

    node_map_add_int64(out, "audio_epoch", (int64_t)lp->audio_epoch);
    node_map_add_int64(out, "audio_endpoint_rebuild_count",
                       (int64_t)lp->audio_endpoint_rebuild_count);
    node_map_add_int64(out, "last_anchor_recovery_us", (int64_t)lp->last_anchor_recovery_us);
    node_map_add_int64(out, "max_anchor_recovery_us", (int64_t)lp->max_anchor_recovery_us);
    node_map_add_flag(out, "eof_reached", lp->eof_reached);
    node_map_add_int64(out, "reopen_count", (int64_t)lp->reopen_count);
    node_map_add_flag(out, "reopen_clean", lp->reopen_clean);

    const struct yu_w05_trace *trace = lp->w05.active ? &lp->w05 : &yu->output_mgr.w05_trace;
    add_w05_trace_map(out, trace);

    struct mpv_node *frames = node_map_add(out, "frames", MPV_FORMAT_NODE_ARRAY);
    if (include_frames && max_frames > 0 && lp->ring_count > 0) {
        size_t cap = max_frames < YU_LP_RING_CAPACITY ? max_frames : YU_LP_RING_CAPACITY;
        struct yu_lp_frame_sample tmp[YU_LP_RING_CAPACITY];
        size_t n = yu_lp_copy_recent_frames(lp, tmp, cap);
        for (size_t i = 0; i < n; i++) {
            const struct yu_lp_frame_sample *f = &tmp[i];
            struct mpv_node *fm = node_array_add(frames, MPV_FORMAT_NODE_MAP);
            node_map_add_int64(fm, "frame_index", (int64_t)f->frame_index);
            node_map_add_double(fm, "title_pts_ms", f->title_pts_ms);
            if (f->has_audio_clock) {
                node_map_add_double(fm, "playing_audio_pts_ms", f->playing_audio_pts_ms);
                node_map_add_double(fm, "av_delta_ms", f->av_delta_ms);
            } else {
                add_null_field(fm, "playing_audio_pts_ms");
                add_null_field(fm, "av_delta_ms");
            }
            node_map_add_int64(fm, "decode_queue_depth", f->decode_queue_depth);
            node_map_add_int64(fm, "io_wait_us", f->io_wait_us);
            node_map_add_int64(fm, "reconstruct_us", f->reconstruct_us);
            node_map_add_int64(fm, "gpu_fence_us", f->gpu_fence_us);
            node_map_add_int64(fm, "present_us", f->present_us);
            node_map_add_int64(fm, "late_us", f->late_us);
            node_map_add_int64(fm, "segment_index", (int64_t)f->segment_index);
            node_map_add_flag(fm, "post_seek", f->post_seek);
            node_map_add_int64(fm, "audio_epoch", (int64_t)f->audio_epoch);
            node_map_add_flag(fm, "audio_deadline_error", f->audio_deadline_error);
            node_map_add_flag(fm, "dropped", f->dropped);
            node_map_add_flag(fm, "repeated", f->repeated);
            node_map_add_flag(fm, "audio_underrun", f->audio_underrun);
        }
    }
}

static void add_rect_map(struct mpv_node *parent, const char *key, const struct yu_rect *r)
{
    struct mpv_node *m = node_map_add(parent, key, MPV_FORMAT_NODE_MAP);
    node_map_add_int64(m, "x", r->x);
    node_map_add_int64(m, "y", r->y);
    node_map_add_int64(m, "width", r->width);
    node_map_add_int64(m, "height", r->height);
}

void yu_build_overlay_compose_node(struct MPContext *mpctx, struct mpv_node *out)
{
    struct yu_session_ctx *yu = mpctx ? mpctx->yu_session : NULL;
    node_init(out, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(out, "schema", 1);
    node_map_add_string(out, "session_id", yu ? yu->session_id : "");
    if (!yu)
        return;

    const struct yu_overlay_compose_ctx *oc = &yu->overlay_compose;
    node_map_add_int64(out, "timeline_epoch", (int64_t)oc->timeline_epoch);
    node_map_add_int64(out, "output_epoch", (int64_t)yu->output_mgr.output_epoch);
    node_map_add_int64(out, "source_segment", (int64_t)oc->source_segment);
    node_map_add_int64(out, "layer_revision", (int64_t)oc->layer_revision);
    node_map_add_int64(out, "geometry_revision", (int64_t)oc->geometry_revision);
    node_map_add_int64(out, "redraw_seq", (int64_t)oc->redraw_seq);
    node_map_add_int64(out, "pause_redraw_count", (int64_t)oc->pause_redraw_count);
    node_map_add_int64(out, "mode_switch_count", (int64_t)oc->mode_switch_count);
    node_map_add_int64(out, "pg_dedup_dropped_count", (int64_t)oc->pg_dedup_dropped_count);
    node_map_add_int64(out, "post_pack_draw_rejected", (int64_t)oc->post_pack_draw_rejected);
    node_map_add_int64(out, "fel_reconstruct_count", (int64_t)oc->fel_reconstruct_count);
    node_map_add_int64(out, "present_seq",
                       (int64_t)(yu->output_mgr.fence.next_present_seq > 1
                                 ? yu->output_mgr.fence.next_present_seq - 1 : 0));
    node_map_add_int64(out, "last_confirmed_picture_id", (int64_t)oc->last_confirmed_picture_id);
    node_map_add_int64(out, "last_confirmed_media_pts_us", oc->last_confirmed_pts_us);
    node_map_add_flag(out, "l5_full_canvas_active", oc->l5_full_canvas_active);
    node_map_add_flag(out, "l5_refresh_flag", oc->l5_refresh_flag);
    node_map_add_flag(out, "bdj_carries_pg", oc->bdj_carries_pg);
    node_map_add_flag(out, "byte_exact_no_overlay", oc->byte_exact_no_overlay);
    node_map_add_flag(out, "last_carrier_unpack_ok", oc->last_carrier_unpack_ok);
    node_map_add_flag(out, "post_pack_draw_forbidden", true);
    node_map_add_flag(out, "disc_inherits_ui_ref_white", false);
    node_map_add_flag(out, "ordinary_fallback_active", oc->ordinary_fallback_active);
    if (oc->overlay_fallback_reason[0])
        node_map_add_string(out, "overlay_fallback_reason", oc->overlay_fallback_reason);
    else
        add_null_field(out, "overlay_fallback_reason");
    node_map_add_flag(out, "subtitles_preserved", oc->subtitles_preserved);
    node_map_add_flag(out, "controls_preserved", oc->controls_preserved);
    node_map_add_flag(out, "user_prefs_preserved", oc->user_prefs_preserved);

    struct mpv_node *caps = node_map_add(out, "resource_caps", MPV_FORMAT_NODE_MAP);
    node_map_add_int64(caps, "max_pending_commits", YU_OVERLAY_MAX_PENDING_COMMITS);
    node_map_add_int64(caps, "max_source_cache", YU_OVERLAY_MAX_SOURCE_CACHE);
    node_map_add_int64(caps, "max_pending_snapshots", YU_OVERLAY_MAX_PENDING_SNAPSHOTS);
    node_map_add_int64(caps, "pending_commits", oc->has_pending_commit ? 1 : 0);
    node_map_add_int64(caps, "source_cache_count", oc->source_cache.valid ? 1 : 0);
    node_map_add_int64(caps, "pending_snapshots", oc->has_pending_snapshot ? 1 : 0);

    struct mpv_node *geoms = node_map_add(out, "geometries", MPV_FORMAT_NODE_MAP);
    add_rect_map(geoms, "source_crop", &oc->geometries.source_crop);
    add_rect_map(geoms, "disc_coords", &oc->geometries.disc_coords);
    add_rect_map(geoms, "subtitle_safe_rect", &oc->geometries.subtitle_safe_rect);
    add_rect_map(geoms, "output_viewport", &oc->geometries.output_viewport);

    struct mpv_node *l5m = node_map_add(out, "active_l5_margins", MPV_FORMAT_NODE_ARRAY);
    for (int i = 0; i < 4; i++)
        node_array_add(l5m, MPV_FORMAT_INT64)->u.int64 = oc->active_l5_margins[i];

    struct mpv_node *sl5 = node_map_add(out, "source_l5_margins", MPV_FORMAT_NODE_ARRAY);
    for (int i = 0; i < 4; i++)
        node_array_add(sl5, MPV_FORMAT_INT64)->u.int64 = oc->source_l5_margins[i];

    struct mpv_node *layers = node_map_add(out, "layers", MPV_FORMAT_NODE_ARRAY);
    bool any_vis = false;
    bool popup_act = false;
    for (int i = 0; i < YU_LAYER_COUNT; i++) {
        const struct yu_layer_desc *ld = &oc->live_layers[i];
        bool effective_vis = ld->visible;
        if (i == YU_LAYER_SUBTITLE_PGS && oc->bdj_carries_pg)
            effective_vis = false;
        if (i > 0 && effective_vis)
            any_vis = true;
        if ((i == YU_LAYER_DISC_HDMV_IG || i == YU_LAYER_DISC_BDJ_ARGB) && effective_vis)
            popup_act = true;
        struct mpv_node *lm = node_array_add(layers, MPV_FORMAT_NODE_MAP);
        node_map_add_int64(lm, "z_order", i);
        node_map_add_string(lm, "kind", yu_layer_kind_name((enum yu_layer_kind)i));
        node_map_add_flag(lm, "visible", effective_vis);
        node_map_add_string(lm, "alpha_mode",
                            ld->alpha_mode == YU_ALPHA_STRAIGHT ? "straight" : "premultiplied");
        node_map_add_double(lm, "ref_white_nits", ld->ref_white_nits);
        node_map_add_flag(lm, "inherits_ui_ref_white", ld->inherits_ui_ref_white);
        add_rect_map(lm, "rect", &ld->rect);
    }
    node_map_add_flag(out, "overlay_visible", any_vis);
    node_map_add_flag(out, "popup_active", popup_act);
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
    yu_build_video_state_node(mpctx, &video);
    talloc_steal(out->u.list, video.u.list);
    *node_map_add(out, "yu-video-state", MPV_FORMAT_NONE) = video;

    struct mpv_node output = {0};
    yu_build_output_state_node(mpctx, &output);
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
    return prop_readonly_node(ctx, action, arg, yu_build_video_state_node);
}

int yu_property_output_state(void *ctx, struct m_property *prop, int action, void *arg)
{
    return prop_readonly_node(ctx, action, arg, yu_build_output_state_node);
}
