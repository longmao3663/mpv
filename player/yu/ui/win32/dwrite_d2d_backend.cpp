#ifdef _WIN32

#include "player/yu/ui/win32/dwrite_d2d_backend.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace yu::ui {

namespace {

std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), len);
    return out;
}

D2D1_COLOR_F to_d2d_color(ColorRGBA c, float opacity) {
    float a = (c.a / 255.0f) * std::max(0.0f, std::min(1.0f, opacity));
    return D2D1::ColorF(c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, a);
}

}  // namespace

size_t TextLayoutCacheKeyHash::operator()(const TextLayoutCacheKey& k) const {
    size_t h = std::hash<std::string>{}(k.text);
    h ^= std::hash<std::string>{}(k.locale) + 0x9e3779b9 + (h << 6) + (h >> 2);
    h ^= static_cast<size_t>(k.font_size_px * 31 + k.max_width_px * 17 + k.dpi_x100 * 13 + k.scale_x100);
    return h;
}

DWriteD2DBackend::DWriteD2DBackend(uint64_t max_cache_bytes, float ref_white_nits)
    : max_cache_bytes_(max_cache_bytes), ref_white_nits_(ref_white_nits) {}

DWriteD2DBackend::~DWriteD2DBackend() {
    shutdown();
}

void DWriteD2DBackend::shutdown() {
    text_cache_.clear();
    brush_.Reset();
    rt_.Reset();
    wic_bitmap_.Reset();
    wic_factory_.Reset();
    dwrite_factory_.Reset();
    d2d_factory_.Reset();
    cache_bytes_ = 0;
    ready_ = false;
}

void DWriteD2DBackend::set_locale(const std::string& locale) {
    if (!locale.empty() && locale_ != locale) {
        locale_ = locale;
        evict_text_cache();
    }
}

void DWriteD2DBackend::evict_text_cache() {
    text_cache_.clear();
    cache_bytes_ = 0;
}

bool DWriteD2DBackend::initialize() {
    if (ready_) return true;

    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory_.GetAddressOf());
    if (FAILED(hr)) return false;

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                             __uuidof(IDWriteFactory),
                             reinterpret_cast<IUnknown**>(dwrite_factory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(wic_factory_.GetAddressOf()));
    if (FAILED(hr)) return false;

    // 3840x2160 premultiplied BGRA (sRGB, reference white tagged separately via UiLayer).
    hr = wic_factory_->CreateBitmap(YU_UI_CANVAS_WIDTH, YU_UI_CANVAS_HEIGHT,
                                    GUID_WICPixelFormat32bppPBGRA,
                                    WICBitmapCacheOnDemand,
                                    wic_bitmap_.GetAddressOf());
    if (FAILED(hr)) return false;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f,
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);

    hr = d2d_factory_->CreateWicBitmapRenderTarget(wic_bitmap_.Get(), props, rt_.GetAddressOf());
    if (FAILED(hr)) return false;

    // Grayscale anti-aliasing avoids small-font color fringing over HDR/WCG video (02 §2.4).
    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    hr = rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), brush_.GetAddressOf());
    if (FAILED(hr)) return false;

    ready_ = true;
    return true;
}

Microsoft::WRL::ComPtr<IDWriteTextLayout> DWriteD2DBackend::get_or_create_text_layout(
    const DrawCommand& cmd, const std::string& locale, double dpi_scale) {
    TextLayoutCacheKey key;
    key.text = cmd.text;
    key.locale = locale;
    key.font_size_px = static_cast<int32_t>(std::lround(cmd.font_size));
    key.max_width_px = static_cast<int32_t>(std::lround(cmd.rect.w));
    key.dpi_x100 = static_cast<int32_t>(std::lround(dpi_scale * 100.0));
    key.scale_x100 = 100;

    auto it = text_cache_.find(key);
    if (it != text_cache_.end()) return it->second;

    // Evict rebuildable text layouts before exceeding budget.
    if (text_cache_.size() >= 256 || cache_bytes_ >= max_cache_bytes_ / 4) {
        evict_text_cache();
    }

    std::wstring wlocale = utf8_to_wide(locale);
    std::wstring wtext = utf8_to_wide(cmd.text);
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = dwrite_factory_->CreateTextFormat(
        L"Segoe UI", nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        std::max(10.0f, cmd.font_size),
        wlocale.empty() ? L"zh-CN" : wlocale.c_str(),
        fmt.GetAddressOf());
    if (FAILED(hr)) return nullptr;

    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetTextAlignment(cmd.align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER
                          : (cmd.align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                            : DWRITE_TEXT_ALIGNMENT_LEADING));
    // Supports bidi shaping & language font fallback automatically via system font collection.
    fmt->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);

    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    hr = dwrite_factory_->CreateTextLayout(
        wtext.c_str(), static_cast<UINT32>(wtext.size()),
        fmt.Get(),
        std::max(1.0f, cmd.rect.w),
        std::max(1.0f, cmd.rect.h),
        layout.GetAddressOf());
    if (FAILED(hr)) return nullptr;

    DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    layout->SetTrimming(&trimming, nullptr);

    text_cache_.emplace(std::move(key), layout);
    cache_bytes_ += 4096;
    return layout;
}

bool DWriteD2DBackend::render(const LayoutResult& layout, RasterSurface& out_surface) {
    if (layout.suspended_zero_size || layout.transform.zero_size) return false;
    if (!ready_ && !initialize()) return false;

    rt_->BeginDraw();
    rt_->Clear(D2D1::ColorF(0, 0, 0, 0));

    // Clip to layout dirty region when valid.
    bool pushed_clip = false;
    if (layout.dirty_canvas_rect.w > 0 && layout.dirty_canvas_rect.h > 0) {
        D2D1_RECT_F clip = D2D1::RectF(
            static_cast<float>(layout.dirty_canvas_rect.x),
            static_cast<float>(layout.dirty_canvas_rect.y),
            static_cast<float>(layout.dirty_canvas_rect.x + layout.dirty_canvas_rect.w),
            static_cast<float>(layout.dirty_canvas_rect.y + layout.dirty_canvas_rect.h));
        rt_->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        pushed_clip = true;
    }

    for (const auto& cmd : layout.draw_list) {
        D2D1_RECT_F rc = D2D1::RectF(cmd.rect.x, cmd.rect.y, cmd.rect.x + cmd.rect.w, cmd.rect.y + cmd.rect.h);
        switch (cmd.kind) {
        case DrawOpKind::Rect:
            brush_->SetColor(to_d2d_color(cmd.fill, cmd.opacity));
            rt_->FillRectangle(rc, brush_.Get());
            break;
        case DrawOpKind::RoundedRect:
            brush_->SetColor(to_d2d_color(cmd.fill, cmd.opacity));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(rc, cmd.radius, cmd.radius), brush_.Get());
            break;
        case DrawOpKind::FocusRing:
            brush_->SetColor(to_d2d_color(cmd.stroke, cmd.opacity));
            rt_->DrawRoundedRectangle(D2D1::RoundedRect(rc, cmd.radius, cmd.radius),
                                      brush_.Get(), std::max(1.0f, cmd.stroke_width));
            break;
        case DrawOpKind::ProgressBar: {
            float cy = cmd.rect.y + cmd.rect.h * 0.5f;
            D2D1_RECT_F track = D2D1::RectF(cmd.rect.x, cy - 8.0f, cmd.rect.x + cmd.rect.w, cy + 8.0f);
            brush_->SetColor(to_d2d_color(cmd.fill, cmd.opacity));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(track, 8.0f, 8.0f), brush_.Get());
            float fw = cmd.rect.w * std::max(0.0f, std::min(1.0f, cmd.progress));
            D2D1_RECT_F fill = D2D1::RectF(cmd.rect.x, cy - 8.0f, cmd.rect.x + fw, cy + 8.0f);
            brush_->SetColor(to_d2d_color(cmd.stroke, cmd.opacity));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(fill, 8.0f, 8.0f), brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, cmd.opacity));
            rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cmd.rect.x + fw, cy), 18.0f, 18.0f), brush_.Get());
            break;
        }
        case DrawOpKind::Text: {
            auto tl = get_or_create_text_layout(cmd, locale_, layout.transform.scale);
            if (tl) {
                brush_->SetColor(to_d2d_color(cmd.fill, cmd.opacity));
                rt_->DrawTextLayout(D2D1::Point2F(cmd.rect.x, cmd.rect.y), tl.Get(), brush_.Get());
            }
            break;
        }
        }
    }

    if (pushed_clip) rt_->PopAxisAlignedClip();
    HRESULT end_hr = rt_->EndDraw();
    if (end_hr == D2DERR_RECREATE_TARGET) {
        shutdown(); // REV-021: cleanly drop target so next render recreates on UI thread.
        return false;
    }
    if (FAILED(end_hr)) return false;

    WICRect lock_rc{0, 0, YU_UI_CANVAS_WIDTH, YU_UI_CANVAS_HEIGHT};
    Microsoft::WRL::ComPtr<IWICBitmapLock> lock;
    if (FAILED(wic_bitmap_->Lock(&lock_rc, WICBitmapLockRead, lock.GetAddressOf()))) {
        return false;
    }

    UINT src_stride = 0, buf_sz = 0;
    BYTE* ptr = nullptr;
    if (FAILED(lock->GetStride(&src_stride)) || FAILED(lock->GetDataPointer(&buf_sz, &ptr)) ||
        !ptr || src_stride < static_cast<UINT>(YU_UI_CANVAS_WIDTH) * 4u) {
        return false;
    }
    const size_t min_src_bytes = static_cast<size_t>(src_stride) *
                                 static_cast<size_t>(YU_UI_CANVAS_HEIGHT);
    if (buf_sz < min_src_bytes) {
        return false;
    }

    // REV-048: always allocate 32-line aligned height + 64-byte alignment headroom
    // so mp_image_from_buffer(IMGFMT_BGRA, 3840, 2160, 64, ...) never fails with NULL.
    const uint32_t dst_stride = SoftwareRasterBackend::aligned_stride_bytes(
        YU_UI_CANVAS_WIDTH, SoftwareRasterBackend::kSurfaceByteAlign);
    const int32_t dst_alloc_h = SoftwareRasterBackend::aligned_alloc_height(YU_UI_CANVAS_HEIGHT);
    const size_t dst_total = SoftwareRasterBackend::aligned_surface_bytes(
        YU_UI_CANVAS_WIDTH, YU_UI_CANVAS_HEIGHT, SoftwareRasterBackend::kSurfaceByteAlign);
    if (dst_total == 0 || dst_total > max_cache_bytes_) {
        return false;
    }

    out_surface.width = YU_UI_CANVAS_WIDTH;
    out_surface.height = YU_UI_CANVAS_HEIGHT;
    out_surface.alloc_height = dst_alloc_h;
    out_surface.stride_bytes = dst_stride;
    out_surface.byte_align = static_cast<uint32_t>(SoftwareRasterBackend::kSurfaceByteAlign);
    out_surface.dirty_rect = layout.dirty_canvas_rect;
    out_surface.pixels.assign(dst_total, 0);
    const size_t row_copy = static_cast<size_t>(YU_UI_CANVAS_WIDTH) * 4u;
    for (int32_t y = 0; y < YU_UI_CANVAS_HEIGHT; ++y) {
        std::memcpy(out_surface.pixels.data() + static_cast<size_t>(y) * dst_stride,
                    ptr + static_cast<size_t>(y) * src_stride,
                    row_copy);
    }
    return true;
}

}  // namespace yu::ui

#endif  // _WIN32
