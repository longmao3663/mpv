/*
 * This file is part of mpv, distributed under the GNU Lesser General Public
 * License, version 2.1 or (at your option) any later version.
 */
#include <assert.h>
#include "filters/dovi_pair_identity.h"

int main(void)
{
    struct dovi_pair_identity a = {.au = 8, .split_au = true};
    struct dovi_pair_identity b = a;
    assert(dovi_pair_matches(a, b)); // same AU, no timestamps
    b.au = 9;
    assert(!dovi_pair_matches(a, b)); // repeated PTS or seek cannot alias AU
    a.pts = b.pts = 4.0;
    a.pts_valid = b.pts_valid = true;
    assert(!dovi_pair_matches(a, b));
    b.au = 0;
    assert(!dovi_pair_matches(a, b)); // missing opaque propagation
    b.split_au = false;
    assert(!dovi_pair_matches(a, b)); // never mix provenance types
    a.split_au = false;
    assert(dovi_pair_matches(a, b)); // independent streams, real PTS
    b.pts_valid = false;
    assert(!dovi_pair_matches(a, b)); // never compare synthetic PTS
    b.pts_valid = true;
    b.pts = 4.04;
    assert(!dovi_pair_matches(a, b));
    b.pts = NAN;
    assert(!dovi_pair_matches(a, b));
    b.pts = 4;
    b.corrupt = true;
    assert(!dovi_pair_matches(a, b));
    b.corrupt = false;
    a.corrupt = true;
    assert(!dovi_pair_matches(a, b));
    enum dovi_pair_wait_budget budget = DOVI_WAIT_READY;
    assert(dovi_pair_wait_arm(&budget));
    assert(budget == DOVI_WAIT_ARMED);
    for (int n = 0; n < 256; n++)
        assert(!dovi_pair_wait_arm(&budget)); // same deadline before timeout
    dovi_pair_wait_timeout(&budget);
    assert(budget == DOVI_WAIT_EXHAUSTED);
    for (int n = 0; n < 256; n++) {
        assert(!dovi_pair_wait_arm(&budget)); // no per-BL retry on damaged span
        dovi_pair_wait_timeout(&budget);
        assert(budget == DOVI_WAIT_EXHAUSTED);
    }
    dovi_pair_wait_recover(&budget); // successful exact pair or seek/reset
    assert(dovi_pair_wait_arm(&budget));
    dovi_pair_wait_recover(&budget); // successful pair before deadline
    dovi_pair_wait_timeout(&budget); // late wake from canceled timer is inert
    assert(budget == DOVI_WAIT_READY);
    assert(dovi_pair_wait_arm(&budget));
    return 0;
}
