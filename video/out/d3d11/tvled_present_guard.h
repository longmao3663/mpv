// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef MP_TVLED_PRESENT_GUARD_H
#define MP_TVLED_PRESENT_GUARD_H
#include <cstdint>
namespace tvled_lab {
// Per-present render-thread-only transaction. No HWND, GPU ownership, or driver
// state. Invalidate on stream/seek/surface/resize/device changes. Media timing
// is integer PTS in a timebase fixed for the stream. No wall clock comparisons.
// This bookkeeping never claims physical TV-led output.
struct Stamp {
    uint64_t stream, epoch, surface, picture;
    int64_t pts;
    unsigned w,h;
    uint64_t layer_revision = 0;
    uint64_t redraw_seq = 0;
    bool same(const Stamp& b)const{return stream==b.stream && epoch==b.epoch
        &&surface==b.surface&&picture==b.picture&&pts==b.pts&&w==b.w&&h==b.h
        &&layer_revision==b.layer_revision&&redraw_seq==b.redraw_seq;}
};
class Guard {
    uint64_t stream=0,epoch=0,surface=0,last_picture=0;
    uint64_t last_layer_revision=0,last_redraw_seq=0,present_seq_counter=0;
    unsigned w=0,h=0; bool ready=false,has_last=false,broken=true; int64_t last_pts=0;
    bool last_was_pause_redraw=false;
    Stamp pending{};
public:
    void invalidate(){
        broken=true;ready=false;has_last=false;last_picture=0;
        last_layer_revision=0;last_redraw_seq=0;last_was_pause_redraw=false;
    }
    bool bind(uint64_t stream_,uint64_t generation,uint64_t surface_,unsigned width,unsigned height) {
        // Owner epochs must increase for the lifetime of this guard (including
        // a new video). Never let a delayed ack match a recycled swapchain.
        if(!stream_||!surface_||generation<=epoch||!width||!height||(width&1))return false;
        invalidate();stream=stream_;epoch=generation;surface=surface_;w=width;h=height;broken=false;return true;
    }
    // P6A (05 §5.6): Allow same-frame pause redraw when (stream, epoch, surface,
    // picture, pts) match the last committed frame AND layer_revision or redraw_seq
    // strictly increases. Continue strictly rejecting regressed/out-of-order new
    // video frames and duplicate submits with unchanged layer/redraw sequence.
    bool stage(const Stamp& pixels,const Stamp& dm) {
        if(broken||ready||!pixels.same(dm)||!pixels.picture||pixels.stream!=stream||pixels.epoch!=epoch||
           pixels.surface!=surface||pixels.w!=w||pixels.h!=h)return false;
        bool is_pause_redraw=false;
        if(has_last){
            if(pixels.picture==last_picture && pixels.pts==last_pts){
                if(pixels.layer_revision<=last_layer_revision && pixels.redraw_seq<=last_redraw_seq)
                    return false;
                is_pause_redraw=true;
            }else if(pixels.picture<=last_picture || pixels.pts<=last_pts){
                return false;
            }
        }
        pending=pixels;ready=true;last_was_pause_redraw=is_pause_redraw;return true;
    }
    // Native HRESULT must be exactly S_OK. A failed/occluded Present does not
    // advance metadata. Recover by rebind+new epoch and force metadata refresh.
    bool finish(const Stamp& ack,int32_t hr) {
        if(!ready || !ack.same(pending))return false;
        ready=false;
        if(hr!=0){invalidate();return false;}
        last_picture=ack.picture;last_pts=ack.pts;
        last_layer_revision=ack.layer_revision;last_redraw_seq=ack.redraw_seq;
        has_last=true;++present_seq_counter;return true;
    }
    uint64_t present_seq() const { return present_seq_counter; }
    bool last_commit_was_pause_redraw() const { return last_was_pause_redraw; }
    int64_t last_committed_pts() const { return last_pts; }
};
}
#endif
