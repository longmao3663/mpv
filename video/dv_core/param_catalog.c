/*
 * Graded video parameter catalog and atomic validation/rollback (P4C / P4-07).
 */
#include "video/dv_core/param_catalog.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const struct dv_param_spec kCatalog[DV_PARAM_CATALOG_COUNT] = {
    /* 17 MpvRenderSettings options (P0-03 §2.3) */
    { "motion", DV_PGROUP_MPV_RENDER, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "auto", "off", "always" }, 3, 0, 0, "auto", false, 0, 0, NULL, NULL },
    { "sync", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "auto", "audio", "display-resample" }, 3, 0, 0, "auto", false, 0, 0, NULL, NULL },
    { "clock", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "auto", "off" }, 2, 0, 0, "auto", false, 0, 0, NULL, NULL },
    { "limit", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "0.15", "0.10", "0.05" }, 3, 0, 0, "0.15", false, 0, 0, NULL, NULL },
    { "tscale", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "oversample", "linear", "mitchell" }, 3, 0, 0, "oversample", false, 0, 0, NULL, NULL },
    { "interpolation-threshold", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "0.01", "0.02", "0.05", "0" }, 4, 0, 0, "0.01", false, 0, 0, NULL, NULL },
    { "scale", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "spline36", "lanczos", "ewa_lanczossharp", "bilinear" }, 5, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "dscale", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "mitchell", "spline36", "lanczos", "bilinear" }, 5, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "cscale", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "spline36", "lanczos", "bilinear" }, 4, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "scale-antiring", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "0", "0.5", "1" }, 4, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "tone-mapping", DV_PGROUP_MPV_RENDER, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "auto", "bt.2390", "reinhard", "clip" }, 5, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "target-peak", DV_PGROUP_MPV_RENDER, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "100", "203", "400", "600", "1000" }, 6, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "gamut-mapping-mode", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "auto", "clip", "perceptual" }, 4, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "icc", DV_PGROUP_MPV_RENDER, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "no", "yes" }, 2, 0, 0, "no", false, 0, 0, NULL, "cb1-reference" },
    { "dither", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "fruit", "ordered", "no" }, 4, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "deband", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "yes", "no" }, 3, 0, 0, "default", false, 0, 0, NULL, NULL },
    { "correct-downscaling", DV_PGROUP_MPV_RENDER, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "default", "yes", "no" }, 3, 0, 0, "default", false, 0, 0, NULL, NULL },

    /* 8 HDR210 options (P0-03 §2.4) */
    { "hdr210-output-bits", DV_PGROUP_HDR210, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "auto", "8", "10" }, 3, 0, 0, "auto", false, 0, 0, NULL, NULL },
    { "hdr210-output-levels", DV_PGROUP_HDR210, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "auto", "full", "limited" }, 3, 0, 0, "auto", false, 0, 0, NULL, NULL },
    { "hdr210-gamma-curve", DV_PGROUP_HDR210, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "off", "power", "bt709" }, 3, 0, 0, "off", false, 0, 0, NULL, NULL },
    { "hdr210-signal", DV_PGROUP_HDR210, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "legacy", "sdr", "hdr10", "passthrough" }, 4, 0, 0, "legacy", false, 0, 0, NULL, "cb1-reference" },
    { "hdr210-send-metadata", DV_PGROUP_HDR210, DV_PTIER_EXPERT, DV_PTYPE_BOOL, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 0, 0, NULL, true, 0, 0, NULL, NULL },
    { "hdr210-show-labels", DV_PGROUP_HDR210, DV_PTIER_BASIC, DV_PTYPE_BOOL, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 0, 0, NULL, true, 0, 0, NULL, NULL },
    { "hdr210-target-gamma", DV_PGROUP_HDR210, DV_PTIER_EXPERT, DV_PTYPE_FLOAT, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 1.0, 4.0, NULL, false, 0, 2.2, "hdr210-gamma-curve", NULL },
    { "hdr210-calibration-gamma", DV_PGROUP_HDR210, DV_PTIER_EXPERT, DV_PTYPE_FLOAT, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 1.0, 4.0, NULL, false, 0, 2.2, "hdr210-gamma-curve", NULL },

    /* 9 CB1 options (P0-03 §2.4) */
    { "cb1-reference", DV_PGROUP_CB1, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "off", "sdr", "hdr10" }, 3, 0, 0, "off", false, 0, 0, NULL, "icc" },
    { "cb1-d3d11-hdr10-contract", DV_PGROUP_CB1, DV_PTIER_EXPERT, DV_PTYPE_INT, DV_TIMING_REOPEN_REQUIRED,
      { NULL }, 0, 1.0, 1.0, NULL, false, 1, 0, "cb1-reference", NULL },
    { "cb1-d3d11-active-area-contract", DV_PGROUP_CB1, DV_PTIER_EXPERT, DV_PTYPE_INT, DV_TIMING_REOPEN_REQUIRED,
      { NULL }, 0, 1.0, 1.0, NULL, false, 1, 0, "cb1-reference", NULL },
    { "cb1-active-area", DV_PGROUP_CB1, DV_PTIER_EXPERT, DV_PTYPE_CHOICE, DV_TIMING_LOCAL_REBUILD,
      { "l5", "off" }, 2, 0, 0, "l5", false, 0, 0, "cb1-reference", NULL },
    { "cb1-peak", DV_PGROUP_CB1, DV_PTIER_BASIC, DV_PTYPE_FLOAT, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 0.0, 10000.0, NULL, false, 0, 0.0, "cb1-reference", NULL },
    { "cb1-black", DV_PGROUP_CB1, DV_PTIER_EXPERT, DV_PTYPE_FLOAT, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 0.0, 1.0, NULL, false, 0, 0.0, "cb1-reference", NULL },
    { "cb1-panel", DV_PGROUP_CB1, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "unset", "oled", "lcd" }, 3, 0, 0, "unset", false, 0, 0, "cb1-reference", NULL },
    { "cb1-gamut", DV_PGROUP_CB1, DV_PTIER_BASIC, DV_PTYPE_CHOICE, DV_TIMING_IMMEDIATE,
      { "unset", "bt709", "p3-d65", "bt2020" }, 4, 0, 0, "unset", false, 0, 0, "cb1-reference", NULL },
    { "cb1-assume-gamma22", DV_PGROUP_CB1, DV_PTIER_EXPERT, DV_PTYPE_BOOL, DV_TIMING_IMMEDIATE,
      { NULL }, 0, 0, 0, NULL, false, 0, 0, "cb1-reference", NULL },
};

size_t dv_param_catalog_count(void)
{
    return DV_PARAM_CATALOG_COUNT;
}

const struct dv_param_spec *dv_param_catalog_get(size_t idx)
{
    if (idx >= DV_PARAM_CATALOG_COUNT)
        return NULL;
    return &kCatalog[idx];
}

int dv_param_catalog_find(const char *key)
{
    if (!key || !key[0])
        return -1;
    for (size_t i = 0; i < DV_PARAM_CATALOG_COUNT; i++) {
        if (strcmp(kCatalog[i].key, key) == 0)
            return (int)i;
    }
    return -1;
}

void dv_param_state_init_defaults(struct dv_param_state *st)
{
    if (!st)
        return;
    memset(st, 0, sizeof(*st));
    for (size_t i = 0; i < DV_PARAM_CATALOG_COUNT; i++) {
        const struct dv_param_spec *s = &kCatalog[i];
        struct dv_param_value *v = &st->values[i];
        v->type = s->type;
        switch (s->type) {
        case DV_PTYPE_CHOICE:
            snprintf(v->str_val, sizeof(v->str_val), "%s",
                     s->default_str ? s->default_str : "");
            break;
        case DV_PTYPE_BOOL:
            v->bool_val = s->default_bool;
            break;
        case DV_PTYPE_INT:
            v->int_val = s->default_int;
            break;
        case DV_PTYPE_FLOAT:
            v->float_val = s->default_float;
            break;
        }
    }
    st->revision = 1;
}

static bool validate_single(const struct dv_param_spec *s,
                            const struct dv_param_value *v,
                            const char **out_reason)
{
    if (v->type != s->type) {
        *out_reason = "type_mismatch";
        return false;
    }
    switch (s->type) {
    case DV_PTYPE_CHOICE:
        for (int i = 0; i < s->num_choices; i++) {
            if (strcmp(s->choices[i], v->str_val) == 0)
                return true;
        }
        *out_reason = "invalid_choice";
        return false;
    case DV_PTYPE_BOOL:
        return true;
    case DV_PTYPE_INT:
        if ((double)v->int_val < s->min_val || (double)v->int_val > s->max_val) {
            *out_reason = "int_out_of_range";
            return false;
        }
        return true;
    case DV_PTYPE_FLOAT:
        if (!isfinite(v->float_val) ||
            v->float_val < s->min_val || v->float_val > s->max_val) {
            *out_reason = "float_out_of_range";
            return false;
        }
        return true;
    }
    *out_reason = "unknown_type";
    return false;
}

struct dv_param_apply_result dv_param_state_apply_batch(
    struct dv_param_state *st,
    const struct dv_param_update_item *items,
    size_t count)
{
    struct dv_param_apply_result res;
    memset(&res, 0, sizeof(res));
    if (!st) {
        res.error_reason = "null_state";
        return res;
    }
    res.accepted_revision = st->revision;
    if (count > 0 && !items) {
        res.rolled_back = true;
        res.error_reason = "null_items";
        return res;
    }

    struct dv_param_state staged = *st;
    enum dv_apply_timing max_timing = DV_TIMING_IMMEDIATE;

    for (size_t i = 0; i < count; i++) {
        int idx = dv_param_catalog_find(items[i].key);
        if (idx < 0) {
            res.rolled_back = true;
            res.error_key = items[i].key;
            res.error_reason = "unknown_param_key";
            return res;
        }
        const struct dv_param_spec *spec = &kCatalog[idx];
        const char *reason = NULL;
        if (!validate_single(spec, &items[i].value, &reason)) {
            res.rolled_back = true;
            res.error_key = spec->key;
            res.error_reason = reason;
            return res;
        }
        staged.values[idx] = items[i].value;
        if (spec->apply_timing > max_timing)
            max_timing = spec->apply_timing;
    }

    /* Cross-parameter mutual exclusion checks (atomic rollback on failure). */
    int cb1_idx = dv_param_catalog_find("cb1-reference");
    int icc_idx = dv_param_catalog_find("icc");
    int sig_idx = dv_param_catalog_find("hdr210-signal");

    bool cb1_on = cb1_idx >= 0 &&
                  strcmp(staged.values[cb1_idx].str_val, "off") != 0;
    bool icc_on = icc_idx >= 0 &&
                  strcmp(staged.values[icc_idx].str_val, "yes") == 0;
    bool sig_pt = sig_idx >= 0 &&
                  strcmp(staged.values[sig_idx].str_val, "passthrough") == 0;

    if (cb1_on && icc_on) {
        res.rolled_back = true;
        res.error_key = "cb1-reference";
        res.error_reason = "mutually_exclusive_with_icc";
        return res;
    }
    if (cb1_on && sig_pt) {
        res.rolled_back = true;
        res.error_key = "hdr210-signal";
        res.error_reason = "mutually_exclusive_with_cb1_reference";
        return res;
    }

    /* Commit staged configuration atomically. */
    if (count > 0)
        staged.revision = st->revision + 1;
    *st = staged;

    res.ok = true;
    res.rolled_back = false;
    res.accepted_revision = st->revision;
    res.apply_timing = max_timing;
    return res;
}

const char *dv_param_group_name(enum dv_param_group g)
{
    switch (g) {
    case DV_PGROUP_MPV_RENDER: return "mpv_render";
    case DV_PGROUP_HDR210:     return "hdr210";
    case DV_PGROUP_CB1:        return "cb1";
    default:                   return "unknown";
    }
}

const char *dv_param_tier_name(enum dv_param_tier t)
{
    return t == DV_PTIER_BASIC ? "basic" : "expert";
}

const char *dv_param_type_name(enum dv_param_type t)
{
    switch (t) {
    case DV_PTYPE_CHOICE: return "choice";
    case DV_PTYPE_BOOL:   return "bool";
    case DV_PTYPE_INT:    return "int";
    case DV_PTYPE_FLOAT:  return "float";
    default:              return "unknown";
    }
}

const char *dv_apply_timing_name(enum dv_apply_timing t)
{
    switch (t) {
    case DV_TIMING_IMMEDIATE:       return "immediate";
    case DV_TIMING_LOCAL_REBUILD:   return "local_rebuild";
    case DV_TIMING_REOPEN_REQUIRED: return "reopen_required";
    default:                        return "immediate";
    }
}
