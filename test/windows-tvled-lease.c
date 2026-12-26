/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "windows-tvled-lease.h"
#include <stdio.h>
#include <assert.h>
static struct tvled_lease active(void)
{
    struct tvled_lease s={0};
    assert(tvled_prepare(&s,42));
    assert(tvled_ready(&s,TVLED_NONE));
    assert(tvled_activate(&s,true,TVLED_NONE));
    return s;
}
static void frame(struct tvled_lease *s,uint64_t e,uint64_t p,int64_t pts)
{
    assert(tvled_frame_begin(s,42,e,p,pts,true,TVLED_NONE));
    assert(s->picture!=p || s->epoch!=e);
    assert(tvled_frame_presented(s,true,TVLED_NONE));
    assert(tvled_frame_commit(s));
}
int main(void)
{
    unsigned cases=0;
    struct tvled_lease s=active();
    frame(&s,1,1,120); frame(&s,1,2,220); frame(&s,2,1,0);
    assert(s.epoch==2 && s.picture==1 && s.pts==0);
    tvled_stop(&s,TVLED_NORMAL); assert(tvled_close(&s,true));
    assert(!tvled_prepare(&s,43)); assert(!tvled_activate(&s,true,TVLED_NONE)); cases++;
    for (enum tvled_reason r=TVLED_FULLSCREEN; r<=TVLED_RENDER; r++) {
        // Every reason must close before READY, before PLAY, and at both
        // pre-copy and post-Present checks. Never commit a stale in-flight frame.
        s=(struct tvled_lease){0}; assert(tvled_prepare(&s,42));
        assert(!tvled_ready(&s,r)); assert(!s.ready_sent && s.reason==r); cases++;
        s=(struct tvled_lease){0}; assert(tvled_prepare(&s,42));
        assert(tvled_ready(&s,TVLED_NONE));
        assert(!tvled_activate(&s,true,r)); assert(s.ready_sent && s.reason==r);
        assert(!tvled_close(&s,false)); cases++;
        s=active(); frame(&s,1,1,1);
        assert(!tvled_frame_begin(&s,42,1,2,2,true,r));
        assert(s.picture==1 && s.reason==r); assert(!tvled_frame_commit(&s)); cases++;
        s=active(); frame(&s,1,1,1);
        assert(tvled_frame_begin(&s,42,1,2,2,true,TVLED_NONE));
        assert(!tvled_frame_presented(&s,true,r)); assert(s.picture==1 && s.reason==r);
        assert(!tvled_frame_commit(&s)); assert(s.reason==r); cases++;
    }
    s=active(); assert(!tvled_frame_begin(&s,43,1,1,1,true,TVLED_NONE)); cases++;
    s=active(); assert(!tvled_frame_begin(&s,42,1,1,1,false,TVLED_NONE)); cases++;
    s=active(); frame(&s,1,1,1); assert(!tvled_frame_begin(&s,42,1,2,1,true,TVLED_NONE)); cases++;
    s=active(); frame(&s,1,1,1); assert(!tvled_frame_begin(&s,42,1,3,2,true,TVLED_NONE)); cases++;
    s=active(); frame(&s,2,1,1); assert(!tvled_frame_begin(&s,42,1,1,2,true,TVLED_NONE)); cases++;
    s=active(); assert(tvled_frame_begin(&s,42,1,1,1,true,TVLED_NONE));
    assert(!tvled_frame_presented(&s,false,TVLED_OCCLUDED)); assert(!tvled_frame_commit(&s)); cases++;
    s=active(); assert(tvled_frame_begin(&s,42,1,1,1,true,TVLED_NONE));
    assert(!tvled_frame_commit(&s)); cases++;
    s=active(); tvled_stop(&s,TVLED_USER_STOP);
    assert(!tvled_frame_begin(&s,42,1,1,0,true,TVLED_NONE));
    assert(s.reason==TVLED_USER_STOP); assert(tvled_close(&s,true)); cases++;
    // HDR/WCG active and user preference bits are independent; enumerate
    // all 256 documented low-byte combinations, plus wrong modes/wire formats.
    for(unsigned f=0;f<256;f++){
        const bool expected=!(f&0xAAu);
        assert(tvled_sdr_rgb8(f,0,0,8)==expected);cases++;
    }
    assert(tvled_sdr_rgb8(0x51,0,0,8)); cases++; // capabilities only
    assert(!tvled_sdr_rgb8(0,1,0,8)); cases++; // WCG even if flags false
    assert(!tvled_sdr_rgb8(0,2,0,8)); cases++;
    assert(!tvled_sdr_rgb8(0,0,1,8)); cases++;
    assert(!tvled_sdr_rgb8(0,0,0,10)); cases++;
    assert(!tvled_sdr_rgb8(0,0,0,12)); cases++;
    assert(tvled_rect_exact(0,0,3840,2160,0,0,3840,2160)); cases++;
    assert(tvled_rect_exact(-3840,20,0,2180,-3840,20,3840,2160)); cases++;
    assert(!tvled_rect_exact(0,0,1920,1080,0,0,3840,2160)); cases++;
    assert(!tvled_rect_exact(1,0,3841,2160,0,0,3840,2160)); cases++;
    assert(!tvled_rect_exact(0,0,3840,2159,0,0,3840,2160)); cases++;
    assert(!tvled_rect_exact(0,0,0,2160,0,0,0,2160)); cases++;
    // Stop notification is one-shot, prior to teardown. Delayed PLAY/frames
    // can no longer revive even an otherwise valid session. Never notify pre-READY.
    s=(struct tvled_lease){0};tvled_prepare(&s,11);tvled_stop(&s,TVLED_STALE);
    assert(!tvled_claim_stop_notice(&s));cases++;
    s=active();assert(tvled_frame_begin(&s,42,1,1,0,true,TVLED_NONE));
    tvled_stop(&s,TVLED_OCCLUDED);assert(tvled_claim_stop_notice(&s));
    assert(!s.pending&&!tvled_activate(&s,true,TVLED_NONE)&&!tvled_claim_stop_notice(&s));
    assert(!tvled_frame_commit(&s)&&s.reason==TVLED_OCCLUDED);cases++;
    s=(struct tvled_lease){0};assert(tvled_prepare(&s,12));assert(tvled_ready(&s,TVLED_NONE));
    tvled_stop(&s,TVLED_IPC);assert(tvled_claim_stop_notice(&s));assert(!tvled_activate(&s,true,TVLED_NONE));
    assert(!tvled_claim_stop_notice(&s)&&tvled_close(&s,true));cases++;
    printf("PASS %u lease, desktop HDR/WCG and rectangle cases\n",cases);
}
