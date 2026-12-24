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

// A Profile 7 stream can regain RPU/EL after seek, so its base fallback
// remains owned by native playback. Other parsed DV profiles are not HDR10.
// Profile 5 keeps the existing explicitly supported HDR210 reconstruction.
static inline bool hdr210_dovi_native_required(int profile, bool has_dovi,
                                               bool has_el, bool layered)
{
    return layered || profile == 7 || has_el || (profile != 5 && has_dovi);
}

#endif
