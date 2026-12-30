/*
 * Internal C++17 value types for YU Player Core P2 native 4K UI.
 */

#ifndef MPV_PLAYER_YU_UI_CORE_TYPES_H
#define MPV_PLAYER_YU_UI_CORE_TYPES_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "player/yu/ui/bridge.h"

namespace yu::ui {

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    bool empty() const { return w <= 0.0f || h <= 0.0f; }
    bool contains(float px, float py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
    RectF intersect(const RectF& o) const {
        float x0 = std::max(x, o.x);
        float y0 = std::max(y, o.y);
        float x1 = std::min(x + w, o.x + o.w);
        float y1 = std::min(y + h, o.y + o.h);
        if (x1 <= x0 || y1 <= y0) return {};
        return {x0, y0, x1 - x0, y1 - y0};
    }
};

struct ColorRGBA {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 255;
};

struct CanvasTransform {
    int32_t canvas_w = YU_UI_CANVAS_WIDTH;
    int32_t canvas_h = YU_UI_CANVAS_HEIGHT;
    int32_t viewport_w = YU_UI_CANVAS_WIDTH;
    int32_t viewport_h = YU_UI_CANVAS_HEIGHT;
    double scale = 1.0;
    double offset_x = 0.0;
    double offset_y = 0.0;
    bool zero_size = false;
    bool compact = false;

    static CanvasTransform compute(int32_t cw, int32_t ch, int32_t vw, int32_t vh) {
        CanvasTransform t;
        t.canvas_w = std::max(1, cw);
        t.canvas_h = std::max(1, ch);
        t.viewport_w = vw;
        t.viewport_h = vh;
        if (vw <= 0 || vh <= 0) {
            t.zero_size = true;
            t.scale = 0.0;
            t.offset_x = 0.0;
            t.offset_y = 0.0;
            t.compact = true;
            return t;
        }
        double sx = static_cast<double>(vw) / static_cast<double>(t.canvas_w);
        double sy = static_cast<double>(vh) / static_cast<double>(t.canvas_h);
        t.scale = std::min(sx, sy);
        t.offset_x = (static_cast<double>(vw) - t.canvas_w * t.scale) * 0.5;
        t.offset_y = (static_cast<double>(vh) - t.canvas_h * t.scale) * 0.5;
        t.compact = (vw < 1280 || vh < 720);
        return t;
    }

    // Physical pixel -> 4K canvas logical coordinates (does NOT multiply DPI twice).
    bool physical_to_canvas(double px, double py, float& out_cx, float& out_cy) const {
        if (zero_size || scale <= 0.0) return false;
        out_cx = static_cast<float>((px - offset_x) / scale);
        out_cy = static_cast<float>((py - offset_y) / scale);
        return true;
    }

    yu_ui_rect_i32_t canvas_to_physical_rect(const RectF& r) const {
        if (zero_size || scale <= 0.0 || r.empty()) return {0, 0, 0, 0};
        int32_t x0 = static_cast<int32_t>(std::lround(offset_x + r.x * scale));
        int32_t y0 = static_cast<int32_t>(std::lround(offset_y + r.y * scale));
        int32_t x1 = static_cast<int32_t>(std::lround(offset_x + (r.x + r.w) * scale));
        int32_t y1 = static_cast<int32_t>(std::lround(offset_y + (r.y + r.h) * scale));
        return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
    }
};

enum class DrawOpKind : uint8_t {
    Rect,
    RoundedRect,
    Text,
    ProgressBar,
    FocusRing,
};

struct DrawCommand {
    DrawOpKind kind = DrawOpKind::Rect;
    RectF rect{};
    ColorRGBA fill{};
    ColorRGBA stroke{};
    float radius = 0.0f;
    float stroke_width = 0.0f;
    float font_size = 36.0f;
    float progress = 0.0f; // 0..1 for ProgressBar
    float opacity = 1.0f;
    std::string text;
    std::string id;
    int32_t align = 0; // 0=left, 1=center, 2=right
};

struct FocusNeighbors {
    std::string left;
    std::string right;
    std::string up;
    std::string down;
};

struct LayoutNode {
    std::string id;
    std::string role;
    std::string name;
    std::string value;
    RectF canvas_rect{};
    yu_ui_rect_i32_t screen_rect{};
    bool enabled = true;
    bool focusable = true;
    bool focused = false;
    bool visible = true;
    bool in_modal = false;
    bool compact_hidden = false;
    FocusNeighbors neighbors{};
};

struct LayoutResult {
    CanvasTransform transform{};
    uint64_t geometry_revision = 0;
    uint64_t layer_revision = 0;
    RectF video_rect_canvas{};
    yu_ui_rect_i32_t video_rect_px{};
    std::vector<DrawCommand> draw_list;
    std::vector<LayoutNode> nodes;
    yu_ui_rect_i32_t dirty_canvas_rect{0, 0, 0, 0};
    yu_ui_rect_i32_t clip_canvas_rect{0, 0, YU_UI_CANVAS_WIDTH, YU_UI_CANVAS_HEIGHT};
    bool controls_visible = false;
    bool suspended_zero_size = false;

    const LayoutNode* find_node(const std::string& id) const {
        for (const auto& n : nodes) {
            if (n.id == id) return &n;
        }
        return nullptr;
    }

    const LayoutNode* hit_test_control(float cx, float cy) const {
        // Reverse order: topmost painted control wins.
        for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
            if (it->visible && it->enabled && !it->compact_hidden &&
                it->canvas_rect.contains(cx, cy)) {
                return &(*it);
            }
        }
        return nullptr;
    }
};

struct SettingItem {
    std::string key;
    std::string label;
    std::string saved_value;      // persisted preference
    std::string draft_value;      // user preview
    std::string requested_value;  // last submitted request
    std::string effective_value;  // engine readback
    bool requires_restart = false;
    bool pending_apply = false;
    bool pending_persist = false;
    std::string status_note;      // e.g., "仅本次有效", "已拒绝，已还原"
};

struct DiagnosticGroup {
    std::string title;
    std::vector<std::pair<std::string, std::string>> rows;
};

struct TrackItem {
    int32_t id = -1;
    bool selected = false;
    bool is_bitmap = false;
    std::string lang;
    std::string title;
};

struct UiSnapshot {
    std::string session_id;
    uint64_t timeline_epoch = 0;
    uint64_t output_epoch = 0;
    uint64_t revision = 0;
    uint64_t updated_monotonic_us = 0;

    bool paused = false;
    bool muted = false;
    bool eof = false;
    bool fullscreen = false;
    bool sub_visible = true;
    bool disc_menu_visible = false;
    bool disc_input_allowed = false;
    bool disc_has_popup = false;
    bool audio_passthrough = false;
    bool tv_led_preferred = false;
    bool fel_active = false;
    bool receiver_confirmed = false;

    double position_sec = 0.0;
    double duration_sec = 0.0;
    double volume = 100.0;
    double sub_delay_sec = 0.0;
    double audio_delay_sec = 0.0;
    double av_delta_ms = 0.0;
    bool av_delta_valid = false;

    int32_t video_src_w = 0;
    int32_t video_src_h = 0;
    int32_t chapter_index = 0;
    int32_t chapter_count = 0;

    std::vector<TrackItem> audio_tracks;
    std::vector<TrackItem> sub_tracks;

    std::string title;
    std::string chapter_title;
    std::string source_kind;
    std::string nav_limitation;
    std::string dv_declared;
    std::string dv_bl_el;
    std::string dv_rpu_status;
    std::string mapper_name;
    std::string degrade_reason;
    std::string output_device;
    std::string output_mode;
    std::string output_eotf;
    std::string audio_format;
    std::string toast_message;
};

struct ViewportState {
    int32_t width_px = YU_UI_CANVAS_WIDTH;
    int32_t height_px = YU_UI_CANVAS_HEIGHT;
    yu_ui_rect_i32_t video_rect_px{0, 0, YU_UI_CANVAS_WIDTH, YU_UI_CANVAS_HEIGHT};
    uint64_t geometry_revision = 1;
    uint64_t output_epoch = 0;
    double dpi_scale = 1.0;
    float text_scale = 1.0f;
    bool fullscreen = false;
    bool reduce_motion = false;
    bool high_contrast = false;
};

}  // namespace yu::ui

#endif  // MPV_PLAYER_YU_UI_CORE_TYPES_H
