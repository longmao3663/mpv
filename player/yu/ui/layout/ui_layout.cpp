#include "player/yu/ui/layout/ui_layout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace yu::ui {

namespace {

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    return out;
}

void union_dirty(yu_ui_rect_i32_t& dst, const RectF& r, int32_t cw, int32_t ch) {
    if (r.empty()) return;
    int32_t x0 = std::max(0, static_cast<int32_t>(std::floor(r.x)));
    int32_t y0 = std::max(0, static_cast<int32_t>(std::floor(r.y)));
    int32_t x1 = std::min(cw, static_cast<int32_t>(std::ceil(r.x + r.w)));
    int32_t y1 = std::min(ch, static_cast<int32_t>(std::ceil(r.y + r.h)));
    if (x1 <= x0 || y1 <= y0) return;
    if (dst.w <= 0 || dst.h <= 0) {
        dst = {x0, y0, x1 - x0, y1 - y0};
    } else {
        int32_t ux0 = std::min(dst.x, x0);
        int32_t uy0 = std::min(dst.y, y0);
        int32_t ux1 = std::max(dst.x + dst.w, x1);
        int32_t uy1 = std::max(dst.y + dst.h, y1);
        dst = {ux0, uy0, ux1 - ux0, uy1 - uy0};
    }
}

void add_button(LayoutResult& out,
                const UiModel& model,
                const std::string& id,
                const std::string& name,
                const std::string& label,
                const std::string& value,
                const RectF& rect,
                bool enabled,
                bool compact_hidden,
                float op,
                const ColorRGBA& bg,
                const ColorRGBA& fg,
                const ColorRGBA& accent,
                float font_size,
                bool in_modal = false) {
    if (compact_hidden) return;
    bool focused = (model.focus_id() == id &&
                    ((in_modal && model.focus_owner() == YU_UI_FOCUS_MODAL) ||
                     (!in_modal && model.focus_owner() == YU_UI_FOCUS_CONTROLS)));

    LayoutNode node;
    node.id = id;
    node.role = "button";
    node.name = name;
    node.value = value;
    node.canvas_rect = rect;
    node.screen_rect = out.transform.canvas_to_physical_rect(rect);
    node.enabled = enabled;
    node.focusable = enabled;
    node.focused = focused;
    node.visible = true;
    node.in_modal = in_modal;
    out.nodes.push_back(std::move(node));

    DrawCommand box;
    box.kind = DrawOpKind::RoundedRect;
    box.rect = rect;
    box.fill = focused ? accent : bg;
    if (!enabled) box.fill.a = static_cast<uint8_t>(box.fill.a / 2);
    box.radius = 18.0f;
    box.opacity = op;
    box.id = id;
    out.draw_list.push_back(std::move(box));

    if (focused) {
        DrawCommand ring;
        ring.kind = DrawOpKind::FocusRing;
        ring.rect = {rect.x - 6.0f, rect.y - 6.0f, rect.w + 12.0f, rect.h + 12.0f};
        ring.stroke = {255, 255, 255, 255};
        ring.stroke_width = model.high_contrast() ? 8.0f : 5.0f;
        ring.radius = 22.0f;
        ring.opacity = op;
        out.draw_list.push_back(std::move(ring));
    }

    DrawCommand txt;
    txt.kind = DrawOpKind::Text;
    txt.rect = rect;
    txt.fill = fg;
    if (!enabled) txt.fill.a = static_cast<uint8_t>(txt.fill.a / 2);
    txt.font_size = font_size * model.text_scale();
    txt.text = label;
    txt.opacity = op;
    txt.align = 1;
    out.draw_list.push_back(std::move(txt));
    union_dirty(out.dirty_canvas_rect, rect, out.transform.canvas_w, out.transform.canvas_h);
}

}  // namespace

std::string UiLayoutEngine::format_time(double seconds) {
    if (seconds < 0.0 || !std::isfinite(seconds)) seconds = 0.0;
    int64_t total = static_cast<int64_t>(std::floor(seconds));
    int64_t h = total / 3600;
    int64_t m = (total % 3600) / 60;
    int64_t s = total % 60;
    char buf[32];
    if (h > 0) {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld",
                      static_cast<long long>(h), static_cast<long long>(m), static_cast<long long>(s));
    } else {
        std::snprintf(buf, sizeof(buf), "%02lld:%02lld",
                      static_cast<long long>(m), static_cast<long long>(s));
    }
    return buf;
}

LayoutResult UiLayoutEngine::build(const UiModel& model,
                                   const ViewportState& viewport,
                                   uint64_t layer_revision,
                                   int32_t canvas_w,
                                   int32_t canvas_h) {
    LayoutResult out;
    out.geometry_revision = viewport.geometry_revision;
    out.layer_revision = layer_revision;
    out.transform = CanvasTransform::compute(canvas_w, canvas_h, viewport.width_px, viewport.height_px);
    out.clip_canvas_rect = {0, 0, out.transform.canvas_w, out.transform.canvas_h};
    out.video_rect_px = viewport.video_rect_px;

    if (out.transform.zero_size) {
        out.suspended_zero_size = true;
        out.controls_visible = false;
        return out;
    }

    // Compute valid video rect in 4K canvas coordinates (letterbox clicks stay outside this rect!).
    float vx0 = 0.0f, vy0 = 0.0f, vx1 = 0.0f, vy1 = 0.0f;
    if (viewport.video_rect_px.w > 0 && viewport.video_rect_px.h > 0 &&
        out.transform.physical_to_canvas(viewport.video_rect_px.x, viewport.video_rect_px.y, vx0, vy0) &&
        out.transform.physical_to_canvas(viewport.video_rect_px.x + viewport.video_rect_px.w,
                                         viewport.video_rect_px.y + viewport.video_rect_px.h, vx1, vy1)) {
        out.video_rect_canvas = RectF{vx0, vy0, vx1 - vx0, vy1 - vy0}.intersect(
            RectF{0.0f, 0.0f, static_cast<float>(out.transform.canvas_w), static_cast<float>(out.transform.canvas_h)});
    } else {
        out.video_rect_canvas = {0.0f, 0.0f, static_cast<float>(out.transform.canvas_w),
                                 static_cast<float>(out.transform.canvas_h)};
    }

    const ColorRGBA panel_bg = model.high_contrast()
                                   ? ColorRGBA{8, 8, 12, 240}
                                   : ColorRGBA{16, 20, 28, 212};
    const ColorRGBA btn_bg = model.high_contrast()
                                 ? ColorRGBA{36, 40, 52, 245}
                                 : ColorRGBA{40, 48, 64, 210};
    const ColorRGBA accent = model.high_contrast()
                                 ? ColorRGBA{255, 210, 0, 255}
                                 : ColorRGBA{38, 132, 255, 238};
    const ColorRGBA fg = model.high_contrast()
                             ? ColorRGBA{255, 255, 255, 255}
                             : ColorRGBA{242, 246, 252, 255};
    const ColorRGBA fg_focus = model.high_contrast() ? ColorRGBA{0, 0, 0, 255} : fg;
    const ColorRGBA muted_fg{178, 188, 206, 255};

    const bool compact = out.transform.compact;
    const float cw = static_cast<float>(out.transform.canvas_w);
    const float ch = static_cast<float>(out.transform.canvas_h);
    const float op = model.controls_opacity();
    out.controls_visible = model.controls_visible();

    if (out.controls_visible) {
        // ---- TOP BAR ----
        RectF top_bar{0.0f, 0.0f, cw, 180.0f};
        DrawCommand tb;
        tb.kind = DrawOpKind::Rect;
        tb.rect = top_bar;
        tb.fill = panel_bg;
        tb.opacity = op;
        out.draw_list.push_back(tb);
        union_dirty(out.dirty_canvas_rect, top_bar, out.transform.canvas_w, out.transform.canvas_h);

        add_button(out, model, "btn_back", "返回", "<", "", {64.0f, 40.0f, 120.0f, 100.0f},
                   true, false, op, btn_bg,
                   (model.focus_id() == "btn_back") ? fg_focus : fg, accent, 42.0f);

        DrawCommand title_cmd;
        title_cmd.kind = DrawOpKind::Text;
        title_cmd.rect = {220.0f, 36.0f, cw - 920.0f, 70.0f};
        title_cmd.fill = fg;
        title_cmd.font_size = 44.0f * model.text_scale();
        title_cmd.text = model.snapshot().title.empty() ? "YU Player" : model.snapshot().title;
        title_cmd.opacity = op;
        out.draw_list.push_back(std::move(title_cmd));

        if (!compact) {
            DrawCommand chap_cmd;
            chap_cmd.kind = DrawOpKind::Text;
            chap_cmd.rect = {220.0f, 108.0f, 960.0f, 48.0f};
            chap_cmd.fill = muted_fg;
            chap_cmd.font_size = 28.0f * model.text_scale();
            chap_cmd.text = model.snapshot().chapter_title.empty()
                                ? "4K NATIVE UI"
                                : model.snapshot().chapter_title;
            chap_cmd.opacity = op;
            out.draw_list.push_back(std::move(chap_cmd));

            add_button(out, model, "btn_diagnostics", "实况", "INFO",
                       model.snapshot().mapper_name, {cw - 320.0f, 44.0f, 240.0f, 92.0f},
                       true, false, op, btn_bg,
                       (model.focus_id() == "btn_diagnostics") ? fg_focus : fg, accent, 32.0f);
        }

        // ---- BOTTOM BAR ----
        RectF bot_bar{0.0f, ch - 300.0f, cw, 300.0f};
        DrawCommand bb;
        bb.kind = DrawOpKind::Rect;
        bb.rect = bot_bar;
        bb.fill = panel_bg;
        bb.opacity = op;
        out.draw_list.push_back(bb);
        union_dirty(out.dirty_canvas_rect, bot_bar, out.transform.canvas_w, out.transform.canvas_h);

        // Progress scrubber
        double dur = model.snapshot().duration_sec;
        double pos = model.display_position_sec();
        float progress = (dur > 0.0) ? static_cast<float>(std::max(0.0, std::min(1.0, pos / dur))) : 0.0f;
        RectF scrub_rc{80.0f, ch - 252.0f, cw - 160.0f, 52.0f};
        {
            LayoutNode sn;
            sn.id = "scrubber_progress";
            sn.role = "slider";
            sn.name = "播放进度";
            sn.value = format_time(pos) + " / " + format_time(dur);
            sn.canvas_rect = scrub_rc;
            sn.screen_rect = out.transform.canvas_to_physical_rect(scrub_rc);
            sn.enabled = (dur > 0.0);
            sn.focusable = (dur > 0.0);
            sn.focused = (model.focus_id() == "scrubber_progress" &&
                          model.focus_owner() == YU_UI_FOCUS_CONTROLS);
            sn.visible = true;
            out.nodes.push_back(std::move(sn));

            DrawCommand pcmd;
            pcmd.kind = DrawOpKind::ProgressBar;
            pcmd.rect = scrub_rc;
            pcmd.fill = {70, 78, 96, 220};
            pcmd.stroke = accent;
            pcmd.progress = progress;
            pcmd.opacity = op;
            pcmd.id = "scrubber_progress";
            out.draw_list.push_back(std::move(pcmd));

            if (model.focus_id() == "scrubber_progress") {
                DrawCommand ring;
                ring.kind = DrawOpKind::FocusRing;
                ring.rect = {scrub_rc.x - 6.0f, scrub_rc.y - 6.0f, scrub_rc.w + 12.0f, scrub_rc.h + 12.0f};
                ring.stroke = {255, 255, 255, 255};
                ring.stroke_width = 5.0f;
                ring.radius = 16.0f;
                ring.opacity = op;
                out.draw_list.push_back(std::move(ring));
            }
        }

        // Time readout
        DrawCommand time_cmd;
        time_cmd.kind = DrawOpKind::Text;
        time_cmd.rect = {80.0f, ch - 186.0f, 520.0f, 60.0f};
        time_cmd.fill = fg;
        time_cmd.font_size = 32.0f * model.text_scale();
        time_cmd.text = format_time(pos) + " / " + format_time(dur);
        time_cmd.opacity = op;
        out.draw_list.push_back(std::move(time_cmd));

        // Transport & controls row
        float row_y = ch - 156.0f;
        float btn_h = 104.0f;
        bool disc_ready = model.snapshot().disc_menu_visible && model.snapshot().disc_input_allowed;

        if (compact) {
            // Compact window retains back, play/pause, and more (02 §2.3).
            add_button(out, model, "btn_play_pause", "播放/暂停",
                       model.snapshot().paused ? "PLAY" : "PAUSE",
                       model.snapshot().paused ? "已暂停" : "播放中",
                       {cw * 0.5f - 140.0f, row_y, 280.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_play_pause") ? fg_focus : fg, accent, 38.0f);
            add_button(out, model, "btn_settings", "更多", "MORE", "",
                       {cw - 260.0f, row_y, 196.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_settings") ? fg_focus : fg, accent, 34.0f);
        } else {
            add_button(out, model, "btn_rewind", "快退", "<<", "-10s",
                       {1480.0f, row_y, 150.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_rewind") ? fg_focus : fg, accent, 34.0f);
            add_button(out, model, "btn_play_pause", "播放/暂停",
                       model.snapshot().paused ? "PLAY" : "PAUSE",
                       model.snapshot().paused ? "已暂停" : "播放中",
                       {1660.0f, row_y, 220.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_play_pause") ? fg_focus : fg, accent, 36.0f);
            add_button(out, model, "btn_forward", "快进", ">>", "+10s",
                       {1910.0f, row_y, 150.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_forward") ? fg_focus : fg, accent, 34.0f);

            char vol_buf[24];
            std::snprintf(vol_buf, sizeof(vol_buf), "%d%%",
                          static_cast<int>(std::lround(model.snapshot().volume)));
            add_button(out, model, "btn_volume", "音量",
                       model.snapshot().muted ? "MUTE" : vol_buf,
                       model.snapshot().muted ? "静音" : vol_buf,
                       {2120.0f, row_y, 170.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_volume") ? fg_focus : fg, accent, 32.0f);

            add_button(out, model, "btn_audio", "音轨", "AUD", "",
                       {2340.0f, row_y, 170.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_audio") ? fg_focus : fg, accent, 32.0f);
            add_button(out, model, "btn_sub", "字幕", "SUB",
                       model.snapshot().sub_visible ? "开" : "关",
                       {2536.0f, row_y, 170.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_sub") ? fg_focus : fg, accent, 32.0f);
            add_button(out, model, "btn_disc_menu", "交还原盘焦点", "DISC",
                       disc_ready ? "可用" : "不可用",
                       {2732.0f, row_y, 210.0f, btn_h}, disc_ready, false, op,
                       btn_bg, (model.focus_id() == "btn_disc_menu") ? fg_focus : fg, accent, 32.0f);
            add_button(out, model, "btn_settings", "设置", "SET", "",
                       {2968.0f, row_y, 180.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_settings") ? fg_focus : fg, accent, 32.0f);
            add_button(out, model, "btn_fullscreen", "全屏",
                       model.snapshot().fullscreen ? "EXIT" : "FULL", "",
                       {3174.0f, row_y, 200.0f, btn_h}, true, false, op,
                       btn_bg, (model.focus_id() == "btn_fullscreen") ? fg_focus : fg, accent, 32.0f);

            // Wire horizontal focus adjacency for bottom controls.
            const std::vector<std::string> row_ids = {
                "btn_rewind", "btn_play_pause", "btn_forward", "btn_volume",
                "btn_audio", "btn_sub", "btn_disc_menu", "btn_settings", "btn_fullscreen"
            };
            std::vector<std::string> active_ids;
            for (const auto& id : row_ids) {
                if (const auto* n = out.find_node(id); n && n->enabled) {
                    active_ids.push_back(id);
                }
            }
            for (size_t i = 0; i < active_ids.size(); ++i) {
                for (auto& n : out.nodes) {
                    if (n.id == active_ids[i]) {
                        if (i > 0) n.neighbors.left = active_ids[i - 1];
                        if (i + 1 < active_ids.size()) n.neighbors.right = active_ids[i + 1];
                        n.neighbors.up = "scrubber_progress";
                    }
                }
            }
            for (auto& n : out.nodes) {
                if (n.id == "scrubber_progress") {
                    n.neighbors.up = "btn_back";
                    n.neighbors.down = "btn_play_pause";
                } else if (n.id == "btn_back") {
                    n.neighbors.down = "scrubber_progress";
                    n.neighbors.right = "btn_diagnostics";
                } else if (n.id == "btn_diagnostics") {
                    n.neighbors.left = "btn_back";
                    n.neighbors.down = "scrubber_progress";
                }
            }
        }

        // ---- RIGHT DRAWER ----
        if (model.drawer() != DrawerKind::None && model.drawer_progress() > 0.01f) {
            float dw = 780.0f;
            float dx = cw - dw * model.drawer_progress();
            RectF drw{dx, 196.0f, dw - 24.0f, ch - 520.0f};
            DrawCommand dc;
            dc.kind = DrawOpKind::RoundedRect;
            dc.rect = drw;
            dc.fill = panel_bg;
            dc.radius = 24.0f;
            dc.opacity = op;
            out.draw_list.push_back(dc);
            union_dirty(out.dirty_canvas_rect, drw, out.transform.canvas_w, out.transform.canvas_h);

            float y = drw.y + 44.0f;
            if (model.drawer() == DrawerKind::Diagnostics) {
                auto groups = model.build_diagnostics();
                for (const auto& g : groups) {
                    DrawCommand gt;
                    gt.kind = DrawOpKind::Text;
                    gt.rect = {drw.x + 36.0f, y, drw.w - 72.0f, 44.0f};
                    gt.fill = accent;
                    gt.font_size = 30.0f * model.text_scale();
                    gt.text = g.title;
                    gt.opacity = op;
                    out.draw_list.push_back(gt);
                    y += 48.0f;
                    for (const auto& kv : g.rows) {
                        DrawCommand rt;
                        rt.kind = DrawOpKind::Text;
                        rt.rect = {drw.x + 48.0f, y, drw.w - 96.0f, 36.0f};
                        rt.fill = fg;
                        rt.font_size = 24.0f * model.text_scale();
                        rt.text = kv.first + ": " + kv.second;
                        rt.opacity = op;
                        out.draw_list.push_back(rt);
                        y += 38.0f;
                    }
                    y += 18.0f;
                }
            } else if (model.drawer() == DrawerKind::Settings) {
                for (const auto& s : model.settings()) {
                    std::string line = s.label + " | 生效:" + s.effective_value +
                                       " 保存:" + s.saved_value + " 草稿:" + s.draft_value;
                    add_button(out, model, "setting_" + s.key, s.label,
                               s.key + ": " + s.draft_value, s.status_note,
                               {drw.x + 36.0f, y, drw.w - 72.0f, 92.0f}, true, false, op,
                               btn_bg, (model.focus_id() == "setting_" + s.key) ? fg_focus : fg,
                               accent, 28.0f);
                    y += 116.0f;
                }
            } else if (model.drawer() == DrawerKind::AudioTracks) {
                for (const auto& tr : model.snapshot().audio_tracks) {
                    std::string id = "audio_track_" + std::to_string(tr.id);
                    std::string label = tr.title.empty() ? ("AUD #" + std::to_string(tr.id)) : tr.title;
                    add_button(out, model, id, label, label, tr.selected ? "已选" : "",
                               {drw.x + 36.0f, y, drw.w - 72.0f, 84.0f}, true, false, op,
                               tr.selected ? accent : btn_bg, fg, accent, 28.0f);
                    y += 104.0f;
                }
            } else if (model.drawer() == DrawerKind::SubTracks) {
                for (const auto& tr : model.snapshot().sub_tracks) {
                    std::string id = "sub_track_" + std::to_string(tr.id);
                    std::string label = tr.title.empty() ? ("SUB #" + std::to_string(tr.id)) : tr.title;
                    add_button(out, model, id, label, label, tr.selected ? "已选" : "",
                               {drw.x + 36.0f, y, drw.w - 72.0f, 84.0f}, true, false, op,
                               tr.selected ? accent : btn_bg, fg, accent, 28.0f);
                    y += 104.0f;
                }
            }
        }
    }

    // ---- NON-FOCUS-STEALING TOAST ----
    if (model.toast().visible) {
        RectF trc{cw * 0.5f - 480.0f, 220.0f, 960.0f, 88.0f};
        DrawCommand bg;
        bg.kind = DrawOpKind::RoundedRect;
        bg.rect = trc;
        bg.fill = panel_bg;
        bg.radius = 20.0f;
        bg.opacity = 1.0f;
        out.draw_list.push_back(bg);

        DrawCommand txt;
        txt.kind = DrawOpKind::Text;
        txt.rect = trc;
        txt.fill = fg;
        txt.font_size = 30.0f * model.text_scale();
        txt.text = model.toast().message;
        txt.align = 1;
        out.draw_list.push_back(txt);
        union_dirty(out.dirty_canvas_rect, trc, out.transform.canvas_w, out.transform.canvas_h);
    }

    // ---- MODAL CONFIRMATION LAYER (highest visual + focus priority) ----
    if (model.modal().open) {
        DrawCommand dim;
        dim.kind = DrawOpKind::Rect;
        dim.rect = {0.0f, 0.0f, cw, ch};
        dim.fill = {0, 0, 0, 150};
        out.draw_list.push_back(dim);

        RectF mrc{cw * 0.5f - 520.0f, ch * 0.5f - 260.0f, 1040.0f, 520.0f};
        DrawCommand mbox;
        mbox.kind = DrawOpKind::RoundedRect;
        mbox.rect = mrc;
        mbox.fill = panel_bg;
        mbox.radius = 28.0f;
        out.draw_list.push_back(mbox);

        DrawCommand mtitle;
        mtitle.kind = DrawOpKind::Text;
        mtitle.rect = {mrc.x + 60.0f, mrc.y + 52.0f, mrc.w - 120.0f, 70.0f};
        mtitle.fill = fg;
        mtitle.font_size = 42.0f * model.text_scale();
        mtitle.text = model.modal().title;
        out.draw_list.push_back(mtitle);

        DrawCommand mbody;
        mbody.kind = DrawOpKind::Text;
        mbody.rect = {mrc.x + 60.0f, mrc.y + 152.0f, mrc.w - 120.0f, 160.0f};
        mbody.fill = muted_fg;
        mbody.font_size = 30.0f * model.text_scale();
        mbody.text = model.modal().body;
        out.draw_list.push_back(mbody);

        add_button(out, model, model.modal().cancel_id, "取消", "CANCEL", "",
                   {mrc.x + 120.0f, mrc.y + 356.0f, 340.0f, 104.0f}, true, false, 1.0f,
                   btn_bg, (model.focus_id() == model.modal().cancel_id) ? fg_focus : fg,
                   accent, 34.0f, true);
        add_button(out, model, model.modal().confirm_id, "确认", "CONFIRM", "",
                   {mrc.x + 580.0f, mrc.y + 356.0f, 340.0f, 104.0f}, true, false, 1.0f,
                   btn_bg, (model.focus_id() == model.modal().confirm_id) ? fg_focus : fg,
                   accent, 34.0f, true);
        union_dirty(out.dirty_canvas_rect, {0.0f, 0.0f, cw, ch}, out.transform.canvas_w, out.transform.canvas_h);
    }

    return out;
}

std::string UiLayoutEngine::serialize_semantics_json(const UiModel& model,
                                                     const LayoutResult& layout) {
    std::ostringstream os;
    const char* owner = "none";
    switch (model.focus_owner()) {
    case YU_UI_FOCUS_CONTROLS: owner = "controls"; break;
    case YU_UI_FOCUS_DISC: owner = "disc"; break;
    case YU_UI_FOCUS_MODAL: owner = "modal"; break;
    default: owner = "none"; break;
    }

    os << "{"
       << "\"schema\":1,"
       << "\"session_id\":\"" << json_escape(model.snapshot().session_id) << "\","
       << "\"geometry_revision\":" << layout.geometry_revision << ","
       << "\"layer_revision\":" << layout.layer_revision << ","
       << "\"timeline_epoch\":" << model.snapshot().timeline_epoch << ","
       << "\"output_epoch\":" << model.snapshot().output_epoch << ","
       << "\"canvas_w\":" << layout.transform.canvas_w << ","
       << "\"canvas_h\":" << layout.transform.canvas_h << ","
       << "\"scale\":" << layout.transform.scale << ","
       << "\"offset_x\":" << layout.transform.offset_x << ","
       << "\"offset_y\":" << layout.transform.offset_y << ","
       << "\"suspended\":" << (layout.suspended_zero_size ? "true" : "false") << ","
       << "\"controls_visible\":" << (layout.controls_visible ? "true" : "false") << ","
       << "\"focus_id\":\"" << json_escape(model.focus_id()) << "\","
       << "\"focus_owner\":\"" << owner << "\","
       << "\"auto_hide_paused\":" << (model.is_auto_hide_paused() ? "true" : "false") << ","
       << "\"nodes\":[";
    bool first = true;
    for (const auto& n : layout.nodes) {
        if (!n.visible || n.compact_hidden) continue;
        if (!first) os << ",";
        first = false;
        os << "{"
           << "\"id\":\"" << json_escape(n.id) << "\","
           << "\"role\":\"" << json_escape(n.role) << "\","
           << "\"name\":\"" << json_escape(n.name) << "\","
           << "\"value\":\"" << json_escape(n.value) << "\","
           << "\"enabled\":" << (n.enabled ? "true" : "false") << ","
           << "\"focused\":" << (n.focused ? "true" : "false") << ","
           << "\"rect_px\":{"
           << "\"x\":" << n.screen_rect.x << ","
           << "\"y\":" << n.screen_rect.y << ","
           << "\"w\":" << n.screen_rect.w << ","
           << "\"h\":" << n.screen_rect.h << "}}";
    }
    os << "]}";
    return os.str();
}

}  // namespace yu::ui
