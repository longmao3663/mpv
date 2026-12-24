/*
 * This file is part of mpv, distributed under the GNU Lesser General Public
 * License, version 2.1 or (at your option) any later version.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <math.h>

#define DOVI_PAIR_PTS_TOLERANCE 1e-6

struct dovi_pair_identity {
    uint64_t au;
    double pts;
    bool split_au;
    bool pts_valid;
    bool corrupt;
};

static inline bool dovi_pair_matches(struct dovi_pair_identity bl,
                                     struct dovi_pair_identity el)
{
    if (bl.corrupt || el.corrupt)
        return false;
    // A splitter-generated frame must never fall back to inferred timestamps
    // if either decoder lost the packet's AU identity.
    if (bl.split_au || el.split_au)
        return bl.split_au && el.split_au && bl.au && bl.au == el.au;
    // Independent tracks have no shared AU identity. Only actual decoded PTS
    // can establish a match; playback-generated / missing PTS cannot.
    return bl.pts_valid && el.pts_valid && isfinite(bl.pts) &&
           isfinite(el.pts) && fabs(bl.pts - el.pts) <= DOVI_PAIR_PTS_TOLERANCE;
}

// One bounded wait budget per interval without a successful EL association.
// In particular, forwarding a BL-only frame must not replenish the budget.
enum dovi_pair_wait_budget {
    DOVI_WAIT_READY,
    DOVI_WAIT_ARMED,
    DOVI_WAIT_EXHAUSTED,
};

static inline bool dovi_pair_wait_arm(enum dovi_pair_wait_budget *budget)
{
    if (*budget != DOVI_WAIT_READY)
        return false;
    *budget = DOVI_WAIT_ARMED;
    return true;
}

static inline void dovi_pair_wait_timeout(enum dovi_pair_wait_budget *budget)
{
    if (*budget == DOVI_WAIT_ARMED)
        *budget = DOVI_WAIT_EXHAUSTED;
}

static inline void dovi_pair_wait_recover(enum dovi_pair_wait_budget *budget)
{
    *budget = DOVI_WAIT_READY;
}
