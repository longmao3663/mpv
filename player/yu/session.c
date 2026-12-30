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
    // Reject URL schemes except Windows drive letters (e.g. C:\...) and P1-safe file://
    const char *scheme = strstr(path, "://");
    if (scheme) {
        size_t slen = (size_t)(scheme - path);
        if (slen == 4 && strncasecmp(path, "file", 4) == 0)
            return true;
        // Reject remote, script, and virtual/unsafe protocols in P1.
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

    mpctx->yu_session = yu;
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
    double pos = get_playback_time(mpctx);
    if (pos != MP_NOPTS_VALUE && pos >= 0)
        yu->last_confirmed_position_sec = pos;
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

    char *buf = talloc_strdup(yu, "");
    if (result && result->format != MPV_FORMAT_NONE) {
        json_write(&buf, (struct mpv_node *)result);
    } else {
        buf = talloc_strdup(yu, "{}");
    }
    e->result_json = buf;

    snprintf(yu->last_op_id, sizeof(yu->last_op_id), "%s", operation_id);
    snprintf(yu->last_op_status, sizeof(yu->last_op_status), "%s", e->status);
    snprintf(yu->last_op_code, sizeof(yu->last_op_code), "%s", e->code);
}
