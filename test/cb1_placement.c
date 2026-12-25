/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <float.h>
#include "video/out/gpu_next/cb1/placement.h"

int main(void)
{
    // Avoid assert(): release builds must run these tests too.
    return !(mp_cb1_fitted_extent(324,216,384,256,1) &&
             mp_cb1_fitted_extent(383,215,16,9,1) &&
             mp_cb1_fitted_extent(383,160,239,100,1) &&
             mp_cb1_fitted_extent(383,383,1,1,1) &&
             mp_cb1_fitted_extent(320,180,4,3,4.0/3.0) &&
             !mp_cb1_fitted_extent(384,216,384,256,1) &&
             !mp_cb1_fitted_extent(0,1,1,1,1) &&
             !mp_cb1_fitted_extent(2,2,0,1,1) &&
             !mp_cb1_fitted_extent(2,2,2,2,NAN) &&
             !mp_cb1_fitted_extent(2,2,2,2,DBL_MAX));
}
