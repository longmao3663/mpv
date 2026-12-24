#include <assert.h>
#include <stdbool.h>

#include "video/filter/hdr210_dovi.h"

int main(void)
{
#ifdef _WIN32
    assert(hdr210_dovi_dimensions_supported(3840, 2160));
    assert(!hdr210_dovi_dimensions_supported(1920, 1080));
#else
    assert(hdr210_dovi_dimensions_supported(3840, 2160));
    assert(hdr210_dovi_dimensions_supported(1920, 1080));
#endif
    assert(!hdr210_dovi_dimensions_supported(2560, 1440));
    assert(!hdr210_dovi_dimensions_supported(1920, 1088));
    assert(!hdr210_dovi_dimensions_supported(0, 0));
    return 0;
}
