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

#endif
