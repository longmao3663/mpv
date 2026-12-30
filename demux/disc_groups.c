/*
 * This file is part of mpv (YU Player Core P3 dynamic stream group resolver).
 */

#include "disc_groups.h"

#include <stdio.h>
#include <string.h>

#define DISC_HEVC_CODING_TYPE 0x24

void disc_group_resolver_init(struct disc_group_resolver *r)
{
    if (!r)
        return;
    memset(r, 0, sizeof(*r));
    r->next_revision = 1;
}

static bool is_valid_dv_el_pid(int32_t pid)
{
    return (pid >= 0x1011 && pid <= 0x101F);
}

static bool snapshot_differs(const struct disc_group_snapshot *a,
                             const struct disc_group_snapshot *b)
{
    return a->source_segment != b->source_segment ||
           a->bl_pid != b->bl_pid ||
           a->el_pid != b->el_pid ||
           a->dependency_source != b->dependency_source ||
           a->confidence != b->confidence ||
           a->selected_confirmed != b->selected_confirmed ||
           a->el_stream_ptr != b->el_stream_ptr;
}

void disc_group_resolve(struct disc_group_resolver *r,
                        const struct disc_group_input *in,
                        struct disc_group_snapshot *out)
{
    if (!r || !in)
        return;

    /* Build candidate completely into local staging before atomic publish. */
    struct disc_group_snapshot staged;
    memset(&staged, 0, sizeof(staged));
    staged.source_segment = in->source_segment;
    staged.bl_pid = in->bl_pid;
    staged.el_stream_ptr = in->el_stream_ptr;

    bool have_disc_candidate = false;
    bool disc_conflict = false;
    int32_t disc_el_pid = 0;

    int eligible = 0;
    for (int i = 0; i < in->num_dv_candidates && i < DISC_GROUPS_MAX_CANDIDATES; i++) {
        const struct disc_dv_candidate *c = &in->dv_candidates[i];
        /* Never treat secondary video (PiP) as EL. */
        if (c->is_pip)
            continue;
        if (!c->is_el_role)
            continue;
        if (c->pid == in->bl_pid)
            continue;
        if (!is_valid_dv_el_pid(c->pid))
            continue;
        if (c->coding_type != 0 && c->coding_type != DISC_HEVC_CODING_TYPE)
            continue;
        if (eligible == 0) {
            disc_el_pid = c->pid;
            have_disc_candidate = true;
        } else if (c->pid != disc_el_pid) {
            /* Multiple distinct EL candidates are ambiguous: isolate! */
            disc_conflict = true;
        }
        eligible++;
    }

    if (in->has_pmt_explicit) {
        if (in->pmt_el_is_pip || in->pmt_el_pid == in->bl_pid ||
            !is_valid_dv_el_pid(in->pmt_el_pid)) {
            staged.confidence = DISC_CONF_CONFLICT;
            staged.dependency_source = DISC_DEP_PMT_EXPLICIT;
            snprintf(staged.degrade_reason, sizeof(staged.degrade_reason),
                     "pmt_el_invalid_or_pip");
        } else if (in->pmt_el_coding_type != 0 &&
                   in->pmt_el_coding_type != DISC_HEVC_CODING_TYPE) {
            staged.confidence = DISC_CONF_CONFLICT;
            staged.dependency_source = DISC_DEP_PMT_EXPLICIT;
            snprintf(staged.degrade_reason, sizeof(staged.degrade_reason),
                     "pmt_el_codec_mismatch");
        } else if (have_disc_candidate && !disc_conflict &&
                   disc_el_pid != in->pmt_el_pid) {
            /* Conflicting PMT vs disc dv_streams declaration: isolate! */
            staged.confidence = DISC_CONF_CONFLICT;
            staged.dependency_source = DISC_DEP_PMT_EXPLICIT;
            snprintf(staged.degrade_reason, sizeof(staged.degrade_reason),
                     "pmt_vs_disc_dv_streams_conflict");
        } else {
            /* PMT explicit dependency wins (highest priority). */
            staged.el_pid = in->pmt_el_pid;
            staged.dependency_source = DISC_DEP_PMT_EXPLICIT;
            staged.confidence = DISC_CONF_CONFIRMED;
            staged.selected_confirmed = in->demux_selected_confirmed;
            staged.bind_ready = staged.selected_confirmed;
            if (!staged.selected_confirmed) {
                snprintf(staged.degrade_reason, sizeof(staged.degrade_reason),
                         "awaiting_demux_selection");
            }
        }
    } else if (disc_conflict) {
        staged.confidence = DISC_CONF_CONFLICT;
        staged.dependency_source = DISC_DEP_DISC_DV_STREAMS;
        snprintf(staged.degrade_reason, sizeof(staged.degrade_reason),
                 "multiple_dv_stream_candidates");
    } else if (have_disc_candidate) {
        /* Disc dv_streams only provides a pending candidate until PMT/packet confirms. */
        staged.el_pid = disc_el_pid;
        staged.dependency_source = DISC_DEP_DISC_DV_STREAMS;
        staged.confidence = DISC_CONF_PENDING;
        staged.selected_confirmed = false;
        staged.bind_ready = false;
        snprintf(staged.degrade_reason, sizeof(staged.degrade_reason),
                 "pending_pmt_confirmation");
    } else {
        staged.confidence = DISC_CONF_NONE;
        staged.dependency_source = DISC_DEP_NONE;
    }

    bool same_ptr_cross_group =
        (in->el_stream_ptr != NULL &&
         r->last_el_stream_ptr == in->el_stream_ptr &&
         (r->last_source_segment != in->source_segment ||
          r->published.bl_pid != staged.bl_pid ||
          r->published.el_pid != staged.el_pid ||
          r->published.confidence != staged.confidence));

    bool changed = !r->last_had_group ||
                   snapshot_differs(&r->published, &staged) ||
                   same_ptr_cross_group;

    if (changed) {
        staged.stream_group_revision = r->next_revision++;
        staged.stale_eof_cleared = same_ptr_cross_group ||
                                   (r->last_source_segment != in->source_segment);
        staged.rebind_required = same_ptr_cross_group ||
                                 (r->published.el_pid != staged.el_pid) ||
                                 (r->published.bind_ready != staged.bind_ready) ||
                                 (r->published.confidence != staged.confidence);
        r->published = staged;
        r->last_source_segment = in->source_segment;
        r->last_el_stream_ptr = in->el_stream_ptr;
        r->last_had_group = true;
    }

    if (out)
        *out = r->published;
}

bool disc_group_confirm_selection(struct disc_group_resolver *r,
                                  uint64_t revision,
                                  const void *el_stream_ptr,
                                  struct disc_group_snapshot *out)
{
    if (!r || !r->last_had_group)
        return false;
    if (revision != r->published.stream_group_revision)
        return false;
    if (r->published.confidence != DISC_CONF_CONFIRMED)
        return false;

    bool ptr_changed = (el_stream_ptr != r->published.el_stream_ptr);
    if (r->published.selected_confirmed && !ptr_changed) {
        if (out)
            *out = r->published;
        return true;
    }

    struct disc_group_snapshot next = r->published;
    next.stream_group_revision = r->next_revision++;
    next.selected_confirmed = true;
    next.bind_ready = true;
    next.el_stream_ptr = el_stream_ptr;
    next.stale_eof_cleared = true;
    next.rebind_required = true;
    next.degrade_reason[0] = '\0';

    r->published = next;
    r->last_el_stream_ptr = el_stream_ptr;
    if (out)
        *out = r->published;
    return true;
}

void disc_group_revoke(struct disc_group_resolver *r,
                       uint64_t new_source_segment,
                       const char *reason,
                       struct disc_group_snapshot *out)
{
    if (!r)
        return;
    struct disc_group_snapshot next;
    memset(&next, 0, sizeof(next));
    next.stream_group_revision = r->next_revision++;
    next.source_segment = new_source_segment;
    next.bl_pid = r->published.bl_pid;
    next.el_pid = 0;
    next.dependency_source = DISC_DEP_NONE;
    next.confidence = DISC_CONF_NONE;
    next.selected_confirmed = false;
    next.bind_ready = false;
    next.stale_eof_cleared = true;
    next.rebind_required = true;
    if (reason && reason[0])
        snprintf(next.degrade_reason, sizeof(next.degrade_reason), "%s", reason);

    r->published = next;
    r->last_source_segment = new_source_segment;
    r->last_el_stream_ptr = NULL;
    r->last_had_group = true;
    if (out)
        *out = r->published;
}

const char *disc_dep_source_name(enum disc_dep_source src)
{
    switch (src) {
    case DISC_DEP_DISC_DV_STREAMS: return "disc_dv_streams";
    case DISC_DEP_PMT_EXPLICIT:    return "pmt_explicit";
    case DISC_DEP_NONE:
    default:                       return "none";
    }
}

const char *disc_group_confidence_name(enum disc_group_confidence c)
{
    switch (c) {
    case DISC_CONF_PENDING:   return "pending";
    case DISC_CONF_CONFIRMED: return "confirmed";
    case DISC_CONF_CONFLICT:  return "conflict";
    case DISC_CONF_NONE:
    default:                  return "none";
    }
}
