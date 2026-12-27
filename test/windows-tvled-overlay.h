/* SPDX-License-Identifier: GPL-2.0-or-later
 * TV-led V7.2 conservative overlap classifier. Pure C, no Windows/GPU.
 * This recognizes affirmative facts, never a window class, process, size, or
 * guessed transparency. Collector must revalidate HWND/identity/facts before
 * using a skip result. It is not proof of physical scan-out or permission to
 * mutate the display.
 */
#ifndef MP_TVLED_OVERLAY_H
#define MP_TVLED_OVERLAY_H
#include <stdbool.h>
#include <stdint.h>

enum tvled_overlay_action {
    TVLED_OVERLAY_SKIP_NONRENDERING,
    TVLED_OVERLAY_SKIP_OUTSIDE,
    TVLED_OVERLAY_BLOCK,
};
// Public Win32/DWM values. ERROR is zero; never interpret a failed query as
// NULLREGION or infer an empty region from a zero-initialized RECT.
enum tvled_overlay_region {
    TVLED_OVERLAY_REGION_UNKNOWN=0, // Win32 ERROR
    TVLED_OVERLAY_REGION_EMPTY=1,   // NULLREGION (successful query)
    TVLED_OVERLAY_REGION_SIMPLE=2,  // SIMPLEREGION
    TVLED_OVERLAY_REGION_COMPLEX=3, // COMPLEXREGION
};
enum {
    TVLED_OVERLAY_CLOAK_APP=1u,
    TVLED_OVERLAY_CLOAK_SHELL=2u,
    TVLED_OVERLAY_CLOAK_INHERITED=4u,
    TVLED_OVERLAY_CLOAK_KNOWN=7u,
    TVLED_OVERLAY_LWA_COLORKEY=1u,
    TVLED_OVERLAY_LWA_ALPHA=2u,
};
struct tvled_overlay_facts {
    // True only for current same-window facts (identity checked around query).
    // A vanished HWND, stale/unknown identity or untrusted result is blocked.
    bool facts_current;
    bool visibility_known, visible, iconic_known, iconic;
    bool rect_known, rect_nonempty, intersects;
    bool cloak_known;
    uint32_t cloak_flags;
    bool ex_style_known, layered, layered_attrs_known;
    uint32_t layered_flags;
    uint8_t alpha;
    bool region_known;
    enum tvled_overlay_region region;
};
static inline enum tvled_overlay_action tvled_overlay_classify(const struct tvled_overlay_facts *s){
    if(!s||!s->facts_current)return TVLED_OVERLAY_BLOCK;

    // Each non-rendering case independently requires positive OS evidence.
    if((s->visibility_known&&!s->visible)||(s->iconic_known&&s->iconic))
        return TVLED_OVERLAY_SKIP_NONRENDERING;
    if(s->cloak_known&&s->cloak_flags&&!(s->cloak_flags&~TVLED_OVERLAY_CLOAK_KNOWN))
        return TVLED_OVERLAY_SKIP_NONRENDERING;
    // A successful GetLayeredWindowAttributes with uniform alpha exactly zero
    // is sufficient, but color key, unknown flags, per-pixel layered windows,
    // WS_EX_TRANSPARENT, or nonzero alpha do not prove invisible output.
    if(s->ex_style_known&&s->layered&&s->layered_attrs_known&&
       s->layered_flags==TVLED_OVERLAY_LWA_ALPHA&&s->alpha==0)
        return TVLED_OVERLAY_SKIP_NONRENDERING;
    if(s->region_known&&s->region==TVLED_OVERLAY_REGION_EMPTY)
        return TVLED_OVERLAY_SKIP_NONRENDERING;

    // Outside only if GetWindowRect succeeded with a nonempty valid rectangle.
    // An empty rect is not an explicit NULLREGION and cannot prove no pixels.
    if(s->rect_known&&s->rect_nonempty&&!s->intersects)
        return TVLED_OVERLAY_SKIP_OUTSIDE;
    return TVLED_OVERLAY_BLOCK;
}
#endif

