#include <assert.h>
#include <stdbool.h>

#include "video/filter/hdr210_dovi.h"
#include "video/mp_image.h"
#include "video/img_format.h"
#include "video/fmt-conversion.h"
#include <libavutil/pixfmt.h>
#include "ta/ta_talloc.h"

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
    assert(!hdr210_dovi_native_required(0, false, false, false)); // HDR10
    assert(!hdr210_dovi_native_required(5, true, false, false)); // existing P5 backend
    assert(hdr210_dovi_native_required(7, false, false, false)); // seek/recovery window
    assert(hdr210_dovi_native_required(7, true, true, false));  // FEL
    assert(hdr210_dovi_native_required(8, true, false, false)); // keep RPU
    assert(hdr210_dovi_native_required(0, true, false, false)); // undeclared RPU
    assert(hdr210_dovi_native_required(5, true, true, false));  // incompatible EL
    // Real independent-layer BL with unknown profile, no RPU/EL before seek
    // recovery or during missing frames must not become ordinary HDR10.
    assert(hdr210_dovi_native_required(0, false, false, true));
    assert(hdr210_dovi_native_required(0, true, true, true));
    assert(hdr210_dovi_native_required(5, true, false, true));

    // Hardware downloads, filters and other attribute-preserving copies
    // must retain provenance independently of RPU and per-AU EL flags.
    int fmt = pixfmt2imgfmt(AV_PIX_FMT_YUV420P10LE);
    assert(fmt);
    struct mp_image *src = mp_image_alloc(fmt, 32, 32);
    struct mp_image *dst = mp_image_alloc(fmt, 32, 32);
    assert(src && dst);
    src->dovi_layered = true;
    src->dolby_vision_profile = 0;
    src->dovi_el_expected = false;
    mp_image_copy_attributes(dst, src);
    assert(dst->dovi_layered && !dst->dolby_vision_profile && !dst->dovi_el_expected);
    struct mp_image *ref = mp_image_new_ref(dst);
    assert(ref && ref->dovi_layered);
    talloc_free(ref);
    // Destination reuse for a different ordinary source clears old ownership.
    src->dovi_layered = false;
    mp_image_copy_attributes(dst, src);
    assert(!dst->dovi_layered);
    talloc_free(dst);
    talloc_free(src);
    return 0;
}
