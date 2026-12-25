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
    bool same(const Stamp& b)const{return stream==b.stream && epoch==b.epoch
        &&surface==b.surface&&picture==b.picture&&pts==b.pts&&w==b.w&&h==b.h;}
};
class Guard {
    uint64_t stream=0,epoch=0,surface=0,last_picture=0;
    unsigned w=0,h=0; bool ready=false,has_last=false,broken=true; int64_t last_pts=0;
    Stamp pending{};
public:
    void invalidate(){broken=true;ready=false;has_last=false;last_picture=0;}
    bool bind(uint64_t stream_,uint64_t generation,uint64_t surface_,unsigned width,unsigned height) {
        // Owner epochs must increase for the lifetime of this guard (including
        // a new video). Never let a delayed ack match a recycled swapchain.
        if(!stream_||!surface_||generation<=epoch||!width||!height||(width&1))return false;
        invalidate();stream=stream_;epoch=generation;surface=surface_;w=width;h=height;broken=false;return true;
    }
    bool stage(const Stamp& pixels,const Stamp& dm) {
        if(broken||ready||!pixels.same(dm)||!pixels.picture||pixels.stream!=stream||pixels.epoch!=epoch||
           pixels.surface!=surface||pixels.w!=w||pixels.h!=h||(has_last &&
           (pixels.picture<=last_picture||pixels.pts<=last_pts)))return false;
        pending=pixels;ready=true;return true;
    }
    // Native HRESULT must be exactly S_OK. A failed/occluded Present does not
    // advance metadata. Recover by rebind+new epoch and force metadata refresh.
    bool finish(const Stamp& ack,int32_t hr) {
        if(!ready || !ack.same(pending))return false;
        ready=false;
        if(hr!=0){invalidate();return false;}
        last_picture=ack.picture;last_pts=ack.pts;has_last=true;return true;
    }
};
}
#endif
