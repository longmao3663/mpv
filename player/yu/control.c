/*
 * This file is part of mpv (YU Player Core P1 worker extensions).
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "common/common.h"
#include "misc/json.h"
#include "misc/node.h"
#include "options/m_config_frontend.h"
#include "options/options.h"
#include "player/core.h"
#include "player/yu/ui/bridge.h"
#include "player/yu/yu_worker.h"
#include "stream/stream.h"
#include "stream/bluray_state.h"

static int64_t current_worker_pid(void)
{
#ifdef _WIN32
    return (int64_t)_getpid();
#else
    return (int64_t)getpid();
#endif
}

static const char *const kSupportedCaps[] = {
    "session_state_v1",
    "json_ipc_whitelist_v1",
    "pid_auth_v1",
    "guardian_mock_v1",
    "native_ui_4k_v1",
    "disc_nav_v1",
    "dv_video_state_v1",
    "cinema_audio_v1",
    "display_output_v1",
    "longplay_telemetry_v1",
    "overlay_compose_v1",
    NULL
};

static bool is_cap_supported(const char *cap)
{
    if (!cap)
        return false;
    for (int i = 0; kSupportedCaps[i]; i++) {
        if (strcmp(kSupportedCaps[i], cap) == 0)
            return true;
    }
    return false;
}

static bool key_in_list(const char *key, const char *const *allowed)
{
    for (int i = 0; allowed[i]; i++) {
        if (strcmp(key, allowed[i]) == 0)
            return true;
    }
    return false;
}

static bool validate_payload_keys(const struct mpv_node *payload,
                                  const char *const *allowed,
                                  char *bad_key, size_t bad_key_sz)
{
    if (!payload || payload->format == MPV_FORMAT_NONE)
        return true;
    if (payload->format != MPV_FORMAT_NODE_MAP || !payload->u.list)
        return false;
    for (int i = 0; i < payload->u.list->num; i++) {
        const char *k = payload->u.list->keys[i];
        if (!k || !key_in_list(k, allowed)) {
            if (bad_key && bad_key_sz > 0)
                snprintf(bad_key, bad_key_sz, "%s", k ? k : "");
            return false;
        }
    }
    return true;
}

static void clone_node(void *ta_ctx, struct mpv_node *dst, const struct mpv_node *src)
{
    if (!src || src->format == MPV_FORMAT_NONE) {
        dst->format = MPV_FORMAT_NONE;
        return;
    }
    switch (src->format) {
    case MPV_FORMAT_STRING:
        dst->format = MPV_FORMAT_STRING;
        dst->u.string = talloc_strdup(ta_ctx, src->u.string ? src->u.string : "");
        break;
    case MPV_FORMAT_FLAG:
    case MPV_FORMAT_INT64:
    case MPV_FORMAT_DOUBLE:
        *dst = *src;
        break;
    case MPV_FORMAT_NODE_ARRAY: {
        dst->format = MPV_FORMAT_NODE_ARRAY;
        struct mpv_node_list *list = talloc_zero(ta_ctx, struct mpv_node_list);
        if (src->u.list && src->u.list->num > 0) {
            list->num = src->u.list->num;
            list->values = talloc_array(list, struct mpv_node, list->num);
            for (int i = 0; i < list->num; i++)
                clone_node(list, &list->values[i], &src->u.list->values[i]);
        }
        dst->u.list = list;
        break;
    }
    case MPV_FORMAT_NODE_MAP: {
        dst->format = MPV_FORMAT_NODE_MAP;
        struct mpv_node_list *list = talloc_zero(ta_ctx, struct mpv_node_list);
        if (src->u.list && src->u.list->num > 0) {
            list->num = src->u.list->num;
            list->keys = talloc_array(list, char *, list->num);
            list->values = talloc_array(list, struct mpv_node, list->num);
            for (int i = 0; i < list->num; i++) {
                list->keys[i] = talloc_strdup(list, src->u.list->keys[i] ? src->u.list->keys[i] : "");
                clone_node(list, &list->values[i], &src->u.list->values[i]);
            }
        }
        dst->u.list = list;
        break;
    }
    default:
        dst->format = MPV_FORMAT_NONE;
        break;
    }
}

static void init_envelope(struct mpv_node *out,
                          bool ok,
                          const char *status,
                          const char *code,
                          const char *message,
                          const char *session_id,
                          const char *operation_id,
                          uint64_t timeline_epoch,
                          uint64_t output_epoch,
                          uint64_t revision,
                          bool deduplicated,
                          const struct mpv_node *result_opt)
{
    node_init(out, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_flag(out, "ok", ok);
    node_map_add_string(out, "status", status ? status : (ok ? "completed" : "rejected"));
    node_map_add_string(out, "code", code ? code : (ok ? "OK" : "ERR_INTERNAL"));
    node_map_add_string(out, "message", message ? message : "");
    node_map_add_string(out, "session_id", session_id ? session_id : "");
    node_map_add_string(out, "operation_id", operation_id ? operation_id : "");
    node_map_add_int64(out, "timeline_epoch", (int64_t)timeline_epoch);
    node_map_add_int64(out, "output_epoch", (int64_t)output_epoch);
    node_map_add_int64(out, "revision", (int64_t)revision);
    node_map_add_flag(out, "deduplicated", deduplicated);

    if (result_opt && result_opt->format != MPV_FORMAT_NONE) {
        struct mpv_node *dst = node_map_add(out, "result", MPV_FORMAT_NONE);
        clone_node(out->u.list, dst, result_opt);
    } else {
        node_map_add(out, "result", MPV_FORMAT_NODE_MAP);
    }
}

static void add_str_list(struct mpv_node *parent_map, const char *key,
                         const char *const *items)
{
    struct mpv_node *arr = node_map_add(parent_map, key, MPV_FORMAT_NODE_ARRAY);
    for (int i = 0; items[i]; i++) {
        struct mpv_node *el = node_array_add(arr, MPV_FORMAT_NONE);
        el->format = MPV_FORMAT_STRING;
        el->u.string = talloc_strdup(arr->u.list, items[i]);
    }
}

static void fill_caps_array(struct mpv_node *parent_map, const char *key)
{
    add_str_list(parent_map, key, kSupportedCaps);
}

static bool get_int_field(const struct mpv_node *map, const char *key, int64_t *out)
{
    if (!map || map->format != MPV_FORMAT_NODE_MAP || !key || !out)
        return false;
    struct mpv_node *n = node_map_get((struct mpv_node *)map, key);
    if (!n || n->format != MPV_FORMAT_INT64)
        return false;
    *out = n->u.int64;
    return true;
}

static bool get_double_field(const struct mpv_node *map, const char *key, double *out)
{
    if (!map || map->format != MPV_FORMAT_NODE_MAP || !key || !out)
        return false;
    struct mpv_node *n = node_map_get((struct mpv_node *)map, key);
    if (!n)
        return false;
    if (n->format == MPV_FORMAT_DOUBLE) {
        *out = n->u.double_;
        return true;
    }
    if (n->format == MPV_FORMAT_INT64) {
        *out = (double)n->u.int64;
        return true;
    }
    return false;
}

static bool get_bool_field(const struct mpv_node *map, const char *key, bool *out)
{
    if (!map || map->format != MPV_FORMAT_NODE_MAP || !key || !out)
        return false;
    struct mpv_node *n = node_map_get((struct mpv_node *)map, key);
    if (!n || n->format != MPV_FORMAT_FLAG)
        return false;
    *out = n->u.flag;
    return true;
}

static const char *get_str_field(const struct mpv_node *map, const char *key)
{
    if (!map || map->format != MPV_FORMAT_NODE_MAP || !key)
        return NULL;
    struct mpv_node *n = node_map_get((struct mpv_node *)map, key);
    if (!n || n->format != MPV_FORMAT_STRING)
        return NULL;
    return n->u.string;
}

static void parse_json_to_node(void *ta_ctx, const char *json_str, struct mpv_node *out)
{
    if (!json_str || !json_str[0]) {
        node_init(out, MPV_FORMAT_NODE_MAP, NULL);
        if (out->u.list)
            talloc_steal(ta_ctx, out->u.list);
        return;
    }
    char *copy = talloc_strdup(ta_ctx, json_str);
    char *p = copy;
    if (json_parse(ta_ctx, out, &p, MAX_JSON_DEPTH) < 0) {
        node_init(out, MPV_FORMAT_NODE_MAP, NULL);
        if (out->u.list)
            talloc_steal(ta_ctx, out->u.list);
    }
}

static void record_and_reply(struct yu_session_ctx *yu,
                             struct mpv_node *out_result,
                             const char *session_id,
                             const char *operation_id,
                             const char *digest_hex,
                             bool ok,
                             const char *status,
                             const char *code,
                             const char *message,
                             const struct mpv_node *result_opt,
                             bool cache_idempotency)
{
    if (cache_idempotency) {
        yu_idempotency_record(yu, session_id, operation_id, digest_hex,
                              status, code, message,
                              yu->timeline_epoch, yu->output_epoch, yu->revision,
                              result_opt);
    } else {
        snprintf(yu->last_op_id, sizeof(yu->last_op_id), "%s", operation_id ? operation_id : "");
        snprintf(yu->last_op_status, sizeof(yu->last_op_status), "%s", status ? status : "");
        snprintf(yu->last_op_code, sizeof(yu->last_op_code), "%s", code ? code : "");
    }
    init_envelope(out_result, ok, status, code, message,
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision,
                  false, result_opt);
}

static int handle_handshake(struct MPContext *mpctx,
                            const char *session_id,
                            const char *operation_id,
                            const char *digest,
                            const struct mpv_node *payload,
                            struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    int64_t major_min = 0, major_max = 0, minor = 0;

    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !get_int_field(payload, "protocol_major_min", &major_min) ||
        !get_int_field(payload, "protocol_major_max", &major_max)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "handshake requires protocol_major_min and protocol_major_max",
                         NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    get_int_field(payload, "protocol_minor", &minor);

    if (YU_PROTOCOL_MAJOR < major_min || YU_PROTOCOL_MAJOR > major_max) {
        struct mpv_node res = {0};
        node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
        node_map_add_int64(&res, "supported_major", YU_PROTOCOL_MAJOR);
        node_map_add_int64(&res, "supported_minor", YU_PROTOCOL_MINOR);
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "supported protocol major is %d, requested range [%" PRId64 ", %" PRId64 "]",
                 YU_PROTOCOL_MAJOR, major_min, major_max);
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_PROTOCOL_INCOMPATIBLE", msg, &res, true);
        talloc_free(res.u.list);
        return MPV_ERROR_SUCCESS;
    }

    struct mpv_node *req_caps = node_map_get((struct mpv_node *)payload, "required_capabilities");
    if (req_caps && req_caps->format == MPV_FORMAT_NODE_ARRAY && req_caps->u.list) {
        for (int i = 0; i < req_caps->u.list->num; i++) {
            struct mpv_node *c = &req_caps->u.list->values[i];
            if (c->format != MPV_FORMAT_STRING || !is_cap_supported(c->u.string)) {
                struct mpv_node res = {0};
                node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
                node_map_add_string(&res, "missing_capability",
                                    c->format == MPV_FORMAT_STRING ? c->u.string : "<invalid>");
                fill_caps_array(&res, "supported_capabilities");
                record_and_reply(yu, out_result, session_id, operation_id, digest,
                                 false, "rejected", "ERR_PROTOCOL_INCOMPATIBLE",
                                 "missing required capability", &res, true);
                talloc_free(res.u.list);
                return MPV_ERROR_SUCCESS;
            }
        }
    }

    // REV-037: optional controller instance/build validation before accepting handshake.
    if (payload && payload->format == MPV_FORMAT_NODE_MAP) {
        const char *exp_build = get_str_field(payload, "expected_build_id");
        if (exp_build && exp_build[0] && strcmp(exp_build, YU_WORKER_BUILD_ID) != 0) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_IDENTITY_MISMATCH",
                             "worker_build_id does not match expected_build_id", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        int64_t req_cpid = 0;
        if (get_int_field(payload, "controller_pid", &req_cpid) &&
            req_cpid > 0 && yu->controller_pid > 0 && req_cpid != yu->controller_pid) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_IDENTITY_MISMATCH",
                             "controller_pid does not match worker launch controller", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(&res, "negotiated_major", YU_PROTOCOL_MAJOR);
    node_map_add_int64(&res, "negotiated_minor", YU_PROTOCOL_MINOR);
    node_map_add_string(&res, "worker_build_id", YU_WORKER_BUILD_ID);
    node_map_add_string(&res, "build_id", YU_WORKER_BUILD_ID);
    node_map_add_string(&res, "session_id", yu->session_id);
    node_map_add_int64(&res, "worker_pid", current_worker_pid());
    node_map_add_int64(&res, "controller_pid", yu->controller_pid);
    node_map_add_int64(&res, "worker_start_time_ns", (int64_t)yu->worker_start_time_ns);
    fill_caps_array(&res, "capabilities");

    struct mpv_node *missing_opt = node_map_add(&res, "missing_optional", MPV_FORMAT_NODE_ARRAY);
    struct mpv_node *opt_caps = node_map_get((struct mpv_node *)payload, "optional_capabilities");
    if (opt_caps && opt_caps->format == MPV_FORMAT_NODE_ARRAY && opt_caps->u.list) {
        for (int i = 0; i < opt_caps->u.list->num; i++) {
            struct mpv_node *c = &opt_caps->u.list->values[i];
            if (c->format == MPV_FORMAT_STRING && !is_cap_supported(c->u.string)) {
                struct mpv_node *el = node_array_add(missing_opt, MPV_FORMAT_NONE);
                el->format = MPV_FORMAT_STRING;
                el->u.string = talloc_strdup(missing_opt->u.list, c->u.string);
            }
        }
    }

    yu->handshake_done = true;
    if (!yu->closing && yu->lifecycle == YU_LIFECYCLE_CONNECTING)
        yu->lifecycle = YU_LIFECYCLE_OPENING;
    yu_session_bump_revision(mpctx);

    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_get_snapshot(struct MPContext *mpctx,
                               const char *session_id,
                               const char *operation_id,
                               const struct mpv_node *payload,
                               struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    struct mpv_node res = {0};
    yu_build_four_domain_snapshot_node(mpctx, &res);

    const char *qop = payload && payload->format == MPV_FORMAT_NODE_MAP
        ? get_str_field(payload, "query_operation_id") : NULL;
    if (qop && qop[0]) {
        struct yu_idempotency_entry *rec = yu_idempotency_find(yu, session_id, qop);
        if (rec) {
            struct mpv_node *op_node = node_map_add(&res, "operation_record", MPV_FORMAT_NODE_MAP);
            node_map_add_string(op_node, "operation_id", rec->operation_id);
            node_map_add_string(op_node, "status", rec->status);
            node_map_add_string(op_node, "code", rec->code);
            node_map_add_int64(op_node, "revision", (int64_t)rec->revision);
            node_map_add_int64(op_node, "timeline_epoch", (int64_t)rec->timeline_epoch);
            node_map_add_int64(op_node, "output_epoch", (int64_t)rec->output_epoch);
        } else {
            node_map_add_string(&res, "operation_record", "UNKNOWN");
        }
    }

    init_envelope(out_result, true, "completed", "OK", "",
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision,
                  false, &res);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_set_business_data(struct MPContext *mpctx,
                                    const char *session_id,
                                    const char *operation_id,
                                    const char *digest,
                                    const struct mpv_node *payload,
                                    struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "business_revision", "title", "media_identity", "source_kind",
        "locale", "resume_position_sec", "auto_play", NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        char msg[192];
        snprintf(msg, sizeof(msg), "forbidden or unknown field in set-business-data: %s",
                 bad_key[0] ? bad_key : "<invalid payload>");
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST", msg, NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    const char *sk = get_str_field(payload, "source_kind");
    if (sk && strcmp(sk, "local_file") != 0 &&
        strcmp(sk, "bluray_bdmv") != 0 &&
        strcmp(sk, "bluray_iso") != 0) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid source_kind", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t rev = yu->business_revision;
    if (get_int_field(payload, "business_revision", &rev))
        yu->business_revision = rev;
    const char *title = get_str_field(payload, "title");
    if (title)
        snprintf(yu->title, sizeof(yu->title), "%s", title);
    const char *mid = get_str_field(payload, "media_identity");
    if (mid)
        snprintf(yu->media_identity, sizeof(yu->media_identity), "%s", mid);
    if (sk)
        snprintf(yu->source_kind, sizeof(yu->source_kind), "%s", sk);
    const char *loc = get_str_field(payload, "locale");
    if (loc)
        snprintf(yu->locale, sizeof(yu->locale), "%s", loc);
    get_double_field(payload, "resume_position_sec", &yu->resume_position_sec);
    get_bool_field(payload, "auto_play", &yu->auto_play);

    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(&res, "accepted_business_revision", yu->business_revision);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_set_preferences(struct MPContext *mpctx,
                                  const char *session_id,
                                  const char *operation_id,
                                  const char *digest,
                                  const struct mpv_node *payload,
                                  struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "preference_revision", "auto_match_source_frame_rate", "dv_mode",
        "audio_passthrough", "audio_passthrough_formats",
        "audio_output_device", "decode_mode", NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        char msg[192];
        snprintf(msg, sizeof(msg), "invalid field in set-preferences: %s",
                 bad_key[0] ? bad_key : "<invalid payload>");
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST", msg, NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t new_rev = 0;
    if (!get_int_field(payload, "preference_revision", &new_rev)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "set-preferences requires integer preference_revision", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (new_rev < yu->preference_revision) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "preference_revision %" PRId64 " is older than accepted %" PRId64,
                 new_rev, yu->preference_revision);
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_PREFERENCE_CONFLICT", msg, NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    yu->preference_revision = new_rev;
    bool prev_auto_match = yu->auto_match_source_frame_rate;
    get_bool_field(payload, "auto_match_source_frame_rate", &yu->auto_match_source_frame_rate);
    bool mid_playback = (yu->lifecycle == YU_LIFECYCLE_ACTIVE ||
                         yu->lifecycle == YU_LIFECYCLE_RECONFIGURING);
    if (yu->auto_match_source_frame_rate != prev_auto_match) {
        yu_output_mgr_set_auto_match_pref(&yu->output_mgr,
                                          yu->auto_match_source_frame_rate,
                                          new_rev, mid_playback);
    } else {
        yu->output_mgr.preference_revision = new_rev;
    }
    const char *dv = get_str_field(payload, "dv_mode");
    if (dv)
        snprintf(yu->dv_mode, sizeof(yu->dv_mode), "%s", dv);
    get_bool_field(payload, "audio_passthrough", &yu->audio_passthrough);
    yu->audio_intent.passthrough_enabled = yu->audio_passthrough;
    struct mpv_node *fmts = node_map_get((struct mpv_node *)payload, "audio_passthrough_formats");
    if (fmts && fmts->format == MPV_FORMAT_NODE_ARRAY && fmts->u.list) {
        uint32_t mask = 0;
        for (int i = 0; i < fmts->u.list->num; i++) {
            struct mpv_node *el = &fmts->u.list->values[i];
            if (el->format == MPV_FORMAT_STRING)
                mask |= yu_audio_format_bit(el->u.string);
        }
        yu->audio_intent.allowed_formats_mask = mask;
    }
    const char *dev = get_str_field(payload, "audio_output_device");
    if (dev) {
        snprintf(yu->audio_output_device, sizeof(yu->audio_output_device), "%s", dev);
        snprintf(yu->audio_intent.device_preference,
                 sizeof(yu->audio_intent.device_preference), "%s", dev);
    }
    const char *dm = get_str_field(payload, "decode_mode");
    if (dm)
        snprintf(yu->decode_mode, sizeof(yu->decode_mode), "%s", dm);

    yu_session_refresh_video_route(mpctx);
    yu_session_refresh_audio_state(mpctx, mpctx->opts ? mpctx->opts->pause : false);
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(&res, "accepted_preference_revision", yu->preference_revision);
    node_map_add(&res, "deferred_fields", MPV_FORMAT_NODE_ARRAY);

    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_set_output_intent(struct MPContext *mpctx,
                                    const char *session_id,
                                    const char *operation_id,
                                    const char *digest,
                                    const struct mpv_node *payload,
                                    struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "intent_revision", "fullscreen", "tv_led_preferred",
        "viewport_width_px", "viewport_height_px",
        "geometry_revision", "dpi_scale", NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid field in set-output-intent", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t irev = yu->intent_revision;
    if (get_int_field(payload, "intent_revision", &irev))
        yu->intent_revision = irev;
    get_bool_field(payload, "fullscreen", &yu->fullscreen_intent);
    get_bool_field(payload, "tv_led_preferred", &yu->tv_led_preferred);
    get_int_field(payload, "viewport_width_px", &yu->viewport_width_px);
    get_int_field(payload, "viewport_height_px", &yu->viewport_height_px);
    get_int_field(payload, "geometry_revision", &yu->geometry_revision);
    get_double_field(payload, "dpi_scale", &yu->dpi_scale);
    if (yu->geometry_revision > 0)
        yu->output_mgr.geometry_revision = (uint64_t)yu->geometry_revision;
    yu->output_mgr.tv_led_preferred = yu->tv_led_preferred;

    // Q16: tv_led_preferred never overwrites ordinary dv_mode.
    yu_session_refresh_video_route(mpctx);
    // P1/P4CD: intent only — never changes physical display directly.
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(&res, "accepted_intent_revision", yu->intent_revision);
    node_map_add_flag(&res, "physical_mode_changed", false);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "accepted", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_ack_action(struct MPContext *mpctx,
                             const char *session_id,
                             const char *operation_id,
                             const char *digest,
                             const struct mpv_node *payload,
                             struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "action_id", "outcome", "error_code", "preference_revision", NULL
    };
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, NULL, 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid payload in ack-action", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    const char *action_id = get_str_field(payload, "action_id");
    const char *outcome = get_str_field(payload, "outcome");
    const char *err_code = get_str_field(payload, "error_code");
    if (!action_id || !action_id[0] || !outcome ||
        (strcmp(outcome, "completed") != 0 &&
         strcmp(outcome, "rejected") != 0 &&
         strcmp(outcome, "canceled") != 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "ack-action requires valid action_id and outcome", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    struct yu_pending_action *found = NULL;
    for (int i = 0; i < yu->num_pending_actions; i++) {
        if (strcmp(yu->pending_actions[i].action_id, action_id) == 0) {
            found = &yu->pending_actions[i];
            break;
        }
    }
    if (!found) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_ACTION_NOT_FOUND",
                         "pending action_id not found", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    if (found->acked) {
        if (strcmp(found->outcome, outcome) == 0 &&
            strcmp(found->error_code, err_code ? err_code : "OK") == 0) {
            struct mpv_node res = {0};
            node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
            node_map_add_string(&res, "action_id", action_id);
            node_map_add_string(&res, "outcome", found->outcome);
            init_envelope(out_result, true, "completed", "OK", "idempotent replay",
                          session_id, operation_id,
                          yu->timeline_epoch, yu->output_epoch, yu->revision,
                          true, &res);
            talloc_free(res.u.list);
            return MPV_ERROR_SUCCESS;
        }
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_IDEMPOTENCY_CONFLICT",
                         "action_id already acked with different outcome", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    found->acked = true;
    snprintf(found->outcome, sizeof(found->outcome), "%s", outcome);
    snprintf(found->error_code, sizeof(found->error_code), "%s", err_code ? err_code : "OK");
    get_int_field(payload, "preference_revision", &found->preference_revision);

    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_string(&res, "action_id", action_id);
    node_map_add_string(&res, "outcome", found->outcome);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_begin_close(struct MPContext *mpctx,
                              const char *session_id,
                              const char *operation_id,
                              const char *digest,
                              const struct mpv_node *payload,
                              struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    const char *reason = payload && payload->format == MPV_FORMAT_NODE_MAP
        ? get_str_field(payload, "reason") : NULL;
    if (!reason ||
        (strcmp(reason, "user_back") != 0 &&
         strcmp(reason, "replace_media") != 0 &&
         strcmp(reason, "app_exit") != 0 &&
         strcmp(reason, "error") != 0 &&
         strcmp(reason, "ipc_timeout") != 0 &&
         strcmp(reason, "cancel") != 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid begin-close reason", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    double pos = get_playback_time(mpctx);
    if (pos != MP_NOPTS_VALUE && pos >= 0)
        yu->last_confirmed_position_sec = pos;

    yu->closing = true;
    yu->lifecycle = YU_LIFECYCLE_CLOSING;
    snprintf(yu->close_reason, sizeof(yu->close_reason), "%s", reason);
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_string(&res, "lifecycle", yu_lifecycle_name(yu->lifecycle));
    node_map_add_double(&res, "last_confirmed_position_sec", yu->last_confirmed_position_sec);
    node_map_add_string(&res, "recovery_phase", yu->recovery_phase);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static uint32_t parse_input_source(const char *s)
{
    if (!s) return YU_UI_INPUT_KEYBOARD;
    if (strcmp(s, "mouse") == 0) return YU_UI_INPUT_MOUSE;
    if (strcmp(s, "wheel") == 0) return YU_UI_INPUT_WHEEL;
    if (strcmp(s, "remote") == 0) return YU_UI_INPUT_REMOTE;
    if (strcmp(s, "media_key") == 0) return YU_UI_INPUT_MEDIA_KEY;
    if (strcmp(s, "uia") == 0) return YU_UI_INPUT_UIA;
    if (strcmp(s, "system") == 0) return YU_UI_INPUT_SYSTEM;
    return YU_UI_INPUT_KEYBOARD;
}

static uint32_t parse_input_kind(const char *s)
{
    if (!s) return YU_UI_EV_KEY_DOWN;
    if (strcmp(s, "key_up") == 0) return YU_UI_EV_KEY_UP;
    if (strcmp(s, "pointer_move") == 0) return YU_UI_EV_POINTER_MOVE;
    if (strcmp(s, "pointer_down") == 0) return YU_UI_EV_POINTER_DOWN;
    if (strcmp(s, "pointer_up") == 0) return YU_UI_EV_POINTER_UP;
    if (strcmp(s, "wheel") == 0) return YU_UI_EV_WHEEL;
    if (strcmp(s, "focus_lost") == 0) return YU_UI_EV_FOCUS_LOST;
    if (strcmp(s, "monitor_changed") == 0) return YU_UI_EV_MONITOR_CHANGED;
    if (strcmp(s, "disconnect") == 0) return YU_UI_EV_DISCONNECT;
    if (strcmp(s, "cancel_capture") == 0) return YU_UI_EV_CANCEL_CAPTURE;
    if (strcmp(s, "emergency_exit") == 0) return YU_UI_EV_EMERGENCY_EXIT;
    if (strcmp(s, "return_disc_focus") == 0) return YU_UI_EV_RETURN_DISC_FOCUS;
    if (strcmp(s, "show_controls") == 0) return YU_UI_EV_SHOW_CONTROLS;
    if (strcmp(s, "invoke_control") == 0) return YU_UI_EV_INVOKE_CONTROL;
    if (strcmp(s, "set_reader_focus") == 0) return YU_UI_EV_SET_READER_FOCUS;
    return YU_UI_EV_KEY_DOWN;
}

static uint32_t parse_key_code(const char *s)
{
    if (!s) return YU_UI_KEY_NONE;
    if (strcmp(s, "enter") == 0) return YU_UI_KEY_ENTER;
    if (strcmp(s, "space") == 0) return YU_UI_KEY_SPACE;
    if (strcmp(s, "escape") == 0) return YU_UI_KEY_ESCAPE;
    if (strcmp(s, "left") == 0) return YU_UI_KEY_LEFT;
    if (strcmp(s, "right") == 0) return YU_UI_KEY_RIGHT;
    if (strcmp(s, "up") == 0) return YU_UI_KEY_UP;
    if (strcmp(s, "down") == 0) return YU_UI_KEY_DOWN;
    if (strcmp(s, "menu") == 0) return YU_UI_KEY_MENU;
    if (strcmp(s, "popup") == 0) return YU_UI_KEY_POPUP;
    if (strcmp(s, "back") == 0) return YU_UI_KEY_BACK;
    if (strcmp(s, "play_pause") == 0) return YU_UI_KEY_PLAY_PAUSE;
    if (strcmp(s, "seek_back") == 0) return YU_UI_KEY_SEEK_BACK;
    if (strcmp(s, "seek_fwd") == 0) return YU_UI_KEY_SEEK_FWD;
    if (strcmp(s, "volume_up") == 0) return YU_UI_KEY_VOLUME_UP;
    if (strcmp(s, "volume_down") == 0) return YU_UI_KEY_VOLUME_DOWN;
    if (strcmp(s, "mute") == 0) return YU_UI_KEY_MUTE;
    if (strcmp(s, "fullscreen") == 0) return YU_UI_KEY_FULLSCREEN;
    if (strcmp(s, "color_red") == 0) return YU_UI_KEY_COLOR_RED;
    if (strcmp(s, "color_green") == 0) return YU_UI_KEY_COLOR_GREEN;
    if (strcmp(s, "color_yellow") == 0) return YU_UI_KEY_COLOR_YELLOW;
    if (strcmp(s, "color_blue") == 0) return YU_UI_KEY_COLOR_BLUE;
    if (strcmp(s, "controls") == 0) return YU_UI_KEY_CONTROLS;
    return YU_UI_KEY_NONE;
}

static const char *disposition_name(uint32_t d)
{
    switch (d) {
    case YU_UI_DISP_CONTROL_ACTION: return "control_action";
    case YU_UI_DISP_DISC_HANDOFF:   return "disc_handoff";
    case YU_UI_DISP_SHORTCUT:       return "shortcut";
    case YU_UI_DISP_MODAL:          return "modal";
    case YU_UI_DISP_EMERGENCY:      return "emergency";
    case YU_UI_DISP_DROPPED_STALE:  return "dropped_stale";
    case YU_UI_DISP_DROPPED_DUP:    return "dropped_dup";
    case YU_UI_DISP_CANCELED:       return "canceled";
    default:                        return "ignored";
    }
}

static const char *focus_owner_name(uint32_t o)
{
    switch (o) {
    case YU_UI_FOCUS_CONTROLS: return "controls";
    case YU_UI_FOCUS_DISC:     return "disc";
    case YU_UI_FOCUS_MODAL:    return "modal";
    default:                   return "none";
    }
}

static int handle_set_viewport(struct MPContext *mpctx,
                               const char *session_id,
                               const char *operation_id,
                               const char *digest,
                               const struct mpv_node *payload,
                               struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    if (!yu->ui) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_CAPABILITY_UNAVAILABLE",
                         "native_ui_4k_v1 is not initialized", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    // REV-049: strict payload schema, type, bounds, monotonic geometry_revision,
    // and atomic commit (never mutate yu->viewport_* on rejection or failure).
    static const char *const kAllowed[] = {
        "width_px", "height_px", "geometry_revision", "output_epoch",
        "dpi_scale", "text_scale", "fullscreen", "reduce_motion",
        "high_contrast", "video_rect", NULL
    };
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, NULL, 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "set-viewport requires valid payload map", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t w = -1, h = -1;
    if (!get_int_field(payload, "width_px", &w) ||
        !get_int_field(payload, "height_px", &h) ||
        w < 0 || h < 0 || w > 16384 || h > 16384) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "set-viewport requires integer width_px/height_px in [0, 16384]", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t grev = yu->geometry_revision + 1;
    if (node_map_get((struct mpv_node *)payload, "geometry_revision")) {
        if (!get_int_field(payload, "geometry_revision", &grev) || grev <= 0) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "geometry_revision must be a positive integer", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        if (grev <= yu->geometry_revision) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_STALE_GEOMETRY",
                             "geometry_revision must be strictly monotonic", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    int64_t oep = (int64_t)yu->output_epoch;
    if (node_map_get((struct mpv_node *)payload, "output_epoch")) {
        if (!get_int_field(payload, "output_epoch", &oep) || oep < 0) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "output_epoch must be a non-negative integer", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    double dpi = yu->dpi_scale > 0.0 ? yu->dpi_scale : 1.0;
    if (node_map_get((struct mpv_node *)payload, "dpi_scale")) {
        if (!get_double_field(payload, "dpi_scale", &dpi) || !isfinite(dpi) || dpi <= 0.0 || dpi > 8.0) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "dpi_scale must be finite in (0, 8]", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    double tscale = 1.0;
    if (node_map_get((struct mpv_node *)payload, "text_scale")) {
        if (!get_double_field(payload, "text_scale", &tscale) || !isfinite(tscale) || tscale < 0.5 || tscale > 4.0) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "text_scale must be finite in [0.5, 4]", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    bool fs = yu->fullscreen_intent, rm = false, hc = false;
    if (node_map_get((struct mpv_node *)payload, "fullscreen") &&
        !get_bool_field(payload, "fullscreen", &fs)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "fullscreen must be boolean", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (node_map_get((struct mpv_node *)payload, "reduce_motion") &&
        !get_bool_field(payload, "reduce_motion", &rm)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "reduce_motion must be boolean", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (node_map_get((struct mpv_node *)payload, "high_contrast") &&
        !get_bool_field(payload, "high_contrast", &hc)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "high_contrast must be boolean", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    yu_ui_viewport_t vp = {0};
    vp.struct_size = sizeof(vp);
    vp.abi_version = YU_UI_ABI_VERSION;
    vp.width_px = (int32_t)w;
    vp.height_px = (int32_t)h;
    vp.geometry_revision = (uint64_t)grev;
    vp.output_epoch = (uint64_t)oep;
    vp.dpi_scale = dpi;
    vp.text_scale = (float)tscale;
    vp.fullscreen = fs ? 1 : 0;
    vp.reduce_motion = rm ? 1 : 0;
    vp.high_contrast = hc ? 1 : 0;
    vp.video_rect_px.w = (int32_t)w;
    vp.video_rect_px.h = (int32_t)h;

    struct mpv_node *vr = node_map_get((struct mpv_node *)payload, "video_rect");
    if (vr) {
        if (vr->format != MPV_FORMAT_NODE_MAP) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "video_rect must be an object", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        int64_t vx = 0, vy = 0, vw = w, vh = h;
        if ((node_map_get(vr, "x") && !get_int_field(vr, "x", &vx)) ||
            (node_map_get(vr, "y") && !get_int_field(vr, "y", &vy)) ||
            (node_map_get(vr, "w") && !get_int_field(vr, "w", &vw)) ||
            (node_map_get(vr, "h") && !get_int_field(vr, "h", &vh)) ||
            vw < 0 || vh < 0 || vw > 16384 || vh > 16384 ||
            vx < -16384 || vx > 16384 || vy < -16384 || vy > 16384) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "video_rect coordinates out of bounds or invalid type", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        vp.video_rect_px.x = (int32_t)vx;
        vp.video_rect_px.y = (int32_t)vy;
        vp.video_rect_px.w = (int32_t)vw;
        vp.video_rect_px.h = (int32_t)vh;
    }

    // Atomic commit: apply to UI engine FIRST; only commit session state on success.
    yu_ui_status_t st = yu_ui_set_viewport(yu->ui, &vp);
    if (st != YU_UI_OK) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INTERNAL",
                         "yu_ui_set_viewport failed", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    yu->viewport_width_px = w;
    yu->viewport_height_px = h;
    yu->geometry_revision = (int64_t)vp.geometry_revision;
    yu->dpi_scale = vp.dpi_scale;
    yu->fullscreen_intent = fs;
    yu_ui_mpv_sync_osd(mpctx);
    yu_ui_stats_t stats = {0};
    yu_ui_get_stats(yu->ui, &stats);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_flag(&res, "accepted", true);
    node_map_add_int64(&res, "geometry_revision", (int64_t)stats.geometry_revision);
    node_map_add_int64(&res, "canvas_w", stats.canvas_w);
    node_map_add_int64(&res, "canvas_h", stats.canvas_h);
    node_map_add_double(&res, "scale", stats.scale);
    node_map_add_flag(&res, "suspended", stats.suspended_zero_size != 0);
    node_map_add_int64(&res, "layer_revision", (int64_t)stats.layer_revision);
    yu_session_bump_revision(mpctx);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_push_input(struct MPContext *mpctx,
                             const char *session_id,
                             const char *operation_id,
                             const char *digest,
                             const struct mpv_node *payload,
                             struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    if (!yu->ui) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_CAPABILITY_UNAVAILABLE",
                         "native_ui_4k_v1 is not initialized", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    // REV-049: validate push-input payload existence & field types before dispatch.
    const char *ev_kind_str = get_str_field(payload, "event_kind");
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP || !ev_kind_str || !ev_kind_str[0]) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "push-input requires payload map with string event_kind", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if ((node_map_get((struct mpv_node *)payload, "repeat") &&
         node_map_get((struct mpv_node *)payload, "repeat")->format != MPV_FORMAT_FLAG) ||
        (node_map_get((struct mpv_node *)payload, "geometry_revision") &&
         node_map_get((struct mpv_node *)payload, "geometry_revision")->format != MPV_FORMAT_INT64) ||
        (node_map_get((struct mpv_node *)payload, "sequence") &&
         node_map_get((struct mpv_node *)payload, "sequence")->format != MPV_FORMAT_INT64)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "push-input field type mismatch", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    yu_ui_input_event_t ev = {0};
    ev.struct_size = sizeof(ev);
    ev.abi_version = YU_UI_ABI_VERSION;
    ev.source = parse_input_source(get_str_field(payload, "source"));
    ev.kind = parse_input_kind(ev_kind_str);
    ev.key_code = parse_key_code(get_str_field(payload, "key_code"));

    bool rep = false;
    get_bool_field(payload, "repeat", &rep);
    ev.repeat = rep ? 1 : 0;

    int64_t seq = 0, grev = 0, tlep = 0, mono = 0;
    get_int_field(payload, "sequence", &seq);
    get_int_field(payload, "geometry_revision", &grev);
    get_int_field(payload, "timeline_epoch", &tlep);
    get_int_field(payload, "monotonic_us", &mono);
    ev.sequence = seq > 0 ? (uint64_t)seq : 0;
    ev.geometry_revision = grev > 0 ? (uint64_t)grev : 0;
    ev.timeline_epoch = tlep >= 0 ? (uint64_t)tlep : 0;
    ev.monotonic_us = mono > 0 ? (uint64_t)mono : yu_monotonic_us();

    get_double_field(payload, "x_px", &ev.x_px);
    get_double_field(payload, "y_px", &ev.y_px);
    get_double_field(payload, "wheel_delta", &ev.wheel_delta);

    const char *dev = get_str_field(payload, "device_id");
    const char *cid = get_str_field(payload, "control_id");
    if (dev) snprintf(ev.device_id, sizeof(ev.device_id), "%s", dev);
    if (cid) snprintf(ev.control_id, sizeof(ev.control_id), "%s", cid);

    yu_ui_input_result_t ires = {0};
    yu_ui_status_t st = yu_ui_push_input(yu->ui, &ev, &ires);
    if (st != YU_UI_OK) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INTERNAL",
                         "yu_ui_push_input failed", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    // REV-006: drain queued core actions (play/pause, seek, mute, volume, track, discnav)
    // immediately under dispatch lock so execution status and player state reflect reality.
    uint64_t exec_before = yu->ui_actions_executed;
    uint64_t fail_before = yu->ui_actions_failed;
    yu_ui_mpv_drain_actions(mpctx);
    bool any_exec = yu->ui_actions_executed > exec_before;
    bool any_fail = yu->ui_actions_failed > fail_before;
    yu_ui_mpv_sync_osd(mpctx);

    // P3: mirror focus owner transitions (disc <-> controls <-> modal) into yu-disc-state.
    snprintf(yu->disc_focus_owner, sizeof(yu->disc_focus_owner), "%s",
             focus_owner_name(ires.focus_owner));

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_flag(&res, "consumed", ires.consumed != 0);
    node_map_add_flag(&res, "controls_visible", ires.controls_visible != 0);
    node_map_add_flag(&res, "auto_hide_paused", ires.auto_hide_paused != 0);
    node_map_add_string(&res, "disposition", disposition_name(ires.disposition));
    node_map_add_int64(&res, "action_kind", (int64_t)ires.action_kind);
    node_map_add_flag(&res, "action_executed", any_exec);
    node_map_add_string(&res, "action_status",
                        any_fail ? "failed" : (any_exec ? "executed" : "none"));
    node_map_add_int64(&res, "executed_action_count", (int64_t)yu->ui_actions_executed);
    node_map_add_int64(&res, "failed_action_count", (int64_t)yu->ui_actions_failed);
    node_map_add_string(&res, "last_executed_action", yu->ui_last_executed_action);
    node_map_add_string(&res, "focus_id", ires.focus_id);
    node_map_add_string(&res, "focus_owner", focus_owner_name(ires.focus_owner));
    node_map_add_int64(&res, "layer_revision", (int64_t)ires.layer_revision);
    node_map_add_int64(&res, "action_count", (int64_t)ires.action_count);
    node_map_add_int64(&res, "dropped_stale_inputs", (int64_t)ires.dropped_stale_inputs);
    node_map_add_string(&res, "reason", ires.reason);

    yu_session_bump_revision(mpctx);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_get_semantics(struct MPContext *mpctx,
                                const char *session_id,
                                const char *operation_id,
                                struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    if (!yu->ui) {
        init_envelope(out_result, false, "rejected", "ERR_CAPABILITY_UNAVAILABLE",
                      "native_ui_4k_v1 is not initialized", session_id, operation_id,
                      yu->timeline_epoch, yu->output_epoch, yu->revision, false, NULL);
        return MPV_ERROR_SUCCESS;
    }

    uint32_t needed = 0;
    yu_ui_get_semantics_json(yu->ui, NULL, 0, &needed);
    void *tmp = talloc_new(NULL);
    char *buf = talloc_zero_size(tmp, (size_t)needed + 1);
    yu_ui_status_t st = yu_ui_get_semantics_json(yu->ui, buf, needed + 1, &needed);
    if (st != YU_UI_OK) {
        talloc_free(tmp);
        init_envelope(out_result, false, "rejected", "ERR_INTERNAL",
                      "yu_ui_get_semantics_json failed", session_id, operation_id,
                      yu->timeline_epoch, yu->output_epoch, yu->revision, false, NULL);
        return MPV_ERROR_SUCCESS;
    }
    struct mpv_node res = {0};
    parse_json_to_node(tmp, buf, &res);
    init_envelope(out_result, true, "completed", "OK", "",
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision, false, &res);
    talloc_free(tmp);
    return MPV_ERROR_SUCCESS;
}

static int handle_disc_open_intent(struct MPContext *mpctx,
                                   const char *session_id,
                                   const char *operation_id,
                                   const char *digest,
                                   const struct mpv_node *payload,
                                   struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "entry", "device_path", "mpls", "angle",
        "resume_position_sec", "remember_default", NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid field in disc-open-intent", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    const char *entry = get_str_field(payload, "entry");
    if (!entry || !entry[0])
        entry = "menu";
    const char *device_path = get_str_field(payload, "device_path");
    if (!device_path || !device_path[0] || !yu_validate_local_media_path(device_path)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_COMMAND_FORBIDDEN",
                         "disc-open-intent requires valid local device_path", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t mpls = -1, angle = 1;
    if (node_map_get((struct mpv_node *)payload, "mpls") &&
        !get_int_field(payload, "mpls", &mpls)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "mpls must be an integer", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (node_map_get((struct mpv_node *)payload, "angle")) {
        if (!get_int_field(payload, "angle", &angle) || angle < 1 || angle > 999) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "angle must be an integer in [1, 999]", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    char uri[128];
    bool disc_menu = false;
    if (strcmp(entry, "menu") == 0) {
        snprintf(uri, sizeof(uri), "bd://menu");
        disc_menu = true;
    } else if (strcmp(entry, "longest") == 0) {
        snprintf(uri, sizeof(uri), "bd://longest");
        disc_menu = false;
    } else if (strcmp(entry, "mpls") == 0) {
        if (mpls < 1 || mpls > 99999) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "mpls must be in range [1, 99999]", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        snprintf(uri, sizeof(uri), "bd://mpls/%05" PRId64, mpls);
        disc_menu = false;
    } else {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "entry must be menu, longest, or mpls", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    // REV-045: atomically apply ALL disc-open options (including explicit angle=1 reset
    // when omitted!) and verify every m_config_set_option_cli return code before committing
    // session state. Preserve ISO vs BDMV source_kind.
    char abuf[16];
    snprintf(abuf, sizeof(abuf), "%" PRId64, angle);
    if (mpctx->mconfig) {
        int r1 = m_config_set_option_cli(mpctx->mconfig, bstr0("edition"), bstr0("auto"), 0);
        int r2 = m_config_set_option_cli(mpctx->mconfig, bstr0("disc-menu"),
                                         bstr0(disc_menu ? "yes" : "no"), 0);
        int r3 = m_config_set_option_cli(mpctx->mconfig, bstr0("bluray-device"),
                                         bstr0(device_path), 0);
        int r4 = m_config_set_option_cli(mpctx->mconfig, bstr0("bluray-angle"),
                                         bstr0(abuf), 0);
        if (r1 < 0 || r2 < 0 || r3 < 0 || r4 < 0) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INTERNAL",
                             "failed to apply disc-open-intent configuration", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }
    if (mpctx->opts) {
        mpctx->opts->edition_id = -1;
        mpctx->opts->disc_menu = disc_menu;
    }

    size_t dplen = strlen(device_path);
    bool is_iso = dplen >= 4 && strcasecmp(device_path + dplen - 4, ".iso") == 0;
    snprintf(yu->disc_requested_entry, sizeof(yu->disc_requested_entry), "%s", uri);
    snprintf(yu->disc_device_path, sizeof(yu->disc_device_path), "%s", device_path);
    snprintf(yu->source_kind, sizeof(yu->source_kind), "%s", is_iso ? "bluray_iso" : "bluray_bdmv");
    yu->disc_edition_cleared_on_open = true;
    yu->disc_menu_opt_enabled = disc_menu;
    yu->disc_mpls = (strcmp(entry, "mpls") == 0) ? (int)mpls : -1;
    yu->disc_angle = (int)angle;
    yu->disc_actual_entry[0] = '\0';
    snprintf(yu->disc_failure_stage, sizeof(yu->disc_failure_stage), "none");
    yu->disc_failure_id[0] = '\0';
    yu->disc_failure_decided = false;
    yu->disc_failure_winner[0] = '\0';
    yu->timeline_epoch++;
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_string(&res, "requested_entry", uri);
    node_map_add_string(&res, "source_kind", yu->source_kind);
    node_map_add_int64(&res, "angle", angle);
    node_map_add_flag(&res, "edition_cleared", true);
    node_map_add_flag(&res, "disc_menu_enabled", disc_menu);
    node_map_add_int64(&res, "edition_id", mpctx->opts ? mpctx->opts->edition_id : -1);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "accepted", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_disc_menu_failure_choice(struct MPContext *mpctx,
                                           const char *session_id,
                                           const char *operation_id,
                                           const char *digest,
                                           const struct mpv_node *payload,
                                           struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = { "failure_id", "choice", NULL };
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, NULL, 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid field in disc-menu-failure-choice", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    const char *failure_id = get_str_field(payload, "failure_id");
    const char *choice = get_str_field(payload, "choice");
    if (!failure_id || !failure_id[0] || !choice ||
        (strcmp(choice, "retry") != 0 &&
         strcmp(choice, "main_title") != 0 &&
         strcmp(choice, "cancel") != 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "requires failure_id and choice (retry|main_title|cancel)", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    // Prefer active Blu-ray stream failure fence when present.
    struct stream *s = disc_nav_get_stream(mpctx);
    if (s) {
        struct stream_menu_failure_choice_req req = {
            .failure_id = failure_id,
            .choice = choice,
            .result_rc = BD_DECIDE_WRONG_ID,
        };
        if (stream_control(s, STREAM_CTRL_MENU_FAILURE_DECIDE, &req) == STREAM_OK) {
            if (req.result_rc == BD_DECIDE_OK || req.result_rc == BD_DECIDE_ALREADY_SAME) {
                bool dup = (req.result_rc == BD_DECIDE_ALREADY_SAME);
                bool is_cancel = strcmp(choice, "cancel") == 0;
                bool open_confirmed = req.actual_entry[0] != '\0';
                // REV-029: only clear failure & claim open when actual_entry is confirmed
                // (or explicitly cancelled). Never report opening failure as success!
                if (!is_cancel && !open_confirmed) {
                    struct stream_nav_state post = {0};
                    if (stream_control(s, STREAM_CTRL_GET_NAV_STATE, &post) == STREAM_OK) {
                        yu_session_sync_disc_state(mpctx, &post, false);
                    }
                    struct mpv_node res = {0};
                    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
                    node_map_add_string(&res, "failure_id", yu->disc_failure_id);
                    node_map_add_string(&res, "choice", choice);
                    node_map_add_string(&res, "open_state", "failed");
                    node_map_add_string(&res, "actual_entry", "");
                    record_and_reply(yu, out_result, session_id, operation_id, digest,
                                     false, "rejected", "ERR_MENU_OPEN_FAILED",
                                     "selected action failed to open target entry", &res, true);
                    talloc_free(res.u.list);
                    return MPV_ERROR_SUCCESS;
                }
                if (open_confirmed)
                    snprintf(yu->disc_actual_entry, sizeof(yu->disc_actual_entry), "%s", req.actual_entry);
                yu->disc_failure_decided = true;
                snprintf(yu->disc_failure_winner, sizeof(yu->disc_failure_winner), "%s", choice);
                if (req.result_rc == BD_DECIDE_OK)
                    snprintf(yu->disc_failure_stage, sizeof(yu->disc_failure_stage), "none");
                yu_session_bump_revision(mpctx);
                struct mpv_node res = {0};
                node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
                node_map_add_string(&res, "failure_id", failure_id);
                node_map_add_string(&res, "choice", choice);
                node_map_add_string(&res, "open_state", is_cancel ? "cancelled" : "confirmed");
                node_map_add_string(&res, "actual_entry", yu->disc_actual_entry);
                init_envelope(out_result, true, "completed", "OK",
                              dup ? "idempotent replay" : "",
                              session_id, operation_id,
                              yu->timeline_epoch, yu->output_epoch, yu->revision, dup, &res);
                talloc_free(res.u.list);
                return MPV_ERROR_SUCCESS;
            }
            const char *code = (req.result_rc == BD_DECIDE_CONFLICT) ? "ERR_IDEMPOTENCY_CONFLICT"
                             : (req.result_rc == BD_DECIDE_WRONG_ID) ? "ERR_EPOCH_MISMATCH"
                             : "ERR_INVALID_REQUEST";
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", code,
                             "menu failure decision rejected by single-winner fence", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
    }

    // Session-level fence (handles pre-open / synthetic failure contexts).
    if (!yu->disc_failure_stage[0] || strcmp(yu->disc_failure_stage, "none") == 0 ||
        strcmp(yu->disc_failure_id, failure_id) != 0) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_EPOCH_MISMATCH",
                         "no matching active menu failure_id", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (yu->disc_failure_decided) {
        if (strcmp(yu->disc_failure_winner, choice) == 0) {
            struct mpv_node res = {0};
            node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
            node_map_add_string(&res, "failure_id", failure_id);
            node_map_add_string(&res, "choice", choice);
            init_envelope(out_result, true, "completed", "OK", "idempotent replay",
                          session_id, operation_id,
                          yu->timeline_epoch, yu->output_epoch, yu->revision, true, &res);
            talloc_free(res.u.list);
            return MPV_ERROR_SUCCESS;
        }
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_IDEMPOTENCY_CONFLICT",
                         "failure_id already decided with a different choice", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (strcmp(choice, "retry") == 0 && !yu->disc_failure_retryable) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "retry is not allowed for this failure stage", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    if (strcmp(choice, "main_title") == 0 && !yu->disc_failure_can_main_title) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "main_title is not available for unreadable/encrypted disc", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    yu->disc_failure_decided = true;
    snprintf(yu->disc_failure_winner, sizeof(yu->disc_failure_winner), "%s", choice);
    // REV-029: in session-level fallback (no active stream confirm yet), separate
    // "accepted / opening" from "actual open confirmed". Never fabricate actual_entry!
    const char *status_out = "accepted";
    const char *open_state = "opening";
    if (strcmp(choice, "main_title") == 0) {
        snprintf(yu->disc_requested_entry, sizeof(yu->disc_requested_entry), "bd://longest");
        yu->disc_actual_entry[0] = '\0';
        status_out = "accepted";
        open_state = "opening";
    } else if (strcmp(choice, "retry") == 0) {
        snprintf(yu->disc_requested_entry, sizeof(yu->disc_requested_entry), "bd://menu");
        yu->disc_actual_entry[0] = '\0';
        status_out = "accepted";
        open_state = "opening";
    } else if (strcmp(choice, "cancel") == 0) {
        yu->disc_actual_entry[0] = '\0';
        snprintf(yu->disc_failure_stage, sizeof(yu->disc_failure_stage), "none");
        status_out = "completed";
        open_state = "cancelled";
    }
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_string(&res, "failure_id", failure_id);
    node_map_add_string(&res, "choice", choice);
    node_map_add_string(&res, "open_state", open_state);
    node_map_add_string(&res, "requested_entry", yu->disc_requested_entry);
    node_map_add_string(&res, "actual_entry", yu->disc_actual_entry);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, status_out, "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_disc_list_titles(struct MPContext *mpctx,
                                   const char *session_id,
                                   const char *operation_id,
                                   const struct mpv_node *payload,
                                   struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    int64_t offset = 0;
    int64_t limit = 64;
    if (payload && payload->format == MPV_FORMAT_NODE_MAP) {
        get_int_field(payload, "offset", &offset);
        get_int_field(payload, "limit", &limit);
    }
    if (offset < 0) offset = 0;
    if (limit < 1) limit = 1;
    if (limit > 100) limit = 100;

    // REV-044: Fetch authoritative disc titles FIRST; read-only query MUST NOT
    // mutate yu->disc_id or bump revision.
    struct stream_disc_titles_req req = {0};
    bool have_req = false;
    struct stream *s = disc_nav_get_stream(mpctx);
    if (s && stream_control(s, STREAM_CTRL_GET_DISC_TITLES, &req) == STREAM_OK) {
        have_req = true;
    }

    const char *disc_id = (have_req && req.disc_id[0]) ? req.disc_id : yu->disc_id;
    int total_titles = have_req ? req.num_titles : 0;
    int64_t start = offset < total_titles ? offset : total_titles;
    int64_t end = start + limit;
    if (end > total_titles) end = total_titles;

    // Build titles array standalone so parent map reallocation can NEVER dangle it.
    struct mpv_node titles_arr = {0};
    node_init(&titles_arr, MPV_FORMAT_NODE_ARRAY, NULL);
    size_t budget_bytes = (size_t)YU_IPC_MAX_LINE_BYTES - 4096u;
    size_t est_bytes = 512u + strlen(disc_id);
    int emitted = 0;
    bool truncated = false;
    for (int64_t i = start; i < end; i++) {
        size_t entry_est = 128u;
        if (est_bytes + entry_est > budget_bytes) {
            truncated = true;
            break;
        }
        struct mpv_node *t = node_array_add(&titles_arr, MPV_FORMAT_NODE_MAP);
        node_map_add_int64(t, "index", req.titles[i].index);
        node_map_add_int64(t, "mpls", req.titles[i].mpls);
        node_map_add_double(t, "duration_sec", req.titles[i].duration_sec);
        node_map_add_int64(t, "angle_count", req.titles[i].angle_count);
        est_bytes += entry_est;
        emitted++;
    }
    if (start + emitted < total_titles)
        truncated = true;
    if (have_req)
        talloc_free(req.titles);

    // Single-pass parent map construction: unique `disc_id`, attach `titles` LAST.
    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_string(&res, "disc_id", disc_id);
    node_map_add_int64(&res, "total_titles", total_titles);
    node_map_add_int64(&res, "offset", offset);
    node_map_add_int64(&res, "limit", limit);
    node_map_add_int64(&res, "num_titles", emitted);
    node_map_add_flag(&res, "truncated", truncated);
    node_map_add_int64(&res, "next_offset", truncated ? (start + emitted) : -1);
    struct mpv_node *slot = node_map_badd(&res, bstr0("titles"), MPV_FORMAT_NONE);
    *slot = titles_arr;
    talloc_steal(res.u.list, titles_arr.u.list);

    init_envelope(out_result, true, "completed", "OK", "",
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision, false, &res);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_get_video_param_catalog(struct MPContext *mpctx,
                                          const char *session_id,
                                          const char *operation_id,
                                          const struct mpv_node *payload,
                                          struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    const char *tier_filter = (payload && payload->format == MPV_FORMAT_NODE_MAP)
        ? get_str_field(payload, "tier") : NULL;

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(&res, "schema", 1);
    struct mpv_node *arr = node_map_add(&res, "params", MPV_FORMAT_NODE_ARRAY);

    size_t total = dv_param_catalog_count();
    int64_t emitted = 0;
    for (size_t i = 0; i < total; i++) {
        const struct dv_param_spec *spec = dv_param_catalog_get(i);
        const char *tier_name = dv_param_tier_name(spec->tier);
        if (tier_filter && tier_filter[0] && strcmp(tier_filter, tier_name) != 0)
            continue;

        struct mpv_node *item = node_array_add(arr, MPV_FORMAT_NODE_MAP);
        node_map_add_string(item, "key", spec->key);
        node_map_add_string(item, "group", dv_param_group_name(spec->group));
        node_map_add_string(item, "tier", tier_name);
        node_map_add_string(item, "type", dv_param_type_name(spec->type));
        node_map_add_string(item, "apply_timing", dv_apply_timing_name(spec->apply_timing));

        if (spec->type == DV_PTYPE_CHOICE) {
            struct mpv_node *choices = node_map_add(item, "values", MPV_FORMAT_NODE_ARRAY);
            for (int c = 0; c < spec->num_choices; c++) {
                struct mpv_node *el = node_array_add(choices, MPV_FORMAT_NONE);
                el->format = MPV_FORMAT_STRING;
                el->u.string = talloc_strdup(choices->u.list, spec->choices[c]);
            }
            node_map_add_string(item, "default", spec->default_str ? spec->default_str : "");
        } else if (spec->type == DV_PTYPE_BOOL) {
            node_map_add_flag(item, "default", spec->default_bool);
        } else if (spec->type == DV_PTYPE_INT) {
            node_map_add_int64(item, "min", (int64_t)spec->min_val);
            node_map_add_int64(item, "max", (int64_t)spec->max_val);
            node_map_add_int64(item, "default", spec->default_int);
        } else if (spec->type == DV_PTYPE_FLOAT) {
            node_map_add_double(item, "min", spec->min_val);
            node_map_add_double(item, "max", spec->max_val);
            node_map_add_double(item, "default", spec->default_float);
        }

        if (spec->depends_on)
            node_map_add_string(item, "depends_on", spec->depends_on);
        else
            node_map_add(item, "depends_on", MPV_FORMAT_NONE);

        if (spec->excludes)
            node_map_add_string(item, "excludes", spec->excludes);
        else
            node_map_add(item, "excludes", MPV_FORMAT_NONE);

        emitted++;
    }

    node_map_add_int64(&res, "count", emitted);
    node_map_add_int64(&res, "param_revision", (int64_t)yu->video_params.revision);
    init_envelope(out_result, true, "completed", "OK", "",
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision, false, &res);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_set_video_params(struct MPContext *mpctx,
                                   const char *session_id,
                                   const char *operation_id,
                                   const char *digest,
                                   const struct mpv_node *payload,
                                   struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = { "params", NULL };
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, NULL, 0)) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "set-video-params requires { params: { ... } }", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    struct mpv_node *params = node_map_get((struct mpv_node *)payload, "params");
    if (!params || params->format != MPV_FORMAT_NODE_MAP || !params->u.list) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "set-video-params requires object field 'params'", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    void *tmp = talloc_new(NULL);
    size_t n = (size_t)params->u.list->num;
    struct dv_param_update_item *items = n > 0
        ? talloc_zero_array(tmp, struct dv_param_update_item, n) : NULL;

    for (size_t i = 0; i < n; i++) {
        const char *k = params->u.list->keys[i];
        struct mpv_node *v = &params->u.list->values[i];
        items[i].key = k;
        if (v->format == MPV_FORMAT_STRING && v->u.string) {
            items[i].value.type = DV_PTYPE_CHOICE;
            snprintf(items[i].value.str_val, sizeof(items[i].value.str_val),
                     "%s", v->u.string);
        } else if (v->format == MPV_FORMAT_FLAG) {
            items[i].value.type = DV_PTYPE_BOOL;
            items[i].value.bool_val = v->u.flag;
        } else if (v->format == MPV_FORMAT_INT64) {
            int idx = dv_param_catalog_find(k);
            if (idx >= 0 && dv_param_catalog_get((size_t)idx)->type == DV_PTYPE_FLOAT) {
                items[i].value.type = DV_PTYPE_FLOAT;
                items[i].value.float_val = (double)v->u.int64;
            } else {
                items[i].value.type = DV_PTYPE_INT;
                items[i].value.int_val = v->u.int64;
            }
        } else if (v->format == MPV_FORMAT_DOUBLE) {
            items[i].value.type = DV_PTYPE_FLOAT;
            items[i].value.float_val = v->u.double_;
        } else {
            struct mpv_node err_res = {0};
            node_init(&err_res, MPV_FORMAT_NODE_MAP, NULL);
            node_map_add_flag(&err_res, "rolled_back", true);
            node_map_add_int64(&err_res, "accepted_param_revision", (int64_t)yu->video_params.revision);
            node_map_add_string(&err_res, "error_key", k ? k : "");
            node_map_add_string(&err_res, "error_reason", "unsupported_value_type");
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "unsupported parameter value type; batch rolled back",
                             &err_res, true);
            talloc_free(err_res.u.list);
            talloc_free(tmp);
            return MPV_ERROR_SUCCESS;
        }
    }

    struct dv_param_apply_result ares = dv_param_state_apply_batch(&yu->video_params, items, n);
    talloc_free(tmp);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_flag(&res, "rolled_back", ares.rolled_back);
    node_map_add_int64(&res, "accepted_param_revision", (int64_t)ares.accepted_revision);

    if (!ares.ok) {
        node_map_add_string(&res, "error_key", ares.error_key ? ares.error_key : "");
        node_map_add_string(&res, "error_reason", ares.error_reason ? ares.error_reason : "invalid_params");
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         ares.error_reason ? ares.error_reason : "video param validation failed",
                         &res, true);
        talloc_free(res.u.list);
        return MPV_ERROR_SUCCESS;
    }

    node_map_add_string(&res, "apply_timing", dv_apply_timing_name(ares.apply_timing));
    struct mpv_node *applied = node_map_add(&res, "applied_keys", MPV_FORMAT_NODE_ARRAY);
    for (size_t i = 0; i < n; i++) {
        struct mpv_node *el = node_array_add(applied, MPV_FORMAT_NONE);
        el->format = MPV_FORMAT_STRING;
        el->u.string = talloc_strdup(applied->u.list, params->u.list->keys[i]);
    }

    yu_session_refresh_video_route(mpctx);
    yu_session_bump_revision(mpctx);
    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_set_audio_intent(struct MPContext *mpctx,
                                   const char *session_id,
                                   const char *operation_id,
                                   const char *digest,
                                   const struct mpv_node *payload,
                                   struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "preference_revision", "passthrough_enabled", "passthrough_formats",
        "device_preference", "volume", "mute", "delay_ms",
        "simulate_endpoint_reject", "simulate_codec",
        "simulate_endpoint_id", "simulate_endpoint_version", NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        char msg[192];
        snprintf(msg, sizeof(msg), "invalid field in set-audio-intent: %s",
                 bad_key[0] ? bad_key : "<invalid payload>");
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST", msg, NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t new_rev = yu->audio_intent.preference_revision;
    if (get_int_field(payload, "preference_revision", &new_rev)) {
        if (new_rev < yu->audio_intent.preference_revision) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_PREFERENCE_CONFLICT",
                             "stale audio preference_revision", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        yu->audio_intent.preference_revision = new_rev;
    }

    get_bool_field(payload, "passthrough_enabled", &yu->audio_intent.passthrough_enabled);
    yu->audio_passthrough = yu->audio_intent.passthrough_enabled;

    struct mpv_node *fmts = node_map_get((struct mpv_node *)payload, "passthrough_formats");
    if (fmts) {
        if (fmts->format != MPV_FORMAT_NODE_ARRAY || !fmts->u.list) {
            record_and_reply(yu, out_result, session_id, operation_id, digest,
                             false, "rejected", "ERR_INVALID_REQUEST",
                             "passthrough_formats must be an array of codec names", NULL, true);
            return MPV_ERROR_SUCCESS;
        }
        uint32_t mask = 0;
        for (int i = 0; i < fmts->u.list->num; i++) {
            struct mpv_node *el = &fmts->u.list->values[i];
            if (el->format != MPV_FORMAT_STRING || !yu_audio_format_bit(el->u.string)) {
                record_and_reply(yu, out_result, session_id, operation_id, digest,
                                 false, "rejected", "ERR_INVALID_REQUEST",
                                 "unknown codec in passthrough_formats", NULL, true);
                return MPV_ERROR_SUCCESS;
            }
            mask |= yu_audio_format_bit(el->u.string);
        }
        yu->audio_intent.allowed_formats_mask = mask;
    }

    const char *dev = get_str_field(payload, "device_preference");
    if (dev) {
        snprintf(yu->audio_intent.device_preference,
                 sizeof(yu->audio_intent.device_preference), "%s", dev);
        snprintf(yu->audio_output_device, sizeof(yu->audio_output_device), "%s", dev);
    }
    get_double_field(payload, "volume", &yu->audio_intent.volume);
    get_bool_field(payload, "mute", &yu->audio_intent.mute);
    get_int_field(payload, "delay_ms", &yu->audio_intent.delay_ms);

    /* Optional QA endpoint simulation (never overwrites user intent). */
    bool sim_reject = false;
    if (get_bool_field(payload, "simulate_endpoint_reject", &sim_reject))
        yu->audio_endpoint.reject_current_attempt = sim_reject;
    else
        yu->audio_endpoint.reject_current_attempt = false;

    const char *sim_codec = get_str_field(payload, "simulate_codec");
    if (sim_codec)
        yu->audio_codec = yu_audio_parse_codec(sim_codec);

    const char *sim_ep = get_str_field(payload, "simulate_endpoint_id");
    if (sim_ep)
        snprintf(yu->audio_endpoint.endpoint_id,
                 sizeof(yu->audio_endpoint.endpoint_id), "%s", sim_ep);

    int64_t sim_ep_ver = 0;
    if (get_int_field(payload, "simulate_endpoint_version", &sim_ep_ver) && sim_ep_ver >= 0)
        yu->audio_endpoint.endpoint_version = (uint64_t)sim_ep_ver;

    yu_session_refresh_audio_state(mpctx, mpctx->opts ? mpctx->opts->pause : false);
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_int64(&res, "audio_epoch", (int64_t)yu->audio_epoch);
    node_map_add_flag(&res, "passthrough_requested", yu->audio_intent.passthrough_enabled);
    node_map_add_flag(&res, "passthrough_active", yu->audio_receipt.passthrough_active);
    node_map_add_flag(&res, "retry_suppressed", yu->audio_receipt.retry_suppressed);
    node_map_add_flag(&res, "volume_controllable", yu->audio_receipt.volume_controllable);
    node_map_add_string(&res, "rebuild_stage",
                        yu_audio_rebuild_stage_name(yu->audio_receipt.rebuild_stage));
    if (yu->audio_receipt.fallback_reason)
        node_map_add_string(&res, "fallback_reason", yu->audio_receipt.fallback_reason);
    else
        node_map_add(&res, "fallback_reason", MPV_FORMAT_NONE);

    struct mpv_node *allowed = node_map_add(&res, "passthrough_formats_allowed", MPV_FORMAT_NODE_ARRAY);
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

    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     true, "completed", "OK", "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_submit_rate_plan(struct MPContext *mpctx,
                                   const char *session_id,
                                   const char *operation_id,
                                   const char *digest,
                                   const struct mpv_node *payload,
                                   struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "preference_revision", "endpoint_fingerprint", "output_epoch",
        "source_segment", "source_fps_num", "source_fps_den",
        "auto_match_enabled", "is_stop_marker_current", "is_exact_or_multiple",
        "target_width", "target_height", "target_refresh_num", "target_refresh_den",
        NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid field in submit-rate-plan", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t pref_rev = 0, out_ep = 0, seg = 0;
    int64_t fps_num = 0, fps_den = 0;
    int64_t tw = 0, th = 0, trn = 0, trd = 0;
    bool auto_en = false, is_stop = false, is_exact = false;
    const char *ep = get_str_field(payload, "endpoint_fingerprint");

    if (!get_int_field(payload, "preference_revision", &pref_rev) ||
        !get_int_field(payload, "output_epoch", &out_ep) ||
        !get_int_field(payload, "source_fps_num", &fps_num) ||
        !get_int_field(payload, "source_fps_den", &fps_den) ||
        !get_bool_field(payload, "auto_match_enabled", &auto_en) ||
        !get_bool_field(payload, "is_stop_marker_current", &is_stop) ||
        !get_int_field(payload, "target_width", &tw) ||
        !get_int_field(payload, "target_height", &th) ||
        !get_int_field(payload, "target_refresh_num", &trn) ||
        !get_int_field(payload, "target_refresh_den", &trd) ||
        !ep || !ep[0]) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "submit-rate-plan missing required fields", NULL, true);
        return MPV_ERROR_SUCCESS;
    }
    get_int_field(payload, "source_segment", &seg);
    get_bool_field(payload, "is_exact_or_multiple", &is_exact);

    struct yu_rate_plan plan = {0};
    plan.preference_revision = pref_rev;
    snprintf(plan.endpoint_fingerprint, sizeof(plan.endpoint_fingerprint), "%s", ep);
    plan.output_epoch = (uint64_t)out_ep;
    plan.source_segment = seg > 0 ? (uint64_t)seg : yu->output_mgr.source_segment;
    plan.source_fps.num = (int32_t)fps_num;
    plan.source_fps.den = (int32_t)fps_den;
    plan.auto_match_enabled = auto_en;
    plan.is_stop_marker_current = is_stop;
    plan.is_exact_or_multiple = is_exact;
    plan.target_mode.width = (int32_t)tw;
    plan.target_mode.height = (int32_t)th;
    plan.target_mode.refresh_num = (int32_t)trn;
    plan.target_mode.refresh_den = (int32_t)trd;
    plan.target_mode.hdr = yu->output_mgr.actual_mode.hdr;
    snprintf(plan.target_mode.color_format, sizeof(plan.target_mode.color_format),
             "%s", yu->output_mgr.actual_mode.color_format[0]
                 ? yu->output_mgr.actual_mode.color_format : "rgb_full_8b");

    struct yu_rate_plan_result r = yu_output_mgr_apply_rate_plan(&yu->output_mgr, &plan);
    yu->output_epoch = yu->output_mgr.output_epoch;
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_flag(&res, "accepted", r.accepted);
    node_map_add_flag(&res, "applied_switch", r.applied_switch);
    node_map_add_string(&res, "reason", r.reason ? r.reason : "");
    node_map_add_int64(&res, "refresh_match_set_count",
                       (int64_t)yu->output_mgr.refresh_match_set_count);
    node_map_add_int64(&res, "refresh_restore_set_count",
                       (int64_t)yu->output_mgr.refresh_restore_set_count);
    node_map_add_int64(&res, "signal_handshake_count",
                       (int64_t)yu->output_mgr.signal_handshake_count);
    node_map_add_int64(&res, "refresh_current_hz_num",
                       yu->output_mgr.actual_mode.refresh_num);
    node_map_add_int64(&res, "refresh_current_hz_den",
                       yu->output_mgr.actual_mode.refresh_den);

    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     r.accepted, r.accepted ? "completed" : "rejected",
                     r.accepted ? "OK" : "ERR_INVALID_REQUEST",
                     r.reason ? r.reason : "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_output_sim_event(struct MPContext *mpctx,
                                   const char *session_id,
                                   const char *operation_id,
                                   const char *digest,
                                   const struct mpv_node *payload,
                                   struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    static const char *const kAllowed[] = {
        "event", "now_ms", "fps_num", "fps_den", "source_segment",
        "auto_match_enabled", "preference_revision", "mid_playback",
        "width", "height", "refresh_num", "refresh_den", "hdr",
        "lease_id", "lease_seq", "picture_id", "source_pts_us",
        "swapchain_id", "present_hr", "metadata_commit_ok",
        "operator",
        "frame_count", "base_pts_ms", "av_delta_ms", "segment_index",
        "post_seek", "audio_deadline_error", "dropped", "repeated",
        "audio_underrun", "no_clock", "anchor_recovery_us",
        "media_exit_outcome", "fail_step", "failure_reason", "recovery_owner",
        "layer", "visible", "required", "alpha_mode", "ref_white_nits",
        "inherits_ui_ref_white", "bdj_carries_pg", "rect_x", "rect_y",
        "rect_w", "rect_h", "op_name", "reason",
        NULL
    };
    char bad_key[128] = {0};
    if (!payload || payload->format != MPV_FORMAT_NODE_MAP ||
        !validate_payload_keys(payload, kAllowed, bad_key, sizeof(bad_key))) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "invalid field in output-sim-event", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    const char *ev = get_str_field(payload, "event");
    if (!ev || !ev[0]) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "output-sim-event requires event string", NULL, true);
        return MPV_ERROR_SUCCESS;
    }

    int64_t now_ms_i = (int64_t)(yu_monotonic_us() / 1000);
    get_int_field(payload, "now_ms", &now_ms_i);
    uint64_t now_ms = now_ms_i > 0 ? (uint64_t)now_ms_i : 0;

    bool ok = false;
    const char *note = "unhandled";
    struct yu_output_manager *m = &yu->output_mgr;

    if (strcmp(ev, "new_source_fps") == 0) {
        int64_t fn = 24000, fd = 1001, seg = (int64_t)m->source_segment;
        get_int_field(payload, "fps_num", &fn);
        get_int_field(payload, "fps_den", &fd);
        get_int_field(payload, "source_segment", &seg);
        struct yu_rate_probe p = yu_output_mgr_emit_rate_probe(
            m, (struct yu_rational){ (int32_t)fn, (int32_t)fd }, (uint64_t)seg);
        ok = yu_rational_valid((struct yu_rational){ (int32_t)fn, (int32_t)fd });
        note = p.valid ? "rate_probe_emitted" : "auto_match_disabled_or_no_probe";
    } else if (strcmp(ev, "set_auto_match") == 0) {
        bool en = false, mid = true;
        int64_t pr = m->preference_revision + 1;
        get_bool_field(payload, "auto_match_enabled", &en);
        get_bool_field(payload, "mid_playback", &mid);
        get_int_field(payload, "preference_revision", &pr);
        yu->auto_match_source_frame_rate = en;
        if (pr > yu->preference_revision)
            yu->preference_revision = pr;
        yu_output_mgr_set_auto_match_pref(m, en, pr, mid);
        ok = true;
        note = en ? (mid ? "auto_match_pending_next_open" : "auto_match_enabled")
                  : "auto_match_disabled";
    } else if (strcmp(ev, "enter_tvled") == 0) {
        const char *lid = get_str_field(payload, "lease_id");
        int64_t lseq = 1, w = 3840, h = 2160, rn = 24000, rd = 1001;
        bool hdr = true;
        get_int_field(payload, "lease_seq", &lseq);
        get_int_field(payload, "width", &w);
        get_int_field(payload, "height", &h);
        get_int_field(payload, "refresh_num", &rn);
        get_int_field(payload, "refresh_den", &rd);
        get_bool_field(payload, "hdr", &hdr);
        struct yu_display_mode tgt = {
            .width = (int32_t)w, .height = (int32_t)h,
            .refresh_num = (int32_t)rn, .refresh_den = (int32_t)rd,
            .hdr = hdr, .color_format = "rgb_full_8b",
        };
        const char *err = NULL;
        ok = yu_output_mgr_begin_preflight(m, lid ? lid : "sim-lease-1",
                                           (uint64_t)(lseq > 0 ? lseq : 1), &tgt, &err);
        if (ok) ok = yu_output_mgr_begin_apply(m, &err);
        if (ok) ok = yu_output_mgr_confirm_active(m, &tgt, &err);
        note = ok ? "tvled_active_simulated" : (err ? err : "enter_tvled_failed");
    } else if (strcmp(ev, "leave_dedicated") == 0) {
        const char *err = NULL;
        struct yu_display_mode ord = m->last_ordinary_mode;
        ok = yu_output_mgr_leave_dedicated(m, &ord, &err);
        note = ok ? "left_dedicated_restored" : (err ? err : "leave_dedicated_failed");
    } else if (strcmp(ev, "segment_change") == 0) {
        int64_t seg = (int64_t)m->source_segment + 1;
        int64_t w = m->actual_mode.width, h = m->actual_mode.height;
        int64_t rn = m->actual_mode.refresh_num, rd = m->actual_mode.refresh_den;
        bool hdr = m->actual_mode.hdr;
        get_int_field(payload, "source_segment", &seg);
        bool has_mode = get_int_field(payload, "refresh_num", &rn);
        get_int_field(payload, "refresh_den", &rd);
        get_int_field(payload, "width", &w);
        get_int_field(payload, "height", &h);
        get_bool_field(payload, "hdr", &hdr);
        struct yu_display_mode hint = {
            .width = (int32_t)w, .height = (int32_t)h,
            .refresh_num = (int32_t)rn, .refresh_den = (int32_t)rd,
            .hdr = hdr, .color_format = "rgb_full_8b",
        };
        yu_output_mgr_handle_segment_change(m, (uint64_t)(seg > 0 ? seg : 1),
                                            has_mode ? &hint : NULL);
        ok = true;
        note = "segment_changed_initial_snapshot_preserved";
    } else if (strcmp(ev, "stage_present") == 0) {
        int64_t pic = 1, pts = 0, sw = 1;
        get_int_field(payload, "picture_id", &pic);
        get_int_field(payload, "source_pts_us", &pts);
        get_int_field(payload, "swapchain_id", &sw);
        struct yu_present_key k = {0};
        snprintf(k.session_id, sizeof(k.session_id), "%s", yu->session_id);
        k.timeline_epoch = yu->timeline_epoch;
        k.output_epoch = m->output_epoch;
        k.picture_id = (uint64_t)(pic > 0 ? pic : 1);
        k.swapchain_id = (uint64_t)(sw > 0 ? sw : 1);
        k.source_pts_us = pts;
        uint64_t assigned = 0;
        const char *err = NULL;
        ok = yu_output_mgr_stage_present(m, &k, &assigned, true, &err);
        note = ok ? "present_staged" : (err ? err : "stage_failed");
    } else if (strcmp(ev, "present_ok") == 0 ||
               strcmp(ev, "present_skip") == 0 ||
               strcmp(ev, "present_fail") == 0 ||
               strcmp(ev, "metadata_commit_fail") == 0) {
        int32_t hr = 0;
        bool meta_ok = true;
        if (strcmp(ev, "present_skip") == 0) hr = 1;
        else if (strcmp(ev, "present_fail") == 0) hr = -1;
        else if (strcmp(ev, "metadata_commit_fail") == 0) meta_ok = false;
        struct yu_present_key ack = m->fence.pending;
        struct yu_present_finish_result pr =
            yu_output_mgr_finish_present(m, &ack, hr, meta_ok);
        ok = true;
        note = pr.reason ? pr.reason : ev;
    } else if (strcmp(ev, "ack_manual_restore") == 0) {
        const char *op_name = get_str_field(payload, "operator");
        ok = yu_output_mgr_ack_manual_restore(m, op_name ? op_name : "qa-operator",
                                              &m->initial_snapshot);
        note = ok ? "manual_restore_acked" : "manual_restore_rejected";
    } else if (strcmp(ev, "telemetry_sim_frames") == 0) {
        int64_t count = 1, seg = (int64_t)m->source_segment;
        double base_pts = 0.0, av_delta = 2.0;
        bool post_seek = false, dl_err = false, dropped = false;
        bool repeated = false, underrun = false, no_clock = false;
        get_int_field(payload, "frame_count", &count);
        get_int_field(payload, "segment_index", &seg);
        get_double_field(payload, "base_pts_ms", &base_pts);
        get_double_field(payload, "av_delta_ms", &av_delta);
        get_bool_field(payload, "post_seek", &post_seek);
        get_bool_field(payload, "audio_deadline_error", &dl_err);
        get_bool_field(payload, "dropped", &dropped);
        get_bool_field(payload, "repeated", &repeated);
        get_bool_field(payload, "audio_underrun", &underrun);
        get_bool_field(payload, "no_clock", &no_clock);
        if (count < 1) count = 1;
        if (count > 20000) count = 20000;
        double step_ms = 1001.0 / 24.0;
        for (int64_t i = 0; i < count; i++) {
            struct yu_lp_frame_sample s = {
                .title_pts_ms = base_pts + (double)i * step_ms,
                .has_audio_clock = !no_clock,
                .playing_audio_pts_ms = base_pts + (double)i * step_ms - av_delta,
                .av_delta_ms = av_delta,
                .decode_queue_depth = 4,
                .io_wait_us = 600,
                .reconstruct_us = 4200,
                .gpu_fence_us = 1500,
                .present_us = 900,
                .late_us = (dropped ? 50000U : 0U),
                .segment_index = (uint64_t)(seg > 0 ? seg : 1),
                .post_seek = post_seek,
                .audio_epoch = yu->audio_epoch,
                .audio_deadline_error = dl_err && (i == count - 1),
                .dropped = dropped && (i == count - 1),
                .repeated = repeated && (i == count - 1),
                .audio_underrun = underrun && (i == count - 1),
            };
            yu_lp_record_frame(&yu->longplay, &s);
        }
        ok = true;
        note = "telemetry_frames_recorded";
    } else if (strcmp(ev, "telemetry_audio_rebuild") == 0) {
        int64_t rec_us = 18500;
        get_int_field(payload, "anchor_recovery_us", &rec_us);
        yu->audio_epoch++;
        yu_lp_record_audio_endpoint_rebuild(&yu->longplay, yu->audio_epoch,
                                            rec_us > 0 ? (uint64_t)rec_us : 0);
        ok = true;
        note = "telemetry_audio_rebuilt";
    } else if (strcmp(ev, "telemetry_reopen") == 0) {
        yu->audio_epoch++;
        yu_lp_prepare_reopen(&yu->longplay, yu->audio_epoch);
        yu->timeline_epoch++;
        ok = true;
        note = yu->longplay.reopen_clean ? "telemetry_reopen_clean" : "telemetry_reopen_dirty";
    } else if (strcmp(ev, "telemetry_w05_trace") == 0) {
        const char *m_out = get_str_field(payload, "media_exit_outcome");
        const char *fail_step = get_str_field(payload, "fail_step");
        const char *fail_reason = get_str_field(payload, "failure_reason");
        const char *owner = get_str_field(payload, "recovery_owner");
        enum yu_media_exit_outcome mo = yu_parse_media_exit_outcome(m_out ? m_out : "ok");
        yu_w05_trace_begin(&yu->longplay.w05, mo, owner ? owner : "worker");
        uint64_t base_us = yu_monotonic_us();
        for (int i = 0; i < YU_W05_STEP_COUNT; i++) {
            const char *sn = yu_w05_step_name((enum yu_w05_step)i);
            bool step_ok = !(fail_step && fail_step[0] && strcmp(fail_step, sn) == 0);
            yu_w05_trace_record_step(&yu->longplay.w05, (enum yu_w05_step)i,
                                     base_us + (uint64_t)i * 100,
                                     base_us + (uint64_t)i * 100 + 80,
                                     step_ok, step_ok ? NULL : (fail_reason ? fail_reason : "sim_fail"));
        }
        yu_w05_trace_finalize_verdict(&yu->longplay.w05, false);
        ok = true;
        note = yu_desktop_recovery_verdict_name(yu->longplay.w05.desktop_recovery_verdict);
    } else if (strcmp(ev, "overlay_set_layer") == 0) {
        const char *lname = get_str_field(payload, "layer");
        enum yu_layer_kind kind = YU_LAYER_NATIVE_CONTROLS;
        if (!yu_parse_layer_kind(lname, &kind)) {
            ok = false;
            note = "invalid_layer_kind";
        } else {
            bool vis = true, req_l = false, inh = false, bdj_pg = false;
            const char *amode = get_str_field(payload, "alpha_mode");
            double rw = yu_layer_default_ref_white(kind);
            int64_t rx = 0, ry = 0, rw_px = 0, rh_px = 0;
            get_bool_field(payload, "visible", &vis);
            get_bool_field(payload, "required", &req_l);
            get_bool_field(payload, "inherits_ui_ref_white", &inh);
            get_bool_field(payload, "bdj_carries_pg", &bdj_pg);
            get_double_field(payload, "ref_white_nits", &rw);
            get_int_field(payload, "rect_x", &rx);
            get_int_field(payload, "rect_y", &ry);
            get_int_field(payload, "rect_w", &rw_px);
            get_int_field(payload, "rect_h", &rh_px);
            struct yu_layer_desc desc = {
                .kind = kind,
                .visible = vis,
                .required = req_l,
                .alpha_mode = (amode && strcmp(amode, "straight") == 0)
                    ? YU_ALPHA_STRAIGHT : YU_ALPHA_PREMULTIPLIED,
                .ref_white_nits = (float)rw,
                .inherits_ui_ref_white = inh,
                .rect = { (int32_t)rx, (int32_t)ry, (int32_t)rw_px, (int32_t)rh_px },
                .color_rgba = { 0.85f, 0.85f, 0.85f, 0.5f },
            };
            ok = yu_overlay_compose_set_layer(&yu->overlay_compose, &desc, bdj_pg);
            m->layer_revision = yu->overlay_compose.layer_revision;
            note = ok ? "overlay_layer_updated" : "overlay_layer_rejected";
        }
    } else if (strcmp(ev, "overlay_clear_layer") == 0) {
        const char *lname = get_str_field(payload, "layer");
        enum yu_layer_kind kind = YU_LAYER_NATIVE_CONTROLS;
        if (!yu_parse_layer_kind(lname, &kind)) {
            ok = false;
            note = "invalid_layer_kind";
        } else {
            ok = yu_overlay_compose_clear_layer(&yu->overlay_compose, kind);
            m->layer_revision = yu->overlay_compose.layer_revision;
            note = "overlay_layer_cleared";
        }
    } else if (strcmp(ev, "overlay_clear_all") == 0) {
        yu_overlay_compose_clear_all(&yu->overlay_compose);
        m->layer_revision = yu->overlay_compose.layer_revision;
        ok = true;
        note = "overlay_all_cleared";
    } else if (strcmp(ev, "overlay_pause_redraw") == 0) {
        /* Use deterministic compact 128x64 test raster (8192 px >= 3072 px/pkt). */
        const uint32_t sw = 128, sh = 64;
        size_t nfloats = (size_t)sw * (size_t)sh * 4u;
        if (!yu->overlay_sim_src_buf || yu->overlay_sim_w != sw || yu->overlay_sim_h != sh) {
            yu->overlay_sim_src_buf = talloc_array(yu, float, nfloats);
            yu->overlay_sim_w = sw;
            yu->overlay_sim_h = sh;
            for (uint32_t y = 0; y < sh; y++) {
                for (uint32_t x = 0; x < sw; x++) {
                    size_t idx = ((size_t)y * sw + x) * 4u;
                    bool bar = (y < 8 || y >= sh - 8);
                    yu->overlay_sim_src_buf[idx + 0] = bar ? 0.0f : (0.25f + 0.5f * ((float)x / sw));
                    yu->overlay_sim_src_buf[idx + 1] = bar ? 0.0f : 0.45f;
                    yu->overlay_sim_src_buf[idx + 2] = bar ? 0.0f : 0.55f;
                    yu->overlay_sim_src_buf[idx + 3] = 1.0f;
                }
            }
        }
        static const uint32_t sim_l5[4] = { 0, 0, 8, 8 };
        int64_t pic = 1, pts_us = 1000000;
        if (get_int_field(payload, "picture_id", &pic) ||
            !yu->overlay_compose.has_confirmed_frame) {
            if (!get_int_field(payload, "source_pts_us", &pts_us) &&
                yu->overlay_compose.has_confirmed_frame) {
                pts_us = yu->overlay_compose.last_confirmed_pts_us;
            }
            if (yu->overlay_compose.output_epoch != m->output_epoch)
                yu_overlay_compose_on_output_epoch_change(&yu->overlay_compose, m->output_epoch);
            yu->overlay_compose.timeline_epoch = yu->timeline_epoch;
            if (!yu->overlay_compose.has_confirmed_frame ||
                (uint64_t)pic != yu->overlay_compose.last_confirmed_picture_id) {
                yu_overlay_cache_confirmed_source(&yu->overlay_compose,
                                                  (uint64_t)(pic > 0 ? pic : 1),
                                                  pts_us, sw, sh, sim_l5,
                                                  yu->overlay_sim_src_buf, nfloats,
                                                  true);
            }
        } else if (yu->overlay_compose.output_epoch != m->output_epoch) {
            yu_overlay_compose_on_output_epoch_change(&yu->overlay_compose, m->output_epoch);
            yu->overlay_compose.timeline_epoch = yu->timeline_epoch;
            yu_overlay_cache_confirmed_source(&yu->overlay_compose,
                                              yu->overlay_compose.last_confirmed_picture_id,
                                              yu->overlay_compose.last_confirmed_pts_us,
                                              sw, sh, sim_l5,
                                              yu->overlay_sim_src_buf, nfloats,
                                              false);
        }
        const char *err = NULL;
        ok = yu_overlay_execute_pause_redraw(&yu->overlay_compose, m, 1,
                                             yu->overlay_sim_src_buf, sw, sh, &err);
        note = ok ? "pause_redraw_ok" : (err ? err : "pause_redraw_failed");
    } else if (strcmp(ev, "overlay_verify_no_overlay_exact") == 0) {
        const uint32_t sw = 128, sh = 64;
        size_t nfloats = (size_t)sw * (size_t)sh * 4u;
        float *buf = talloc_array(yu, float, nfloats);
        for (uint32_t y = 0; y < sh; y++) {
            for (uint32_t x = 0; x < sw; x++) {
                size_t idx = ((size_t)y * sw + x) * 4u;
                bool bar = (y < 8 || y >= sh - 8);
                buf[idx + 0] = bar ? 0.0f : (0.25f + 0.5f * ((float)x / sw));
                buf[idx + 1] = bar ? 0.0f : 0.45f;
                buf[idx + 2] = bar ? 0.0f : 0.55f;
                buf[idx + 3] = 1.0f;
            }
        }
        static const uint32_t sim_l5[4] = { 0, 0, 8, 8 };
        ok = yu_overlay_verify_no_overlay_byte_exact(&yu->overlay_compose, buf, sw, sh, sim_l5);
        talloc_free(buf);
        note = ok ? "byte_exact_no_overlay_ok" : "byte_exact_no_overlay_mismatch";
    } else if (strcmp(ev, "overlay_verify_post_pack_guard") == 0) {
        const char *opn = get_str_field(payload, "op_name");
        bool allowed = yu_overlay_reject_post_pack_draw(&yu->overlay_compose,
                                                         opn ? opn : "ordinary_osd_blend");
        ok = !allowed;
        note = ok ? "post_pack_draw_rejected" : "post_pack_guard_violated";
    } else if (strcmp(ev, "overlay_fail_required_layer") == 0) {
        const char *rsn = get_str_field(payload, "reason");
        ok = yu_overlay_fail_to_ordinary(&yu->overlay_compose, m,
                                         rsn ? rsn : "required_layer_missing");
        note = ok ? "fallback_ordinary_preserved_prefs" : "fallback_failed";
    } else if (strcmp(ev, "overlay_menu_roundtrip") == 0) {
        const char *err = NULL;
        struct yu_display_mode dv_mode = {
            .width = 3840, .height = 2160,
            .refresh_num = 24000, .refresh_den = 1001,
            .hdr = true, .color_format = "rgb_full_8b",
        };
        struct yu_display_mode saved_initial = m->initial_snapshot;
        /* Leave DV feature back to SDR main menu (keeps initial_snapshot). */
        if (m->tx_state == YU_OUT_ACTIVE) {
            yu_output_mgr_leave_dedicated(m, &m->last_ordinary_mode, &err);
        }
        /* Re-enter DV feature (must NOT overwrite initial_snapshot). */
        bool re_ok = yu_output_mgr_begin_preflight(m, "rt-lease-2", 2, &dv_mode, &err);
        if (re_ok) re_ok = yu_output_mgr_begin_apply(m, &err);
        if (re_ok) re_ok = yu_output_mgr_confirm_active(m, &dv_mode, &err);
        yu_overlay_compose_on_output_epoch_change(&yu->overlay_compose, m->output_epoch);
        bool snap_intact = yu_mode_same_timing(&m->initial_snapshot, &saved_initial) &&
                           m->initial_snapshot.hdr == saved_initial.hdr &&
                           m->initial_snapshot_latched;
        ok = re_ok && snap_intact;
        note = ok ? "menu_roundtrip_initial_snapshot_intact" : "menu_roundtrip_failed";
    } else if (strcmp(ev, "overlay_popup_toggle") == 0) {
        bool vis = true;
        get_bool_field(payload, "visible", &vis);
        const char *err = NULL;
        ok = yu_overlay_popup_toggle(&yu->overlay_compose, m, vis, &err);
        note = ok ? (vis ? "popup_shown_zero_mode_switch" : "popup_hidden_zero_mode_switch")
                  : (err ? err : "popup_toggle_failed");
    } else if (strcmp(ev, "overlay_seek_clear") == 0) {
        yu->timeline_epoch++;
        yu_output_mgr_handle_clock_event(m, YU_CLK_SEEK, now_ms);
        yu_overlay_compose_on_seek(&yu->overlay_compose, yu->timeline_epoch);
        m->layer_revision = yu->overlay_compose.layer_revision;
        ok = true;
        note = "overlay_seek_cleared_cache_invalidated";
    } else if (strcmp(ev, "overlay_segment_clear") == 0) {
        int64_t seg = (int64_t)yu->overlay_compose.source_segment + 1;
        get_int_field(payload, "source_segment", &seg);
        yu_overlay_compose_on_segment_change(&yu->overlay_compose, (uint64_t)(seg > 0 ? seg : 1));
        m->source_segment = yu->overlay_compose.source_segment;
        m->layer_revision = yu->overlay_compose.layer_revision;
        ok = true;
        note = "overlay_segment_cleared_cache_invalidated";
    } else {
        ok = yu_output_mgr_inject_sim_event(m, ev, now_ms, &note);
    }

    if (strcmp(ev, "eof") == 0 && ok)
        yu_lp_mark_eof(&yu->longplay, yu_monotonic_us());
    if (yu->output_epoch != m->output_epoch) {
        yu->output_epoch = m->output_epoch;
        yu_overlay_compose_on_output_epoch_change(&yu->overlay_compose, m->output_epoch);
    }
    if (m->tx_state == YU_OUT_RECOVERY_PENDING) {
        yu->lifecycle = YU_LIFECYCLE_RECOVERY_PENDING;
        snprintf(yu->recovery_phase, sizeof(yu->recovery_phase), "recovery_pending");
    } else if (yu->lifecycle == YU_LIFECYCLE_RECOVERY_PENDING) {
        yu->lifecycle = YU_LIFECYCLE_ACTIVE;
        snprintf(yu->recovery_phase, sizeof(yu->recovery_phase), "restored");
    }
    yu_session_bump_revision(mpctx);

    struct mpv_node res = {0};
    node_init(&res, MPV_FORMAT_NODE_MAP, NULL);
    node_map_add_flag(&res, "event_accepted", ok);
    node_map_add_string(&res, "event", ev);
    node_map_add_string(&res, "note", note ? note : "");
    node_map_add_flag(&res, "simulated", true);
    node_map_add_string(&res, "transaction_state", yu_output_tx_state_name(m->tx_state));
    node_map_add_string(&res, "present_result", yu_present_result_name(m->present_result));
    node_map_add_string(&res, "recovery_state", yu_recovery_state_name(m->recovery_state));
    node_map_add_int64(&res, "output_epoch", (int64_t)m->output_epoch);
    node_map_add_int64(&res, "refresh_match_set_count", (int64_t)m->refresh_match_set_count);
    node_map_add_int64(&res, "refresh_restore_set_count", (int64_t)m->refresh_restore_set_count);
    node_map_add_int64(&res, "signal_handshake_count", (int64_t)m->signal_handshake_count);

    record_and_reply(yu, out_result, session_id, operation_id, digest,
                     ok, ok ? "completed" : "rejected",
                     ok ? "OK" : "ERR_INVALID_REQUEST",
                     note ? note : "", &res, true);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_get_longplay_telemetry(struct MPContext *mpctx,
                                         const char *session_id,
                                         const char *operation_id,
                                         const struct mpv_node *payload,
                                         struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    bool include_frames = true;
    int64_t max_frames = YU_LP_RING_CAPACITY;
    if (payload && payload->format == MPV_FORMAT_NODE_MAP) {
        get_bool_field(payload, "include_frames", &include_frames);
        get_int_field(payload, "max_frames", &max_frames);
        if (max_frames < 0) max_frames = 0;
        if (max_frames > YU_LP_RING_CAPACITY) max_frames = YU_LP_RING_CAPACITY;
    }

    struct mpv_node res = {0};
    yu_build_longplay_telemetry_node(mpctx, include_frames, (size_t)max_frames, &res);
    init_envelope(out_result, true, "completed", "OK", "",
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision,
                  false, &res);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

static int handle_get_overlay_compose_state(struct MPContext *mpctx,
                                            const char *session_id,
                                            const char *operation_id,
                                            struct mpv_node *out_result)
{
    struct yu_session_ctx *yu = mpctx->yu_session;
    struct mpv_node res = {0};
    yu_build_overlay_compose_node(mpctx, &res);
    init_envelope(out_result, true, "completed", "OK", "",
                  session_id, operation_id,
                  yu->timeline_epoch, yu->output_epoch, yu->revision,
                  false, &res);
    talloc_free(res.u.list);
    return MPV_ERROR_SUCCESS;
}

int yu_control_execute(struct MPContext *mpctx,
                       const struct mpv_node *req,
                       struct mpv_node *out_result)
{
    if (!mpctx || !mpctx->yu_session) {
        init_envelope(out_result, false, "rejected", "ERR_CAPABILITY_UNAVAILABLE",
                      "yu-worker-mode is not enabled", "", "", 0, 0, 0, false, NULL);
        return MPV_ERROR_SUCCESS;
    }

    struct yu_session_ctx *yu = mpctx->yu_session;
    if (!req || req->format != MPV_FORMAT_NODE_MAP) {
        init_envelope(out_result, false, "rejected", "ERR_INVALID_REQUEST",
                      "yu-control argument must be a JSON object",
                      yu->session_id, "", yu->timeline_epoch, yu->output_epoch,
                      yu->revision, false, NULL);
        return MPV_ERROR_SUCCESS;
    }

    const char *action = get_str_field(req, "action");
    const char *session_id = get_str_field(req, "session_id");
    const char *operation_id = get_str_field(req, "operation_id");
    struct mpv_node *payload = node_map_get((struct mpv_node *)req, "payload");

    if (!action || !action[0] || !session_id || !operation_id ||
        !yu_validate_operation_id(operation_id)) {
        init_envelope(out_result, false, "rejected", "ERR_INVALID_REQUEST",
                      "missing or invalid action/session_id/operation_id",
                      session_id ? session_id : "",
                      operation_id ? operation_id : "",
                      yu->timeline_epoch, yu->output_epoch, yu->revision, false, NULL);
        return MPV_ERROR_SUCCESS;
    }

    if (strcmp(session_id, yu->session_id) != 0) {
        init_envelope(out_result, false, "rejected", "ERR_SESSION_MISMATCH",
                      "session_id does not match worker --yu-session-id",
                      session_id, operation_id,
                      yu->timeline_epoch, yu->output_epoch, yu->revision, false, NULL);
        return MPV_ERROR_SUCCESS;
    }

    bool is_read_only = (strcmp(action, "get-snapshot") == 0 ||
                         strcmp(action, "get-semantics") == 0 ||
                         strcmp(action, "disc-list-titles") == 0 ||
                         strcmp(action, "get-video-param-catalog") == 0 ||
                         strcmp(action, "get-longplay-telemetry") == 0 ||
                         strcmp(action, "get-overlay-compose-state") == 0);
    bool is_handshake = (strcmp(action, "handshake") == 0);
    bool is_begin_close = (strcmp(action, "begin-close") == 0);

    void *tmp = talloc_new(NULL);
    char *digest = yu_compute_canonical_digest(tmp, action, payload);

    // Check idempotency record for mutating actions.
    if (!is_read_only) {
        struct yu_idempotency_entry *existing =
            yu_idempotency_find(yu, session_id, operation_id);
        if (existing) {
            if (strcmp(existing->digest_hex, digest) == 0) {
                struct mpv_node saved_res = {0};
                parse_json_to_node(tmp, existing->result_json, &saved_res);
                bool ok = strcmp(existing->code, "OK") == 0;
                init_envelope(out_result, ok, existing->status, existing->code,
                              "idempotent replay", session_id, operation_id,
                              existing->timeline_epoch, existing->output_epoch,
                              existing->revision, true, &saved_res);
                talloc_free(tmp);
                return MPV_ERROR_SUCCESS;
            }
            init_envelope(out_result, false, "rejected", "ERR_IDEMPOTENCY_CONFLICT",
                          "operation_id already recorded with a different payload digest",
                          session_id, operation_id,
                          yu->timeline_epoch, yu->output_epoch, yu->revision, false, NULL);
            talloc_free(tmp);
            return MPV_ERROR_SUCCESS;
        }
    }

    // Check optional epoch preconditions.
    int64_t exp_tl = 0, exp_out = 0;
    if (get_int_field(req, "expected_timeline_epoch", &exp_tl) &&
        (uint64_t)exp_tl != yu->timeline_epoch) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_EPOCH_MISMATCH",
                         "expected_timeline_epoch does not match current timeline_epoch",
                         NULL, !is_read_only);
        talloc_free(tmp);
        return MPV_ERROR_SUCCESS;
    }
    if (get_int_field(req, "expected_output_epoch", &exp_out) &&
        (uint64_t)exp_out != yu->output_epoch) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_EPOCH_MISMATCH",
                         "expected_output_epoch does not match current output_epoch",
                         NULL, !is_read_only);
        talloc_free(tmp);
        return MPV_ERROR_SUCCESS;
    }

    // Freeze writes after begin-close.
    if (yu->closing && !is_read_only && !is_begin_close) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_CLOSING",
                         "session is closing; new writes are rejected",
                         NULL, true);
        talloc_free(tmp);
        return MPV_ERROR_SUCCESS;
    }

    // Require handshake before protected mutating actions.
    if (!yu->handshake_done && !is_handshake && !is_read_only && !is_begin_close) {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_HANDSHAKE_REQUIRED",
                         "handshake must complete before this action",
                         NULL, true);
        talloc_free(tmp);
        return MPV_ERROR_SUCCESS;
    }

    int rc;
    if (is_handshake) {
        rc = handle_handshake(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "get-semantics") == 0) {
        rc = handle_get_semantics(mpctx, session_id, operation_id, out_result);
    } else if (strcmp(action, "set-viewport") == 0) {
        rc = handle_set_viewport(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "push-input") == 0) {
        rc = handle_push_input(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "disc-open-intent") == 0) {
        rc = handle_disc_open_intent(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "disc-menu-failure-choice") == 0) {
        rc = handle_disc_menu_failure_choice(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "disc-list-titles") == 0) {
        rc = handle_disc_list_titles(mpctx, session_id, operation_id, payload, out_result);
    } else if (strcmp(action, "get-video-param-catalog") == 0) {
        rc = handle_get_video_param_catalog(mpctx, session_id, operation_id, payload, out_result);
    } else if (strcmp(action, "set-video-params") == 0) {
        rc = handle_set_video_params(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "set-audio-intent") == 0) {
        rc = handle_set_audio_intent(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "submit-rate-plan") == 0) {
        rc = handle_submit_rate_plan(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "output-sim-event") == 0) {
        rc = handle_output_sim_event(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "get-longplay-telemetry") == 0) {
        rc = handle_get_longplay_telemetry(mpctx, session_id, operation_id, payload, out_result);
    } else if (strcmp(action, "get-overlay-compose-state") == 0) {
        rc = handle_get_overlay_compose_state(mpctx, session_id, operation_id, out_result);
    } else if (is_read_only) {
        rc = handle_get_snapshot(mpctx, session_id, operation_id, payload, out_result);
    } else if (strcmp(action, "set-business-data") == 0) {
        rc = handle_set_business_data(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "set-preferences") == 0) {
        rc = handle_set_preferences(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "set-output-intent") == 0) {
        rc = handle_set_output_intent(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (strcmp(action, "ack-action") == 0) {
        rc = handle_ack_action(mpctx, session_id, operation_id, digest, payload, out_result);
    } else if (is_begin_close) {
        rc = handle_begin_close(mpctx, session_id, operation_id, digest, payload, out_result);
    } else {
        record_and_reply(yu, out_result, session_id, operation_id, digest,
                         false, "rejected", "ERR_INVALID_REQUEST",
                         "unknown yu-control action", NULL, true);
        rc = MPV_ERROR_SUCCESS;
    }

    talloc_free(tmp);
    return rc;
}
