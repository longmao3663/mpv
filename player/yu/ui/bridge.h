/*
 * This file is part of mpv (YU Player Core P2 native 4K UI).
 *
 * Strict narrow C ABI boundary (P2-contract-v1 / 02-统一4K原生UI架构.md).
 * - Pure C11/C++17 compatible header.
 * - Opaque handle, fixed-width fields, struct_size + abi_version on every struct.
 * - Zero STL types, C++ exceptions, or borrowed mpv pointers across the ABI.
 */

#ifndef MPV_PLAYER_YU_UI_BRIDGE_H
#define MPV_PLAYER_YU_UI_BRIDGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define YU_UI_ABI_MAJOR 1u
#define YU_UI_ABI_MINOR 1u
#define YU_UI_PACK_VERSION(maj, min) (((uint32_t)(maj) << 16) | (uint32_t)(min))
#define YU_UI_ABI_VERSION YU_UI_PACK_VERSION(YU_UI_ABI_MAJOR, YU_UI_ABI_MINOR)

/* Maximum 64-char session ID + mandatory trailing NUL terminator (REV-027). */
#define YU_UI_SESSION_ID_BUF_SIZE 65
#define YU_UI_BUFFER_BYTE_ALIGN   64
#define YU_UI_BUFFER_HEIGHT_ALIGN 32

#define YU_UI_CANVAS_WIDTH  3840
#define YU_UI_CANVAS_HEIGHT 2160
#define YU_UI_DEFAULT_REF_WHITE_NITS 203.0f
#define YU_UI_DEFAULT_MAX_CACHE_BYTES (128u * 1024u * 1024u)

typedef struct yu_ui_engine yu_ui_handle;

typedef enum yu_ui_status {
    YU_UI_OK = 0,
    YU_UI_ERR_INVALID_ARG = -1,
    YU_UI_ERR_ABI_MISMATCH = -2,
    YU_UI_ERR_NO_MEMORY = -3,
    YU_UI_ERR_QUEUE_FULL = -4,
    YU_UI_ERR_UNAVAILABLE = -5,
    YU_UI_ERR_SHUTTING_DOWN = -6,
    YU_UI_ERR_EXCEPTION = -7,
    YU_UI_ERR_BUSY = -8,
    YU_UI_ERR_STALE_GEOMETRY = -9,
} yu_ui_status_t;

typedef enum yu_ui_backend_kind {
    YU_UI_BACKEND_AUTO = 0,
    YU_UI_BACKEND_SOFTWARE = 1,
    YU_UI_BACKEND_DWRITE_D2D = 2,
} yu_ui_backend_kind_t;

typedef enum yu_ui_layer_visibility {
    YU_UI_LAYER_UNAVAILABLE = 0,
    YU_UI_LAYER_CLEAR = 1,
    YU_UI_LAYER_VISIBLE = 2,
} yu_ui_layer_visibility_t;

typedef enum yu_ui_pixel_format {
    YU_UI_PIXFMT_NONE = 0,
    YU_UI_PIXFMT_BGRA_PREMUL = 1, /* 32-bit B,G,R,A byte order, premultiplied alpha */
} yu_ui_pixel_format_t;

typedef enum yu_ui_color_primaries {
    YU_UI_PRIMARIES_BT709 = 1,
    YU_UI_PRIMARIES_BT2020 = 9,
} yu_ui_color_primaries_t;

typedef enum yu_ui_color_transfer {
    YU_UI_TRANSFER_SRGB = 13,
} yu_ui_color_transfer_t;

typedef enum yu_ui_input_source {
    YU_UI_INPUT_KEYBOARD = 0,
    YU_UI_INPUT_MOUSE = 1,
    YU_UI_INPUT_WHEEL = 2,
    YU_UI_INPUT_REMOTE = 3,
    YU_UI_INPUT_MEDIA_KEY = 4,
    YU_UI_INPUT_UIA = 5,
    YU_UI_INPUT_SYSTEM = 6,
} yu_ui_input_source_t;

typedef enum yu_ui_input_kind {
    YU_UI_EV_KEY_DOWN = 0,
    YU_UI_EV_KEY_UP = 1,
    YU_UI_EV_POINTER_MOVE = 2,
    YU_UI_EV_POINTER_DOWN = 3,
    YU_UI_EV_POINTER_UP = 4,
    YU_UI_EV_WHEEL = 5,
    YU_UI_EV_FOCUS_LOST = 6,
    YU_UI_EV_MONITOR_CHANGED = 7,
    YU_UI_EV_DISCONNECT = 8,
    YU_UI_EV_CANCEL_CAPTURE = 9,
    YU_UI_EV_EMERGENCY_EXIT = 10,
    YU_UI_EV_RETURN_DISC_FOCUS = 11,
    YU_UI_EV_SHOW_CONTROLS = 12,
    YU_UI_EV_INVOKE_CONTROL = 13,
    YU_UI_EV_SET_READER_FOCUS = 14,
} yu_ui_input_kind_t;

typedef enum yu_ui_key_code {
    YU_UI_KEY_NONE = 0,
    YU_UI_KEY_ENTER = 1,
    YU_UI_KEY_SPACE = 2,
    YU_UI_KEY_ESCAPE = 3,
    YU_UI_KEY_LEFT = 4,
    YU_UI_KEY_RIGHT = 5,
    YU_UI_KEY_UP = 6,
    YU_UI_KEY_DOWN = 7,
    YU_UI_KEY_MENU = 8,
    YU_UI_KEY_POPUP = 9,
    YU_UI_KEY_BACK = 10,
    YU_UI_KEY_PLAY_PAUSE = 11,
    YU_UI_KEY_SEEK_BACK = 12,
    YU_UI_KEY_SEEK_FWD = 13,
    YU_UI_KEY_VOLUME_UP = 14,
    YU_UI_KEY_VOLUME_DOWN = 15,
    YU_UI_KEY_MUTE = 16,
    YU_UI_KEY_FULLSCREEN = 17,
    YU_UI_KEY_COLOR_RED = 18,
    YU_UI_KEY_COLOR_GREEN = 19,
    YU_UI_KEY_COLOR_YELLOW = 20,
    YU_UI_KEY_COLOR_BLUE = 21,
    YU_UI_KEY_CONTROLS = 22,
} yu_ui_key_code_t;

typedef enum yu_ui_action_kind {
    YU_UI_ACT_NONE = 0,
    YU_UI_ACT_BACK = 1,
    YU_UI_ACT_EMERGENCY_EXIT = 2,
    YU_UI_ACT_TOGGLE_PAUSE = 3,
    YU_UI_ACT_SEEK_ABSOLUTE = 4,
    YU_UI_ACT_SEEK_RELATIVE = 5,
    YU_UI_ACT_SET_VOLUME = 6,
    YU_UI_ACT_TOGGLE_MUTE = 7,
    YU_UI_ACT_SELECT_AUDIO_TRACK = 8,
    YU_UI_ACT_SELECT_SUB_TRACK = 9,
    YU_UI_ACT_TOGGLE_SUB_VISIBILITY = 10,
    YU_UI_ACT_TOGGLE_FULLSCREEN = 11,
    YU_UI_ACT_DISC_NAV = 12,
    YU_UI_ACT_DISC_MOUSE = 13,
    YU_UI_ACT_RETURN_DISC_FOCUS = 14,
    YU_UI_ACT_APPLY_SETTING = 15,
    YU_UI_ACT_PERSIST_PREFERENCE = 16,
    YU_UI_ACT_OPEN_MODAL = 17,
    YU_UI_ACT_CLOSE_MODAL = 18,
    YU_UI_ACT_SHOW_TOAST = 19,
} yu_ui_action_kind_t;

typedef enum yu_ui_focus_owner {
    YU_UI_FOCUS_NONE = 0,
    YU_UI_FOCUS_CONTROLS = 1,
    YU_UI_FOCUS_DISC = 2,
    YU_UI_FOCUS_MODAL = 3,
} yu_ui_focus_owner_t;

typedef enum yu_ui_input_disposition {
    YU_UI_DISP_IGNORED = 0,
    YU_UI_DISP_CONTROL_ACTION = 1,
    YU_UI_DISP_DISC_HANDOFF = 2,
    YU_UI_DISP_SHORTCUT = 3,
    YU_UI_DISP_MODAL = 4,
    YU_UI_DISP_EMERGENCY = 5,
    YU_UI_DISP_DROPPED_STALE = 6,
    YU_UI_DISP_DROPPED_DUP = 7,
    YU_UI_DISP_CANCELED = 8,
} yu_ui_input_disposition_t;

typedef struct yu_utf8_view {
    const char *data;
    uint32_t len;
} yu_utf8_view_t;

typedef struct yu_ui_rect_i32 {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} yu_ui_rect_i32_t;

typedef struct yu_ui_action {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t session_epoch;
    uint64_t timeline_epoch;
    uint64_t geometry_revision;
    uint64_t sequence;
    uint32_t kind; /* yu_ui_action_kind_t */
    int32_t int_arg;
    double value;
    double x;
    double y;
    char key[64];
    char str_arg[128];
} yu_ui_action_t;

typedef struct yu_ui_callbacks {
    void *user_data;
    void (*post_action)(void *user_data, const yu_ui_action_t *action);
    void (*request_redraw)(void *user_data, uint64_t deadline_monotonic_us);
} yu_ui_callbacks_t;

typedef struct yu_ui_config {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t backend; /* yu_ui_backend_kind_t */
    uint32_t max_cache_bytes;
    int32_t canvas_width;
    int32_t canvas_height;
    float ref_white_nits;
    float text_scale;
    uint8_t reduce_motion;
    uint8_t high_contrast;
    uint8_t reserved[2];
    char session_id[YU_UI_SESSION_ID_BUF_SIZE];
    char locale[32];
    yu_ui_callbacks_t callbacks;
} yu_ui_config_t;

typedef struct yu_ui_track_info {
    int32_t id;
    uint8_t selected;
    uint8_t is_bitmap;
    uint8_t reserved[2];
    char lang[16];
    char title[64];
} yu_ui_track_info_t;

#define YU_UI_MAX_TRACKS 16

typedef struct yu_ui_state_snapshot {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t revision;
    uint64_t updated_monotonic_us;

    uint8_t paused;
    uint8_t muted;
    uint8_t eof;
    uint8_t fullscreen;
    uint8_t sub_visible;
    uint8_t disc_menu_visible;
    uint8_t disc_input_allowed;
    uint8_t disc_has_popup;
    uint8_t audio_passthrough;
    uint8_t tv_led_preferred;
    uint8_t fel_active;
    uint8_t receiver_confirmed;
    uint8_t reserved[4];

    double position_sec;
    double duration_sec;
    double volume;
    double sub_delay_sec;
    double audio_delay_sec;
    double av_delta_ms;
    uint8_t av_delta_valid;
    uint8_t reserved2[7];

    int32_t video_src_w;
    int32_t video_src_h;
    int32_t chapter_index;
    int32_t chapter_count;

    int32_t num_audio_tracks;
    int32_t num_sub_tracks;
    yu_ui_track_info_t audio_tracks[YU_UI_MAX_TRACKS];
    yu_ui_track_info_t sub_tracks[YU_UI_MAX_TRACKS];

    char session_id[YU_UI_SESSION_ID_BUF_SIZE];
    char title[192];
    char chapter_title[96];
    char source_kind[32];
    char nav_limitation[96];
    char dv_declared[48];
    char dv_bl_el[64];
    char dv_rpu_status[48];
    char mapper_name[48];
    char degrade_reason[96];
    char output_device[64];
    char output_mode[64];
    char output_eotf[32];
    char audio_format[32];
    char toast_message[128];
} yu_ui_state_snapshot_t;

typedef struct yu_ui_viewport {
    uint32_t struct_size;
    uint32_t abi_version;
    int32_t width_px;
    int32_t height_px;
    yu_ui_rect_i32_t video_rect_px;
    uint64_t geometry_revision;
    uint64_t output_epoch;
    double dpi_scale;
    float text_scale;
    uint8_t fullscreen;
    uint8_t reduce_motion;
    uint8_t high_contrast;
    uint8_t reserved;
} yu_ui_viewport_t;

typedef struct yu_ui_input_event {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t source;    /* yu_ui_input_source_t */
    uint32_t kind;      /* yu_ui_input_kind_t */
    uint32_t key_code;  /* yu_ui_key_code_t */
    uint32_t repeat;    /* 0 or 1 */
    uint64_t sequence;
    uint64_t geometry_revision;
    uint64_t timeline_epoch;
    uint64_t monotonic_us;
    double x_px;
    double y_px;
    double wheel_delta;
    char device_id[32];
    char control_id[64];
} yu_ui_input_event_t;

typedef struct yu_ui_input_result {
    uint32_t struct_size;
    uint32_t abi_version;
    uint8_t consumed;
    uint8_t controls_visible;
    uint8_t auto_hide_paused;
    uint8_t reserved;
    uint32_t disposition; /* yu_ui_input_disposition_t */
    uint32_t action_kind; /* yu_ui_action_kind_t */
    uint32_t focus_owner; /* yu_ui_focus_owner_t */
    uint64_t layer_revision;
    uint64_t action_count;
    uint64_t dropped_stale_inputs;
    char focus_id[64];
    char reason[96];
} yu_ui_input_result_t;

typedef struct yu_ui_layer yu_ui_layer_t;

typedef void (*yu_ui_layer_release_fn)(void *release_ctx, yu_ui_layer_t *layer);

struct yu_ui_layer {
    uint32_t struct_size;
    uint32_t abi_version;

    char session_id[YU_UI_SESSION_ID_BUF_SIZE];
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t geometry_revision;
    uint64_t layer_revision;
    uint64_t frame_key;
    uint64_t valid_from_us;
    uint64_t valid_until_us;

    uint32_t visibility; /* yu_ui_layer_visibility_t */
    int32_t z_order;
    int32_t canvas_w;
    int32_t canvas_h;
    yu_ui_rect_i32_t src_rect;
    yu_ui_rect_i32_t dst_rect;
    yu_ui_rect_i32_t dirty_rect;
    yu_ui_rect_i32_t clip_rect;

    uint32_t format;        /* yu_ui_pixel_format_t */
    uint32_t stride_bytes;
    uint32_t byte_align;
    int32_t alloc_height;
    uint64_t byte_length;
    uint8_t premultiplied;
    uint8_t reserved[3];
    uint32_t primaries;     /* yu_ui_color_primaries_t */
    uint32_t transfer;      /* yu_ui_color_transfer_t */
    float ref_white_nits;

    const uint8_t *pixels;
    yu_ui_layer_release_fn release_fn;
    void *release_ctx;
    uint64_t token;
};

typedef struct yu_ui_stats {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t layer_revision;
    uint64_t geometry_revision;
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    uint64_t active_vo_refs;
    uint64_t rendered_frames;
    uint64_t skipped_frames;
    uint64_t action_count;
    uint64_t dropped_stale_inputs;
    uint64_t dropped_dup_inputs;
    uint64_t cache_bytes;
    uint64_t cache_budget_bytes;
    double last_media_pts;
    double scale;
    double offset_x;
    double offset_y;
    int32_t canvas_w;
    int32_t canvas_h;
    int32_t viewport_w;
    int32_t viewport_h;
    uint8_t controls_visible;
    uint8_t suspended_zero_size;
    uint8_t auto_hide_paused;
    uint8_t compact_mode;
    uint8_t media_pts_frozen;
    uint8_t reserved[3];
    uint32_t focus_owner;
    char focus_id[64];
} yu_ui_stats_t;

yu_ui_status_t yu_ui_create(const yu_ui_config_t *config, yu_ui_handle **out_handle);
void yu_ui_destroy(yu_ui_handle *handle);
/* Bounded teardown helper (used by core and ASan timeout tests; REV-005). */
void yu_ui_destroy_with_timeout_ms(yu_ui_handle *handle, uint32_t timeout_ms);

yu_ui_status_t yu_ui_publish_state(yu_ui_handle *handle,
                                   const yu_ui_state_snapshot_t *snapshot);
yu_ui_status_t yu_ui_set_viewport(yu_ui_handle *handle,
                                  const yu_ui_viewport_t *viewport);
yu_ui_status_t yu_ui_push_input(yu_ui_handle *handle,
                                const yu_ui_input_event_t *event,
                                yu_ui_input_result_t *out_result);

yu_ui_status_t yu_ui_acquire_layer(yu_ui_handle *handle,
                                   uint64_t frame_key,
                                   uint64_t geometry_revision,
                                   yu_ui_layer_t *out_layer);
void yu_ui_release_layer(yu_ui_handle *handle, yu_ui_layer_t *layer);

yu_ui_status_t yu_ui_get_semantics_json(yu_ui_handle *handle,
                                        char *buf,
                                        uint32_t cap,
                                        uint32_t *out_len);
yu_ui_status_t yu_ui_get_stats(yu_ui_handle *handle, yu_ui_stats_t *out_stats);
yu_ui_status_t yu_ui_tick(yu_ui_handle *handle, uint64_t now_monotonic_us);

/* Test/diagnostic hook: verifies C++ exception boundary conversion to status code. */
yu_ui_status_t yu_ui_test_fault_boundary(yu_ui_handle *handle, int32_t fault_mode);
/* Test/diagnostic hook: reports single-render-thread invariant & active VO borrows. */
yu_ui_status_t yu_ui_test_get_diagnostics(yu_ui_handle *handle,
                                          uint64_t *out_render_thread_violations,
                                          uint64_t *out_active_vo_refs,
                                          int32_t *out_last_thread_error);

#ifdef __cplusplus
}
#endif

#endif /* MPV_PLAYER_YU_UI_BRIDGE_H */
