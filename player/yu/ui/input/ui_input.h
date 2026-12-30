/*
 * Unified input normalization, dedup, stale-geometry rejection,
 * focus arbitration (Emergency -> Modal -> Controls -> Disc -> Shortcuts),
 * pointer capture / scrubber drag preview + single commit, and cancel on focus loss.
 */

#ifndef MPV_PLAYER_YU_UI_INPUT_H
#define MPV_PLAYER_YU_UI_INPUT_H

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

#include "player/yu/ui/core_types.h"
#include "player/yu/ui/model/ui_model.h"

namespace yu::ui {

struct InputDispatchOutput {
    yu_ui_input_result_t result{};
    std::vector<yu_ui_action_t> actions;
    bool state_changed = false;
};

class UiInputArbiter {
 public:
    InputDispatchOutput dispatch(const yu_ui_input_event_t& ev,
                                 UiModel& model,
                                 const ViewportState& viewport,
                                 const LayoutResult& layout);

    void on_geometry_changed(uint64_t new_geometry_revision);
    void cancel_all(UiModel& model, const std::string& reason);

    uint64_t action_count() const { return action_count_; }
    uint64_t dropped_stale() const { return dropped_stale_; }
    uint64_t dropped_dup() const { return dropped_dup_; }
    bool has_pointer_capture() const { return !captured_control_id_.empty(); }
    size_t held_key_count() const { return held_keys_.size(); }

 private:
    yu_ui_action_t make_action(const UiModel& model,
                               const ViewportState& viewport,
                               uint64_t seq,
                               yu_ui_action_kind_t kind,
                               int32_t int_arg = 0,
                               double value = 0.0,
                               double x = 0.0,
                               double y = 0.0,
                               const std::string& key = "",
                               const std::string& str_arg = "");
    void emit_control_activation(const std::string& control_id,
                                 uint64_t seq,
                                 UiModel& model,
                                 const ViewportState& viewport,
                                 InputDispatchOutput& out);
    bool move_focus(UiModel& model, const LayoutResult& layout, yu_ui_key_code_t dir);
    double scrubber_ratio_from_canvas_x(const LayoutResult& layout, float cx) const;

    uint64_t last_seen_seq_ = 0;
    bool has_seen_seq_ = false;
    std::unordered_set<uint32_t> held_keys_;
    std::string captured_control_id_;
    uint64_t capture_geometry_revision_ = 0;
    uint64_t action_count_ = 0;
    uint64_t dropped_stale_ = 0;
    uint64_t dropped_dup_ = 0;
};

}  // namespace yu::ui

#endif  // MPV_PLAYER_YU_UI_INPUT_H
