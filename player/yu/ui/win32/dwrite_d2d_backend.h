/*
 * Windows DirectWrite + Direct2D offscreen 4K premultiplied BGRA backend.
 * Compiled on Windows (_WIN32) only; core UI logic stays HWND-free.
 */

#ifndef MPV_PLAYER_YU_UI_DWRITE_D2D_BACKEND_H
#define MPV_PLAYER_YU_UI_DWRITE_D2D_BACKEND_H

#ifdef _WIN32
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "player/yu/ui/core_types.h"
#include "player/yu/ui/raster/software_backend.h"

namespace yu::ui {

// Cache key: font + size + locale + weight + width + DPI + scale (02 §2.4).
struct TextLayoutCacheKey {
    std::string text;
    std::string locale;
    int32_t font_size_px = 36;
    int32_t max_width_px = 0;
    int32_t dpi_x100 = 100;
    int32_t scale_x100 = 100;
    bool operator==(const TextLayoutCacheKey& o) const {
        return font_size_px == o.font_size_px && max_width_px == o.max_width_px &&
               dpi_x100 == o.dpi_x100 && scale_x100 == o.scale_x100 &&
               text == o.text && locale == o.locale;
    }
};

struct TextLayoutCacheKeyHash {
    size_t operator()(const TextLayoutCacheKey& k) const;
};

class DWriteD2DBackend {
 public:
    explicit DWriteD2DBackend(uint64_t max_cache_bytes = YU_UI_DEFAULT_MAX_CACHE_BYTES,
                              float ref_white_nits = YU_UI_DEFAULT_REF_WHITE_NITS);
    ~DWriteD2DBackend();

    bool initialize();
    void shutdown();
    bool is_ready() const { return ready_; }
    void set_locale(const std::string& locale);

    // Renders 3840x2160 offscreen target via Direct2D + DirectWrite (grayscale AA,
    // bidi layout, system font fallback), maps premultiplied BGRA pixels with
    // dirty-rect metadata, and records sRGB + UI reference white nits.
    bool render(const LayoutResult& layout, RasterSurface& out_surface);
    void evict_text_cache();

    uint64_t cache_bytes() const { return cache_bytes_; }
    float ref_white_nits() const { return ref_white_nits_; }

 private:
    Microsoft::WRL::ComPtr<IDWriteTextLayout> get_or_create_text_layout(
        const DrawCommand& cmd, const std::string& locale, double dpi_scale);

    uint64_t max_cache_bytes_ = YU_UI_DEFAULT_MAX_CACHE_BYTES;
    uint64_t cache_bytes_ = 0;
    float ref_white_nits_ = YU_UI_DEFAULT_REF_WHITE_NITS;
    std::string locale_ = "zh-CN";
    bool ready_ = false;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_factory_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_factory_;
    Microsoft::WRL::ComPtr<IWICImagingFactory> wic_factory_;
    Microsoft::WRL::ComPtr<IWICBitmap> wic_bitmap_;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> rt_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    std::unordered_map<TextLayoutCacheKey,
                       Microsoft::WRL::ComPtr<IDWriteTextLayout>,
                       TextLayoutCacheKeyHash> text_cache_;
};

}  // namespace yu::ui

#endif  // _WIN32
#endif  // MPV_PLAYER_YU_UI_DWRITE_D2D_BACKEND_H
