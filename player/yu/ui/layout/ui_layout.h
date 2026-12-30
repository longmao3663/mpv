/*
 * Single-pass 3840x2160 native canvas layout engine.
 * Outputs draw list, hit-test rectangles, directional focus neighbors,
 * and layout-versioned accessibility semantic tree simultaneously.
 */

#ifndef MPV_PLAYER_YU_UI_LAYOUT_H
#define MPV_PLAYER_YU_UI_LAYOUT_H

#include <string>

#include "player/yu/ui/core_types.h"
#include "player/yu/ui/model/ui_model.h"

namespace yu::ui {

class UiLayoutEngine {
 public:
    static LayoutResult build(const UiModel& model,
                              const ViewportState& viewport,
                              uint64_t layer_revision,
                              int32_t canvas_w = YU_UI_CANVAS_WIDTH,
                              int32_t canvas_h = YU_UI_CANVAS_HEIGHT);

    static std::string serialize_semantics_json(const UiModel& model,
                                                const LayoutResult& layout);

    static std::string format_time(double seconds);
};

}  // namespace yu::ui

#endif  // MPV_PLAYER_YU_UI_LAYOUT_H
