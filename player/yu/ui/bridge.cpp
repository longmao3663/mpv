/*
 * Narrow C ABI implementation for YU Player Core P2 native 4K UI.
 *
 * Guarantees (including Batch 1 fixes REV-004/005/021/027/048):
 * - Single dedicated C++17 UI/render thread owns raster backend creation,
 *   rendering, COM apartment (on Win32), and destruction (REV-021).
 * - Per-borrow unique ownership token: double-borrowing the same layer returns
 *   distinct tokens; releasing one NEVER revokes the other (REV-004).
 * - Self-contained shared_ptr release control: destroy timeout NEVER frees
 *   buffers or context referenced by delayed release callbacks (REV-005).
 * - Bounded string reads (strnlen) and run_loop try/catch exception boundary
 *   preventing std::terminate across the C ABI (REV-027).
 * - 64-byte-aligned, 32-line-height-padded BGRA buffer capacity guarantees
 *   mp_image_from_buffer(IMGFMT_BGRA, w, h, 64, ...) succeeds for 4K and
 *   arbitrary dimensions (REV-048).
 */

#include "player/yu/ui/bridge.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <new>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#include "player/yu/ui/win32/dwrite_d2d_backend.h"
#endif

#include "player/yu/ui/core_types.h"
#include "player/yu/ui/input/ui_input.h"
#include "player/yu/ui/layout/ui_layout.h"
#include "player/yu/ui/model/ui_model.h"
#include "player/yu/ui/raster/software_backend.h"

namespace {

uint64_t monotonic_now_us() {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

std::string bounded_str(const char* src, size_t max_len) {
    if (!src || max_len == 0) return {};
    return std::string(src, ::strnlen(src, max_len));
}

void copy_str(char* dst, size_t dst_sz, const std::string& s) {
    if (!dst || dst_sz == 0) return;
    const size_t n = std::min(s.size(), dst_sz - 1);
    if (n > 0) std::memcpy(dst, s.data(), n);
    dst[n] = '\0';
}

struct AlignedPixelStorage {
    uint8_t* ptr = nullptr;
    size_t size = 0;
    size_t align = 64;

    AlignedPixelStorage() = default;
    AlignedPixelStorage(const AlignedPixelStorage&) = delete;
    AlignedPixelStorage& operator=(const AlignedPixelStorage&) = delete;
    ~AlignedPixelStorage() { reset(); }

    void reset() {
        if (ptr) {
            ::operator delete(ptr, std::align_val_t{align});
            ptr = nullptr;
            size = 0;
        }
    }

    bool allocate_copy(const uint8_t* src, size_t n, size_t alignment) {
        reset();
        if (!src || n == 0) return false;
        align = alignment > 0 ? alignment : 64;
        void* mem = ::operator new(n, std::align_val_t{align}, std::nothrow);
        if (!mem) return false;
        ptr = static_cast<uint8_t*>(mem);
        size = n;
        std::memcpy(ptr, src, n);
        return true;
    }
};

struct OwnedLayerBuffer {
    std::string session_id;
    float ref_white_nits = YU_UI_DEFAULT_REF_WHITE_NITS;
    uint64_t buffer_id = 0;
    uint64_t layer_revision = 0;
    uint64_t geometry_revision = 0;
    uint64_t timeline_epoch = 0;
    uint64_t output_epoch = 0;
    uint64_t valid_from_us = 0;
    uint32_t visibility = YU_UI_LAYER_CLEAR;
    int32_t canvas_w = YU_UI_CANVAS_WIDTH;
    int32_t canvas_h = YU_UI_CANVAS_HEIGHT;
    int32_t width = 0;
    int32_t height = 0;
    int32_t alloc_height = 0;
    uint32_t stride_bytes = 0;
    uint32_t byte_align = 64;
    yu_ui_rect_i32_t dst_rect{0, 0, 0, 0};
    yu_ui_rect_i32_t dirty_rect{0, 0, 0, 0};
    yu_ui_rect_i32_t clip_rect{0, 0, YU_UI_CANVAS_WIDTH, YU_UI_CANVAS_HEIGHT};
    AlignedPixelStorage pixels;
    std::atomic<uint64_t> refs{1}; // 1 logical owner slot + 1 per active borrow
};

// REV-004 + REV-005: Refcounted control block that outlives yu_ui_engine whenever
// a VO/consumer still holds a borrowed layer after yu_ui_destroy times out.
struct LayerReleaseControl {
    std::mutex mu;
    std::condition_variable cv;
    std::unordered_map<uint64_t, std::shared_ptr<OwnedLayerBuffer>> inflight_borrows;
    uint64_t next_borrow_id = 1;
    uint64_t active_vo_refs = 0;

    uint64_t acquire(const std::shared_ptr<OwnedLayerBuffer>& buf) {
        std::lock_guard<std::mutex> lk(mu);
        uint64_t bid = next_borrow_id++;
        if (bid == 0) bid = next_borrow_id++;
        buf->refs.fetch_add(1, std::memory_order_acq_rel);
        inflight_borrows.emplace(bid, buf);
        active_vo_refs++;
        return bid;
    }

    void release(uint64_t borrow_id) {
        if (borrow_id == 0) return;
        std::lock_guard<std::mutex> lk(mu);
        auto it = inflight_borrows.find(borrow_id);
        if (it != inflight_borrows.end()) {
            it->second->refs.fetch_sub(1, std::memory_order_acq_rel);
            inflight_borrows.erase(it);
            if (active_vo_refs > 0) active_vo_refs--;
            if (active_vo_refs == 0) cv.notify_all();
        }
    }

    void wait_drained(uint32_t timeout_ms) {
        std::unique_lock<std::mutex> lk(mu);
        cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this]() {
            return active_vo_refs == 0;
        });
        // IMPORTANT (REV-005): Do NOT clear inflight_borrows on timeout!
        // Outstanding LayerBorrowTokens keep both this control block and each
        // OwnedLayerBuffer alive until every delayed release callback runs.
    }

    uint64_t active_count() {
        std::lock_guard<std::mutex> lk(mu);
        return active_vo_refs;
    }

    // REV-042: deduplicated total held pixel bytes across latest_layer + unique inflight borrows.
    uint64_t total_held_bytes(const std::shared_ptr<OwnedLayerBuffer>& latest) {
        std::lock_guard<std::mutex> lk(mu);
        uint64_t total = 0;
        std::unordered_map<uint64_t, uint64_t> seen;
        if (latest && latest->buffer_id != 0) {
            seen.emplace(latest->buffer_id, static_cast<uint64_t>(latest->pixels.size));
        }
        for (const auto& kv : inflight_borrows) {
            if (kv.second && kv.second->buffer_id != 0) {
                seen.emplace(kv.second->buffer_id, static_cast<uint64_t>(kv.second->pixels.size));
            }
        }
        for (const auto& kv : seen) {
            total += kv.second;
        }
        return total;
    }
};

// Self-contained per-borrow token passed as yu_ui_layer_t::release_ctx.
struct LayerBorrowToken {
    std::shared_ptr<LayerReleaseControl> ctrl;
    std::shared_ptr<OwnedLayerBuffer> buf;
    uint64_t borrow_id = 0;
};

void self_contained_layer_release(void* release_ctx, yu_ui_layer_t* layer) {
    auto* tok = static_cast<LayerBorrowToken*>(release_ctx);
    if (tok) {
        if (tok->ctrl && tok->borrow_id != 0) {
            tok->ctrl->release(tok->borrow_id);
        }
        tok->buf.reset();
        tok->ctrl.reset();
        delete tok;
    }
    if (layer) {
        layer->pixels = nullptr;
        layer->token = 0;
        layer->release_fn = nullptr;
        layer->release_ctx = nullptr;
    }
}

enum class MsgKind {
    RenderSync,
    State,
    Viewport,
    Tick,
    InjectFault,
    Stop,
};

struct UiMessage {
    MsgKind kind = MsgKind::Tick;
    uint64_t seq = 0;
    yu::ui::UiSnapshot snapshot;
    yu::ui::ViewportState viewport;
    uint64_t now_us = 0;
};

bool check_abi(uint32_t size, uint32_t expected_size, uint32_t ver) {
    if (size < expected_size) return false;
    return (ver >> 16) == YU_UI_ABI_MAJOR;
}

}  // namespace

struct yu_ui_engine {
    std::string session_id;
    int32_t canvas_w = YU_UI_CANVAS_WIDTH;
    int32_t canvas_h = YU_UI_CANVAS_HEIGHT;
    float ref_white_nits = YU_UI_DEFAULT_REF_WHITE_NITS;
    uint32_t backend_kind = YU_UI_BACKEND_SOFTWARE;
    uint64_t max_cache_bytes = YU_UI_DEFAULT_MAX_CACHE_BYTES;

    // Callback mutex allows revoking callbacks before teardown without racing UI thread.
    std::mutex cb_mu;
    yu_ui_callbacks_t callbacks{};
    bool callbacks_revoked = false;

    // Engine state & message queue
    std::mutex state_mu;
    std::condition_variable queue_cv;
    std::condition_variable render_done_cv;
    std::deque<UiMessage> queue;
    uint64_t next_msg_seq = 1;
    uint64_t processed_msg_seq = 0;
    bool accepting_input = true;
    bool shutting_down = false;
    static constexpr size_t kMaxQueueSize = 256;

    yu::ui::UiModel model;
    yu::ui::ViewportState viewport;
    yu::ui::LayoutResult current_layout;
    yu::ui::UiInputArbiter arbiter;
    std::string current_semantics_json;

    // Layer handoff & VO reference tracking
    std::mutex layer_mu;
    std::shared_ptr<OwnedLayerBuffer> latest_layer;
    std::shared_ptr<LayerReleaseControl> release_ctrl;
    uint64_t next_buffer_id = 1;
    uint64_t layer_revision = 0;

    // Raster backends (created, used, and destroyed EXCLUSIVELY on ui_thread; REV-021)
    std::unique_ptr<yu::ui::SoftwareRasterBackend> sw_backend;
    std::atomic<uint64_t> sw_cache_bytes{0};
#ifdef _WIN32
    std::unique_ptr<yu::ui::DWriteD2DBackend> d2d_backend;
#endif
    std::thread::id render_thread_id{};
    std::atomic<bool> render_thread_id_set{false};
    std::atomic<uint64_t> render_thread_violations{0};
    std::atomic<int32_t> last_thread_error{YU_UI_OK};

    // Stats
    uint64_t rendered_frames = 0;
    uint64_t skipped_frames = 0;
    double last_media_pts = 0.0;
    bool media_pts_frozen = false;

    std::thread ui_thread;

    explicit yu_ui_engine(const yu_ui_config_t& cfg)
        : session_id(bounded_str(cfg.session_id, sizeof(cfg.session_id))),
          canvas_w(cfg.canvas_width > 0 ? cfg.canvas_width : YU_UI_CANVAS_WIDTH),
          canvas_h(cfg.canvas_height > 0 ? cfg.canvas_height : YU_UI_CANVAS_HEIGHT),
          ref_white_nits(cfg.ref_white_nits > 0.0f ? cfg.ref_white_nits : YU_UI_DEFAULT_REF_WHITE_NITS),
          backend_kind(cfg.backend),
          max_cache_bytes(cfg.max_cache_bytes > 0 ? cfg.max_cache_bytes : YU_UI_DEFAULT_MAX_CACHE_BYTES),
          callbacks(cfg.callbacks),
          release_ctrl(std::make_shared<LayerReleaseControl>()) {
        std::string loc = bounded_str(cfg.locale, sizeof(cfg.locale));
        model.set_locale(loc.empty() ? "zh-CN" : loc);
        model.set_accessibility(cfg.reduce_motion != 0, cfg.high_contrast != 0,
                                cfg.text_scale > 0.0f ? cfg.text_scale : 1.0f);
        yu::ui::UiSnapshot s;
        s.session_id = session_id;
        model.apply_snapshot(s, monotonic_now_us());
        viewport.width_px = canvas_w;
        viewport.height_px = canvas_h;
        viewport.video_rect_px = {0, 0, canvas_w, canvas_h};
        viewport.geometry_revision = 1;
        current_layout = yu::ui::UiLayoutEngine::build(model, viewport, ++layer_revision, canvas_w, canvas_h);
        current_semantics_json = yu::ui::UiLayoutEngine::serialize_semantics_json(model, current_layout);

        // Start dedicated UI/render thread and wait for its initial render so NO rendering
        // ever executes on the caller thread (REV-021).
        ui_thread = std::thread([this]() { run_loop(); });
        uint64_t init_seq = enqueue_message_and_get_seq(MsgKind::RenderSync, {}, {}, monotonic_now_us());
        wait_for_seq(init_seq);
    }

    uint64_t enqueue_message_and_get_seq(MsgKind kind,
                                         yu::ui::UiSnapshot snap,
                                         const yu::ui::ViewportState& vp,
                                         uint64_t now_us) {
        uint64_t seq = 0;
        {
            std::lock_guard<std::mutex> lk(state_mu);
            if (shutting_down) return 0;
            if (queue.size() >= kMaxQueueSize && kind != MsgKind::Stop && kind != MsgKind::RenderSync) {
                return UINT64_MAX; // sentinel for queue full
            }
            UiMessage m;
            m.kind = kind;
            m.seq = next_msg_seq++;
            m.snapshot = std::move(snap);
            m.viewport = vp;
            m.now_us = now_us;
            seq = m.seq;
            queue.push_back(std::move(m));
        }
        queue_cv.notify_one();
        return seq;
    }

    void wait_for_seq(uint64_t target_seq) {
        if (target_seq == 0 || target_seq == UINT64_MAX) return;
        std::unique_lock<std::mutex> lk(state_mu);
        render_done_cv.wait_for(lk, std::chrono::seconds(5), [this, target_seq]() {
            return processed_msg_seq >= target_seq || shutting_down;
        });
    }

    void post_action_safe(const yu_ui_action_t& act) {
        yu_ui_callbacks_t cbs{};
        {
            std::lock_guard<std::mutex> lk(cb_mu);
            if (callbacks_revoked) return;
            cbs = callbacks;
        }
        if (cbs.post_action) {
            cbs.post_action(cbs.user_data, &act);
        }
    }

    void request_redraw_safe(uint64_t deadline_us) {
        yu_ui_callbacks_t cbs{};
        {
            std::lock_guard<std::mutex> lk(cb_mu);
            if (callbacks_revoked) return;
            cbs = callbacks;
        }
        if (cbs.request_redraw) {
            cbs.request_redraw(cbs.user_data, deadline_us);
        }
    }

    // Must be called EXCLUSIVELY on ui_thread (with state_mu held).
    void render_and_publish_on_ui_thread_locked(uint64_t now_us) {
        if (!render_thread_id_set.load(std::memory_order_acquire) ||
            std::this_thread::get_id() != render_thread_id) {
            render_thread_violations.fetch_add(1, std::memory_order_relaxed);
            last_thread_error.store(YU_UI_ERR_EXCEPTION, std::memory_order_release);
            return;
        }

        current_layout = yu::ui::UiLayoutEngine::build(model, viewport, layer_revision, canvas_w, canvas_h);
        current_semantics_json = yu::ui::UiLayoutEngine::serialize_semantics_json(model, current_layout);

        auto buf = std::make_shared<OwnedLayerBuffer>();
        buf->session_id = session_id;
        buf->ref_white_nits = ref_white_nits;
        buf->layer_revision = layer_revision;
        buf->geometry_revision = viewport.geometry_revision;
        buf->timeline_epoch = model.snapshot().timeline_epoch;
        buf->output_epoch = viewport.output_epoch;
        buf->valid_from_us = now_us;
        buf->canvas_w = canvas_w;
        buf->canvas_h = canvas_h;
        // REV-023: atomically snapshot exact aspect-preserving dst_rect matching hit coords!
        buf->dst_rect = current_layout.transform.canvas_to_physical_rect(
            {0.0f, 0.0f, static_cast<float>(canvas_w), static_cast<float>(canvas_h)});
        buf->clip_rect = current_layout.clip_canvas_rect;
        buf->dirty_rect = current_layout.dirty_canvas_rect;

        if (current_layout.suspended_zero_size || !current_layout.controls_visible) {
            buf->visibility = YU_UI_LAYER_CLEAR;
            skipped_frames++;
        } else {
            yu::ui::RasterSurface surface;
            bool ok = false;
#ifdef _WIN32
            if (d2d_backend && d2d_backend->initialize()) {
                ok = d2d_backend->render(current_layout, surface);
            }
#endif
            if (!ok && sw_backend) {
                ok = sw_backend->render(current_layout, surface, /*keep_native_4k_canvas=*/true);
                sw_cache_bytes.store(sw_backend->cache_bytes(), std::memory_order_relaxed);
            }
            if (ok && surface.width > 0 && surface.height > 0 && !surface.pixels.empty()) {
                const size_t min_req = yu::ui::SoftwareRasterBackend::aligned_surface_bytes(
                    surface.width, surface.height,
                    static_cast<int32_t>(surface.byte_align ? surface.byte_align : 64));
                if (surface.pixels.size() >= min_req &&
                    buf->pixels.allocate_copy(surface.pixels.data(), surface.pixels.size(),
                                              surface.byte_align ? surface.byte_align : 64)) {
                    buf->width = surface.width;
                    buf->height = surface.height;
                    buf->alloc_height = surface.alloc_height > 0
                        ? surface.alloc_height
                        : yu::ui::SoftwareRasterBackend::aligned_alloc_height(surface.height);
                    buf->stride_bytes = surface.stride_bytes;
                    buf->byte_align = surface.byte_align ? surface.byte_align : 64;
                    buf->dirty_rect = surface.dirty_rect;
                    buf->visibility = YU_UI_LAYER_VISIBLE;
                    rendered_frames++;
                } else {
                    buf->visibility = YU_UI_LAYER_UNAVAILABLE;
                    skipped_frames++;
                }
            } else {
                buf->visibility = YU_UI_LAYER_UNAVAILABLE;
                skipped_frames++;
            }
        }
        model.clear_dirty();

        {
            std::lock_guard<std::mutex> llk(layer_mu);
            buf->buffer_id = next_buffer_id++;
            latest_layer = std::move(buf);
        }
        request_redraw_safe(now_us);
    }

    void run_loop() {
        render_thread_id = std::this_thread::get_id();
        render_thread_id_set.store(true, std::memory_order_release);

#ifdef _WIN32
        HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool com_initialized = SUCCEEDED(com_hr);
#endif
        try {
            sw_backend = std::make_unique<yu::ui::SoftwareRasterBackend>(max_cache_bytes);
#ifdef _WIN32
            if (backend_kind == YU_UI_BACKEND_AUTO || backend_kind == YU_UI_BACKEND_DWRITE_D2D) {
                d2d_backend = std::make_unique<yu::ui::DWriteD2DBackend>(max_cache_bytes, ref_white_nits);
                d2d_backend->set_locale(model.locale());
            }
#endif
        } catch (const std::bad_alloc&) {
            last_thread_error.store(YU_UI_ERR_NO_MEMORY, std::memory_order_release);
        } catch (...) {
            last_thread_error.store(YU_UI_ERR_EXCEPTION, std::memory_order_release);
        }

        for (;;) {
            UiMessage msg;
            bool has_msg = false;
            bool periodic_tick = false;
            {
                std::unique_lock<std::mutex> lk(state_mu);
                // REV-022: schedule deadline wakeup for monotonic auto-hide/animation ticks
                // so paused frames with zero external input still update & publish new layers.
                if (queue.empty() && !shutting_down &&
                    model.controls_visible() && !model.is_auto_hide_paused()) {
                    queue_cv.wait_until(
                        lk,
                        std::chrono::steady_clock::now() + std::chrono::milliseconds(100),
                        [this]() { return !queue.empty() || shutting_down; });
                } else {
                    queue_cv.wait(lk, [this]() { return !queue.empty() || shutting_down; });
                }
                if (queue.empty() && shutting_down) {
                    break;
                }
                if (!queue.empty()) {
                    msg = std::move(queue.front());
                    queue.pop_front();
                    has_msg = true;
                } else {
                    periodic_tick = true;
                }
            }
            if (periodic_tick) {
                try {
                    std::lock_guard<std::mutex> lk(state_mu);
                    const uint64_t now_us = monotonic_now_us();
                    if (model.tick(now_us) || model.is_dirty()) {
                        layer_revision++;
                        render_and_publish_on_ui_thread_locked(now_us);
                    }
                } catch (const std::bad_alloc&) {
                    last_thread_error.store(YU_UI_ERR_NO_MEMORY, std::memory_order_release);
                } catch (...) {
                    last_thread_error.store(YU_UI_ERR_EXCEPTION, std::memory_order_release);
                }
                continue;
            }
            if (!has_msg) continue;
            if (msg.kind == MsgKind::Stop) {
                std::lock_guard<std::mutex> lk(state_mu);
                if (msg.seq > processed_msg_seq) processed_msg_seq = msg.seq;
                render_done_cv.notify_all();
                break;
            }

            // REV-027: Catch ALL C++ exceptions inside the UI thread so std::terminate
            // can never fire from allocation/render failures.
            try {
                if (msg.kind == MsgKind::InjectFault) {
                    throw std::runtime_error("injected UI thread exception");
                }
                std::lock_guard<std::mutex> lk(state_mu);
                bool need_redraw = false;
                if (msg.kind == MsgKind::RenderSync) {
                    need_redraw = true;
                } else if (msg.kind == MsgKind::State) {
                    double prev_pts = last_media_pts;
                    bool was_paused = model.snapshot().paused;
                    model.apply_snapshot(msg.snapshot, msg.now_us);
                    last_media_pts = msg.snapshot.position_sec;
                    media_pts_frozen = (msg.snapshot.paused && was_paused &&
                                        std::fabs(last_media_pts - prev_pts) < 1e-6);
                    need_redraw = true;
                } else if (msg.kind == MsgKind::Viewport) {
                    viewport = msg.viewport;
                    model.set_accessibility(vp_rm(viewport), vp_hc(viewport), viewport.text_scale);
                    arbiter.on_geometry_changed(viewport.geometry_revision);
                    model.mark_dirty();
                    need_redraw = true;
                } else if (msg.kind == MsgKind::Tick) {
                    if (model.tick(msg.now_us) || model.is_dirty()) {
                        need_redraw = true;
                    }
                    if (model.snapshot().paused) {
                        media_pts_frozen = true;
                    }
                }
                if (need_redraw) {
                    layer_revision++;
                    render_and_publish_on_ui_thread_locked(msg.now_us);
                }
                if (msg.seq > processed_msg_seq) {
                    processed_msg_seq = msg.seq;
                }
            } catch (const std::bad_alloc&) {
                last_thread_error.store(YU_UI_ERR_NO_MEMORY, std::memory_order_release);
                std::lock_guard<std::mutex> lk(state_mu);
                if (msg.seq > processed_msg_seq) processed_msg_seq = msg.seq;
            } catch (...) {
                last_thread_error.store(YU_UI_ERR_EXCEPTION, std::memory_order_release);
                std::lock_guard<std::mutex> lk(state_mu);
                if (msg.seq > processed_msg_seq) processed_msg_seq = msg.seq;
            }
            render_done_cv.notify_all();
        }

        // Destroy backends strictly on the same UI thread that created them (REV-021).
        try {
#ifdef _WIN32
            if (d2d_backend) {
                d2d_backend->shutdown();
                d2d_backend.reset();
            }
#endif
            sw_backend.reset();
        } catch (...) {
            // Swallow teardown exceptions.
        }
#ifdef _WIN32
        if (com_initialized) {
            CoUninitialize();
        }
#endif
    }

    static bool vp_rm(const yu::ui::ViewportState& vp) { return vp.reduce_motion; }
    static bool vp_hc(const yu::ui::ViewportState& vp) { return vp.high_contrast; }
};

extern "C" {

yu_ui_status_t yu_ui_create(const yu_ui_config_t* config, yu_ui_handle** out_handle) {
    try {
        if (!config || !out_handle) return YU_UI_ERR_INVALID_ARG;
        if (!check_abi(config->struct_size, sizeof(yu_ui_config_t), config->abi_version)) {
            return YU_UI_ERR_ABI_MISMATCH;
        }
        *out_handle = new yu_ui_engine(*config);
        return YU_UI_OK;
    } catch (const std::bad_alloc&) {
        return YU_UI_ERR_NO_MEMORY;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

void yu_ui_destroy_with_timeout_ms(yu_ui_handle* handle, uint32_t timeout_ms) {
    if (!handle) return;
    try {
        // 1. Stop accepting input and wake any waiters.
        {
            std::lock_guard<std::mutex> lk(handle->state_mu);
            handle->accepting_input = false;
            handle->shutting_down = true;
        }
        // 2. Revoke callbacks so UI thread can never call back into torn-down core.
        {
            std::lock_guard<std::mutex> clk(handle->cb_mu);
            handle->callbacks_revoked = true;
            handle->callbacks = {};
        }
        // 3. Drain and join UI thread (which destroys raster/COM backends on its own thread).
        handle->queue_cv.notify_all();
        handle->render_done_cv.notify_all();
        if (handle->ui_thread.joinable()) {
            handle->ui_thread.join();
        }
        // 4. Bounded wait for VO to return outstanding borrows.
        //    If wait times out, do NOT forcefully clear inflight_borrows or destroy
        //    buffer objects: each borrowed layer holds a shared_ptr to both
        //    LayerReleaseControl and OwnedLayerBuffer (REV-005).
        std::shared_ptr<LayerReleaseControl> ctrl;
        {
            std::lock_guard<std::mutex> llk(handle->layer_mu);
            ctrl = handle->release_ctrl;
            handle->latest_layer.reset();
        }
        if (ctrl) {
            ctrl->wait_drained(timeout_ms);
        }
        // 5. Release engine handle (never referenced by outstanding release_ctx tokens).
        delete handle;
    } catch (...) {
        delete handle;
    }
}

void yu_ui_destroy(yu_ui_handle* handle) {
    yu_ui_destroy_with_timeout_ms(handle, 2000u);
}

yu_ui_status_t yu_ui_publish_state(yu_ui_handle* handle,
                                   const yu_ui_state_snapshot_t* snapshot) {
    try {
        if (!handle || !snapshot) return YU_UI_ERR_INVALID_ARG;
        if (!check_abi(snapshot->struct_size, sizeof(yu_ui_state_snapshot_t), snapshot->abi_version)) {
            return YU_UI_ERR_ABI_MISMATCH;
        }
        yu::ui::UiSnapshot snap;
        snap.session_id = bounded_str(snapshot->session_id, sizeof(snapshot->session_id));
        snap.timeline_epoch = snapshot->timeline_epoch;
        snap.output_epoch = snapshot->output_epoch;
        snap.revision = snapshot->revision;
        snap.updated_monotonic_us = snapshot->updated_monotonic_us;
        snap.paused = snapshot->paused != 0;
        snap.muted = snapshot->muted != 0;
        snap.eof = snapshot->eof != 0;
        snap.fullscreen = snapshot->fullscreen != 0;
        snap.sub_visible = snapshot->sub_visible != 0;
        snap.disc_menu_visible = snapshot->disc_menu_visible != 0;
        snap.disc_input_allowed = snapshot->disc_input_allowed != 0;
        snap.disc_has_popup = snapshot->disc_has_popup != 0;
        snap.audio_passthrough = snapshot->audio_passthrough != 0;
        snap.tv_led_preferred = snapshot->tv_led_preferred != 0;
        snap.fel_active = snapshot->fel_active != 0;
        snap.receiver_confirmed = snapshot->receiver_confirmed != 0;
        snap.position_sec = snapshot->position_sec;
        snap.duration_sec = snapshot->duration_sec;
        snap.volume = snapshot->volume;
        snap.sub_delay_sec = snapshot->sub_delay_sec;
        snap.audio_delay_sec = snapshot->audio_delay_sec;
        snap.av_delta_ms = snapshot->av_delta_ms;
        snap.av_delta_valid = snapshot->av_delta_valid != 0;
        snap.video_src_w = snapshot->video_src_w;
        snap.video_src_h = snapshot->video_src_h;
        snap.chapter_index = snapshot->chapter_index;
        snap.chapter_count = snapshot->chapter_count;
        int na = std::max(0, std::min(YU_UI_MAX_TRACKS, snapshot->num_audio_tracks));
        for (int i = 0; i < na; ++i) {
            const auto& t = snapshot->audio_tracks[i];
            snap.audio_tracks.push_back({t.id, t.selected != 0, t.is_bitmap != 0,
                                         bounded_str(t.lang, sizeof(t.lang)),
                                         bounded_str(t.title, sizeof(t.title))});
        }
        int ns = std::max(0, std::min(YU_UI_MAX_TRACKS, snapshot->num_sub_tracks));
        for (int i = 0; i < ns; ++i) {
            const auto& t = snapshot->sub_tracks[i];
            snap.sub_tracks.push_back({t.id, t.selected != 0, t.is_bitmap != 0,
                                       bounded_str(t.lang, sizeof(t.lang)),
                                       bounded_str(t.title, sizeof(t.title))});
        }
        snap.title = bounded_str(snapshot->title, sizeof(snapshot->title));
        snap.chapter_title = bounded_str(snapshot->chapter_title, sizeof(snapshot->chapter_title));
        snap.source_kind = bounded_str(snapshot->source_kind, sizeof(snapshot->source_kind));
        snap.nav_limitation = bounded_str(snapshot->nav_limitation, sizeof(snapshot->nav_limitation));
        snap.dv_declared = bounded_str(snapshot->dv_declared, sizeof(snapshot->dv_declared));
        snap.dv_bl_el = bounded_str(snapshot->dv_bl_el, sizeof(snapshot->dv_bl_el));
        snap.dv_rpu_status = bounded_str(snapshot->dv_rpu_status, sizeof(snapshot->dv_rpu_status));
        snap.mapper_name = bounded_str(snapshot->mapper_name, sizeof(snapshot->mapper_name));
        snap.degrade_reason = bounded_str(snapshot->degrade_reason, sizeof(snapshot->degrade_reason));
        snap.output_device = bounded_str(snapshot->output_device, sizeof(snapshot->output_device));
        snap.output_mode = bounded_str(snapshot->output_mode, sizeof(snapshot->output_mode));
        snap.output_eotf = bounded_str(snapshot->output_eotf, sizeof(snapshot->output_eotf));
        snap.audio_format = bounded_str(snapshot->audio_format, sizeof(snapshot->audio_format));
        snap.toast_message = bounded_str(snapshot->toast_message, sizeof(snapshot->toast_message));

        uint64_t seq = handle->enqueue_message_and_get_seq(
            MsgKind::State, std::move(snap), {}, monotonic_now_us());
        if (seq == 0) return YU_UI_ERR_SHUTTING_DOWN;
        if (seq == UINT64_MAX) return YU_UI_ERR_QUEUE_FULL;
        return YU_UI_OK;
    } catch (const std::bad_alloc&) {
        return YU_UI_ERR_NO_MEMORY;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_set_viewport(yu_ui_handle* handle,
                                  const yu_ui_viewport_t* viewport) {
    try {
        if (!handle || !viewport) return YU_UI_ERR_INVALID_ARG;
        if (!check_abi(viewport->struct_size, sizeof(yu_ui_viewport_t), viewport->abi_version)) {
            return YU_UI_ERR_ABI_MISMATCH;
        }
        yu::ui::ViewportState vp;
        vp.width_px = viewport->width_px;
        vp.height_px = viewport->height_px;
        vp.video_rect_px = viewport->video_rect_px;
        vp.geometry_revision = viewport->geometry_revision;
        vp.output_epoch = viewport->output_epoch;
        vp.dpi_scale = viewport->dpi_scale > 0.0 ? viewport->dpi_scale : 1.0;
        vp.text_scale = viewport->text_scale > 0.0f ? viewport->text_scale : 1.0f;
        vp.fullscreen = viewport->fullscreen != 0;
        vp.reduce_motion = viewport->reduce_motion != 0;
        vp.high_contrast = viewport->high_contrast != 0;

        // Dispatch viewport + render onto the single UI thread and wait for completion (REV-021).
        uint64_t seq = handle->enqueue_message_and_get_seq(
            MsgKind::Viewport, {}, vp, monotonic_now_us());
        if (seq == 0) return YU_UI_ERR_SHUTTING_DOWN;
        if (seq == UINT64_MAX) return YU_UI_ERR_QUEUE_FULL;
        handle->wait_for_seq(seq);
        return YU_UI_OK;
    } catch (const std::bad_alloc&) {
        return YU_UI_ERR_NO_MEMORY;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_push_input(yu_ui_handle* handle,
                                const yu_ui_input_event_t* event,
                                yu_ui_input_result_t* out_result) {
    try {
        if (!handle || !event) return YU_UI_ERR_INVALID_ARG;
        if (!check_abi(event->struct_size, sizeof(yu_ui_input_event_t), event->abi_version)) {
            return YU_UI_ERR_ABI_MISMATCH;
        }
        // Sanitize fixed-size char buffers against missing NUL terminators (REV-027).
        yu_ui_input_event_t safe_ev = *event;
        safe_ev.device_id[sizeof(safe_ev.device_id) - 1] = '\0';
        safe_ev.control_id[sizeof(safe_ev.control_id) - 1] = '\0';

        std::vector<yu_ui_action_t> actions_to_post;
        yu_ui_input_result_t res{};
        bool need_render = false;
        uint64_t render_ts = safe_ev.monotonic_us > 0 ? safe_ev.monotonic_us : monotonic_now_us();
        {
            std::lock_guard<std::mutex> lk(handle->state_mu);
            if (!handle->accepting_input || handle->shutting_down) {
                return YU_UI_ERR_SHUTTING_DOWN;
            }
            auto d = handle->arbiter.dispatch(safe_ev, handle->model, handle->viewport, handle->current_layout);
            res = d.result;
            need_render = d.state_changed;
            actions_to_post = std::move(d.actions);
        }
        if (need_render) {
            // Render strictly on UI thread (REV-021).
            uint64_t seq = handle->enqueue_message_and_get_seq(
                MsgKind::RenderSync, {}, {}, render_ts);
            handle->wait_for_seq(seq);
        }
        {
            std::lock_guard<std::mutex> lk(handle->state_mu);
            res.layer_revision = handle->layer_revision;
        }
        // Post callbacks strictly OUTSIDE state_mu to guarantee zero deadlocks.
        for (const auto& act : actions_to_post) {
            handle->post_action_safe(act);
        }
        if (out_result) {
            *out_result = res;
        }
        return YU_UI_OK;
    } catch (const std::bad_alloc&) {
        return YU_UI_ERR_NO_MEMORY;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_acquire_layer(yu_ui_handle* handle,
                                   uint64_t frame_key,
                                   uint64_t geometry_revision,
                                   yu_ui_layer_t* out_layer) {
    try {
        if (!handle || !out_layer) return YU_UI_ERR_INVALID_ARG;
        std::memset(out_layer, 0, sizeof(*out_layer));
        out_layer->struct_size = sizeof(*out_layer);
        out_layer->abi_version = YU_UI_ABI_VERSION;

        std::shared_ptr<OwnedLayerBuffer> buf;
        std::shared_ptr<LayerReleaseControl> ctrl;
        {
            // REV-023: single-lock immutable snapshot; zero cross-lock read of state_mu viewport!
            std::lock_guard<std::mutex> llk(handle->layer_mu);
            buf = handle->latest_layer;
            ctrl = handle->release_ctrl;
        }
        if (!buf || !ctrl) {
            out_layer->visibility = YU_UI_LAYER_UNAVAILABLE;
            return YU_UI_ERR_UNAVAILABLE;
        }
        if (geometry_revision != 0 && buf->geometry_revision != geometry_revision) {
            out_layer->visibility = YU_UI_LAYER_CLEAR;
            out_layer->layer_revision = buf->layer_revision;
            out_layer->geometry_revision = buf->geometry_revision;
            return YU_UI_ERR_STALE_GEOMETRY;
        }

        copy_str(out_layer->session_id, sizeof(out_layer->session_id), buf->session_id);
        out_layer->timeline_epoch = buf->timeline_epoch;
        out_layer->output_epoch = buf->output_epoch;
        out_layer->geometry_revision = buf->geometry_revision;
        out_layer->layer_revision = buf->layer_revision;
        out_layer->frame_key = frame_key;
        out_layer->valid_from_us = buf->valid_from_us;
        out_layer->valid_until_us = 0;
        out_layer->visibility = buf->visibility;
        out_layer->z_order = 100;
        out_layer->canvas_w = buf->canvas_w;
        out_layer->canvas_h = buf->canvas_h;
        out_layer->dirty_rect = buf->dirty_rect;
        out_layer->clip_rect = buf->clip_rect;
        out_layer->primaries = YU_UI_PRIMARIES_BT709;
        out_layer->transfer = YU_UI_TRANSFER_SRGB;
        out_layer->ref_white_nits = buf->ref_white_nits;

        if (buf->visibility == YU_UI_LAYER_VISIBLE && buf->pixels.ptr && buf->pixels.size > 0) {
            auto* tok = new LayerBorrowToken();
            tok->ctrl = ctrl;
            tok->buf = buf;
            tok->borrow_id = ctrl->acquire(buf); // unique per-borrow token (REV-004)

            out_layer->src_rect = {0, 0, buf->width, buf->height};
            out_layer->dst_rect = buf->dst_rect;
            out_layer->format = YU_UI_PIXFMT_BGRA_PREMUL;
            out_layer->stride_bytes = buf->stride_bytes;
            out_layer->byte_align = buf->byte_align;
            out_layer->alloc_height = buf->alloc_height;
            out_layer->byte_length = buf->pixels.size;
            out_layer->premultiplied = 1;
            out_layer->pixels = buf->pixels.ptr;
            out_layer->release_fn = self_contained_layer_release;
            out_layer->release_ctx = tok;
            out_layer->token = tok->borrow_id;
        }
        return YU_UI_OK;
    } catch (const std::bad_alloc&) {
        return YU_UI_ERR_NO_MEMORY;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

void yu_ui_release_layer(yu_ui_handle* handle, yu_ui_layer_t* layer) {
    (void)handle; // REV-005: NEVER dereference handle; release_ctx is self-contained.
    if (!layer || layer->token == 0) return;
    try {
        if (layer->release_fn) {
            layer->release_fn(layer->release_ctx, layer);
        }
    } catch (...) {
        // Swallow exceptions in release path.
    }
}

yu_ui_status_t yu_ui_get_semantics_json(yu_ui_handle* handle,
                                        char* buf,
                                        uint32_t cap,
                                        uint32_t* out_len) {
    try {
        if (!handle || !out_len) return YU_UI_ERR_INVALID_ARG;
        std::lock_guard<std::mutex> lk(handle->state_mu);
        uint32_t needed = static_cast<uint32_t>(handle->current_semantics_json.size());
        *out_len = needed;
        if (!buf || cap == 0) return YU_UI_OK;
        if (cap <= needed) return YU_UI_ERR_NO_MEMORY;
        std::memcpy(buf, handle->current_semantics_json.data(), needed);
        buf[needed] = '\0';
        return YU_UI_OK;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_get_stats(yu_ui_handle* handle, yu_ui_stats_t* out_stats) {
    try {
        if (!handle || !out_stats) return YU_UI_ERR_INVALID_ARG;
        std::memset(out_stats, 0, sizeof(*out_stats));
        out_stats->struct_size = sizeof(*out_stats);
        out_stats->abi_version = YU_UI_ABI_VERSION;

        std::shared_ptr<OwnedLayerBuffer> latest;
        std::shared_ptr<LayerReleaseControl> ctrl;
        {
            std::lock_guard<std::mutex> llk(handle->layer_mu);
            latest = handle->latest_layer;
            ctrl = handle->release_ctrl;
        }
        const uint64_t held_layer_bytes = ctrl ? ctrl->total_held_bytes(latest) : 0;
        std::lock_guard<std::mutex> lk(handle->state_mu);
        out_stats->layer_revision = handle->layer_revision;
        out_stats->geometry_revision = handle->viewport.geometry_revision;
        out_stats->timeline_epoch = handle->model.snapshot().timeline_epoch;
        out_stats->output_epoch = handle->viewport.output_epoch;
        out_stats->active_vo_refs = ctrl ? ctrl->active_count() : 0;
        out_stats->rendered_frames = handle->rendered_frames;
        out_stats->skipped_frames = handle->skipped_frames;
        out_stats->action_count = handle->arbiter.action_count();
        out_stats->dropped_stale_inputs = handle->arbiter.dropped_stale();
        out_stats->dropped_dup_inputs = handle->arbiter.dropped_dup();
        out_stats->cache_bytes = handle->sw_cache_bytes.load(std::memory_order_relaxed) + held_layer_bytes;
        out_stats->cache_budget_bytes = handle->max_cache_bytes;
        out_stats->last_media_pts = handle->last_media_pts;
        out_stats->scale = handle->current_layout.transform.scale;
        out_stats->offset_x = handle->current_layout.transform.offset_x;
        out_stats->offset_y = handle->current_layout.transform.offset_y;
        out_stats->canvas_w = handle->canvas_w;
        out_stats->canvas_h = handle->canvas_h;
        out_stats->viewport_w = handle->viewport.width_px;
        out_stats->viewport_h = handle->viewport.height_px;
        out_stats->controls_visible = handle->model.controls_visible() ? 1 : 0;
        out_stats->suspended_zero_size = handle->current_layout.suspended_zero_size ? 1 : 0;
        out_stats->auto_hide_paused = handle->model.is_auto_hide_paused() ? 1 : 0;
        out_stats->compact_mode = handle->current_layout.transform.compact ? 1 : 0;
        out_stats->media_pts_frozen = handle->media_pts_frozen ? 1 : 0;
        out_stats->focus_owner = static_cast<uint32_t>(handle->model.focus_owner());
        copy_str(out_stats->focus_id, sizeof(out_stats->focus_id), handle->model.focus_id());
        return YU_UI_OK;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_tick(yu_ui_handle* handle, uint64_t now_monotonic_us) {
    try {
        if (!handle) return YU_UI_ERR_INVALID_ARG;
        uint64_t seq = handle->enqueue_message_and_get_seq(
            MsgKind::Tick, {}, {}, now_monotonic_us);
        if (seq == 0) return YU_UI_ERR_SHUTTING_DOWN;
        if (seq == UINT64_MAX) return YU_UI_ERR_QUEUE_FULL;
        handle->wait_for_seq(seq);
        return YU_UI_OK;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_test_fault_boundary(yu_ui_handle* handle, int32_t fault_mode) {
    try {
        if (!handle) return YU_UI_ERR_INVALID_ARG;
        if (fault_mode == 1) {
            throw std::runtime_error("injected C++ exception at ABI boundary");
        }
        if (fault_mode == 2) {
            throw std::bad_alloc();
        }
        if (fault_mode == 3) {
            // REV-027: verify UI thread catches uncaught exceptions without std::terminate.
            uint64_t seq = handle->enqueue_message_and_get_seq(
                MsgKind::InjectFault, {}, {}, monotonic_now_us());
            if (seq == 0) return YU_UI_ERR_SHUTTING_DOWN;
            handle->wait_for_seq(seq);
            return static_cast<yu_ui_status_t>(
                handle->last_thread_error.load(std::memory_order_acquire));
        }
        return YU_UI_OK;
    } catch (const std::bad_alloc&) {
        return YU_UI_ERR_NO_MEMORY;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

yu_ui_status_t yu_ui_test_get_diagnostics(yu_ui_handle* handle,
                                          uint64_t* out_render_thread_violations,
                                          uint64_t* out_active_vo_refs,
                                          int32_t* out_last_thread_error) {
    try {
        if (!handle) return YU_UI_ERR_INVALID_ARG;
        std::shared_ptr<LayerReleaseControl> ctrl;
        {
            std::lock_guard<std::mutex> llk(handle->layer_mu);
            ctrl = handle->release_ctrl;
        }
        if (out_render_thread_violations)
            *out_render_thread_violations = handle->render_thread_violations.load(std::memory_order_relaxed);
        if (out_active_vo_refs)
            *out_active_vo_refs = ctrl ? ctrl->active_count() : 0;
        if (out_last_thread_error)
            *out_last_thread_error = handle->last_thread_error.load(std::memory_order_acquire);
        return YU_UI_OK;
    } catch (...) {
        return YU_UI_ERR_EXCEPTION;
    }
}

}  // extern "C"
