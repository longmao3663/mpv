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
    uint32_t stride_bytes = 0;
    yu_ui_rect_i32_t dirty_rect{0, 0, 0, 0};
    std::vector<uint8_t> pixels; // premultiplied BGRA
};

class SoftwareRasterBackend {
 public:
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

 private:
    void clear_surface(std::vector<uint8_t>& buf, int32_t w, int32_t h);
    void fill_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                          const RectF& r, ColorRGBA col, float opacity);
    void fill_rounded_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                                  const RectF& r, float radius, ColorRGBA col, float opacity);
    void stroke_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                            const RectF& r, float width, ColorRGBA col, float opacity);
    void draw_text_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                          const RectF& r, const std::string& utf8, float font_size,
                          ColorRGBA col, float opacity, int32_t align);

    uint64_t max_cache_bytes_ = YU_UI_DEFAULT_MAX_CACHE_BYTES;
    uint64_t cache_bytes_ = 0;
    std::vector<uint8_t> canvas_4k_; // reusable 3840x2160 premul BGRA buffer (~31.64 MiB)
};

}  // namespace yu::ui

#endif  // MPV_PLAYER_YU_UI_SOFTWARE_BACKEND_H
