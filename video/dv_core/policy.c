/*
 * DV Core mutually-exclusive mapping & TV-led routing policy (03 §3.7).
 */
#include "video/dv_core/policy.h"

#include <string.h>

static enum dv_source_kind effective_source(const struct dv_route_input *in)
{
    if (in->actual_frame_source != DV_SOURCE_UNKNOWN)
        return in->actual_frame_source;
    return in->declared_source;
}

static bool is_p5_source(enum dv_source_kind k)
{
    return k == DV_SOURCE_DV_P5;
}

static bool is_p7_source(enum dv_source_kind k)
{
    return k == DV_SOURCE_DV_P7_SINGLE || k == DV_SOURCE_DV_P7_DUAL;
}

static bool is_p8_1_source(enum dv_source_kind k)
{
    return k == DV_SOURCE_DV_P8_1;
}

static bool is_p8_4_source(enum dv_source_kind k)
{
    return k == DV_SOURCE_DV_P8_4;
}

static bool is_dv_source(enum dv_source_kind k)
{
    return is_p5_source(k) || is_p7_source(k) || is_p8_1_source(k) ||
           is_p8_4_source(k) || k == DV_SOURCE_CONFLICT;
}

bool dv_route_assert_exclusive(const struct dv_render_decision *d,
                               bool input_already_mapped_by_hdr210)
{
    if (!d)
        return false;
    if (d->mapper == DV_MAPPER_CB1_MASTER && input_already_mapped_by_hdr210)
        return false;
    if (d->tv_led_source_domain_intent && d->mapper != DV_MAPPER_CB1_MASTER)
        return false;
    if (d->suppress_picture && d->mapper != DV_MAPPER_SUPPRESS)
        return false;
    return true;
}

static enum dv_transfer_kind safe_output_transfer(enum dv_source_kind src,
                                                  enum dv_transfer_kind bl_trc,
                                                  bool is_hdr_target)
{
    /* P8.4 HLG MUST NEVER be forced to PQ. */
    if (is_p8_4_source(src))
        return DV_TRC_HLG;
    if (src == DV_SOURCE_SDR)
        return DV_TRC_SDR;
    if (src == DV_SOURCE_HDR10)
        return is_hdr_target ? DV_TRC_PQ : DV_TRC_SDR;
    if (bl_trc == DV_TRC_HLG)
        return DV_TRC_HLG;
    return is_hdr_target ? DV_TRC_PQ : DV_TRC_SDR;
}

struct dv_render_decision dv_select_route(const struct dv_route_input *in,
                                          const struct dv_route_prefs *prefs,
                                          const struct dv_route_caps *caps,
                                          const struct dv_render_decision *prev)
{
    struct dv_render_decision out;
    memset(&out, 0, sizeof(out));
    out.mapper = DV_MAPPER_NATIVE;
    out.route_mode = DV_ROUTE_AUTO;
    out.mutual_exclusion_ok = true;
    out.tv_led_pref_preserved = true;
    out.ordinary_pref_preserved = true;
    out.auto_refresh_rate_touched = false;

    if (!in || !prefs || !caps) {
        out.degrade_reason = "missing_route_inputs";
        return out;
    }

    /* Popup-only changes keep the current output route untouched (03 §3.7). */
    if (in->popup_only_change && prev) {
        out = *prev;
        out.keep_previous_route = true;
        out.reset_stale_metadata = false;
        out.tv_led_pref_preserved = true;
        out.ordinary_pref_preserved = true;
        out.auto_refresh_rate_touched = false;
        out.mutual_exclusion_ok =
            dv_route_assert_exclusive(&out, in->input_already_mapped_by_hdr210);
        return out;
    }

    if (in->dynamic_content_switch)
        out.reset_stale_metadata = true;

    enum dv_source_kind eff = effective_source(in);
    enum dv_source_kind decl = in->declared_source;
    bool track_or_actual_p8 = is_p8_1_source(decl) || is_p8_4_source(decl) ||
                              is_p8_1_source(eff) || is_p8_4_source(eff);
    bool track_or_actual_p7 = is_p7_source(decl) || is_p7_source(eff) ||
                              in->layered || in->has_el;
    bool track_or_actual_dv = is_dv_source(decl) || is_dv_source(eff) ||
                              in->layered || in->has_el || in->frame_has_rpu;

    if (is_p8_4_source(decl) || is_p8_4_source(eff))
        out.force_pq_disallowed = true;

    out.output_transfer = safe_output_transfer(eff, in->bl_transfer,
                                               in->is_hdr_display_target);

    /* Guard: P5 with missing or invalid RPU MUST suppress picture, never HDR10. */
    if (is_p5_source(eff) && (!in->frame_has_rpu || !in->rpu_valid)) {
        out.mapper = DV_MAPPER_SUPPRESS;
        out.route_mode = DV_ROUTE_FALLBACK;
        out.suppress_picture = true;
        out.allow_hdr210_prefilter = false;
        out.degrade_reason = "p5_missing_valid_rpu";
        out.mutual_exclusion_ok =
            dv_route_assert_exclusive(&out, in->input_already_mapped_by_hdr210);
        return out;
    }

    /* Guard: Conflict source stays on Native safe path without HDR210 prefilter. */
    if (eff == DV_SOURCE_CONFLICT || decl == DV_SOURCE_CONFLICT) {
        out.mapper = DV_MAPPER_NATIVE;
        out.route_mode = DV_ROUTE_FALLBACK;
        out.allow_hdr210_prefilter = false;
        out.degrade_reason = "dv_source_conflict";
        out.mutual_exclusion_ok =
            dv_route_assert_exclusive(&out, in->input_already_mapped_by_hdr210);
        return out;
    }

    /* Priority 1: TV-led source-domain branch (never mixes with ordinary RGB). */
    if (prefs->tv_led_preferred && caps->tv_led_link_admitted &&
        caps->cb1_master_available && is_dv_source(eff) && in->rpu_valid &&
        !in->input_already_mapped_by_hdr210 && !is_p8_4_source(eff)) {
        out.mapper = DV_MAPPER_CB1_MASTER;
        out.route_mode = DV_ROUTE_TV_LED_INTENT;
        out.tv_led_source_domain_intent = true;
        out.allow_hdr210_prefilter = false;
        out.output_transfer = DV_TRC_PQ;
        out.degrade_reason = NULL;
        out.mutual_exclusion_ok =
            dv_route_assert_exclusive(&out, in->input_already_mapped_by_hdr210);
        return out;
    }

    /* If input was already mapped by HDR210, CB1 Master is strictly forbidden. */
    const char *tvled_fallback_reason = NULL;
    if (prefs->tv_led_preferred && in->input_already_mapped_by_hdr210)
        tvled_fallback_reason = "hdr210_output_forbidden_for_cb1_master";
    else if (prefs->tv_led_preferred && is_p8_4_source(eff))
        tvled_fallback_reason = "tv_led_p8_4_hlg_not_admitted";
    else if (prefs->tv_led_preferred && !caps->tv_led_link_admitted)
        tvled_fallback_reason = "tv_led_link_not_admitted";

    /* Determine whether HDR210 prefilter is ever allowed (P7/P8/layered blocked). */
    bool p5_single_hdr210_ok = is_p5_source(eff) && !in->layered && !in->has_el &&
                               in->rpu_valid && caps->hdr210_available &&
                               caps->hdr210_p5_uhd_supported;
    bool hdr10_hdr210_ok = (eff == DV_SOURCE_HDR10) && !track_or_actual_dv &&
                           !track_or_actual_p8 && !track_or_actual_p7 &&
                           caps->hdr210_available;
    out.allow_hdr210_prefilter = (hdr10_hdr210_ok || p5_single_hdr210_ok);

    /* Explicit manual engine preference (Q16: completely independent of TV-led). */
    if (prefs->ordinary_engine != DV_ENGINE_PREF_AUTO) {
        out.route_mode = prefs->split_screen ? DV_ROUTE_SPLIT : DV_ROUTE_MANUAL;
        switch (prefs->ordinary_engine) {
        case DV_ENGINE_PREF_NATIVE:
            out.mapper = DV_MAPPER_NATIVE;
            out.allow_hdr210_prefilter = false;
            out.degrade_reason = tvled_fallback_reason;
            break;

        case DV_ENGINE_PREF_CB1_SDR:
        case DV_ENGINE_PREF_CB1_HDR10: {
            bool want_hdr10 = (prefs->ordinary_engine == DV_ENGINE_PREF_CB1_HDR10);
            if (is_p8_4_source(eff)) {
                /* P8.4 HLG must not be forced to PQ CB1 HDR10. */
                out.mapper = DV_MAPPER_NATIVE;
                out.route_mode = DV_ROUTE_FALLBACK;
                out.output_transfer = DV_TRC_HLG;
                out.degrade_reason = "p8_4_hlg_preserves_native";
            } else if (!is_dv_source(eff)) {
                out.mapper = DV_MAPPER_NATIVE;
                out.route_mode = DV_ROUTE_FALLBACK;
                out.degrade_reason = "cb1_requires_dv_source";
            } else if (!caps->cb1_ref_available ||
                       (want_hdr10 && !caps->cb1_hdr10_available)) {
                out.mapper = DV_MAPPER_NATIVE;
                out.route_mode = DV_ROUTE_FALLBACK;
                out.degrade_reason = "cb1_ref_unavailable";
            } else if (!in->rpu_valid) {
                out.mapper = DV_MAPPER_NATIVE;
                out.route_mode = DV_ROUTE_FALLBACK;
                out.degrade_reason = is_p8_1_source(eff) && in->hdr10_compatible_bl
                    ? "p8_1_missing_rpu_hdr10_bl" : "dv_missing_valid_rpu";
            } else {
                out.mapper = DV_MAPPER_CB1_REF;
                out.allow_hdr210_prefilter = false;
                out.output_transfer = want_hdr10 ? DV_TRC_PQ : DV_TRC_SDR;
                out.degrade_reason = tvled_fallback_reason;
            }
            break;
        }

        case DV_ENGINE_PREF_HDR210:
            if (p5_single_hdr210_ok) {
                out.mapper = DV_MAPPER_HDR210;
                out.allow_hdr210_prefilter = true;
                out.output_transfer = DV_TRC_PQ;
                out.degrade_reason = tvled_fallback_reason;
            } else if (hdr10_hdr210_ok) {
                out.mapper = DV_MAPPER_HDR210;
                out.allow_hdr210_prefilter = true;
                out.degrade_reason = tvled_fallback_reason;
            } else {
                out.mapper = DV_MAPPER_NATIVE;
                out.route_mode = DV_ROUTE_FALLBACK;
                out.allow_hdr210_prefilter = false;
                if (track_or_actual_p8)
                    out.degrade_reason = "hdr210_blocked_for_p8";
                else if (track_or_actual_p7)
                    out.degrade_reason = "hdr210_blocked_for_p7_or_layered";
                else if (is_p5_source(eff))
                    out.degrade_reason = "hdr210_p5_requirements_unmet";
                else
                    out.degrade_reason = "hdr210_unavailable_or_unsupported";
            }
            break;

        default:
            break;
        }
        out.mutual_exclusion_ok =
            dv_route_assert_exclusive(&out, in->input_already_mapped_by_hdr210);
        return out;
    }

    /* Automatic best-quality ordinary routing (03 §3.7 table). */
    out.route_mode = prefs->split_screen ? DV_ROUTE_SPLIT : DV_ROUTE_AUTO;
    out.degrade_reason = tvled_fallback_reason;

    if (eff == DV_SOURCE_SDR) {
        out.mapper = DV_MAPPER_NATIVE;
        out.output_transfer = DV_TRC_SDR;
        out.allow_hdr210_prefilter = false;
    } else if (eff == DV_SOURCE_HDR10 && !track_or_actual_dv) {
        if (caps->hdr10_needs_tone_mapping && caps->hdr210_available) {
            out.mapper = DV_MAPPER_HDR210;
            out.allow_hdr210_prefilter = true;
        } else {
            out.mapper = DV_MAPPER_NATIVE;
            out.allow_hdr210_prefilter = false;
        }
    } else if (is_p8_4_source(eff) || is_p8_4_source(decl)) {
        /* P8.4: preserve HLG signal; never force PQ. */
        out.mapper = DV_MAPPER_NATIVE;
        out.output_transfer = DV_TRC_HLG;
        out.allow_hdr210_prefilter = false;
        out.force_pq_disallowed = true;
        if (!in->rpu_valid) {
            out.route_mode = DV_ROUTE_FALLBACK;
            out.degrade_reason = "p8_4_missing_rpu_hlg_bl";
        }
    } else if (is_p5_source(eff)) {
        out.allow_hdr210_prefilter = false;
        if (caps->cb1_ref_available) {
            out.mapper = DV_MAPPER_CB1_REF;
        } else {
            out.mapper = DV_MAPPER_NATIVE;
            out.route_mode = DV_ROUTE_FALLBACK;
            out.degrade_reason = "cb1_ref_unavailable_native_fallback";
        }
    } else if (is_p8_1_source(eff) || is_p8_1_source(decl)) {
        out.allow_hdr210_prefilter = false;
        if (in->rpu_valid && caps->cb1_ref_available) {
            out.mapper = DV_MAPPER_CB1_REF;
        } else {
            out.mapper = DV_MAPPER_NATIVE;
            out.route_mode = DV_ROUTE_FALLBACK;
            out.degrade_reason = !in->rpu_valid
                ? (in->hdr10_compatible_bl ? "p8_1_missing_rpu_hdr10_bl" : "p8_1_missing_rpu")
                : "cb1_ref_unavailable_native_fallback";
        }
    } else if (track_or_actual_p7) {
        out.allow_hdr210_prefilter = false;
        if (in->rpu_valid && caps->cb1_ref_available) {
            out.mapper = DV_MAPPER_CB1_REF;
        } else {
            out.mapper = DV_MAPPER_NATIVE;
            out.route_mode = DV_ROUTE_FALLBACK;
            out.degrade_reason = !in->rpu_valid
                ? "p7_missing_rpu_native_bl"
                : "cb1_ref_unavailable_native_fallback";
        }
    } else {
        out.mapper = DV_MAPPER_NATIVE;
        out.allow_hdr210_prefilter = false;
    }

    out.mutual_exclusion_ok =
        dv_route_assert_exclusive(&out, in->input_already_mapped_by_hdr210);
    return out;
}

const char *dv_mapper_kind_name(enum dv_mapper_kind m)
{
    switch (m) {
    case DV_MAPPER_NONE:       return "none";
    case DV_MAPPER_NATIVE:     return "native";
    case DV_MAPPER_CB1_REF:    return "cb1_ref";
    case DV_MAPPER_HDR210:     return "hdr210";
    case DV_MAPPER_CB1_MASTER: return "cb1_master";
    case DV_MAPPER_SUPPRESS:   return "suppress";
    default:                   return "unknown";
    }
}

const char *dv_route_mode_name(enum dv_route_mode m)
{
    switch (m) {
    case DV_ROUTE_AUTO:          return "auto";
    case DV_ROUTE_MANUAL:        return "manual";
    case DV_ROUTE_SPLIT:         return "split";
    case DV_ROUTE_FALLBACK:      return "fallback";
    case DV_ROUTE_TV_LED_INTENT: return "tv_led_intent";
    default:                     return "auto";
    }
}

const char *dv_ordinary_engine_pref_name(enum dv_ordinary_engine_pref p)
{
    switch (p) {
    case DV_ENGINE_PREF_AUTO:      return "auto";
    case DV_ENGINE_PREF_NATIVE:    return "native";
    case DV_ENGINE_PREF_CB1_SDR:   return "cb1_sdr";
    case DV_ENGINE_PREF_CB1_HDR10: return "cb1_hdr10";
    case DV_ENGINE_PREF_HDR210:    return "hdr210";
    default:                       return "auto";
    }
}

const char *dv_transfer_kind_name(enum dv_transfer_kind t)
{
    switch (t) {
    case DV_TRC_SDR:     return "sdr";
    case DV_TRC_PQ:      return "pq";
    case DV_TRC_HLG:     return "hlg";
    case DV_TRC_UNKNOWN:
    default:             return "unknown";
    }
}
