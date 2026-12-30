/*
 * DV Core shared identity, evidence, policy, and receipt contracts.
 * This file is part of mpv (LGPL-2.1-or-later / GPL-2.0-or-later compatible).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DV_SOURCE_PICTURE_TAG_MAGIC   UINT32_C(0x53505431) /* "SPT1" */
#define DV_SOURCE_PICTURE_TAG_VERSION UINT16_C(1)

#define DV_DECODE_TAG_MAGIC           UINT64_C(0x595550374F524432) /* "YUP7ORD2" */
#define DV_DECODE_TAG_VERSION         UINT32_C(2)

#define DV_POC_INVALID                INT32_MIN
#define DV_RAW_PTS_INVALID            INT64_MIN
#define DV_PAIR_QUEUE_CAP             8
#define DV_PAIR_WAIT_DEFAULT_NS       (UINT64_C(500) * UINT64_C(1000000)) /* 500 ms */

enum dv_layer_role {
    DV_LAYER_UNKNOWN = 0,
    DV_LAYER_BL      = 1,
    DV_LAYER_EL      = 2,
};

/* Internal developer/regression policy switch only; never exposed as a normal user setting. */
enum dv_pair_mode {
    DV_PAIR_MODE_OFF    = 0,
    DV_PAIR_MODE_SHADOW = 1,
    DV_PAIR_MODE_POC    = 2,
};

enum dv_pair_key_kind {
    DV_PAIR_KEY_NONE            = 0,
    DV_PAIR_KEY_SPLIT_AU        = 1,
    DV_PAIR_KEY_INDEPENDENT_PTS = 2,
    DV_PAIR_KEY_POC_ANCHORED    = 3,
};

enum dv_anchor_kind {
    DV_ANCHOR_NONE      = 0,
    DV_ANCHOR_JOINT_IDR = 1,
    DV_ANCHOR_ESTIMATED = 2,
    DV_ANCHOR_CRA       = 3,
};

enum dv_source_kind {
    DV_SOURCE_UNKNOWN      = 0,
    DV_SOURCE_SDR          = 1,
    DV_SOURCE_HDR10        = 2,
    DV_SOURCE_DV_P5        = 3,
    DV_SOURCE_DV_P7_SINGLE = 4,
    DV_SOURCE_DV_P7_DUAL   = 5,
    DV_SOURCE_DV_P8_1      = 6,
    DV_SOURCE_DV_P8_4      = 7,
    DV_SOURCE_CONFLICT     = 8,
};

enum dv_rpu_origin {
    DV_RPU_MISSING      = 0,
    DV_RPU_NEW          = 1,
    DV_RPU_REUSED       = 2,
    DV_RPU_PARSE_FAILED = 3,
};

enum dv_rpu_crc_status {
    DV_CRC_UNCHECKED = 0,
    DV_CRC_PASS      = 1,
    DV_CRC_WARN      = 2,
    DV_CRC_REJECTED  = 3,
};

enum dv_el_type {
    DV_EL_UNKNOWN  = 0,
    DV_EL_DISABLED = 1,
    DV_EL_MEL      = 2,
    DV_EL_FEL      = 3,
};

/* Per-picture identity flags (bitmask, aligned with cb1 dvbridge_pair_abi.h) */
#define DV_ID_SPLIT_AU      (1u << 0)
#define DV_ID_EL_EXPECTED   (1u << 1)
#define DV_ID_PTS_VALID     (1u << 2)
#define DV_ID_PTS_MIRRORED  (1u << 3)
#define DV_ID_POC_VALID     (1u << 4)
#define DV_ID_IS_IDR        (1u << 5)
#define DV_ID_IS_IRAP       (1u << 6)
#define DV_ID_CORRUPT       (1u << 7)
#define DV_ID_REF_BROKEN    (1u << 8)
#define DV_ID_NONZERO_LAYER (1u << 9)
#define DV_ID_PARSE_FAILED  (1u << 10)
#define DV_ID_VALID         (1u << 11)

/* Pair-level health flags */
#define DV_PAIR_HEALTH_BL_VALID         (1u << 0)
#define DV_PAIR_HEALTH_EL_VALID         (1u << 1)
#define DV_PAIR_HEALTH_EL_EXPECTED      (1u << 2)
#define DV_PAIR_HEALTH_BL_CORRUPT       (1u << 3)
#define DV_PAIR_HEALTH_EL_CORRUPT       (1u << 4)
#define DV_PAIR_HEALTH_REF_BROKEN       (1u << 5)
#define DV_PAIR_HEALTH_RPU_VALID        (1u << 6)
#define DV_PAIR_HEALTH_RPU_CONFLICT     (1u << 7)
#define DV_PAIR_HEALTH_RESIDUAL_ALLOWED (1u << 8)

/* Source-side error bits */
#define DV_SRC_ERR_BSF_MISMATCH  (1u << 0)
#define DV_SRC_ERR_PARSE_FAIL    (1u << 1)
#define DV_SRC_ERR_NONZERO_LAYER (1u << 2)
#define DV_SRC_ERR_POC_OVERFLOW  (1u << 3)
#define DV_SRC_ERR_PKT_CORRUPT   (1u << 4)

/* Pair decision reason codes */
enum dv_pair_reason {
    DV_PAIR_REASON_NONE = 0,
    DV_PAIR_REASON_MATCHED_SPLIT_AU,
    DV_PAIR_REASON_MATCHED_PTS,
    DV_PAIR_REASON_MATCHED_POC,
    DV_PAIR_REASON_NO_EL_EXPECTED,
    DV_PAIR_REASON_EL_EOF,
    DV_PAIR_REASON_EL_TIMEOUT,
    DV_PAIR_REASON_EL_MISSING,
    DV_PAIR_REASON_BL_CORRUPT,
    DV_PAIR_REASON_EL_CORRUPT,
    DV_PAIR_REASON_DOMAIN_MISMATCH,
    DV_PAIR_REASON_AMBIGUOUS_DUPLICATE,
    DV_PAIR_REASON_ANCHOR_UNTRUSTED,
    DV_PAIR_REASON_POC_OVERFLOW,
    DV_PAIR_REASON_POC_BACKWARD,
    DV_PAIR_REASON_REF_QUARANTINED,
    DV_PAIR_REASON_DEADLOCK_DRAIN,
    DV_PAIR_REASON_RPU_CONFLICT,
    DV_PAIR_REASON_KEY_MISSING,
    DV_PAIR_REASON_PTS_MIRRORED,
    DV_PAIR_REASON_NONZERO_LAYER,
    DV_PAIR_REASON_POLICY_DISABLED,
};

/* Immutable packet-level provenance carried across packet copy and disk cache readback. */
struct dv_source_picture_tag {
    uint32_t magic;
    uint16_t version;
    uint8_t  layer_role;
    uint8_t  nal_type;
    uint32_t flags;
    uint32_t param_set_rev;
    uint64_t source_segment;
    uint64_t stream_group_revision;
    uint64_t au_id;
    int64_t  raw_pts;
    int32_t  timebase_num;
    int32_t  timebase_den;
    int32_t  poc;
    uint32_t error_bits;
    int64_t  position;
    uint64_t anchor_rev;
};

/* Fixed-size COPY_OPAQUE payload used ONLY between avcodec_send_packet and receive_frame. */
struct dv_decode_tag {
    uint64_t magic;
    uint32_t version;
    uint32_t flags;
    uint64_t session_id;
    uint64_t timeline_epoch;
    uint64_t source_segment;
    uint64_t stream_group_revision;
    uint64_t decode_gen;
    uint64_t au_id;
    int64_t  raw_pts;
    int64_t  position;
    uint64_t anchor_rev;
    int32_t  timebase_num;
    int32_t  timebase_den;
    int32_t  poc;
    uint8_t  layer_role;
    uint8_t  anchor_kind;
    uint8_t  nal_type;
    uint8_t  reserved;
};

/* Single-layer immutable read-only frame identity (no raw pointers). */
struct dv_frame_identity {
    uint64_t session_id;
    uint64_t timeline_epoch;
    uint64_t source_segment;
    uint64_t stream_group_revision;
    uint64_t decode_gen;
    uint64_t au_id;
    int64_t  raw_pts;
    int32_t  timebase_num;
    int32_t  timebase_den;
    double   pts_sec;
    int32_t  poc;
    int64_t  position;
    uint64_t anchor_rev;
    uint8_t  layer_role;
    uint8_t  anchor_kind;
    uint8_t  nal_type;
    uint8_t  reserved;
    uint32_t flags;
};

/* Output of pairing decision preserving both raw BL and raw EL identities untouched. */
struct dv_pair_decision {
    bool     paired;
    uint32_t key_kind;
    uint32_t anchor_kind;
    uint32_t health_flags;
    uint32_t reason_code;
    int64_t  shift;
    double   unified_bl_pts;
    struct dv_frame_identity bl;
    struct dv_frame_identity el;
};

/* Source classification result preventing premature irreversible HDR210 filtering. */
struct dv_source_classification {
    enum dv_source_kind kind;
    bool track_declared_dovi;
    bool frame_has_dovi;
    bool dual_layer_expected;
    bool conflict;
    bool allow_hdr210_prefilter;
    const char *reason;
};

struct dv_source_input {
    bool track_dovi;
    int  dv_profile;
    bool dv_el_present;
    bool dovi_split_au;
    bool dovi_layered;
    bool has_el_sibling;
    bool is_hdr10_signaled;
    bool is_hlg_signaled;
    bool frame_has_rpu;
    bool frame_has_parsed_meta;
    bool frame_has_el;
    bool track_conflict;
};

struct dv_rpu_evidence {
    enum dv_rpu_origin origin;
    enum dv_rpu_crc_status crc_status;
    enum dv_el_type el_type;
    enum dv_layer_role source_layer;
    bool valid;
    bool conflict;
    bool residual_signaled;
    bool mel_retain_metadata_refs;
    size_t raw_rpu_size;
    size_t parsed_meta_size;
    const char *reason;
};

struct dv_frame_evidence {
    struct dv_frame_identity bl_id;
    struct dv_pair_decision pair;
    struct dv_source_classification source;
    struct dv_rpu_evidence rpu;
    bool bl_corrupt;
    bool el_corrupt;
    bool ref_chain_healthy;
};

struct dv_frame_receipt {
    uint64_t picture_id;
    uint64_t timeline_epoch;
    uint64_t output_epoch;
    bool paired;
    bool rpu_valid;
    bool residual_submitted;
    bool residual_applied_known;
    bool residual_applied;
    uint32_t reject_reason;
    const char *degrade_reason;
    enum dv_el_type el_type;
    enum dv_rpu_origin rpu_origin;
};

/* --- source.c --- */
struct dv_source_classification dv_source_classify(const struct dv_source_input *in);

/* --- metadata.c --- */
struct dv_rpu_layer_input {
    bool raw_rpu_present;
    size_t raw_rpu_size;
    const void *parsed_meta;
    size_t parsed_meta_size;
    bool parse_failed;
    bool frame_healthy;
    bool crc_checked;
    bool crc_failed;
    bool crc_strict_exploded;
};

struct dv_rpu_evidence dv_metadata_resolve(const struct dv_rpu_layer_input *bl,
                                           const struct dv_rpu_layer_input *el,
                                           bool el_associated_same_domain,
                                           bool el_pixels_to_be_dropped);

/* --- poc.c --- */
struct dv_poc_sample {
    int32_t poc;
    bool ok;
    bool is_idr;
    bool is_irap;
    bool is_cra;
    bool nonzero_layer;
    bool param_sets_ok;
    uint8_t nal_type;
};

struct dv_poc_tracker {
    int64_t off;
    int64_t high;
    uint64_t count;
    bool initialized;
    bool failed;
};

struct dv_poc_aligner {
    bool locked;
    enum dv_anchor_kind anchor_kind;
    int64_t shift; /* BL.pos - EL.pos */
    uint64_t anchor_rev;
    bool failed;
};

void dv_poc_tracker_reset(struct dv_poc_tracker *t);
bool dv_poc_tracker_push(struct dv_poc_tracker *t, const struct dv_poc_sample *s,
                         int64_t *out_pos);
void dv_poc_aligner_reset(struct dv_poc_aligner *a);
bool dv_poc_aligner_anchor(struct dv_poc_aligner *a,
                           int64_t bl_pos, bool bl_idr, bool bl_params_ok,
                           int64_t el_pos, bool el_idr, bool el_params_ok,
                           bool same_source_au, bool no_packet_loss,
                           bool is_cra_only);
bool dv_poc_aligner_matches(const struct dv_poc_aligner *a,
                            int64_t bl_pos, int64_t el_pos);
bool dv_hevc_inspect_au(const uint8_t *data, size_t size, int nal_length_size,
                        bool *out_is_idr, bool *out_is_irap,
                        bool *out_is_cra, bool *out_nonzero_layer,
                        uint8_t *out_nal_type);

/* --- pair.c --- */
#define DV_SHADOW_LOG_CAP 16

struct dv_shadow_entry {
    uint64_t bl_au;
    uint64_t el_au_off;
    uint64_t el_au_poc;
    int64_t  bl_pos;
    int64_t  el_pos;
    bool     diverged;
};

struct dv_shadow_state {
    struct dv_shadow_entry ring[DV_SHADOW_LOG_CAP];
    size_t write_idx;
    uint64_t total_samples;
    uint64_t divergence_count;
    uint64_t dropped_samples;
};

struct dv_pair_decision dv_pair_decide(enum dv_pair_mode mode,
                                       bool poc_whitelisted,
                                       const struct dv_poc_aligner *aligner,
                                       const struct dv_frame_identity *bl,
                                       const struct dv_frame_identity *el,
                                       struct dv_shadow_state *shadow);

bool dv_pair_ids_match(enum dv_pair_mode mode,
                       bool poc_whitelisted,
                       const struct dv_poc_aligner *aligner,
                       const struct dv_frame_identity *bl,
                       const struct dv_frame_identity *el);

/* Pure 4-step DV-03 queue & bounded wait state machine */
enum dv_wait_budget_state {
    DV_WAIT_READY = 0,
    DV_WAIT_ARMED = 1,
    DV_WAIT_EXHAUSTED = 2,
};

enum dv_queue_action_kind {
    DV_QACT_NEED_INPUT = 0,
    DV_QACT_WAIT       = 1,
    DV_QACT_MATCH      = 2,
    DV_QACT_EMIT_BL    = 3,
    DV_QACT_DROP_EL    = 4,
    DV_QACT_DROP_BL    = 5,
    DV_QACT_EOF        = 6,
};

struct dv_queue_action {
    enum dv_queue_action_kind kind;
    int el_index;
    enum dv_pair_reason reason;
    bool arm_timer;
    bool reset_timer;
    bool drain_el;
};

struct dv_pair_queue_ctrl {
    enum dv_wait_budget_state wait_state;
    uint64_t active_deadline_ns;
    uint64_t paused_remaining_ns;
    bool budget_frozen;
    bool quarantine_active;
    bool has_last_bl_pos;
    int64_t last_bl_pos;
    bool has_last_bl_pts;
    double last_bl_pts;
    int bl_scans_since_el_progress;
    uint64_t el_dropped_count;
    uint64_t deadlock_drains;
    uint64_t wait_timeouts;
    uint64_t ref_quarantines;
};

void dv_pair_queue_ctrl_reset(struct dv_pair_queue_ctrl *c);
void dv_pair_queue_ctrl_freeze(struct dv_pair_queue_ctrl *c, bool freeze, uint64_t now_ns);
void dv_pair_queue_ctrl_on_timeout(struct dv_pair_queue_ctrl *c);
void dv_pair_queue_ctrl_on_el_corrupt(struct dv_pair_queue_ctrl *c);
bool dv_pair_queue_ctrl_admit_el(struct dv_pair_queue_ctrl *c,
                                 const struct dv_frame_identity *el,
                                 uint64_t current_epoch);

struct dv_queue_action dv_pair_queue_step(struct dv_pair_queue_ctrl *c,
                                          enum dv_pair_mode mode,
                                          bool poc_whitelisted,
                                          const struct dv_poc_aligner *aligner,
                                          const struct dv_frame_identity *bl_q,
                                          int bl_count,
                                          const struct dv_frame_identity *el_q,
                                          int el_count,
                                          bool bl_eof,
                                          bool el_eof,
                                          bool downstream_ready,
                                          bool el_possible,
                                          bool wait_expired,
                                          uint64_t current_epoch,
                                          bool allow_el_drop_stale);

/* --- receipt.c --- */
struct dv_frame_receipt dv_record_receipt(uint64_t picture_id,
                                          uint64_t timeline_epoch,
                                          uint64_t output_epoch,
                                          const struct dv_frame_evidence *ev,
                                          bool residual_submitted,
                                          bool backend_receipt_valid,
                                          bool backend_residual_applied,
                                          uint32_t reject_reason,
                                          const char *degrade_reason);

const char *dv_source_kind_name(enum dv_source_kind k);
const char *dv_rpu_origin_name(enum dv_rpu_origin o);
const char *dv_rpu_crc_name(enum dv_rpu_crc_status s);
const char *dv_el_type_name(enum dv_el_type t);
const char *dv_pair_mode_name(enum dv_pair_mode m);
const char *dv_pair_reason_name(enum dv_pair_reason r);

#ifdef __cplusplus
}
#endif
