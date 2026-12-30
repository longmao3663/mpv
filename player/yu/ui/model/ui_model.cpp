#include "player/yu/ui/model/ui_model.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace yu::ui {

UiModel::UiModel() {
    init_default_settings();
}

void UiModel::init_default_settings() {
    settings_.clear();
    settings_.push_back({"dv_mode", "Dolby Vision 映射模式", "auto", "auto", "auto", "auto", true, false, false, ""});
    settings_.push_back({"tv_led", "TV-led 输出偏好", "off", "off", "off", "off", true, false, false, "仅全屏同频且合格时启用"});
    settings_.push_back({"audio_passthrough", "音频直通偏好", "off", "off", "off", "off", false, false, false, ""});
    settings_.push_back({"sub_visible", "字幕显示", "on", "on", "on", "on", false, false, false, ""});
    settings_.push_back({"ui_ref_white", "UI 参考白亮度 (nits)", "203", "203", "203", "203", false, false, false, ""});
}

void UiModel::set_locale(const std::string& locale) {
    if (!locale.empty() && locale_ != locale) {
        locale_ = locale;
        dirty_ = true;
    }
}

void UiModel::set_accessibility(bool reduce_motion, bool high_contrast, float text_scale) {
    float clamped = std::max(0.75f, std::min(2.0f, text_scale <= 0.0f ? 1.0f : text_scale));
    if (reduce_motion_ != reduce_motion || high_contrast_ != high_contrast ||
        std::fabs(text_scale_ - clamped) > 1e-3f) {
        reduce_motion_ = reduce_motion;
        high_contrast_ = high_contrast;
        text_scale_ = clamped;
        dirty_ = true;
    }
}

void UiModel::touch_activity(uint64_t now_us) {
    if (now_us > 0) last_activity_us_ = now_us;
}

void UiModel::apply_snapshot(const UiSnapshot& snap, uint64_t now_us) {
    bool timeline_changed = (snap.timeline_epoch != snapshot_.timeline_epoch);
    snapshot_ = snap;
    if (timeline_changed) {
        clear_timeline_toasts();
    }
    if (!snap.toast_message.empty()) {
        show_toast(snap.toast_message, now_us);
    }
    // Sync effective values for live settings (never overwrite saved preference on fallback).
    for (auto& s : settings_) {
        if (s.key == "sub_visible") {
            s.effective_value = snap.sub_visible ? "on" : "off";
            if (!s.pending_apply) s.draft_value = s.effective_value;
        } else if (s.key == "audio_passthrough") {
            s.effective_value = snap.audio_passthrough ? "on" : "off";
            if (!s.pending_apply) s.draft_value = s.effective_value;
        } else if (s.key == "tv_led") {
            s.effective_value = snap.tv_led_preferred ? "on" : "off";
            if (!s.pending_apply) s.draft_value = s.effective_value;
        }
    }
    // If disc menu becomes unavailable while focus belongs to disc, return to controls with note.
    if (focus_owner_ == YU_UI_FOCUS_DISC && !(snap.disc_menu_visible && snap.disc_input_allowed)) {
        focus_owner_ = YU_UI_FOCUS_CONTROLS;
        if (focus_id_.empty()) focus_id_ = "btn_play_pause";
        show_toast("原盘菜单已退出，焦点已回到播放控制", now_us);
    }
    dirty_ = true;
}

void UiModel::show_controls(uint64_t now_us) {
    controls_target_visible_ = true;
    touch_activity(now_us);
    if (reduce_motion_) controls_opacity_ = 1.0f;
    if (focus_owner_ == YU_UI_FOCUS_NONE) {
        focus_owner_ = YU_UI_FOCUS_CONTROLS;
    }
    dirty_ = true;
}

void UiModel::hide_controls(uint64_t now_us) {
    if (is_auto_hide_paused()) return;
    controls_target_visible_ = false;
    drawer_ = DrawerKind::None;
    if (reduce_motion_) {
        controls_opacity_ = 0.0f;
        drawer_progress_ = 0.0f;
    }
    last_tick_us_ = now_us;
    dirty_ = true;
}

void UiModel::toggle_drawer(DrawerKind kind, uint64_t now_us) {
    controls_target_visible_ = true;
    touch_activity(now_us);
    if (drawer_ == kind) {
        drawer_ = DrawerKind::None;
    } else {
        drawer_ = kind;
    }
    if (reduce_motion_) {
        controls_opacity_ = 1.0f;
        drawer_progress_ = (drawer_ == DrawerKind::None) ? 0.0f : 1.0f;
    }
    dirty_ = true;
}

void UiModel::close_non_modal_panels(uint64_t now_us) {
    if (drawer_ != DrawerKind::None) {
        drawer_ = DrawerKind::None;
        if (reduce_motion_) drawer_progress_ = 0.0f;
        dirty_ = true;
    }
    controls_target_visible_ = false;
    if (reduce_motion_) controls_opacity_ = 0.0f;
    touch_activity(now_us);
}

void UiModel::open_modal(const std::string& title, const std::string& body,
                         const std::string& prior_focus, uint64_t now_us) {
    modal_.open = true;
    modal_.title = title;
    modal_.body = body;
    modal_.prior_focus_id = prior_focus.empty() ? focus_id_ : prior_focus;
    focus_owner_ = YU_UI_FOCUS_MODAL;
    focus_id_ = modal_.cancel_id;
    touch_activity(now_us);
    dirty_ = true;
}

void UiModel::close_modal(uint64_t now_us) {
    if (!modal_.open) return;
    std::string restore = modal_.prior_focus_id.empty() ? "btn_play_pause" : modal_.prior_focus_id;
    modal_.open = false;
    focus_id_ = restore;
    focus_owner_ = controls_target_visible_ ? YU_UI_FOCUS_CONTROLS : YU_UI_FOCUS_NONE;
    touch_activity(now_us);
    dirty_ = true;
}

void UiModel::show_toast(const std::string& msg, uint64_t now_us, uint64_t duration_us) {
    toast_.visible = !msg.empty();
    toast_.message = msg;
    toast_.expires_at_us = now_us + duration_us;
    dirty_ = true;
}

void UiModel::clear_timeline_toasts() {
    if (toast_.visible) {
        toast_.visible = false;
        toast_.message.clear();
        dirty_ = true;
    }
}

void UiModel::set_focus_id(const std::string& id, uint64_t now_us) {
    if (focus_id_ != id) {
        focus_id_ = id;
        dirty_ = true;
    }
    touch_activity(now_us);
}

void UiModel::set_focus_owner(yu_ui_focus_owner_t owner, uint64_t now_us) {
    if (focus_owner_ != owner) {
        focus_owner_ = owner;
        dirty_ = true;
    }
    touch_activity(now_us);
}

void UiModel::set_reader_focus_active(bool active, uint64_t now_us) {
    if (reader_focus_active_ != active) {
        reader_focus_active_ = active;
        dirty_ = true;
    }
    touch_activity(now_us);
}

void UiModel::set_pointer_dragging(bool dragging, double preview_sec, uint64_t now_us) {
    double dur = snapshot_.duration_sec > 0.0 ? snapshot_.duration_sec : 0.0;
    double clamped = dur > 0.0 ? std::max(0.0, std::min(dur, preview_sec)) : std::max(0.0, preview_sec);
    if (scrub_.active != dragging || std::fabs(scrub_.preview_sec - clamped) > 1e-4) {
        scrub_.active = dragging;
        scrub_.preview_sec = clamped;
        dirty_ = true;
    }
    touch_activity(now_us);
}

void UiModel::set_directional_nav_active(bool active, uint64_t now_us) {
    if (directional_nav_active_ != active) {
        directional_nav_active_ = active;
        dirty_ = true;
    }
    if (active) touch_activity(now_us);
}

void UiModel::set_setting_draft(const std::string& key, const std::string& value) {
    for (auto& s : settings_) {
        if (s.key == key) {
            s.draft_value = value;
            s.status_note = "草稿（未提交）";
            dirty_ = true;
            return;
        }
    }
}

bool UiModel::submit_setting(const std::string& key, std::string& out_requested_value) {
    for (auto& s : settings_) {
        if (s.key == key) {
            s.requested_value = s.draft_value;
            s.pending_apply = true;
            s.pending_persist = true;
            s.status_note = s.requires_restart ? "已请求（下次打开生效）" : "应用中…";
            out_requested_value = s.requested_value;
            dirty_ = true;
            return true;
        }
    }
    return false;
}

void UiModel::revert_setting_draft(const std::string& key) {
    for (auto& s : settings_) {
        if (s.key == key) {
            s.draft_value = s.effective_value;
            s.pending_apply = false;
            s.status_note = "已撤销未提交草稿";
            dirty_ = true;
            return;
        }
    }
}

void UiModel::on_setting_applied(const std::string& key, bool ok,
                                 const std::string& effective_value,
                                 const std::string& note) {
    for (auto& s : settings_) {
        if (s.key == key) {
            s.pending_apply = false;
            if (ok) {
                s.effective_value = effective_value;
                s.draft_value = effective_value;
                s.status_note = note.empty() ? "已生效" : note;
            } else {
                // Engine rejected: roll back draft/requested view to actual effective value.
                s.draft_value = s.effective_value;
                s.requested_value = s.effective_value;
                s.pending_persist = false;
                s.status_note = note.empty() ? "引擎拒绝，已还原实际值" : note;
            }
            dirty_ = true;
            return;
        }
    }
}

void UiModel::on_setting_persisted(const std::string& key, bool ok,
                                   const std::string& saved_value) {
    for (auto& s : settings_) {
        if (s.key == key) {
            s.pending_persist = false;
            if (ok) {
                s.saved_value = saved_value;
                s.status_note = "已生效并已持久化";
            } else {
                s.status_note = "仅本次有效（持久化失败，可重试）";
            }
            dirty_ = true;
            return;
        }
    }
}

const SettingItem* UiModel::find_setting(const std::string& key) const {
    for (const auto& s : settings_) {
        if (s.key == key) return &s;
    }
    return nullptr;
}

bool UiModel::is_auto_hide_paused() const {
    return modal_.open || scrub_.active || reader_focus_active_ ||
           directional_nav_active_ || drawer_ != DrawerKind::None;
}

bool UiModel::tick(uint64_t now_us) {
    bool changed = false;
    uint64_t dt_us = 0;
    if (last_tick_us_ > 0 && now_us > last_tick_us_) {
        dt_us = now_us - last_tick_us_;
    }
    last_tick_us_ = now_us;
    if (last_activity_us_ == 0 && now_us > 0) {
        last_activity_us_ = now_us;
    }

    if (toast_.visible && now_us >= toast_.expires_at_us) {
        toast_.visible = false;
        toast_.message.clear();
        changed = true;
    }

    // Auto-hide check (paused during modal, drag, reader focus, directional nav, drawer).
    if (controls_target_visible_ && !is_auto_hide_paused() && last_activity_us_ > 0 &&
        now_us >= last_activity_us_ + kAutoHideDelayUs) {
        controls_target_visible_ = false;
        changed = true;
    }

    // Monotonic fade animation (skips directly to end state when reduce_motion is enabled).
    float target_op = controls_target_visible_ ? 1.0f : 0.0f;
    if (std::fabs(controls_opacity_ - target_op) > 1e-4f) {
        if (reduce_motion_ || dt_us == 0) {
            controls_opacity_ = target_op;
        } else {
            float step = static_cast<float>(dt_us) / static_cast<float>(kFadeDurationUs);
            if (controls_opacity_ < target_op) {
                controls_opacity_ = std::min(target_op, controls_opacity_ + step);
            } else {
                controls_opacity_ = std::max(target_op, controls_opacity_ - step);
            }
        }
        changed = true;
    }

    float target_drawer = (drawer_ != DrawerKind::None && controls_target_visible_) ? 1.0f : 0.0f;
    if (std::fabs(drawer_progress_ - target_drawer) > 1e-4f) {
        if (reduce_motion_ || dt_us == 0) {
            drawer_progress_ = target_drawer;
        } else {
            float step = static_cast<float>(dt_us) / static_cast<float>(kFadeDurationUs);
            if (drawer_progress_ < target_drawer) {
                drawer_progress_ = std::min(target_drawer, drawer_progress_ + step);
            } else {
                drawer_progress_ = std::max(target_drawer, drawer_progress_ - step);
            }
        }
        changed = true;
    }

    if (changed) dirty_ = true;
    return changed;
}

std::vector<DiagnosticGroup> UiModel::build_diagnostics() const {
    std::vector<DiagnosticGroup> groups;

    DiagnosticGroup g1;
    g1.title = "1. 来源 / 原盘 / 导航";
    g1.rows.push_back({"来源", snapshot_.source_kind.empty() ? "未知" : snapshot_.source_kind});
    g1.rows.push_back({"标题", snapshot_.title.empty() ? "未知" : snapshot_.title});
    g1.rows.push_back({"章节", snapshot_.chapter_count > 0
                                 ? (std::to_string(snapshot_.chapter_index + 1) + "/" + std::to_string(snapshot_.chapter_count))
                                 : "无"});
    g1.rows.push_back({"菜单可见", snapshot_.disc_menu_visible ? "是" : "否"});
    g1.rows.push_back({"导航限制", snapshot_.nav_limitation.empty() ? "无" : snapshot_.nav_limitation});
    groups.push_back(std::move(g1));

    DiagnosticGroup g2;
    g2.title = "2. DV / BL / EL / RPU";
    g2.rows.push_back({"片源声明", snapshot_.dv_declared.empty() ? "未知" : snapshot_.dv_declared});
    g2.rows.push_back({"BL/EL 解码", snapshot_.dv_bl_el.empty() ? "未知" : snapshot_.dv_bl_el});
    g2.rows.push_back({"RPU 状态", snapshot_.dv_rpu_status.empty() ? "未知" : snapshot_.dv_rpu_status});
    g2.rows.push_back({"视频源尺寸", (snapshot_.video_src_w > 0 && snapshot_.video_src_h > 0)
                                       ? (std::to_string(snapshot_.video_src_w) + "x" + std::to_string(snapshot_.video_src_h))
                                       : "未知"});
    groups.push_back(std::move(g2));

    DiagnosticGroup g3;
    g3.title = "3. 重建 / 映射 / 图层";
    g3.rows.push_back({"映射路径", snapshot_.mapper_name.empty() ? "未知" : snapshot_.mapper_name});
    g3.rows.push_back({"FEL 参与", snapshot_.fel_active ? "是" : "否"});
    g3.rows.push_back({"降级原因", snapshot_.degrade_reason.empty() ? "无" : snapshot_.degrade_reason});
    groups.push_back(std::move(g3));

    DiagnosticGroup g4;
    g4.title = "4. 显示 / 音频 / 同步";
    g4.rows.push_back({"输出设备", snapshot_.output_device.empty() ? "未知" : snapshot_.output_device});
    g4.rows.push_back({"模式/刷新率", snapshot_.output_mode.empty() ? "未知" : snapshot_.output_mode});
    g4.rows.push_back({"EOTF", snapshot_.output_eotf.empty() ? "未知" : snapshot_.output_eotf});
    g4.rows.push_back({"接收端确认", snapshot_.receiver_confirmed ? "已确认" : "未确认(未知)"});
    g4.rows.push_back({"音频格式", snapshot_.audio_format.empty() ? "未知" : snapshot_.audio_format});
    if (snapshot_.av_delta_valid) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.2f ms", snapshot_.av_delta_ms);
        g4.rows.push_back({"A/V 偏差", buf});
    } else {
        g4.rows.push_back({"A/V 偏差", "未知"});
    }
    groups.push_back(std::move(g4));
    return groups;
}

}  // namespace yu::ui
