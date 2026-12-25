/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <math.h>
#include <stdbool.h>

// aspect.c floors one fitted axis to a whole swapchain pixel. Test the
// physical display aspect rather than assuming square source pixels.
static inline bool mp_cb1_fitted_extent(int w, int h, int dw, int dh, double par)
{
    if (w <= 0 || h <= 0 || dw <= 0 || dh <= 0 || !isfinite(par) || par <= 0)
        return false;
    double ar_width = dw * par;
    double delta = fabs(w * (double)dh - h * ar_width);
    return isfinite(ar_width) && isfinite(delta) &&
           delta <= fmax(dh, ar_width) + 0.001;
}
