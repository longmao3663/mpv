/*
 * This file is part of mpv (YU Player Core P3 dynamic stream group resolver).
 *
 * Pure C11, zero mpv-internal dependencies so it is independently unit-testable
 * under -Wall -Wextra -Werror.
 */

#ifndef MPV_DEMUX_DISC_GROUPS_H
#define MPV_DEMUX_DISC_GROUPS_H

#include <stdbool.h>
#include <stdint.h>

#define DISC_GROUPS_MAX_CANDIDATES 8

enum disc_dep_source {
    DISC_DEP_NONE = 0,
    DISC_DEP_DISC_DV_STREAMS,
    DISC_DEP_PMT_EXPLICIT,
};

enum disc_group_confidence {
    DISC_CONF_NONE = 0,
    DISC_CONF_PENDING,
    DISC_CONF_CONFIRMED,
    DISC_CONF_CONFLICT,
};

struct disc_dv_candidate {
    int32_t pid;
    uint8_t coding_type;   /* 0x24 = HEVC */
    bool is_pip;           /* secondary video (PiP) must NEVER become EL */
    bool is_el_role;       /* explicit dependent/EL role declared */
};

struct disc_group_input {
    uint64_t source_segment;
    int32_t mpls;
    int32_t play_item;
    int32_t angle;
    int32_t bl_pid;
    uint8_t bl_coding_type;

    /* Explicit PMT/lavf group evidence (highest priority). */
    bool has_pmt_explicit;
    int32_t pmt_el_pid;
    uint8_t pmt_el_coding_type;
    bool pmt_el_is_pip;

    /* Disc-declared BLURAY_CLIP_INFO.dv_streams candidates (fallback only). */
    struct disc_dv_candidate dv_candidates[DISC_GROUPS_MAX_CANDIDATES];
    int num_dv_candidates;

    /* Whether demux has confirmed selection of the target EL for current rev. */
    bool demux_selected_confirmed;
    /* Opaque stream pointer identity to catch same-pointer cross-group reuse. */
    const void *el_stream_ptr;
};

struct disc_group_snapshot {
    uint64_t stream_group_revision;
    uint64_t source_segment;
    int32_t bl_pid;
    int32_t el_pid;
    enum disc_dep_source dependency_source;
    enum disc_group_confidence confidence;
    bool selected_confirmed;
    bool bind_ready;         /* true ONLY when confirmed AND selected_confirmed */
    bool stale_eof_cleared;  /* set when group changed or same pointer reused */
    bool rebind_required;    /* caller must invoke update_vo_chain_el_pair */
    const void *el_stream_ptr;
    char degrade_reason[96];
};

struct disc_group_resolver {
    struct disc_group_snapshot published;
    uint64_t next_revision;
    uint64_t last_source_segment;
    const void *last_el_stream_ptr;
    bool last_had_group;
};

void disc_group_resolver_init(struct disc_group_resolver *r);

/* Resolves internal candidate members first, then publishes a single atomic
 * versioned StreamGroupSnapshot only after resolution completes. */
void disc_group_resolve(struct disc_group_resolver *r,
                        const struct disc_group_input *in,
                        struct disc_group_snapshot *out);

/* Called when demux confirms selection of the EL for the given revision.
 * Stale revisions are ignored and return false. */
bool disc_group_confirm_selection(struct disc_group_resolver *r,
                                  uint64_t revision,
                                  const void *el_stream_ptr,
                                  struct disc_group_snapshot *out);

struct demuxer;
struct disc_group_snapshot;
bool demux_disc_get_group_snapshot(struct demuxer *d, struct disc_group_snapshot *out);

/* Clears active group on segment teardown or return to non-DV menu sharing PID. */
void disc_group_revoke(struct disc_group_resolver *r,
                       uint64_t new_source_segment,
                       const char *reason,
                       struct disc_group_snapshot *out);

const char *disc_dep_source_name(enum disc_dep_source src);
const char *disc_group_confidence_name(enum disc_group_confidence c);

#endif /* MPV_DEMUX_DISC_GROUPS_H */
