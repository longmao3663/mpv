#ifndef MP_HDR210_SMOOTH_MOTION_H
#define MP_HDR210_SMOOTH_MOTION_H

#include <math.h>
#include <stdbool.h>

enum hdr210_smooth_policy {
    HDR210_SMOOTH_OFF,
    HDR210_SMOOTH_AVOID_JUDDER,
    HDR210_SMOOTH_ALMOST_ALWAYS,
    HDR210_SMOOTH_ALWAYS,
};

enum { HDR210_SMOOTH_MAX_INPUTS = 4 };

static inline bool hdr210_smooth_active(int policy, double source_period, double refresh_period)
{
    if (!isfinite(source_period) || !isfinite(refresh_period) ||
        source_period <= 0 || refresh_period <= 0)
        return false;
    if (policy == HDR210_SMOOTH_ALWAYS)
        return true;
    if (policy != HDR210_SMOOTH_AVOID_JUDDER && policy != HDR210_SMOOTH_ALMOST_ALWAYS)
        return false;

    // madVR64.ax normalizes to the nearest multiple only on the upsampling side.
    double ratio = source_period / refresh_period;
    double multiple = floor(ratio + 0.5);
    double normalized = ratio > 1.0 ? ratio / multiple : ratio;
    return fabs(normalized - 1.0) > 0.01 ||
           (policy == HDR210_SMOOTH_ALMOST_ALWAYS && multiple > 1.0);
}

static inline double hdr210_smooth_overlap(double begin, double end,
                                           double start, double duration)
{
    return fmax(0.0, fmin(end, start + duration) - fmax(begin, start)) / duration;
}

#endif
