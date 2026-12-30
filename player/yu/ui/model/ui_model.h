/*
 * UI interaction model: top/bottom bars, right drawer, modal, toast,
 * 4-group read-only diagnostics, monotonic animations, auto-hide, settings drafts.
 */

#ifndef MPV_PLAYER_YU_UI_MODEL_H
#define MPV_PLAYER_YU_UI_MODEL_H

#include <cstdint>
#include <string>
#include <vector>

#include "player/yu/ui/core_types.h"

namespace yu::ui {

enum class DrawerKind : uint8_t {
    None = 0,
    AudioTracks,
    SubTracks,
    Settings,
    Diagnostics,
};

struct ModalState {
    bool open = false;
    std::string title;
    std::string body;
    std::string confirm_id = "modal_confirm";
    std::string cancel_id = "modal_cancel";
    std::string prior_focus_id;
};

struct ToastState {
    bool visible = false;
    std::string message;
    uint64_t expires_at_us = 0;
};

struct ScrubberDragState {
    bool active = false;
    double preview_sec = 0.0;
};

class UiModel {
 public:
    UiModel();

    void set_locale(const std::string& locale);
    void set_accessibility(bool reduce_motion, bool high_contrast, float text_scale);
    void apply_snapshot(const UiSnapshot& snap, uint64_t now_us);

    // Controls visibility & monotonic animation
    void show_controls(uint64_t now_us);
    void hide_controls(uint64_t now_us);
    void toggle_drawer(DrawerKind kind, uint64_t now_us);
    void close_non_modal_panels(uint64_t now_us);

    void open_modal(const std::string& title, const std::string& body,
                    const std::string& prior_focus, uint64_t now_us);
    void close_modal(uint64_t now_us);

    void show_toast(const std::string& msg, uint64_t now_us, uint64_t duration_us = 2500000);
    void clear_timeline_toasts();

    void set_focus_id(const std::string& id, uint64_t now_us);
    void set_focus_owner(yu_ui_focus_owner_t owner, uint64_t now_us);
    void set_reader_focus_active(bool active, uint64_t now_us);
    void set_pointer_dragging(bool dragging, double preview_sec, uint64_t now_us);
    void set_directional_nav_active(bool active, uint64_t now_us);

    // Settings draft -> submit -> readback / rollback
    void set_setting_draft(const std::string& key, const std::string& value);
    bool submit_setting(const std::string& key, std::string& out_requested_value);
    void revert_setting_draft(const std::string& key);
    void on_setting_applied(const std::string& key, bool ok,
                            const std::string& effective_value,
                            const std::string& note = "");
    void on_setting_persisted(const std::string& key, bool ok,
                              const std::string& saved_value);
    const SettingItem* find_setting(const std::string& key) const;
    const std::vector<SettingItem>& settings() const { return settings_; }

    // Advance monotonic animations & auto-hide without advancing media PTS.
    // Returns true if visible visual state changed.
    bool tick(uint64_t now_us);
    bool is_auto_hide_paused() const;
    bool is_dirty() const { return dirty_; }
    void mark_dirty() { dirty_ = true; }
    void clear_dirty() { dirty_ = false; }

    // Read-only diagnostics (4 groups per 02 §2.6)
    std::vector<DiagnosticGroup> build_diagnostics() const;

    const UiSnapshot& snapshot() const { return snapshot_; }
    const ModalState& modal() const { return modal_; }
    const ToastState& toast() const { return toast_; }
    const ScrubberDragState& scrub() const { return scrub_; }
    DrawerKind drawer() const { return drawer_; }

    bool controls_visible() const { return controls_target_visible_ || controls_opacity_ > 0.005f; }
    bool controls_interactive() const { return controls_target_visible_; }
    float controls_opacity() const { return controls_opacity_; }
    float drawer_progress() const { return drawer_progress_; }
    const std::string& focus_id() const { return focus_id_; }
    yu_ui_focus_owner_t focus_owner() const { return focus_owner_; }
    bool reduce_motion() const { return reduce_motion_; }
    bool high_contrast() const { return high_contrast_; }
    float text_scale() const { return text_scale_; }
    const std::string& locale() const { return locale_; }
    bool reader_focus_active() const { return reader_focus_active_; }
    double display_position_sec() const {
        return scrub_.active ? scrub_.preview_sec : snapshot_.position_sec;
    }

    static constexpr uint64_t kAutoHideDelayUs = 4000000; // 4s
    static constexpr uint64_t kFadeDurationUs = 200000;   // 200ms

 private:
    void init_default_settings();
    void touch_activity(uint64_t now_us);

    std::string locale_ = "zh-CN";
    bool reduce_motion_ = false;
    bool high_contrast_ = false;
    float text_scale_ = 1.0f;

    UiSnapshot snapshot_{};
    DrawerKind drawer_ = DrawerKind::None;
    ModalState modal_{};
    ToastState toast_{};
    ScrubberDragState scrub_{};

    std::string focus_id_ = "btn_play_pause";
    yu_ui_focus_owner_t focus_owner_ = YU_UI_FOCUS_CONTROLS;

    bool controls_target_visible_ = true;
    float controls_opacity_ = 1.0f;
    float drawer_progress_ = 0.0f;
    uint64_t last_activity_us_ = 0;
    uint64_t last_tick_us_ = 0;

    bool reader_focus_active_ = false;
    bool directional_nav_active_ = false;
    bool dirty_ = true;

    std::vector<SettingItem> settings_;
};

}  // namespace yu::ui

#endif  // MPV_PLAYER_YU_UI_MODEL_H
