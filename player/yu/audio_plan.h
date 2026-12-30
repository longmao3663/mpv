/*
 * Cinema audio passthrough policy, WASAPI plan, receipt, and clock sample
 * (06 §6.1–§6.3 / P4D / P4-09 / R11).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bitmask of user-allowed passthrough formats. */
#define YU_AUDIO_FMT_AC3    (1u << 0)
#define YU_AUDIO_FMT_EAC3   (1u << 1)
#define YU_AUDIO_FMT_DTS    (1u << 2)
#define YU_AUDIO_FMT_DTS_HD (1u << 3)
#define YU_AUDIO_FMT_TRUEHD (1u << 4)
#define YU_AUDIO_FMT_ALL    (YU_AUDIO_FMT_AC3 | YU_AUDIO_FMT_EAC3 | \
                             YU_AUDIO_FMT_DTS | YU_AUDIO_FMT_DTS_HD | \
                             YU_AUDIO_FMT_TRUEHD)

enum yu_audio_codec {
    YU_ACODEC_UNKNOWN = 0,
    YU_ACODEC_AAC,
    YU_ACODEC_MP3,
    YU_ACODEC_FLAC,
    YU_ACODEC_LPCM,
    YU_ACODEC_AC3,
    YU_ACODEC_EAC3,
    YU_ACODEC_DTS,     /* DTS core only — MUST NOT count as DTS-HD. */
    YU_ACODEC_DTS_HD,  /* DTS-HD MA / DTS:X */
    YU_ACODEC_TRUEHD,
};

enum yu_audio_rebuild_stage {
    YU_AREBUILD_IDLE = 0,
    YU_AREBUILD_PROBING,
    YU_AREBUILD_REBUILDING,
    YU_AREBUILD_READY,
    YU_AREBUILD_FALLBACK_PCM,
    YU_AREBUILD_FAILED,
};

enum yu_audio_sync_state {
    YU_ASYNC_UNKNOWN = 0,
    YU_ASYNC_TRACKING,
    YU_ASYNC_PASSTHROUGH_MASTER,
    YU_ASYNC_VIDEO_ONLY,
    YU_ASYNC_PAUSED,
};

struct yu_audio_intent {
    bool passthrough_enabled;
    uint32_t allowed_formats_mask;
    char device_preference[128];
    double volume;
    bool mute;
    int64_t delay_ms;
    int64_t preference_revision;
};

struct yu_audio_endpoint_caps {
    char endpoint_id[128];
    uint64_t endpoint_version;
    bool pcm_available;
    uint32_t supported_passthrough_mask;
    bool reject_current_attempt;
    const char *ao_driver;
};

struct yu_audio_plan {
    uint64_t timeline_epoch;
    int track_id;
    bool is_transcoded;
    enum yu_audio_codec codec;
    char endpoint_id[128];
    uint64_t endpoint_version;
    bool want_passthrough;
    const char *target_format;
    const char *fallback_reason;
};

struct yu_audio_receipt {
    uint64_t audio_epoch;
    char ao_driver[32];
    char endpoint_id[128];
    uint64_t endpoint_version;
    enum yu_audio_codec codec;
    int64_t sample_rate;
    char channel_layout[32];
    char sample_or_spdif_format[48];
    bool passthrough_requested;
    bool passthrough_active;
    uint32_t allowed_formats_mask;
    const char *fallback_reason;
    bool has_av_delta;
    double av_delta_ms;
    enum yu_audio_sync_state sync_state;
    enum yu_audio_rebuild_stage rebuild_stage;
    bool volume_controllable;
    bool retry_suppressed;
};

struct yu_audio_clock_sample {
    uint64_t monotonic_us;
    bool valid;
    bool has_audio_clock;
    double written_audio_pts;
    double playing_audio_pts;
    double audio_delay_sec;
    double video_pts;
    double user_delay_sec;
    uint64_t present_seq;
};

/* Failure retry suppression key: same endpoint + version + codec + prefs. */
struct yu_audio_retry_guard {
    bool last_failed;
    char endpoint_id[128];
    uint64_t endpoint_version;
    enum yu_audio_codec codec;
    uint32_t allowed_mask;
    bool passthrough_enabled;
    const char *last_reason;
};

void yu_audio_intent_init_default(struct yu_audio_intent *intent);
uint32_t yu_audio_format_bit(const char *name);
enum yu_audio_codec yu_audio_parse_codec(const char *name);
const char *yu_audio_codec_name(enum yu_audio_codec c);
const char *yu_audio_rebuild_stage_name(enum yu_audio_rebuild_stage s);
const char *yu_audio_sync_state_name(enum yu_audio_sync_state s);

/* Pure evaluation: NEVER mutates `intent` on endpoint refusal or failure. */
struct yu_audio_plan yu_audio_build_plan(const struct yu_audio_intent *intent,
                                         const struct yu_audio_endpoint_caps *ep,
                                         uint64_t timeline_epoch,
                                         int track_id,
                                         enum yu_audio_codec codec,
                                         bool is_transcoded);

void yu_audio_evaluate_receipt(const struct yu_audio_intent *intent,
                               const struct yu_audio_plan *plan,
                               const struct yu_audio_endpoint_caps *ep,
                               const struct yu_audio_clock_sample *clock,
                               bool paused,
                               struct yu_audio_retry_guard *guard,
                               struct yu_audio_receipt *receipt);

#ifdef __cplusplus
}
#endif
