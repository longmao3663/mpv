/*
 * Comprehensive C++17 unit tests for YU Player Core P2 native 4K UI.
 * Compiled with: g++ -std=c++17 -O2 -Wall -Wextra -Werror -pthread
 */

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "player/yu/ui/bridge.h"
#include "player/yu/ui/core_types.h"
#include "player/yu/ui/input/ui_input.h"
#include "player/yu/ui/layout/ui_layout.h"
#include "player/yu/ui/model/ui_model.h"
#include "player/yu/ui/raster/software_backend.h"

namespace {

struct RecordedActions {
    std::mutex mu;
    std::vector<yu_ui_action_t> actions;
    std::atomic<int> redraws{0};
};

void on_action(void* ud, const yu_ui_action_t* act) {
    auto* rec = static_cast<RecordedActions*>(ud);
    std::lock_guard<std::mutex> lk(rec->mu);
    rec->actions.push_back(*act);
}

void on_redraw(void* ud, uint64_t) {
    auto* rec = static_cast<RecordedActions*>(ud);
    rec->redraws++;
}

yu_ui_config_t make_cfg(RecordedActions* rec, const char* sid = "s-p2-test-001") {
    yu_ui_config_t cfg{};
    cfg.struct_size = sizeof(cfg);
    cfg.abi_version = YU_UI_ABI_VERSION;
    cfg.backend = YU_UI_BACKEND_SOFTWARE;
    cfg.max_cache_bytes = YU_UI_DEFAULT_MAX_CACHE_BYTES;
    cfg.canvas_width = YU_UI_CANVAS_WIDTH;
    cfg.canvas_height = YU_UI_CANVAS_HEIGHT;
    cfg.ref_white_nits = YU_UI_DEFAULT_REF_WHITE_NITS;
    cfg.text_scale = 1.0f;
    std::snprintf(cfg.session_id, sizeof(cfg.session_id), "%s", sid);
    std::snprintf(cfg.locale, sizeof(cfg.locale), "zh-CN");
    cfg.callbacks.user_data = rec;
    cfg.callbacks.post_action = on_action;
    cfg.callbacks.request_redraw = on_redraw;
    return cfg;
}

yu_ui_viewport_t make_vp(int32_t w, int32_t h, uint64_t rev,
                         yu_ui_rect_i32_t vrect, double dpi = 1.0) {
    yu_ui_viewport_t vp{};
    vp.struct_size = sizeof(vp);
    vp.abi_version = YU_UI_ABI_VERSION;
    vp.width_px = w;
    vp.height_px = h;
    vp.video_rect_px = vrect;
    vp.geometry_revision = rev;
    vp.dpi_scale = dpi;
    vp.text_scale = 1.0f;
    return vp;
}

yu_ui_input_event_t make_ev(uint32_t kind, uint32_t key, uint64_t seq,
                            uint64_t grev, double x = 0.0, double y = 0.0,
                            uint32_t repeat = 0, uint64_t mono_us = 1000000) {
    yu_ui_input_event_t ev{};
    ev.struct_size = sizeof(ev);
    ev.abi_version = YU_UI_ABI_VERSION;
    ev.source = (kind == YU_UI_EV_POINTER_DOWN || kind == YU_UI_EV_POINTER_UP ||
                 kind == YU_UI_EV_POINTER_MOVE) ? YU_UI_INPUT_MOUSE : YU_UI_INPUT_KEYBOARD;
    ev.kind = kind;
    ev.key_code = key;
    ev.sequence = seq;
    ev.geometry_revision = grev;
    ev.monotonic_us = mono_us;
    ev.x_px = x;
    ev.y_px = y;
    ev.repeat = repeat;
    return ev;
}

yu_ui_state_snapshot_t make_snap(const char* sid, bool paused, double pos, double dur,
                                 bool disc_vis = false, bool disc_ok = false) {
    yu_ui_state_snapshot_t s{};
    s.struct_size = sizeof(s);
    s.abi_version = YU_UI_ABI_VERSION;
    s.paused = paused ? 1 : 0;
    s.position_sec = pos;
    s.duration_sec = dur;
    s.volume = 80.0;
    s.sub_visible = 1;
    s.video_src_w = 1920;
    s.video_src_h = 1080;
    s.disc_menu_visible = disc_vis ? 1 : 0;
    s.disc_input_allowed = disc_ok ? 1 : 0;
    std::snprintf(s.session_id, sizeof(s.session_id), "%s", sid);
    std::snprintf(s.title, sizeof(s.title), "1080p Sample");
    return s;
}

void test_1080p_source_keeps_4k_canvas() {
    RecordedActions rec;
    auto cfg = make_cfg(&rec);
    yu_ui_handle* h = nullptr;
    assert(yu_ui_create(&cfg, &h) == YU_UI_OK);

    auto s = make_snap("s-p2-test-001", false, 12.0, 120.0);
    assert(yu_ui_publish_state(h, &s) == YU_UI_OK);

    auto vp = make_vp(3840, 2160, 2, {0, 0, 3840, 2160}, 1.5);
    assert(yu_ui_set_viewport(h, &vp) == YU_UI_OK);

    yu_ui_layer_t layer{};
    assert(yu_ui_acquire_layer(h, 1, 2, &layer) == YU_UI_OK);
    assert(layer.visibility == YU_UI_LAYER_VISIBLE);
    assert(layer.canvas_w == 3840 && layer.canvas_h == 2160);
    assert(layer.src_rect.w == 3840 && layer.src_rect.h == 2160);
    assert(layer.premultiplied == 1);
    assert(layer.primaries == YU_UI_PRIMARIES_BT709);
    assert(layer.transfer == YU_UI_TRANSFER_SRGB);
    assert(layer.byte_length == static_cast<uint64_t>(3840) * 2160 * 4);
    assert(layer.ref_white_nits > 100.0f);

    // Verify premultiplied alpha invariant (B,G,R <= A) across sampled rows.
    for (int y = 0; y < 2160; y += 37) {
        const uint8_t* row = layer.pixels + static_cast<size_t>(y) * layer.stride_bytes;
        for (int x = 0; x < 3840; x += 41) {
            const uint8_t* px = row + static_cast<size_t>(x) * 4;
            assert(px[0] <= px[3] && px[1] <= px[3] && px[2] <= px[3]);
        }
    }

    yu_ui_release_layer(h, &layer);
    yu_ui_destroy(h);
    std::printf("[PASS] test_1080p_source_keeps_4k_canvas\n");
}

void test_downscale_and_compact_folding() {
    using namespace yu::ui;
    UiModel model;
    UiSnapshot snap;
    snap.session_id = "s-compact";
    snap.title = "4K Downscale";
    snap.duration_sec = 60.0;
    model.apply_snapshot(snap, 1000);

    // 4K -> 1080p area-averaging downscale keeps premultiplied invariant.
    std::vector<uint8_t> src(4 * 4 * 4, 0);
    for (int i = 0; i < 16; ++i) {
        src[i * 4 + 0] = (i % 2 == 0) ? 200 : 0; // B
        src[i * 4 + 1] = (i % 2 == 0) ? 100 : 0; // G
        src[i * 4 + 2] = (i % 2 == 0) ? 50 : 0;  // R
        src[i * 4 + 3] = (i % 2 == 0) ? 200 : 0; // A
    }
    std::vector<uint8_t> dst(2 * 2 * 4, 0);
    SoftwareRasterBackend::downscale_area_premul_bgra(src.data(), 4, 4, 16, dst.data(), 2, 2, 8);
    assert(dst[3] == 100 && dst[0] == 100 && dst[1] == 50 && dst[2] == 25);

    // Small compact window folds secondary buttons but keeps back, play/pause, more.
    ViewportState vp;
    vp.width_px = 800;
    vp.height_px = 450;
    vp.geometry_revision = 3;
    auto layout = UiLayoutEngine::build(model, vp, 1);
    assert(layout.transform.compact);
    assert(layout.find_node("btn_back") != nullptr);
    assert(layout.find_node("btn_play_pause") != nullptr);
    assert(layout.find_node("btn_settings") != nullptr);
    assert(layout.find_node("btn_rewind") == nullptr);
    assert(layout.find_node("btn_diagnostics") == nullptr);

    // Full 1080p viewport preserves full controls and scale = 0.5.
    vp.width_px = 1920;
    vp.height_px = 1080;
    auto full_layout = UiLayoutEngine::build(model, vp, 2);
    assert(!full_layout.transform.compact);
    assert(std::fabs(full_layout.transform.scale - 0.5) < 1e-6);
    assert(full_layout.find_node("btn_rewind") != nullptr);
    std::printf("[PASS] test_downscale_and_compact_folding\n");
}

void test_letterbox_vs_disc_hit_and_dpi() {
    using namespace yu::ui;
    UiModel model;
    UiSnapshot snap;
    snap.session_id = "s-lb";
    snap.disc_menu_visible = true;
    snap.disc_input_allowed = true;
    snap.duration_sec = 100.0;
    model.apply_snapshot(snap, 1000);
    model.hide_controls(2000);
    model.tick(3000000); // controls hidden

    // Non-16:9 ultrawide 3440x1440 window with 16:9 video centered (pillarbox bars).
    ViewportState vp;
    vp.width_px = 3440;
    vp.height_px = 1440;
    vp.video_rect_px = {440, 0, 2560, 1440};
    vp.geometry_revision = 5;
    vp.dpi_scale = 1.5; // physical pointer must NOT multiply DPI twice

    auto layout = UiLayoutEngine::build(model, vp, 1);
    assert(std::fabs(layout.transform.scale - (1440.0 / 2160.0)) < 1e-6);
    assert(std::fabs(layout.transform.offset_x - 440.0) < 1e-3);

    UiInputArbiter arbiter;
    // Click in left black bar (x=100) MUST NOT hit disc menu.
    auto r1 = arbiter.dispatch(make_ev(YU_UI_EV_POINTER_DOWN, 0, 1, 5, 100.0, 720.0), model, vp, layout);
    assert(r1.actions.empty());
    assert(r1.result.disposition != YU_UI_DISP_DISC_HANDOFF);

    // Hide controls again and click inside valid video rect (x=1720, y=720) -> disc mouse!
    model.hide_controls(4000000);
    model.tick(8000000);
    layout = UiLayoutEngine::build(model, vp, 2);
    auto r2 = arbiter.dispatch(make_ev(YU_UI_EV_POINTER_DOWN, 0, 2, 5, 1720.0, 720.0), model, vp, layout);
    assert(r2.actions.size() == 1);
    assert(r2.actions[0].kind == YU_UI_ACT_DISC_MOUSE);
    assert(std::fabs(r2.actions[0].x - 0.5) < 1e-3);
    assert(std::fabs(r2.actions[0].y - 0.5) < 1e-3);
    assert(r2.result.disposition == YU_UI_DISP_DISC_HANDOFF);

    // Stale geometry_revision click MUST be rejected.
    auto r3 = arbiter.dispatch(make_ev(YU_UI_EV_POINTER_DOWN, 0, 3, 4, 1720.0, 720.0), model, vp, layout);
    assert(r3.actions.empty());
    assert(r3.result.disposition == YU_UI_DISP_DROPPED_STALE);
    assert(arbiter.dropped_stale() == 1);
    std::printf("[PASS] test_letterbox_vs_disc_hit_and_dpi\n");
}

void test_focus_priority_and_disc_handoff() {
    using namespace yu::ui;
    UiModel model;
    UiSnapshot snap;
    snap.session_id = "s-prio";
    snap.disc_menu_visible = true;
    snap.disc_input_allowed = true;
    snap.duration_sec = 120.0;
    model.apply_snapshot(snap, 1000);

    ViewportState vp;
    vp.width_px = 3840;
    vp.height_px = 2160;
    vp.video_rect_px = {0, 0, 3840, 2160};
    vp.geometry_revision = 1;
    UiInputArbiter arbiter;

    // Open modal -> absorbs ordinary play/pause & disc handoff, but Emergency wins.
    model.open_modal("Confirm", "Exit?", "btn_play_pause", 1000);
    auto layout = UiLayoutEngine::build(model, vp, 1);
    auto r_block = arbiter.dispatch(make_ev(YU_UI_EV_RETURN_DISC_FOCUS, 0, 1, 1), model, vp, layout);
    assert(r_block.result.disposition == YU_UI_DISP_MODAL);
    assert(r_block.actions.empty());

    auto r_em = arbiter.dispatch(make_ev(YU_UI_EV_EMERGENCY_EXIT, 0, 2, 1), model, vp, layout);
    assert(r_em.result.disposition == YU_UI_DISP_EMERGENCY);
    assert(r_em.actions.size() == 1 && r_em.actions[0].kind == YU_UI_ACT_EMERGENCY_EXIT);

    // Close modal -> explicit "return focus to disc" closes controls and sets focus_owner = DISC.
    model.close_modal(2000);
    layout = UiLayoutEngine::build(model, vp, 2);
    auto r_hand = arbiter.dispatch(make_ev(YU_UI_EV_RETURN_DISC_FOCUS, 0, 3, 1), model, vp, layout);
    assert(r_hand.result.disposition == YU_UI_DISP_DISC_HANDOFF);
    assert(model.focus_owner() == YU_UI_FOCUS_DISC);
    assert(r_hand.actions.size() == 1 && r_hand.actions[0].kind == YU_UI_ACT_RETURN_DISC_FOCUS);

    // Now directional key goes to discnav (single action).
    layout = UiLayoutEngine::build(model, vp, 3);
    auto r_nav = arbiter.dispatch(make_ev(YU_UI_EV_KEY_DOWN, YU_UI_KEY_DOWN, 4, 1), model, vp, layout);
    assert(r_nav.result.disposition == YU_UI_DISP_DISC_HANDOFF);
    assert(r_nav.actions.size() == 1 && r_nav.actions[0].kind == YU_UI_ACT_DISC_NAV);
    assert(std::string(r_nav.actions[0].key) == "down");

    // Repeated Enter key while held MUST NOT emit duplicate single-shot actions.
    auto r_e1 = arbiter.dispatch(make_ev(YU_UI_EV_KEY_DOWN, YU_UI_KEY_ENTER, 5, 1, 0, 0, 0), model, vp, layout);
    auto r_e2 = arbiter.dispatch(make_ev(YU_UI_EV_KEY_DOWN, YU_UI_KEY_ENTER, 6, 1, 0, 0, 1), model, vp, layout);
    assert(r_e1.actions.size() == 1);
    assert(r_e2.actions.empty() && r_e2.result.disposition == YU_UI_DISP_DROPPED_DUP);
    std::printf("[PASS] test_focus_priority_and_disc_handoff\n");
}

void test_scrubber_drag_and_cancel_on_focus_loss() {
    using namespace yu::ui;
    UiModel model;
    UiSnapshot snap;
    snap.session_id = "s-scrub";
    snap.position_sec = 10.0;
    snap.duration_sec = 200.0;
    model.apply_snapshot(snap, 1000);

    ViewportState vp;
    vp.width_px = 3840;
    vp.height_px = 2160;
    vp.geometry_revision = 1;
    auto layout = UiLayoutEngine::build(model, vp, 1);
    const auto* scrub = layout.find_node("scrubber_progress");
    assert(scrub != nullptr);

    UiInputArbiter arbiter;
    double sx = scrub->canvas_rect.x + scrub->canvas_rect.w * 0.25;
    double sy = scrub->canvas_rect.y + scrub->canvas_rect.h * 0.5;
    double mx = scrub->canvas_rect.x + scrub->canvas_rect.w * 0.50;
    double ex = scrub->canvas_rect.x + scrub->canvas_rect.w * 0.75;

    // Drag down -> move preview -> up commits EXACTLY ONE absolute seek!
    auto d1 = arbiter.dispatch(make_ev(YU_UI_EV_POINTER_DOWN, 0, 1, 1, sx, sy), model, vp, layout);
    assert(d1.actions.empty());
    assert(model.scrub().active);
    assert(model.is_auto_hide_paused());

    auto d2 = arbiter.dispatch(make_ev(YU_UI_EV_POINTER_MOVE, 0, 2, 1, mx, sy), model, vp, layout);
    assert(d2.actions.empty());
    assert(std::fabs(model.display_position_sec() - 100.0) < 1.0);

    auto d3 = arbiter.dispatch(make_ev(YU_UI_EV_POINTER_UP, 0, 3, 1, ex, sy), model, vp, layout);
    assert(d3.actions.size() == 1);
    assert(d3.actions[0].kind == YU_UI_ACT_SEEK_ABSOLUTE);
    assert(std::fabs(d3.actions[0].value - 150.0) < 1.0);

    // Focus loss cancels pointer capture and held keys without committing seek.
    arbiter.dispatch(make_ev(YU_UI_EV_POINTER_DOWN, 0, 4, 1, sx, sy), model, vp, layout);
    arbiter.dispatch(make_ev(YU_UI_EV_KEY_DOWN, YU_UI_KEY_LEFT, 5, 1), model, vp, layout);
    assert(arbiter.has_pointer_capture());
    assert(arbiter.held_key_count() == 1);
    auto c = arbiter.dispatch(make_ev(YU_UI_EV_FOCUS_LOST, 0, 6, 1), model, vp, layout);
    assert(c.result.disposition == YU_UI_DISP_CANCELED);
    assert(!arbiter.has_pointer_capture());
    assert(arbiter.held_key_count() == 0);
    assert(!model.scrub().active);
    std::printf("[PASS] test_scrubber_drag_and_cancel_on_focus_loss\n");
}

void test_paused_redraw_zero_size_abi_fault_and_vo_ref() {
    RecordedActions rec;
    auto cfg = make_cfg(&rec, "s-p2-paused");
    yu_ui_handle* h = nullptr;
    assert(yu_ui_create(&cfg, &h) == YU_UI_OK);

    // Publish paused state and wait until UI thread processes it.
    auto snap = make_snap("s-p2-paused", true, 42.5, 120.0);
    assert(yu_ui_publish_state(h, &snap) == YU_UI_OK);
    yu_ui_stats_t st1{};
    for (int i = 0; i < 100; ++i) {
        assert(yu_ui_get_stats(h, &st1) == YU_UI_OK);
        if (std::fabs(st1.last_media_pts - 42.5) < 1e-6) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(std::fabs(st1.last_media_pts - 42.5) < 1e-6);

    const uint64_t now_us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    assert(yu_ui_tick(h, now_us) == YU_UI_OK);
    assert(yu_ui_tick(h, now_us + 5000000ULL) == YU_UI_OK); // triggers auto-hide / UI redraw while paused
    yu_ui_stats_t st2{};
    assert(yu_ui_get_stats(h, &st2) == YU_UI_OK);
    assert(st2.layer_revision > st1.layer_revision);
    assert(st2.media_pts_frozen == 1);
    assert(std::fabs(st2.last_media_pts - 42.5) < 1e-6);

    // Zero-size viewport suspends raster submission while preserving state.
    auto zvp = make_vp(0, 0, 10, {0, 0, 0, 0});
    assert(yu_ui_set_viewport(h, &zvp) == YU_UI_OK);
    yu_ui_layer_t zlayer{};
    assert(yu_ui_acquire_layer(h, 10, 10, &zlayer) == YU_UI_OK);
    assert(zlayer.visibility == YU_UI_LAYER_CLEAR);

    // Restore 4K viewport and verify VO ref release before destroy.
    auto vp4k = make_vp(3840, 2160, 11, {0, 0, 3840, 2160});
    assert(yu_ui_set_viewport(h, &vp4k) == YU_UI_OK);
    assert(yu_ui_push_input(h, nullptr, nullptr) == YU_UI_ERR_INVALID_ARG);
    auto ev_show = make_ev(YU_UI_EV_SHOW_CONTROLS, 0, 1, 11);
    assert(yu_ui_push_input(h, &ev_show, nullptr) == YU_UI_OK);

    yu_ui_layer_t hold{};
    assert(yu_ui_acquire_layer(h, 11, 11, &hold) == YU_UI_OK);
    assert(hold.visibility == YU_UI_LAYER_VISIBLE);
    yu_ui_stats_t st_ref{};
    yu_ui_get_stats(h, &st_ref);
    assert(st_ref.active_vo_refs == 1);

    // ABI exception boundary conversion.
    assert(yu_ui_test_fault_boundary(h, 1) == YU_UI_ERR_EXCEPTION);
    assert(yu_ui_test_fault_boundary(h, 2) == YU_UI_ERR_NO_MEMORY);
    assert(yu_ui_test_fault_boundary(h, 0) == YU_UI_OK);

    // Wrong ABI version rejected.
    yu_ui_config_t bad_cfg = make_cfg(&rec);
    bad_cfg.abi_version = YU_UI_PACK_VERSION(99, 0);
    yu_ui_handle* bad_h = nullptr;
    assert(yu_ui_create(&bad_cfg, &bad_h) == YU_UI_ERR_ABI_MISMATCH);

    // Delayed VO ref release thread lets yu_ui_destroy complete cleanly after return!
    std::thread releaser([h, hold]() mutable {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        yu_ui_release_layer(h, &hold);
    });
    yu_ui_destroy(h);
    releaser.join();
    std::printf("[PASS] test_paused_redraw_zero_size_abi_fault_and_vo_ref\n");
}

void test_settings_draft_rollback_and_persist() {
    using namespace yu::ui;
    UiModel model;
    model.set_setting_draft("dv_mode", "cb1");
    std::string req;
    assert(model.submit_setting("dv_mode", req));
    assert(req == "cb1");

    // Engine rejects -> rolls back draft/requested to actual effective value.
    model.on_setting_applied("dv_mode", false, "auto");
    const auto* s = model.find_setting("dv_mode");
    assert(s && s->draft_value == "auto" && s->effective_value == "auto");

    // Apply succeeds but persistence fails -> marked temporary, saved value unchanged.
    model.set_setting_draft("sub_visible", "off");
    assert(model.submit_setting("sub_visible", req));
    model.on_setting_applied("sub_visible", true, "off");
    model.on_setting_persisted("sub_visible", false, "on");
    const auto* s2 = model.find_setting("sub_visible");
    assert(s2 && s2->effective_value == "off" && s2->saved_value == "on");
    std::printf("[PASS] test_settings_draft_rollback_and_persist\n");
}

}  // namespace

int main() {
    test_1080p_source_keeps_4k_canvas();
    test_downscale_and_compact_folding();
    test_letterbox_vs_disc_hit_and_dpi();
    test_focus_priority_and_disc_handoff();
    test_scrubber_drag_and_cancel_on_focus_loss();
    test_paused_redraw_zero_size_abi_fault_and_vo_ref();
    test_settings_draft_rollback_and_persist();
    std::printf("ALL P2 C++17 NATIVE 4K UI TESTS PASSED (7/7)\n");
    return 0;
}
