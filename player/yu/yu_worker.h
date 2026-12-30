/*
 * This file is part of mpv (YU Player Core P1 worker extensions).
 *
 * mpv is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef MPV_PLAYER_YU_WORKER_H
#define MPV_PLAYER_YU_WORKER_H

#include <stdbool.h>
#include <stdint.h>

#include <mpv/client.h>

#include "misc/bstr.h"
#include "osdep/threads.h"
#include "player/yu/audio_plan.h"
#include "player/yu/longplay_telemetry.h"
#include "player/yu/output_manager.h"
#include "player/yu/overlay_compose.h"
#include "video/dv_core/decode_policy.h"
#include "video/dv_core/param_catalog.h"
#include "video/dv_core/policy.h"

#define YU_PROTOCOL_MAJOR 1
#define YU_PROTOCOL_MINOR 0
#define YU_IPC_MAX_LINE_BYTES 65536
#define YU_IDEMPOTENCY_CAPACITY 512
#define YU_UI_ACTION_QUEUE_CAP 64
#ifndef YU_WORKER_BUILD_ID
#define YU_WORKER_BUILD_ID "mpv-yu-worker-dev"
#endif

struct MPContext;
struct MPOpts;
struct m_property;

enum yu_lifecycle {
    YU_LIFECYCLE_STARTING = 0,
    YU_LIFECYCLE_CONNECTING,
    YU_LIFECYCLE_OPENING,
    YU_LIFECYCLE_ACTIVE,
    YU_LIFECYCLE_RECONFIGURING,
    YU_LIFECYCLE_CLOSING,
    YU_LIFECYCLE_RECOVERY_PENDING,
    YU_LIFECYCLE_CLOSED,
};

struct yu_idempotency_entry {
    bool used;
    char session_id[96];
    char operation_id[128];
    char digest_hex[65];
    char status[24];
    char code[48];
    char message[256];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t revision;
    char *result_json; // talloc-allocated under session ctx
};

struct yu_pending_action {
    char action_id[128];
    char kind[64];
    bool acked;
    char outcome[24];
    char error_code[48];
    int64_t preference_revision;
};

struct yu_ui_engine;

struct yu_queued_ui_action {
    uint64_t sequence;
    uint32_t kind;
    int32_t int_arg;
    double value;
    double x;
    double y;
    char key[64];
    char str_arg[128];
};

struct yu_session_ctx {
    struct MPContext *mpctx;
    bool worker_mode;
    int64_t controller_pid;
    uint64_t worker_start_time_ns;
    char session_id[96];

    enum yu_lifecycle lifecycle;
    bool handshake_done;
    bool closing;
    char close_reason[32];

    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t revision;
    uint64_t audio_epoch;

    int64_t business_revision;
    int64_t preference_revision;
    int64_t intent_revision;

    char title[256];
    char media_identity[256];
    char source_kind[32];
    char locale[32];
    double resume_position_sec;
    bool auto_play;

    bool auto_match_source_frame_rate;
    char dv_mode[32];
    bool audio_passthrough;
    char audio_output_device[128];
    char decode_mode[32];

    bool fullscreen_intent;
    bool tv_led_preferred;
    int64_t viewport_width_px;
    int64_t viewport_height_px;
    int64_t geometry_revision;
    double dpi_scale;

    double last_confirmed_position_sec;
    char error_stage[64];
    char error_code[64];

    char last_op_id[128];
    char last_op_status[24];
    char last_op_code[48];

    char recovery_phase[32];

    struct yu_pending_action *pending_actions;
    int num_pending_actions;

    struct yu_idempotency_entry idempotency[YU_IDEMPOTENCY_CAPACITY];
    size_t idempotency_next;

    // P2 native 4K UI engine (owned when worker_mode == true)
    struct yu_ui_engine *ui;
    uint64_t ui_frame_key;
    uint64_t ui_last_uploaded_rev;
    uint64_t ui_last_action_count;
    bool ui_pts_frozen_observed;
    // REV-006: bounded core action execution queue + feedback counters
    mp_mutex ui_action_lock;
    bool ui_action_lock_init;
    struct yu_queued_ui_action ui_action_queue[YU_UI_ACTION_QUEUE_CAP];
    int ui_action_head;
    int ui_action_tail;
    int ui_action_count;
    uint64_t ui_actions_executed;
    uint64_t ui_actions_failed;
    uint64_t ui_actions_dropped;
    bool ui_layer_dirty;
    char ui_last_executed_action[64];
    char ui_last_action_status[32];

    // P3 Blu-ray disc navigation & separated state snapshot
    char disc_requested_entry[32];
    char disc_actual_entry[32];
    char disc_device_path[1024];
    bool disc_bdj_detected;
    bool disc_libjvm_detected;
    bool disc_bdj_handled;
    char disc_jar_status[32];
    char disc_failure_stage[32];
    char disc_failure_id[64];
    bool disc_failure_retryable;
    bool disc_failure_can_main_title;
    bool disc_failure_decided;
    char disc_failure_winner[24];
    uint64_t disc_failure_seq;
    bool disc_menu_visible;
    bool disc_popup_available;
    char disc_focus_owner[16];
    char disc_still_mode[16];
    char disc_id[65];
    int disc_title;
    int disc_mpls;
    int disc_play_item;
    int disc_clip_index;
    int disc_angle;
    int disc_chapter;
    int64_t disc_playlist_time_ms;
    uint64_t disc_group_rev;
    uint64_t disc_source_segment;
    int disc_bl_pid;
    int disc_el_pid;
    char disc_dep_source[24];
    char disc_group_confidence[16];
    bool disc_selected_confirmed;
    char disc_degrade_reason[96];
    bool disc_edition_cleared_on_open;
    bool disc_menu_opt_enabled;

    // P4C video route, graded parameter catalog, and dv_video_state_v1 state
    struct dv_param_state video_params;
    struct dv_dual_decode_state decode_state;
    struct dv_render_decision render_decision;
    uint64_t video_picture_id;
    uint64_t video_stream_group_rev;
    enum dv_source_kind video_declared_source;
    enum dv_source_kind video_actual_source;
    enum dv_transfer_kind video_bl_transfer;
    enum dv_transfer_kind video_el_transfer;
    bool video_paired;
    enum dv_pair_key_kind video_pair_key;
    bool video_rpu_valid;
    enum dv_rpu_origin video_rpu_origin;
    enum dv_el_type video_el_type;
    bool video_residual_submitted;
    bool video_residual_applied_known;
    bool video_residual_applied;
    char video_degrade_reason[96];

    // P4D cinema audio R11 intent, endpoint, retry guard, and receipt
    struct yu_audio_intent audio_intent;
    struct yu_audio_endpoint_caps audio_endpoint;
    struct yu_audio_retry_guard audio_retry_guard;
    struct yu_audio_receipt audio_receipt;
    enum yu_audio_codec audio_codec;
    bool audio_sim_active;

    // P5A/P5B DisplayOutputManager, single Present fence & R12 refresh state
    struct yu_output_manager output_mgr;

    // P5C Longplay W-04 telemetry & W-05 decoupled recovery audit
    struct yu_longplay_telemetry longplay;

    // P6A+P6B Source-domain overlay compose, pause redraw & mode transitions
    struct yu_overlay_compose_ctx overlay_compose;
    float *overlay_sim_src_buf;
    uint32_t overlay_sim_w;
    uint32_t overlay_sim_h;
};

// Validation helpers
bool yu_validate_session_id(const char *id);
bool yu_validate_operation_id(const char *id);
bool yu_validate_local_media_path(const char *path);
const char *yu_lifecycle_name(enum yu_lifecycle lc);
uint64_t yu_monotonic_us(void);

// Session lifecycle
bool yu_session_is_worker_opts(const struct MPOpts *opts);
int yu_session_init(struct MPContext *mpctx);
void yu_session_uninit(struct MPContext *mpctx);
bool yu_session_is_active_worker(const struct MPContext *mpctx);
bool yu_session_is_handshake_done(const struct MPContext *mpctx);
bool yu_session_is_closing(const struct MPContext *mpctx);
void yu_session_bump_revision(struct MPContext *mpctx);
void yu_session_on_loadfile(struct MPContext *mpctx);
void yu_session_on_seek(struct MPContext *mpctx);
void yu_session_on_file_loaded(struct MPContext *mpctx);
void yu_session_on_eof(struct MPContext *mpctx);

// Idempotency helpers
struct yu_idempotency_entry *yu_idempotency_find(struct yu_session_ctx *yu,
                                                 const char *session_id,
                                                 const char *operation_id);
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
                           const struct mpv_node *result);
char *yu_compute_canonical_digest(void *ta_ctx,
                                  const char *action,
                                  const struct mpv_node *payload);

// P2 native 4K UI adapter (implemented in player/yu/ui_adapter.c)
void yu_ui_mpv_init(struct MPContext *mpctx);
void yu_ui_mpv_uninit(struct MPContext *mpctx);
void yu_ui_mpv_publish_state(struct MPContext *mpctx);
void yu_ui_mpv_sync_osd(struct MPContext *mpctx);
void yu_ui_mpv_consume_pending_layer(struct MPContext *mpctx);
void yu_ui_mpv_drain_actions(struct MPContext *mpctx);

// P3 disc state sync (called from player/discnav.c)
struct stream_nav_state;
void yu_session_sync_disc_state(struct MPContext *mpctx,
                                const struct stream_nav_state *nav,
                                bool menu_visible);

// Control command handler (executes under MPContext dispatch lock)
int yu_control_execute(struct MPContext *mpctx,
                       const struct mpv_node *req,
                       struct mpv_node *out_result);

// Snapshot builders (caller receives talloc-owned node in *out)
void yu_build_session_state_node(struct MPContext *mpctx, struct mpv_node *out);
void yu_build_disc_state_node(struct MPContext *mpctx, struct mpv_node *out);
void yu_build_video_state_node(struct MPContext *mpctx, struct mpv_node *out);
void yu_build_output_state_node(struct MPContext *mpctx, struct mpv_node *out);
void yu_build_longplay_telemetry_node(struct MPContext *mpctx,
                                      bool include_frames,
                                      size_t max_frames,
                                      struct mpv_node *out);
void yu_build_overlay_compose_node(struct MPContext *mpctx, struct mpv_node *out);
void yu_build_placeholder_state_node(struct MPContext *mpctx, struct mpv_node *out);
void yu_build_four_domain_snapshot_node(struct MPContext *mpctx, struct mpv_node *out);

// P4C/P4D state refresh helpers
void yu_session_refresh_video_route(struct MPContext *mpctx);
void yu_session_refresh_audio_state(struct MPContext *mpctx, bool paused);

// mpv read-only properties
int yu_property_session_state(void *ctx, struct m_property *prop, int action, void *arg);
int yu_property_disc_state(void *ctx, struct m_property *prop, int action, void *arg);
int yu_property_video_state(void *ctx, struct m_property *prop, int action, void *arg);
int yu_property_output_state(void *ctx, struct m_property *prop, int action, void *arg);

#endif
