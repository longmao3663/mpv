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
    assert(!hdr210_dovi_native_required(0, false, false)); // HDR10
    assert(!hdr210_dovi_native_required(5, true, false)); // existing P5 backend
    assert(hdr210_dovi_native_required(7, false, false)); // seek/recovery window
    assert(hdr210_dovi_native_required(7, true, true));  // FEL
    assert(hdr210_dovi_native_required(8, true, false)); // keep RPU
    assert(hdr210_dovi_native_required(0, true, false)); // undeclared RPU
    assert(hdr210_dovi_native_required(5, true, true));  // incompatible EL
    return 0;
}
