#include "player/yu/ui/raster/software_backend.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace yu::ui {

namespace {

inline uint8_t clamp_u8(int v) {
    return static_cast<uint8_t>(std::max(0, std::min(255, v)));
}

// Blend premultiplied source (sr, sg, sb, sa in 0..1) over premultiplied BGRA dst pixel.
inline void blend_premul_bgra(uint8_t* px, float sr, float sg, float sb, float sa) {
    float inv = 1.0f - sa;
    float db = px[0] * inv + sb * 255.0f;
    float dg = px[1] * inv + sg * 255.0f;
    float dr = px[2] * inv + sr * 255.0f;
    float da = px[3] * inv + sa * 255.0f;
    px[0] = clamp_u8(static_cast<int>(std::lround(db)));
    px[1] = clamp_u8(static_cast<int>(std::lround(dg)));
    px[2] = clamp_u8(static_cast<int>(std::lround(dr)));
    px[3] = clamp_u8(static_cast<int>(std::lround(da)));
    // Strictly enforce premultiplied invariant: rgb <= a.
    if (px[0] > px[3]) px[0] = px[3];
    if (px[1] > px[3]) px[1] = px[3];
    if (px[2] > px[3]) px[2] = px[3];
}

// Minimal crisp 5x7 ASCII bitmap glyph helper for Linux software verification rasterizer.
// Non-ASCII UTF-8 bytes render compact placeholder blocks with proper advance so text bounds
// and anti-edge premultiplied invariants are verifiable without external font dependencies.
const uint8_t* ascii_glyph_5x7(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    static const uint8_t kBlank[7] = {0, 0, 0, 0, 0, 0, 0};
    static const uint8_t kBlock[7] = {0x1F, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1F};
    static const uint8_t kDigits[10][7] = {
        {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E},
        {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E},
        {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F},
        {0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E},
        {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02},
        {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E},
        {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E},
        {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08},
        {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E},
        {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C},
    };
    static const uint8_t kColon[7] = {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00};
    static const uint8_t kSlash[7] = {0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10};
    static const uint8_t kLt[7] = {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02};
    static const uint8_t kGt[7] = {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08};
    static const uint8_t kDash[7] = {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00};
    if (c == ' ') return kBlank;
    if (c >= '0' && c <= '9') return kDigits[c - '0'];
    if (c == ':') return kColon;
    if (c == '/') return kSlash;
    if (c == '<') return kLt;
    if (c == '>') return kGt;
    if (c == '-') return kDash;
    return kBlock;
}

}  // namespace

SoftwareRasterBackend::SoftwareRasterBackend(uint64_t max_cache_bytes)
    : max_cache_bytes_(max_cache_bytes) {}

void SoftwareRasterBackend::clear_surface(std::vector<uint8_t>& buf, int32_t w, int32_t h, uint32_t stride) {
    (void)stride;
    size_t needed = aligned_surface_bytes(w, h, kSurfaceByteAlign);
    if (buf.size() != needed) {
        buf.assign(needed, 0);
    } else {
        std::memset(buf.data(), 0, needed);
    }
}

void SoftwareRasterBackend::fill_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                                             uint32_t stride,
                                             const RectF& r, ColorRGBA col, float opacity) {
    int32_t x0 = std::max(0, static_cast<int32_t>(std::floor(r.x)));
    int32_t y0 = std::max(0, static_cast<int32_t>(std::floor(r.y)));
    int32_t x1 = std::min(cw, static_cast<int32_t>(std::ceil(r.x + r.w)));
    int32_t y1 = std::min(ch, static_cast<int32_t>(std::ceil(r.y + r.h)));
    if (x1 <= x0 || y1 <= y0) return;

    float sa = (col.a / 255.0f) * std::max(0.0f, std::min(1.0f, opacity));
    if (sa <= 0.001f) return;
    float sr = (col.r / 255.0f) * sa;
    float sg = (col.g / 255.0f) * sa;
    float sb = (col.b / 255.0f) * sa;

    for (int32_t y = y0; y < y1; ++y) {
        uint8_t* row = buf.data() + static_cast<size_t>(y) * static_cast<size_t>(stride);
        for (int32_t x = x0; x < x1; ++x) {
            blend_premul_bgra(row + static_cast<size_t>(x) * 4u, sr, sg, sb, sa);
        }
    }
}

void SoftwareRasterBackend::fill_rounded_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                                                     uint32_t stride,
                                                     const RectF& r, float radius,
                                                     ColorRGBA col, float opacity) {
    float rad = std::max(0.0f, std::min(radius, std::min(r.w, r.h) * 0.5f));
    if (rad <= 0.5f) {
        fill_rect_premul(buf, cw, ch, stride, r, col, opacity);
        return;
    }
    int32_t x0 = std::max(0, static_cast<int32_t>(std::floor(r.x)));
    int32_t y0 = std::max(0, static_cast<int32_t>(std::floor(r.y)));
    int32_t x1 = std::min(cw, static_cast<int32_t>(std::ceil(r.x + r.w)));
    int32_t y1 = std::min(ch, static_cast<int32_t>(std::ceil(r.y + r.h)));
    if (x1 <= x0 || y1 <= y0) return;

    float base_a = (col.a / 255.0f) * std::max(0.0f, std::min(1.0f, opacity));
    if (base_a <= 0.001f) return;

    float cx0 = r.x + rad, cy0 = r.y + rad;
    float cx1 = r.x + r.w - rad, cy1 = r.y + r.h - rad;
    for (int32_t y = y0; y < y1; ++y) {
        float py = y + 0.5f;
        uint8_t* row = buf.data() + static_cast<size_t>(y) * static_cast<size_t>(stride);
        for (int32_t x = x0; x < x1; ++x) {
            float px = x + 0.5f;
            float cov = 1.0f;
            float dx = 0.0f, dy = 0.0f;
            if (px < cx0) dx = cx0 - px;
            else if (px > cx1) dx = px - cx1;
            if (py < cy0) dy = cy0 - py;
            else if (py > cy1) dy = py - cy1;
            if (dx > 0.0f && dy > 0.0f) {
                float dist = std::sqrt(dx * dx + dy * dy);
                cov = std::max(0.0f, std::min(1.0f, rad + 0.5f - dist));
            }
            if (cov <= 0.001f) continue;
            float sa = base_a * cov;
            blend_premul_bgra(row + static_cast<size_t>(x) * 4u,
                              (col.r / 255.0f) * sa,
                              (col.g / 255.0f) * sa,
                              (col.b / 255.0f) * sa,
                              sa);
        }
    }
}

void SoftwareRasterBackend::stroke_rect_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                                               uint32_t stride,
                                               const RectF& r, float width,
                                               ColorRGBA col, float opacity) {
    float t = std::max(1.0f, width);
    fill_rect_premul(buf, cw, ch, stride, {r.x, r.y, r.w, t}, col, opacity);
    fill_rect_premul(buf, cw, ch, stride, {r.x, r.y + r.h - t, r.w, t}, col, opacity);
    fill_rect_premul(buf, cw, ch, stride, {r.x, r.y + t, t, std::max(0.0f, r.h - 2.0f * t)}, col, opacity);
    fill_rect_premul(buf, cw, ch, stride, {r.x + r.w - t, r.y + t, t, std::max(0.0f, r.h - 2.0f * t)}, col, opacity);
}

void SoftwareRasterBackend::draw_text_premul(std::vector<uint8_t>& buf, int32_t cw, int32_t ch,
                                             uint32_t stride,
                                             const RectF& r, const std::string& utf8,
                                             float font_size, ColorRGBA col, float opacity,
                                             int32_t align) {
    if (utf8.empty()) return;
    int32_t scale = std::max(1, static_cast<int32_t>(std::lround(font_size / 7.0f)));
    float adv = static_cast<float>(6 * scale);
    float total_w = static_cast<float>(utf8.size()) * adv;
    float x = r.x;
    if (align == 1) x = r.x + std::max(0.0f, (r.w - total_w) * 0.5f);
    else if (align == 2) x = r.x + std::max(0.0f, r.w - total_w);
    float y = r.y + std::max(0.0f, (r.h - 7.0f * scale) * 0.5f);

    for (unsigned char ch_byte : utf8) {
        if (x + 5 * scale > r.x + r.w) break;
        const uint8_t* glyph = ascii_glyph_5x7(static_cast<char>(ch_byte));
        for (int row = 0; row < 7; ++row) {
            uint8_t bits = glyph[row];
            if (!bits) continue;
            for (int col_i = 0; col_i < 5; ++col_i) {
                if (bits & (1u << (4 - col_i))) {
                    fill_rect_premul(buf, cw, ch, stride,
                                     {x + col_i * scale, y + row * scale,
                                      static_cast<float>(scale), static_cast<float>(scale)},
                                     col, opacity);
                }
            }
        }
        x += adv;
    }
}

void SoftwareRasterBackend::downscale_area_premul_bgra(const uint8_t* src, int32_t src_w, int32_t src_h,
                                                       uint32_t src_stride,
                                                       uint8_t* dst, int32_t dst_w, int32_t dst_h,
                                                       uint32_t dst_stride) {
    if (!src || !dst || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    double sx_ratio = static_cast<double>(src_w) / static_cast<double>(dst_w);
    double sy_ratio = static_cast<double>(src_h) / static_cast<double>(dst_h);

    for (int32_t dy = 0; dy < dst_h; ++dy) {
        double sy0 = dy * sy_ratio;
        double sy1 = (dy + 1) * sy_ratio;
        int32_t iy0 = std::max(0, static_cast<int32_t>(std::floor(sy0)));
        int32_t iy1 = std::min(src_h, static_cast<int32_t>(std::ceil(sy1)));
        uint8_t* drow = dst + static_cast<size_t>(dy) * dst_stride;

        for (int32_t dx = 0; dx < dst_w; ++dx) {
            double sx0 = dx * sx_ratio;
            double sx1 = (dx + 1) * sx_ratio;
            int32_t ix0 = std::max(0, static_cast<int32_t>(std::floor(sx0)));
            int32_t ix1 = std::min(src_w, static_cast<int32_t>(std::ceil(sx1)));

            double acc_b = 0.0, acc_g = 0.0, acc_r = 0.0, acc_a = 0.0, w_sum = 0.0;
            for (int32_t iy = iy0; iy < iy1; ++iy) {
                double wy = std::min(sy1, static_cast<double>(iy + 1)) -
                            std::max(sy0, static_cast<double>(iy));
                const uint8_t* srow = src + static_cast<size_t>(iy) * src_stride;
                for (int32_t ix = ix0; ix < ix1; ++ix) {
                    double wx = std::min(sx1, static_cast<double>(ix + 1)) -
                                std::max(sx0, static_cast<double>(ix));
                    double w = wx * wy;
                    const uint8_t* sp = srow + static_cast<size_t>(ix) * 4u;
                    acc_b += sp[0] * w;
                    acc_g += sp[1] * w;
                    acc_r += sp[2] * w;
                    acc_a += sp[3] * w;
                    w_sum += w;
                }
            }
            uint8_t* dp = drow + static_cast<size_t>(dx) * 4u;
            if (w_sum > 0.0) {
                dp[0] = clamp_u8(static_cast<int>(std::lround(acc_b / w_sum)));
                dp[1] = clamp_u8(static_cast<int>(std::lround(acc_g / w_sum)));
                dp[2] = clamp_u8(static_cast<int>(std::lround(acc_r / w_sum)));
                dp[3] = clamp_u8(static_cast<int>(std::lround(acc_a / w_sum)));
                // Maintain premultiplied invariant after averaging.
                if (dp[0] > dp[3]) dp[0] = dp[3];
                if (dp[1] > dp[3]) dp[1] = dp[3];
                if (dp[2] > dp[3]) dp[2] = dp[3];
            } else {
                dp[0] = dp[1] = dp[2] = dp[3] = 0;
            }
        }
    }
}

bool SoftwareRasterBackend::render(const LayoutResult& layout,
                                   RasterSurface& out_surface,
                                   bool keep_native_4k_canvas) {
    if (layout.suspended_zero_size || layout.transform.zero_size) {
        return false;
    }

    const int32_t cw = layout.transform.canvas_w;
    const int32_t ch = layout.transform.canvas_h;
    if (cw <= 0 || ch <= 0) {
        return false;
    }
    const uint32_t cstride = aligned_stride_bytes(cw, kSurfaceByteAlign);
    const int32_t callow_h = aligned_alloc_height(ch);
    const size_t full_bytes = aligned_surface_bytes(cw, ch, kSurfaceByteAlign);
    if (full_bytes == 0 || full_bytes > max_cache_bytes_) {
        return false;
    }

    clear_surface(canvas_4k_, cw, ch, cstride);
    cache_bytes_ = canvas_4k_.capacity();

    for (const auto& cmd : layout.draw_list) {
        switch (cmd.kind) {
        case DrawOpKind::Rect:
            fill_rect_premul(canvas_4k_, cw, ch, cstride, cmd.rect, cmd.fill, cmd.opacity);
            break;
        case DrawOpKind::RoundedRect:
            fill_rounded_rect_premul(canvas_4k_, cw, ch, cstride, cmd.rect, cmd.radius, cmd.fill, cmd.opacity);
            break;
        case DrawOpKind::FocusRing:
            stroke_rect_premul(canvas_4k_, cw, ch, cstride, cmd.rect, cmd.stroke_width, cmd.stroke, cmd.opacity);
            break;
        case DrawOpKind::ProgressBar: {
            fill_rounded_rect_premul(canvas_4k_, cw, ch, cstride,
                                     {cmd.rect.x, cmd.rect.y + cmd.rect.h * 0.3f,
                                      cmd.rect.w, cmd.rect.h * 0.4f},
                                     8.0f, cmd.fill, cmd.opacity);
            float fw = cmd.rect.w * std::max(0.0f, std::min(1.0f, cmd.progress));
            if (fw > 1.0f) {
                fill_rounded_rect_premul(canvas_4k_, cw, ch, cstride,
                                         {cmd.rect.x, cmd.rect.y + cmd.rect.h * 0.3f,
                                          fw, cmd.rect.h * 0.4f},
                                         8.0f, cmd.stroke, cmd.opacity);
            }
            float knob_x = cmd.rect.x + fw - 18.0f;
            fill_rounded_rect_premul(canvas_4k_, cw, ch, cstride,
                                     {knob_x, cmd.rect.y + cmd.rect.h * 0.5f - 18.0f, 36.0f, 36.0f},
                                     18.0f, {255, 255, 255, 255}, cmd.opacity);
            break;
        }
        case DrawOpKind::Text:
            draw_text_premul(canvas_4k_, cw, ch, cstride, cmd.rect, cmd.text, cmd.font_size,
                             cmd.fill, cmd.opacity, cmd.align);
            break;
        }
    }

    if (keep_native_4k_canvas ||
        (layout.transform.viewport_w == cw && layout.transform.viewport_h == ch)) {
        out_surface.width = cw;
        out_surface.height = ch;
        out_surface.alloc_height = callow_h;
        out_surface.stride_bytes = cstride;
        out_surface.byte_align = static_cast<uint32_t>(kSurfaceByteAlign);
        out_surface.dirty_rect = layout.dirty_canvas_rect;
        out_surface.pixels = canvas_4k_;
    } else {
        int32_t tw = std::max(1, layout.transform.viewport_w);
        int32_t th = std::max(1, layout.transform.viewport_h);
        uint32_t tstride = aligned_stride_bytes(tw, kSurfaceByteAlign);
        int32_t talloc_h = aligned_alloc_height(th);
        size_t tbytes = aligned_surface_bytes(tw, th, kSurfaceByteAlign);
        if (tbytes == 0 || tbytes > max_cache_bytes_) {
            return false;
        }
        out_surface.width = tw;
        out_surface.height = th;
        out_surface.alloc_height = talloc_h;
        out_surface.stride_bytes = tstride;
        out_surface.byte_align = static_cast<uint32_t>(kSurfaceByteAlign);
        out_surface.dirty_rect = {0, 0, tw, th};
        out_surface.pixels.assign(tbytes, 0);
        downscale_area_premul_bgra(canvas_4k_.data(), cw, ch, cstride,
                                   out_surface.pixels.data(), tw, th, tstride);
    }
    return true;
}

}  // namespace yu::ui
