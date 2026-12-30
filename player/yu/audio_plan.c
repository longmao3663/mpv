/*
 * Cinema audio passthrough policy, WASAPI plan, receipt, and clock sample
 * (06 §6.1–§6.3 / P4D / P4-09 / R11).
 */
#include "player/yu/audio_plan.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void yu_audio_intent_init_default(struct yu_audio_intent *intent)
{
    if (!intent)
        return;
    memset(intent, 0, sizeof(*intent));
    intent->passthrough_enabled = false;
    intent->allowed_formats_mask = YU_AUDIO_FMT_ALL;
    snprintf(intent->device_preference, sizeof(intent->device_preference), "auto");
    intent->volume = 100.0;
    intent->mute = false;
    intent->delay_ms = 0;
    intent->preference_revision = 0;
}

uint32_t yu_audio_format_bit(const char *name)
{
    if (!name || !name[0])
        return 0;
    if (strcmp(name, "ac3") == 0)    return YU_AUDIO_FMT_AC3;
    if (strcmp(name, "eac3") == 0)   return YU_AUDIO_FMT_EAC3;
    if (strcmp(name, "dts") == 0)    return YU_AUDIO_FMT_DTS;
    if (strcmp(name, "dts-hd") == 0) return YU_AUDIO_FMT_DTS_HD;
    if (strcmp(name, "truehd") == 0) return YU_AUDIO_FMT_TRUEHD;
    return 0;
}

enum yu_audio_codec yu_audio_parse_codec(const char *name)
{
    if (!name || !name[0])
        return YU_ACODEC_UNKNOWN;
    if (strcmp(name, "aac") == 0)    return YU_ACODEC_AAC;
    if (strcmp(name, "mp3") == 0)    return YU_ACODEC_MP3;
    if (strcmp(name, "flac") == 0)   return YU_ACODEC_FLAC;
    if (strcmp(name, "lpcm") == 0 || strcmp(name, "pcm") == 0)
        return YU_ACODEC_LPCM;
    if (strcmp(name, "ac3") == 0)    return YU_ACODEC_AC3;
    if (strcmp(name, "eac3") == 0)   return YU_ACODEC_EAC3;
    if (strcmp(name, "dts") == 0)    return YU_ACODEC_DTS;
    if (strcmp(name, "dts-hd") == 0 || strcmp(name, "dtshd") == 0 ||
        strcmp(name, "dts-hd-ma") == 0)
        return YU_ACODEC_DTS_HD;
    if (strcmp(name, "truehd") == 0) return YU_ACODEC_TRUEHD;
    return YU_ACODEC_UNKNOWN;
}

const char *yu_audio_codec_name(enum yu_audio_codec c)
{
    switch (c) {
    case YU_ACODEC_AAC:     return "aac";
    case YU_ACODEC_MP3:     return "mp3";
    case YU_ACODEC_FLAC:    return "flac";
    case YU_ACODEC_LPCM:    return "lpcm";
    case YU_ACODEC_AC3:     return "ac3";
    case YU_ACODEC_EAC3:    return "eac3";
    case YU_ACODEC_DTS:     return "dts";
    case YU_ACODEC_DTS_HD:  return "dts-hd";
    case YU_ACODEC_TRUEHD:  return "truehd";
    case YU_ACODEC_UNKNOWN:
    default:                return "unknown";
    }
}

const char *yu_audio_rebuild_stage_name(enum yu_audio_rebuild_stage s)
{
    switch (s) {
    case YU_AREBUILD_IDLE:         return "idle";
    case YU_AREBUILD_PROBING:      return "probing";
    case YU_AREBUILD_REBUILDING:   return "rebuilding";
    case YU_AREBUILD_READY:        return "ready";
    case YU_AREBUILD_FALLBACK_PCM: return "fallback_pcm";
    case YU_AREBUILD_FAILED:       return "failed";
    default:                       return "idle";
    }
}

const char *yu_audio_sync_state_name(enum yu_audio_sync_state s)
{
    switch (s) {
    case YU_ASYNC_TRACKING:           return "tracking";
    case YU_ASYNC_PASSTHROUGH_MASTER: return "passthrough_master";
    case YU_ASYNC_VIDEO_ONLY:         return "video_only";
    case YU_ASYNC_PAUSED:             return "paused";
    case YU_ASYNC_UNKNOWN:
    default:                          return "unknown";
    }
}

static uint32_t codec_to_passthrough_bit(enum yu_audio_codec c)
{
    switch (c) {
    case YU_ACODEC_AC3:    return YU_AUDIO_FMT_AC3;
    case YU_ACODEC_EAC3:   return YU_AUDIO_FMT_EAC3;
    case YU_ACODEC_DTS:    return YU_AUDIO_FMT_DTS;
    case YU_ACODEC_DTS_HD: return YU_AUDIO_FMT_DTS_HD;
    case YU_ACODEC_TRUEHD: return YU_AUDIO_FMT_TRUEHD;
    default:               return 0;
    }
}

static const char *codec_spdif_format(enum yu_audio_codec c)
{
    switch (c) {
    case YU_ACODEC_AC3:    return "spdif_ac3";
    case YU_ACODEC_EAC3:   return "spdif_eac3";
    case YU_ACODEC_DTS:    return "spdif_dts";
    case YU_ACODEC_DTS_HD: return "spdif_dts_hd";
    case YU_ACODEC_TRUEHD: return "spdif_truehd";
    default:               return "pcm_s32le";
    }
}

struct yu_audio_plan yu_audio_build_plan(const struct yu_audio_intent *intent,
                                         const struct yu_audio_endpoint_caps *ep,
                                         uint64_t timeline_epoch,
                                         int track_id,
                                         enum yu_audio_codec codec,
                                         bool is_transcoded)
{
    struct yu_audio_plan plan;
    memset(&plan, 0, sizeof(plan));
    plan.timeline_epoch = timeline_epoch;
    plan.track_id = track_id;
    plan.codec = codec;
    plan.is_transcoded = is_transcoded;
    plan.target_format = "pcm_s32le";

    if (ep && ep->endpoint_id[0])
        snprintf(plan.endpoint_id, sizeof(plan.endpoint_id), "%s", ep->endpoint_id);
    else
        snprintf(plan.endpoint_id, sizeof(plan.endpoint_id), "unknown");
    plan.endpoint_version = ep ? ep->endpoint_version : 0;

    if (!intent || !intent->passthrough_enabled) {
        plan.want_passthrough = false;
        plan.fallback_reason = NULL;
        return plan;
    }

    if (is_transcoded) {
        plan.want_passthrough = false;
        plan.fallback_reason = "transcoded_track_must_use_pcm";
        return plan;
    }

    /* Non-compressed codecs (AAC/MP3/FLAC/LPCM) NEVER pass through. */
    uint32_t bit = codec_to_passthrough_bit(codec);
    if (bit == 0) {
        plan.want_passthrough = false;
        plan.fallback_reason = NULL;
        return plan;
    }

    /* Per-format check — strictly distinguishes DTS core vs DTS-HD MA. */
    if ((intent->allowed_formats_mask & bit) == 0) {
        plan.want_passthrough = false;
        plan.fallback_reason = "format_disabled_by_user";
        return plan;
    }

    if (ep && ep->reject_current_attempt) {
        plan.want_passthrough = false;
        plan.fallback_reason = "endpoint_rejected_passthrough";
        return plan;
    }

    if (ep && (ep->supported_passthrough_mask & bit) == 0) {
        plan.want_passthrough = false;
        plan.fallback_reason = "endpoint_unsupported_format";
        return plan;
    }

    plan.want_passthrough = true;
    plan.target_format = codec_spdif_format(codec);
    plan.fallback_reason = NULL;
    return plan;
}

static bool same_retry_signature(const struct yu_audio_retry_guard *g,
                                 const struct yu_audio_intent *intent,
                                 const struct yu_audio_plan *plan)
{
    if (!g || !g->last_failed || !intent || !plan)
        return false;
    return strcmp(g->endpoint_id, plan->endpoint_id) == 0 &&
           g->endpoint_version == plan->endpoint_version &&
           g->codec == plan->codec &&
           g->allowed_mask == intent->allowed_formats_mask &&
           g->passthrough_enabled == intent->passthrough_enabled;
}

void yu_audio_evaluate_receipt(const struct yu_audio_intent *intent,
                               const struct yu_audio_plan *plan,
                               const struct yu_audio_endpoint_caps *ep,
                               const struct yu_audio_clock_sample *clock,
                               bool paused,
                               struct yu_audio_retry_guard *guard,
                               struct yu_audio_receipt *receipt)
{
    if (!intent || !plan || !receipt)
        return;

    uint64_t next_epoch = receipt->audio_epoch == 0 ? 1 : receipt->audio_epoch + 1;
    bool prev_active = receipt->passthrough_active;
    enum yu_audio_codec prev_codec = receipt->codec;
    char prev_ep[128];
    snprintf(prev_ep, sizeof(prev_ep), "%s", receipt->endpoint_id);
    uint64_t prev_ep_ver = receipt->endpoint_version;

    receipt->codec = plan->codec;
    receipt->endpoint_version = plan->endpoint_version;
    snprintf(receipt->endpoint_id, sizeof(receipt->endpoint_id), "%s", plan->endpoint_id);
    snprintf(receipt->ao_driver, sizeof(receipt->ao_driver), "%s",
             (ep && ep->ao_driver && ep->ao_driver[0]) ? ep->ao_driver : "auto");

    /* User preferences MUST ALWAYS reflect original intent — never overwritten. */
    receipt->passthrough_requested = intent->passthrough_enabled;
    receipt->allowed_formats_mask = intent->allowed_formats_mask;
    receipt->retry_suppressed = false;

    bool ep_rejected = ep && ep->reject_current_attempt;
    bool pcm_ok = !ep || ep->pcm_available;

    /* Suppress retry loop when endpoint + version + codec + prefs match a prior failure. */
    if (guard && intent->passthrough_enabled && same_retry_signature(guard, intent, plan) &&
        (plan->want_passthrough || ep_rejected)) {
        receipt->passthrough_active = false;
        receipt->retry_suppressed = true;
        receipt->rebuild_stage = pcm_ok ? YU_AREBUILD_FALLBACK_PCM : YU_AREBUILD_FAILED;
        receipt->fallback_reason = guard->last_reason ? guard->last_reason
                                                      : "retry_suppressed_same_endpoint";
        snprintf(receipt->sample_or_spdif_format, sizeof(receipt->sample_or_spdif_format),
                 "pcm_s32le");
        receipt->volume_controllable = pcm_ok;
    } else if (plan->want_passthrough) {
        receipt->passthrough_active = true;
        receipt->rebuild_stage = YU_AREBUILD_READY;
        receipt->fallback_reason = NULL;
        snprintf(receipt->sample_or_spdif_format, sizeof(receipt->sample_or_spdif_format),
                 "%s", plan->target_format);
        receipt->volume_controllable = false; /* Never apply PCM volume to bitstream. */
        if (guard)
            memset(guard, 0, sizeof(*guard));
    } else if (!pcm_ok) {
        receipt->passthrough_active = false;
        receipt->rebuild_stage = YU_AREBUILD_FAILED;
        receipt->fallback_reason = "no_audio_endpoint_available";
        snprintf(receipt->sample_or_spdif_format, sizeof(receipt->sample_or_spdif_format),
                 "unknown");
        receipt->volume_controllable = false;
    } else {
        receipt->passthrough_active = false;
        receipt->rebuild_stage = plan->fallback_reason
            ? YU_AREBUILD_FALLBACK_PCM : YU_AREBUILD_READY;
        receipt->fallback_reason = plan->fallback_reason;
        snprintf(receipt->sample_or_spdif_format, sizeof(receipt->sample_or_spdif_format),
                 "pcm_s32le");
        receipt->volume_controllable = true;

        if (guard && ep_rejected && intent->passthrough_enabled) {
            guard->last_failed = true;
            snprintf(guard->endpoint_id, sizeof(guard->endpoint_id), "%s", plan->endpoint_id);
            guard->endpoint_version = plan->endpoint_version;
            guard->codec = plan->codec;
            guard->allowed_mask = intent->allowed_formats_mask;
            guard->passthrough_enabled = intent->passthrough_enabled;
            guard->last_reason = plan->fallback_reason;
        }
    }

    if (receipt->audio_epoch == 0 ||
        prev_active != receipt->passthrough_active ||
        prev_codec != receipt->codec ||
        prev_ep_ver != receipt->endpoint_version ||
        strcmp(prev_ep, receipt->endpoint_id) != 0) {
        receipt->audio_epoch = next_epoch;
    }

    /* Clock & A/V delta: MUST be null (has_av_delta = false) without reliable audio clock. */
    if (paused) {
        receipt->sync_state = YU_ASYNC_PAUSED;
        receipt->has_av_delta = false;
        receipt->av_delta_ms = 0.0;
    } else if (clock && clock->valid && clock->has_audio_clock &&
               isfinite(clock->video_pts) && isfinite(clock->playing_audio_pts) &&
               isfinite(clock->user_delay_sec)) {
        double delta_ms = (clock->video_pts - clock->playing_audio_pts - clock->user_delay_sec) * 1000.0;
        if (fabs(delta_ms) < 60000.0) {
            receipt->has_av_delta = true;
            receipt->av_delta_ms = delta_ms;
            receipt->sync_state = receipt->passthrough_active
                ? YU_ASYNC_PASSTHROUGH_MASTER : YU_ASYNC_TRACKING;
        } else {
            receipt->has_av_delta = false;
            receipt->av_delta_ms = 0.0;
            receipt->sync_state = YU_ASYNC_UNKNOWN;
        }
    } else {
        receipt->has_av_delta = false;
        receipt->av_delta_ms = 0.0;
        receipt->sync_state = (clock && clock->valid && !clock->has_audio_clock)
            ? YU_ASYNC_VIDEO_ONLY : YU_ASYNC_UNKNOWN;
    }
}
