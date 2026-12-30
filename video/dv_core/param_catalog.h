/*
 * Graded video parameter catalog and atomic validation/rollback (P4C / P4-07).
 * Covers all 17 MpvRenderSettings + 17 HDR210/CB1 options from P0-03.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DV_PARAM_CATALOG_COUNT 34
#define DV_PARAM_KEY_MAX       48
#define DV_PARAM_STR_MAX       32
#define DV_PARAM_CHOICES_MAX   8

enum dv_param_group {
    DV_PGROUP_MPV_RENDER = 0,
    DV_PGROUP_HDR210     = 1,
    DV_PGROUP_CB1        = 2,
};

enum dv_param_tier {
    DV_PTIER_BASIC  = 0,
    DV_PTIER_EXPERT = 1,
};

enum dv_param_type {
    DV_PTYPE_CHOICE = 0,
    DV_PTYPE_BOOL   = 1,
    DV_PTYPE_INT    = 2,
    DV_PTYPE_FLOAT  = 3,
};

enum dv_apply_timing {
    DV_TIMING_IMMEDIATE       = 0,
    DV_TIMING_LOCAL_REBUILD   = 1,
    DV_TIMING_REOPEN_REQUIRED = 2,
};

struct dv_param_spec {
    const char *key;
    enum dv_param_group group;
    enum dv_param_tier tier;
    enum dv_param_type type;
    enum dv_apply_timing apply_timing;
    const char *choices[DV_PARAM_CHOICES_MAX];
    int num_choices;
    double min_val;
    double max_val;
    const char *default_str;
    bool default_bool;
    int64_t default_int;
    double default_float;
    const char *depends_on;
    const char *excludes;
};

struct dv_param_value {
    enum dv_param_type type;
    char str_val[DV_PARAM_STR_MAX];
    bool bool_val;
    int64_t int_val;
    double float_val;
};

struct dv_param_state {
    struct dv_param_value values[DV_PARAM_CATALOG_COUNT];
    uint64_t revision;
};

struct dv_param_update_item {
    const char *key;
    struct dv_param_value value;
};

struct dv_param_apply_result {
    bool ok;
    bool rolled_back;
    uint64_t accepted_revision;
    enum dv_apply_timing apply_timing;
    const char *error_key;
    const char *error_reason;
};

size_t dv_param_catalog_count(void);
const struct dv_param_spec *dv_param_catalog_get(size_t idx);
int dv_param_catalog_find(const char *key);

void dv_param_state_init_defaults(struct dv_param_state *st);
struct dv_param_apply_result dv_param_state_apply_batch(
    struct dv_param_state *st,
    const struct dv_param_update_item *items,
    size_t count);

const char *dv_param_group_name(enum dv_param_group g);
const char *dv_param_tier_name(enum dv_param_tier t);
const char *dv_param_type_name(enum dv_param_type t);
const char *dv_apply_timing_name(enum dv_apply_timing t);

#ifdef __cplusplus
}
#endif
