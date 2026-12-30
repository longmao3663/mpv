/*
 * Platform-independent 3840x2160 premultiplied BGRA software raster backend
 * with high-quality area-averaging downscale and dirty-rect tracking.
 * Used for Linux compilation, unit tests, and pixel/premult/memory verification.
 */

#ifndef MPV_PLAYER_YU_UI_SOFTWARE_BACKEND_H
#define MPV_PLAYER_YU_UI_SOFTWARE_BACKEND_H

#include <cstdint>
#include <vector>

#include "player/yu/ui/core_types.h"

namespace yu::ui {

struct RasterSurface {
    int32_t width = 0;
    int32_t height = 0;
    int32_t alloc_height = 0;
    uint32_t stride_bytes = 0;
    uint32_t byte_align = 64;
    yu_ui_rect_i32_t dirty_rect{0, 0, 0, 0};
    std::vector<uint8_t> pixels; // premultiplied BGRA (sized for 32-line align + byte_align headroom)
};

class SoftwareRasterBackend {
 public:
    static constexpr int32_t kSurfaceByteAlign = 64;
    static constexpr int32_t kSurfaceHeightAlign = 32; // matches mp_image_layout MP_ALIGN_UP(h, 32)

    static uint32_t aligned_stride_bytes(int32_t w, int32_t align = kSurfaceByteAlign) {
        if (w <= 0) return 0;
        const uint64_t line = static_cast<uint64_t>(w) * 4u;
        const uint64_t a = align > 0 ? static_cast<uint64_t>(align) : 1u;
        return static_cast<uint32_t>(((line + a - 1u) / a) * a);
    }

    static int32_t aligned_alloc_height(int32_t h) {
        if (h <= 0) return 0;
        return ((h + kSurfaceHeightAlign - 1) / kSurfaceHeightAlign) * kSurfaceHeightAlign;
    }

    // Total capacity required so mp_image_from_buffer(IMGFMT_BGRA, w, h, align, ...) succeeds
    // even when the caller's base pointer requires up to `align` bytes of padding.
    static size_t aligned_surface_bytes(int32_t w, int32_t h, int32_t align = kSurfaceByteAlign) {
        if (w <= 0 || h <= 0) return 0;
        const size_t stride = static_cast<size_t>(aligned_stride_bytes(w, align));
        const size_t ah = static_cast<size_t>(aligned_alloc_height(h));
        const size_t a = align > 0 ? static_cast<size_t>(align) : 1u;
        return stride * ah + a;
    }

    explicit SoftwareRasterBackend(uint64_t max_cache_bytes = YU_UI_DEFAULT_MAX_CACHE_BYTES);

    // Renders the 4K layout onto the 3840x2160 premultiplied BGRA canvas.
    // If target_w x target_h differs from 3840x2160 (and > 0), performs a single
    // high-quality premultiplied area-averaging downscale pass into out_surface.
    bool render(const LayoutResult& layout,
                RasterSurface& out_surface,
                bool keep_native_4k_canvas = true);

    // High-quality premultiplied area-averaging downscale helper (exposed for tests).
    static void downscale_area_premul_bgra(const uint8_t* src, int32_t src_w, int32_t src_h,
                                           uint32_t src_stride,
                                           uint8_t* dst, int32_t dst_w, int32_t dst_h,
                                           uint32_t dst_stride);

    uint64_t cache_bytes() const { return cache_bytes_; }
    uint64_t cache_budget_bytes() const { return max_cache_bytes_; }
    uint64_t ascii_glyph_hits() const { return ascii_glyph_hits_; }
    uint64_t cjk_fallback_hits() const { return cjk_fallback_hits_; }
    uint64_t other_fallback_hits() const { return other_fallback_hits_; }

 private:
    void clear_surface(std::vector<uint8_t>& buf, int32_t w, int32_t h, uint32_t stride);
    void fill_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch, uint32_t stride,
                          const RectF& r, ColorRGBA col, float opacity);
    void fill_rounded_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch, uint32_t stride,
                                  const RectF& r, float radius, ColorRGBA col, float opacity);
    void stroke_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch, uint32_t stride,
                            const RectF& r, float width, ColorRGBA col, float opacity);
    void draw_text_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch, uint32_t stride,
                          const RectF& r, const std::string& utf8, float font_size,
                          ColorRGBA col, float opacity, int32_t align);

    uint64_t max_cache_bytes_ = YU_UI_DEFAULT_MAX_CACHE_BYTES;
    uint64_t cache_bytes_ = 0;
    uint64_t ascii_glyph_hits_ = 0;
    uint64_t cjk_fallback_hits_ = 0;
    uint64_t other_fallback_hits_ = 0;
    std::vector<uint8_t> canvas_4k_; // reusable 3840x2176 aligned premul BGRA buffer (~31.88 MiB)
};

}  // namespace yu::ui

#endif  // MPV_PLAYER_YU_UI_SOFTWARE_BACKEND_H
