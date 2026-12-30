#include "player/yu/ui/input/ui_input.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace yu::ui {

namespace {

const char* disc_dir_name(uint32_t key) {
    switch (key) {
    case YU_UI_KEY_UP: return "up";
    case YU_UI_KEY_DOWN: return "down";
    case YU_UI_KEY_LEFT: return "left";
    case YU_UI_KEY_RIGHT: return "right";
    case YU_UI_KEY_ENTER:
    case YU_UI_KEY_SPACE: return "select";
    case YU_UI_KEY_ESCAPE:
    case YU_UI_KEY_BACK: return "prev";
    case YU_UI_KEY_MENU: return "menu";
    case YU_UI_KEY_POPUP: return "popup";
    case YU_UI_KEY_COLOR_RED: return "red";
    case YU_UI_KEY_COLOR_GREEN: return "green";
    case YU_UI_KEY_COLOR_YELLOW: return "yellow";
    case YU_UI_KEY_COLOR_BLUE: return "blue";
    default: return "";
    }
}

void fill_result_header(yu_ui_input_result_t& r,
                        const UiModel& model,
                        uint64_t action_count,
                        uint64_t dropped_stale) {
    std::memset(&r, 0, sizeof(r));
    r.struct_size = sizeof(r);
    r.abi_version = YU_UI_ABI_VERSION;
    r.controls_visible = model.controls_visible() ? 1 : 0;
    r.auto_hide_paused = model.is_auto_hide_paused() ? 1 : 0;
    r.focus_owner = static_cast<uint32_t>(model.focus_owner());
    r.action_count = action_count;
    r.dropped_stale_inputs = dropped_stale;
    std::snprintf(r.focus_id, sizeof(r.focus_id), "%s", model.focus_id().c_str());
}

void set_reason(yu_ui_input_result_t& r, const char* msg) {
    std::snprintf(r.reason, sizeof(r.reason), "%s", msg ? msg : "");
}

}  // namespace

yu_ui_action_t UiInputArbiter::make_action(const UiModel& model,
                                           const ViewportState& viewport,
                                           uint64_t seq,
                                           yu_ui_action_kind_t kind,
                                           int32_t int_arg,
                                           double value,
                                           double x,
                                           double y,
                                           const std::string& key,
                                           const std::string& str_arg) {
    yu_ui_action_t a{};
    a.struct_size = sizeof(a);
    a.abi_version = YU_UI_ABI_VERSION;
    a.session_epoch = 0;
    a.timeline_epoch = model.snapshot().timeline_epoch;
    a.geometry_revision = viewport.geometry_revision;
    a.sequence = seq;
    a.kind = static_cast<uint32_t>(kind);
    a.int_arg = int_arg;
    a.value = value;
    a.x = x;
    a.y = y;
    std::snprintf(a.key, sizeof(a.key), "%s", key.c_str());
    std::snprintf(a.str_arg, sizeof(a.str_arg), "%s", str_arg.c_str());
    action_count_++;
    return a;
}

void UiInputArbiter::on_geometry_changed(uint64_t new_geometry_revision) {
    if (!captured_control_id_.empty() && capture_geometry_revision_ != new_geometry_revision) {
        captured_control_id_.clear();
        capture_geometry_revision_ = 0;
    }
}

void UiInputArbiter::cancel_all(UiModel& model, const std::string& reason) {
    held_keys_.clear();
    captured_control_id_.clear();
    capture_geometry_revision_ = 0;
    model.set_directional_nav_active(false, 0);
    if (model.scrub().active) {
        model.set_pointer_dragging(false, model.snapshot().position_sec, 0);
    }
    model.mark_dirty();
    (void)reason;
}

double UiInputArbiter::scrubber_ratio_from_canvas_x(const LayoutResult& layout, float cx) const {
    const auto* node = layout.find_node("scrubber_progress");
    if (!node || node->canvas_rect.w <= 0.0f) return 0.0;
    double r = (cx - node->canvas_rect.x) / node->canvas_rect.w;
    return std::max(0.0, std::min(1.0, r));
}

bool UiInputArbiter::move_focus(UiModel& model, const LayoutResult& layout, yu_ui_key_code_t dir) {
    const auto* cur = layout.find_node(model.focus_id());
    if (!cur) return false;
    std::string next;
    switch (dir) {
    case YU_UI_KEY_LEFT: next = cur->neighbors.left; break;
    case YU_UI_KEY_RIGHT: next = cur->neighbors.right; break;
    case YU_UI_KEY_UP: next = cur->neighbors.up; break;
    case YU_UI_KEY_DOWN: next = cur->neighbors.down; break;
    default: break;
    }
    if (!next.empty()) {
        const auto* tgt = layout.find_node(next);
        if (tgt && tgt->enabled && tgt->visible && !tgt->compact_hidden) {
            model.set_focus_id(next, 0);
            return true;
        }
    }
    return false;
}

void UiInputArbiter::emit_control_activation(const std::string& id,
                                             uint64_t seq,
                                             UiModel& model,
                                             const ViewportState& viewport,
                                             InputDispatchOutput& out) {
    if (id == "btn_back") {
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_BACK));
    } else if (id == "btn_play_pause") {
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_TOGGLE_PAUSE));
    } else if (id == "btn_rewind") {
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_SEEK_RELATIVE, 0, -10.0));
    } else if (id == "btn_forward") {
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_SEEK_RELATIVE, 0, 10.0));
    } else if (id == "btn_volume") {
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_TOGGLE_MUTE));
    } else if (id == "btn_audio") {
        model.toggle_drawer(DrawerKind::AudioTracks, 0);
    } else if (id == "btn_sub") {
        model.toggle_drawer(DrawerKind::SubTracks, 0);
    } else if (id == "btn_settings") {
        model.toggle_drawer(DrawerKind::Settings, 0);
    } else if (id == "btn_diagnostics") {
        model.toggle_drawer(DrawerKind::Diagnostics, 0);
    } else if (id == "btn_fullscreen") {
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_TOGGLE_FULLSCREEN));
    } else if (id == "btn_disc_menu") {
        if (model.snapshot().disc_menu_visible && model.snapshot().disc_input_allowed) {
            model.close_non_modal_panels(0);
            captured_control_id_.clear();
            model.set_focus_owner(YU_UI_FOCUS_DISC, 0);
            out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_RETURN_DISC_FOCUS));
        } else {
            model.show_toast("当前无可用原盘焦点", 0);
        }
    } else if (id.rfind("setting_", 0) == 0) {
        std::string key = id.substr(8);
        std::string req_val;
        if (model.submit_setting(key, req_val)) {
            out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_APPLY_SETTING,
                                              0, 0.0, 0.0, 0.0, key, req_val));
        }
    } else if (id.rfind("audio_track_", 0) == 0) {
        int32_t tid = std::atoi(id.substr(12).c_str());
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_SELECT_AUDIO_TRACK, tid));
    } else if (id.rfind("sub_track_", 0) == 0) {
        int32_t tid = std::atoi(id.substr(10).c_str());
        out.actions.push_back(make_action(model, viewport, seq, YU_UI_ACT_SELECT_SUB_TRACK, tid));
    }
    out.state_changed = true;
}

InputDispatchOutput UiInputArbiter::dispatch(const yu_ui_input_event_t& ev,
                                             UiModel& model,
                                             const ViewportState& viewport,
                                             const LayoutResult& layout) {
    InputDispatchOutput out;
    const uint64_t now_us = ev.monotonic_us;

    // 1. Emergency action ALWAYS wins (even over modal / stale geometry / dup checks).
    if (ev.kind == YU_UI_EV_EMERGENCY_EXIT) {
        cancel_all(model, "emergency_exit");
        auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_EMERGENCY_EXIT);
        out.actions.push_back(act);
        out.state_changed = true;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_EMERGENCY;
        out.result.action_kind = act.kind;
        set_reason(out.result, "emergency_exit");
        return out;
    }

    // 2. Focus-loss / monitor-change / disconnect / cancel-capture always release long-press & capture.
    if (ev.kind == YU_UI_EV_FOCUS_LOST || ev.kind == YU_UI_EV_MONITOR_CHANGED ||
        ev.kind == YU_UI_EV_DISCONNECT || ev.kind == YU_UI_EV_CANCEL_CAPTURE) {
        cancel_all(model, "focus_or_capture_lost");
        out.state_changed = true;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_CANCELED;
        set_reason(out.result, "capture_and_longpress_canceled");
        return out;
    }

    // 3. Dedup strictly increasing sequence when non-zero (ignore exact replays).
    if (ev.sequence != 0 && has_seen_seq_ && ev.sequence == last_seen_seq_) {
        dropped_dup_++;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 0;
        out.result.disposition = YU_UI_DISP_DROPPED_DUP;
        set_reason(out.result, "duplicate_sequence");
        return out;
    }
    if (ev.sequence != 0) {
        has_seen_seq_ = true;
        last_seen_seq_ = ev.sequence;
    }

    // 4. Screen reader focus flag toggles auto-hide pause.
    if (ev.kind == YU_UI_EV_SET_READER_FOCUS) {
        model.set_reader_focus_active(ev.repeat != 0, now_us);
        out.state_changed = true;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
        set_reason(out.result, ev.repeat ? "reader_focus_entered" : "reader_focus_left");
        return out;
    }

    // 5. Reject stale geometry clicks (never replay onto new window size!).
    const bool is_pointer = (ev.kind == YU_UI_EV_POINTER_DOWN ||
                             ev.kind == YU_UI_EV_POINTER_UP ||
                             ev.kind == YU_UI_EV_POINTER_MOVE ||
                             ev.kind == YU_UI_EV_WHEEL);
    if (is_pointer && ev.geometry_revision != 0 &&
        ev.geometry_revision != viewport.geometry_revision) {
        if (ev.kind == YU_UI_EV_POINTER_UP && !captured_control_id_.empty()) {
            cancel_all(model, "stale_geometry_release");
        }
        dropped_stale_++;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 0;
        out.result.disposition = YU_UI_DISP_DROPPED_STALE;
        set_reason(out.result, "stale_geometry_revision");
        return out;
    }

    // 6. Explicit "show controls" / "return disc focus" hooks.
    if (ev.kind == YU_UI_EV_SHOW_CONTROLS) {
        model.show_controls(now_us);
        model.set_focus_owner(YU_UI_FOCUS_CONTROLS, now_us);
        out.state_changed = true;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
        set_reason(out.result, "controls_shown");
        return out;
    }
    if (ev.kind == YU_UI_EV_RETURN_DISC_FOCUS) {
        if (model.modal().open) {
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_MODAL;
            set_reason(out.result, "blocked_by_modal");
            return out;
        }
        if (model.snapshot().disc_menu_visible && model.snapshot().disc_input_allowed) {
            model.close_non_modal_panels(now_us);
            captured_control_id_.clear();
            model.set_focus_owner(YU_UI_FOCUS_DISC, now_us);
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_RETURN_DISC_FOCUS);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_DISC_HANDOFF;
            out.result.action_kind = act.kind;
            set_reason(out.result, "returned_focus_to_disc");
            return out;
        }
        model.show_controls(now_us);
        model.set_focus_owner(YU_UI_FOCUS_CONTROLS, now_us);
        model.show_toast("当前无可用原盘焦点", now_us);
        out.state_changed = true;
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
        set_reason(out.result, "disc_focus_unavailable");
        return out;
    }

    // 7. Direct UIA/control invocation goes through the exact same arbitration path.
    if (ev.kind == YU_UI_EV_INVOKE_CONTROL) {
        std::string cid(ev.control_id);
        if (model.modal().open && cid != model.modal().confirm_id && cid != model.modal().cancel_id) {
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_MODAL;
            set_reason(out.result, "blocked_by_modal");
            return out;
        }
        if (cid == model.modal().confirm_id && model.modal().open) {
            model.close_modal(now_us);
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_CLOSE_MODAL, 1);
            out.actions.push_back(act);
        } else if (cid == model.modal().cancel_id && model.modal().open) {
            model.close_modal(now_us);
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_CLOSE_MODAL, 0);
            out.actions.push_back(act);
        } else {
            model.show_controls(now_us);
            model.set_focus_id(cid, now_us);
            emit_control_activation(cid, ev.sequence, model, viewport, out);
        }
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = model.modal().open ? YU_UI_DISP_MODAL : YU_UI_DISP_CONTROL_ACTION;
        out.result.action_kind = out.actions.empty() ? 0 : out.actions.back().kind;
        set_reason(out.result, "control_invoked");
        return out;
    }

    // 8. MODAL LAYER absorbs ALL remaining input (no pass-through to controls/disc/shortcuts).
    if (model.modal().open) {
        if (ev.kind == YU_UI_EV_KEY_DOWN) {
            if (ev.key_code == YU_UI_KEY_LEFT || ev.key_code == YU_UI_KEY_RIGHT ||
                ev.key_code == YU_UI_KEY_UP || ev.key_code == YU_UI_KEY_DOWN) {
                std::string next = (model.focus_id() == model.modal().confirm_id)
                                       ? model.modal().cancel_id
                                       : model.modal().confirm_id;
                model.set_focus_id(next, now_us);
            } else if ((ev.key_code == YU_UI_KEY_ENTER || ev.key_code == YU_UI_KEY_SPACE) && !ev.repeat) {
                int32_t confirmed = (model.focus_id() == model.modal().confirm_id) ? 1 : 0;
                model.close_modal(now_us);
                out.actions.push_back(make_action(model, viewport, ev.sequence, YU_UI_ACT_CLOSE_MODAL, confirmed));
            } else if ((ev.key_code == YU_UI_KEY_ESCAPE || ev.key_code == YU_UI_KEY_BACK) && !ev.repeat) {
                model.close_modal(now_us);
                out.actions.push_back(make_action(model, viewport, ev.sequence, YU_UI_ACT_CLOSE_MODAL, 0));
            }
            out.state_changed = true;
        } else if (ev.kind == YU_UI_EV_POINTER_DOWN) {
            float cx = 0.0f, cy = 0.0f;
            if (layout.transform.physical_to_canvas(ev.x_px, ev.y_px, cx, cy)) {
                const auto* hit = layout.hit_test_control(cx, cy);
                if (hit && hit->in_modal) {
                    int32_t confirmed = (hit->id == model.modal().confirm_id) ? 1 : 0;
                    model.close_modal(now_us);
                    out.actions.push_back(make_action(model, viewport, ev.sequence, YU_UI_ACT_CLOSE_MODAL, confirmed));
                    out.state_changed = true;
                }
            }
        }
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_MODAL;
        out.result.action_kind = out.actions.empty() ? 0 : out.actions.back().kind;
        set_reason(out.result, "modal_consumed");
        return out;
    }

    // 9. Pointer events: captured scrubber drag > control hit > disc video-rect hit > blank area.
    if (is_pointer) {
        float cx = 0.0f, cy = 0.0f;
        if (!layout.transform.physical_to_canvas(ev.x_px, ev.y_px, cx, cy)) {
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.disposition = YU_UI_DISP_IGNORED;
            set_reason(out.result, "zero_size_viewport");
            return out;
        }

        if (ev.kind == YU_UI_EV_POINTER_DOWN) {
            if (layout.controls_visible) {
                const auto* hit = layout.hit_test_control(cx, cy);
                if (hit) {
                    captured_control_id_ = hit->id;
                    capture_geometry_revision_ = viewport.geometry_revision;
                    model.set_focus_owner(YU_UI_FOCUS_CONTROLS, now_us);
                    model.set_focus_id(hit->id, now_us);
                    if (hit->id == "scrubber_progress") {
                        double ratio = scrubber_ratio_from_canvas_x(layout, cx);
                        model.set_pointer_dragging(true, ratio * model.snapshot().duration_sec, now_us);
                        out.state_changed = true;
                        fill_result_header(out.result, model, action_count_, dropped_stale_);
                        out.result.consumed = 1;
                        out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                        set_reason(out.result, "scrubber_drag_started");
                        return out;
                    }
                    out.state_changed = true;
                    fill_result_header(out.result, model, action_count_, dropped_stale_);
                    out.result.consumed = 1;
                    out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                    set_reason(out.result, "control_pointer_down");
                    return out;
                }
            }

            // Disc menu hit is STRICTLY restricted to valid video rect (never letterbox!).
            if (model.snapshot().disc_menu_visible && model.snapshot().disc_input_allowed &&
                layout.video_rect_canvas.contains(cx, cy)) {
                double nx = (cx - layout.video_rect_canvas.x) / std::max(1.0f, layout.video_rect_canvas.w);
                double ny = (cy - layout.video_rect_canvas.y) / std::max(1.0f, layout.video_rect_canvas.h);
                // Clamp right/bottom edge away from exact 1.0 to avoid OOB src pixel (02 §2.5).
                nx = std::max(0.0, std::min(0.999999, nx));
                ny = std::max(0.0, std::min(0.999999, ny));
                auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_DISC_MOUSE, 0, 0.0, nx, ny, "select");
                out.actions.push_back(act);
                out.state_changed = true;
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_DISC_HANDOFF;
                out.result.action_kind = act.kind;
                set_reason(out.result, "disc_mouse_select");
                return out;
            }

            // Blank area or letterbox click: show controls, never trigger disc menu.
            model.show_controls(now_us);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            set_reason(out.result, layout.video_rect_canvas.contains(cx, cy)
                                       ? "blank_area_show_controls"
                                       : "letterbox_ignored_for_disc");
            return out;
        }

        if (ev.kind == YU_UI_EV_POINTER_MOVE) {
            if (captured_control_id_ == "scrubber_progress") {
                double ratio = scrubber_ratio_from_canvas_x(layout, cx);
                model.set_pointer_dragging(true, ratio * model.snapshot().duration_sec, now_us);
                out.state_changed = true;
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                set_reason(out.result, "scrubber_preview_updated");
                return out;
            }
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.disposition = YU_UI_DISP_IGNORED;
            return out;
        }

        if (ev.kind == YU_UI_EV_POINTER_UP) {
            std::string cap = captured_control_id_;
            captured_control_id_.clear();
            capture_geometry_revision_ = 0;
            if (cap == "scrubber_progress") {
                double ratio = scrubber_ratio_from_canvas_x(layout, cx);
                double target_sec = ratio * model.snapshot().duration_sec;
                model.set_pointer_dragging(false, target_sec, now_us);
                auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_SEEK_ABSOLUTE, 0, target_sec);
                out.actions.push_back(act);
                out.state_changed = true;
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                out.result.action_kind = act.kind;
                set_reason(out.result, "scrubber_commit_once");
                return out;
            }
            if (!cap.empty() && layout.controls_visible) {
                const auto* hit = layout.hit_test_control(cx, cy);
                if (hit && hit->id == cap) {
                    emit_control_activation(cap, ev.sequence, model, viewport, out);
                    fill_result_header(out.result, model, action_count_, dropped_stale_);
                    out.result.consumed = 1;
                    out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                    out.result.action_kind = out.actions.empty() ? 0 : out.actions.back().kind;
                    set_reason(out.result, "control_click_commit");
                    return out;
                }
            }
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = !cap.empty() ? 1 : 0;
            out.result.disposition = !cap.empty() ? YU_UI_DISP_CANCELED : YU_UI_DISP_IGNORED;
            set_reason(out.result, "pointer_released");
            return out;
        }
    }

    // 10. Key release clears held key tracking & directional-nav auto-hide pause.
    if (ev.kind == YU_UI_EV_KEY_UP) {
        held_keys_.erase(ev.key_code);
        if (held_keys_.empty()) {
            model.set_directional_nav_active(false, now_us);
        }
        fill_result_header(out.result, model, action_count_, dropped_stale_);
        out.result.consumed = 1;
        out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
        set_reason(out.result, "key_up");
        return out;
    }

    // 11. Key down arbitration: Control Focus > Disc Handoff > Ordinary Shortcuts.
    if (ev.kind == YU_UI_EV_KEY_DOWN) {
        bool already_held = (held_keys_.find(ev.key_code) != held_keys_.end());
        bool is_repeat = (ev.repeat != 0) || already_held;
        held_keys_.insert(ev.key_code);

        // Single-shot actions MUST fire only once per physical press.
        bool is_dir = (ev.key_code == YU_UI_KEY_LEFT || ev.key_code == YU_UI_KEY_RIGHT ||
                       ev.key_code == YU_UI_KEY_UP || ev.key_code == YU_UI_KEY_DOWN);
        bool is_vol = (ev.key_code == YU_UI_KEY_VOLUME_UP || ev.key_code == YU_UI_KEY_VOLUME_DOWN);
        if (is_repeat && !is_dir && !is_vol) {
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_DROPPED_DUP;
            set_reason(out.result, "single_shot_repeat_suppressed");
            return out;
        }

        // Dedicated "show controls" key pulls focus out of disc back to native controls.
        if (ev.key_code == YU_UI_KEY_CONTROLS) {
            model.show_controls(now_us);
            model.set_focus_owner(YU_UI_FOCUS_CONTROLS, now_us);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
            set_reason(out.result, "controls_recalled");
            return out;
        }

        // Controls focus handler
        if (model.focus_owner() == YU_UI_FOCUS_CONTROLS && layout.controls_visible) {
            if (is_dir) {
                model.set_directional_nav_active(true, now_us);
                if (model.focus_id() == "scrubber_progress" &&
                    (ev.key_code == YU_UI_KEY_LEFT || ev.key_code == YU_UI_KEY_RIGHT)) {
                    double delta = (ev.key_code == YU_UI_KEY_RIGHT) ? 10.0 : -10.0;
                    out.actions.push_back(make_action(model, viewport, ev.sequence, YU_UI_ACT_SEEK_RELATIVE, 0, delta));
                } else {
                    move_focus(model, layout, static_cast<yu_ui_key_code_t>(ev.key_code));
                }
                out.state_changed = true;
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                out.result.action_kind = out.actions.empty() ? 0 : out.actions.back().kind;
                set_reason(out.result, "control_directional_nav");
                return out;
            }
            if (ev.key_code == YU_UI_KEY_ENTER) {
                emit_control_activation(model.focus_id(), ev.sequence, model, viewport, out);
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                out.result.action_kind = out.actions.empty() ? 0 : out.actions.back().kind;
                set_reason(out.result, "control_enter_activate");
                return out;
            }
            if (ev.key_code == YU_UI_KEY_ESCAPE || ev.key_code == YU_UI_KEY_BACK) {
                if (model.drawer() != DrawerKind::None) {
                    model.toggle_drawer(model.drawer(), now_us);
                    out.state_changed = true;
                    fill_result_header(out.result, model, action_count_, dropped_stale_);
                    out.result.consumed = 1;
                    out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                    set_reason(out.result, "drawer_closed");
                    return out;
                }
                if (model.snapshot().fullscreen) {
                    out.actions.push_back(make_action(model, viewport, ev.sequence, YU_UI_ACT_TOGGLE_FULLSCREEN));
                } else {
                    out.actions.push_back(make_action(model, viewport, ev.sequence, YU_UI_ACT_BACK));
                }
                out.state_changed = true;
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_CONTROL_ACTION;
                out.result.action_kind = out.actions.back().kind;
                set_reason(out.result, "back_from_controls");
                return out;
            }
        }

        // Disc navigation handoff hook (02 §2.5).
        if (model.focus_owner() == YU_UI_FOCUS_DISC &&
            model.snapshot().disc_menu_visible && model.snapshot().disc_input_allowed) {
            const char* dcmd = disc_dir_name(ev.key_code);
            if (dcmd && dcmd[0]) {
                auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_DISC_NAV, 0, 0.0, 0.0, 0.0, dcmd);
                out.actions.push_back(act);
                out.state_changed = true;
                fill_result_header(out.result, model, action_count_, dropped_stale_);
                out.result.consumed = 1;
                out.result.disposition = YU_UI_DISP_DISC_HANDOFF;
                out.result.action_kind = act.kind;
                set_reason(out.result, "discnav_forwarded");
                return out;
            }
        }

        // Ordinary shortcuts fallback.
        if (ev.key_code == YU_UI_KEY_SPACE || ev.key_code == YU_UI_KEY_PLAY_PAUSE) {
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_TOGGLE_PAUSE);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            out.result.action_kind = act.kind;
            set_reason(out.result, "shortcut_toggle_pause");
            return out;
        }
        if (ev.key_code == YU_UI_KEY_SEEK_BACK || ev.key_code == YU_UI_KEY_LEFT) {
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_SEEK_RELATIVE, 0, -10.0);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            out.result.action_kind = act.kind;
            set_reason(out.result, "shortcut_seek_back");
            return out;
        }
        if (ev.key_code == YU_UI_KEY_SEEK_FWD || ev.key_code == YU_UI_KEY_RIGHT) {
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_SEEK_RELATIVE, 0, 10.0);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            out.result.action_kind = act.kind;
            set_reason(out.result, "shortcut_seek_fwd");
            return out;
        }
        if (ev.key_code == YU_UI_KEY_MUTE) {
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_TOGGLE_MUTE);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            out.result.action_kind = act.kind;
            set_reason(out.result, "shortcut_toggle_mute");
            return out;
        }
        if (ev.key_code == YU_UI_KEY_FULLSCREEN) {
            auto act = make_action(model, viewport, ev.sequence, YU_UI_ACT_TOGGLE_FULLSCREEN);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            out.result.action_kind = act.kind;
            set_reason(out.result, "shortcut_fullscreen");
            return out;
        }
        if (ev.key_code == YU_UI_KEY_ESCAPE || ev.key_code == YU_UI_KEY_BACK) {
            yu_ui_action_kind_t k = model.snapshot().fullscreen ? YU_UI_ACT_TOGGLE_FULLSCREEN : YU_UI_ACT_BACK;
            auto act = make_action(model, viewport, ev.sequence, k);
            out.actions.push_back(act);
            out.state_changed = true;
            fill_result_header(out.result, model, action_count_, dropped_stale_);
            out.result.consumed = 1;
            out.result.disposition = YU_UI_DISP_SHORTCUT;
            out.result.action_kind = act.kind;
            set_reason(out.result, "shortcut_back");
            return out;
        }
    }

    fill_result_header(out.result, model, action_count_, dropped_stale_);
    out.result.consumed = 0;
    out.result.disposition = YU_UI_DISP_IGNORED;
    set_reason(out.result, "unhandled");
    return out;
}

}  // namespace yu::ui
