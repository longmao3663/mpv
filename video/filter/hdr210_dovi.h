#ifndef MPV_HDR210_DOVI_H
#define MPV_HDR210_DOVI_H

#include <stdbool.h>

static inline bool hdr210_dovi_dimensions_supported(int width, int height)
{
#ifdef _WIN32
    return width == 3840 && height == 2160;
#else
    return (width == 3840 && height == 2160) ||
           (width == 1920 && height == 1080);
#endif
}

// A Profile 7 or Profile 8 stream can regain RPU/EL after seek or carry a
// track-level DV declaration while an individual frame lacks side data. Both
// must stay owned by native playback instead of leaking into HDR210.
// Profile 5 keeps the existing explicitly supported single-layer HDR210 path.
static inline bool hdr210_dovi_native_required_ctx(int profile,
                                                   bool track_declared_dovi,
                                                   int track_declared_profile,
                                                   bool segment_dovi_protected,
                                                   bool has_dovi,
                                                   bool has_el,
                                                   bool layered)
{
    if (layered || has_el || segment_dovi_protected)
        return true;
    if (profile == 7 || profile == 8 ||
        track_declared_profile == 7 || track_declared_profile == 8)
        return true;
    if (track_declared_dovi && profile != 5 && track_declared_profile != 5)
        return true;
    return profile != 5 && has_dovi;
}

static inline bool hdr210_dovi_native_required(int profile, bool has_dovi,
                                               bool has_el, bool layered)
{
    return hdr210_dovi_native_required_ctx(profile, false, 0, false,
                                           has_dovi, has_el, layered);
}

#endif
