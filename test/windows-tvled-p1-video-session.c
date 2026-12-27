// SPDX-License-Identifier: GPL-2.0-or-later
// Standalone continuous decode on caller's D3D device. No display API, timer lease or swapchain.
#define COBJMACROS
#define TVLED_V8_DUAL_FILM 1
#define TVLED_V9_KODI 1
#include "windows-tvled-p1-video-session.h"
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/opt.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <ctype.h>
#include <stdio.h>
#include "dvbridge_metadata_bounds.h"
#define RELEASE(type,x) do {if(x){type##_Release(x);x=NULL;}}while(0)
enum {Q=12};
struct decoder { AVCodecContext *dec; AVBSFContext *bsf; AVFrame *q[Q]; unsigned n; AVBufferRef *device; };
enum v8_decode { V8_SOFT,V8_NATIVE,V8_COPY };
#include "windows-tvled-v8-surface.h"
#include "windows-tvled-v8-decoder.h"
static bool dvbridge_dv_bounds(const AVDOVIMetadata *m,size_t bytes){
    return dvbridge_metadata_bounds(m,bytes)&&m->num_ext_blocks>0;
}
struct film_io_limit {const struct p1_video_request *r; uint64_t deadline; int cause;};
static int film_interrupt(void *ptr){
    struct film_io_limit *l=ptr;
    if(l->cause)return 1;
    int p=l->r->poll(l->r->opaque);
    if(p)l->cause=p==P1_REQUEST_SEEK?2:p==P1_REQUEST_STOP?1:4;
    else if(GetTickCount64()>=l->deadline)l->cause=3;
    return l->cause!=0;
}
#include "windows-tvled-v8-pair.h"
static bool profile6(const AVFrame *b){
    const AVFrameSideData *sd=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
    const AVDOVIRpuDataHeader *h=av_dovi_get_header((const AVDOVIMetadata*)sd->data);
    return h->vdr_rpu_profile==1&&h->el_spatial_resampling_filter_flag&&!h->disable_residual_flag&&
        h->vdr_bit_depth==12&&h->bl_bit_depth==10&&h->el_bit_depth==10&&!h->bl_video_full_range_flag&&
        b->color_trc==AVCOL_TRC_SMPTE2084&&b->color_primaries==AVCOL_PRI_BT2020&&b->colorspace==AVCOL_SPC_BT2020_NCL;
}
#define REQ(x) do{if(!(x)){s->line=__LINE__;goto done;}}while(0)
#define PEAK(m,x) do{if((x)>(m))(m)=(x);}while(0)
enum p1_video_status p1_video_run(const struct p1_video_request *r,struct p1_video_receipt *s){
    enum p1_video_status out=P1_REJECT;
    AVFormatContext *f=NULL;AVPacket *p=NULL;AVFrame *b=NULL,*e=NULL;AVBufferRef *hw=NULL;
    struct decoder bl={0},el={0};struct film_input in={0};struct film_ledger lb={0},le={0};
    struct film_io_limit lim={r,0,0};int64_t last=AV_NOPTS_VALUE,target=0;
    if(!s)return out;*s=(struct p1_video_receipt){.first_us=-1,.last_us=-1};
    REQ(r&&r->device&&r->local_path&&r->epoch&&r->poll&&r->pair&&r->seek_us>=0&&r->seek_us<=INT64_C(604800000000));
    REQ(r->io_timeout_ms>=100&&r->io_timeout_ms<=120000);
    lim.deadline=GetTickCount64()+r->io_timeout_ms;
    REQ(!film_interrupt(&lim)&&film_open(&f,r->local_path,&lim,&in));
    AVStream *v=f->streams[in.bl],*z=in.split?f->streams[in.el]:v;
    REQ(v->start_time!=AV_NOPTS_VALUE&&av_cmp_q(av_guess_frame_rate(f,v,NULL),(AVRational){24000,1001})==0);
    const AVDOVIDecoderConfigurationRecord *a=film_config(v->codecpar),*c=film_config(z->codecpar);
    REQ((!a||a->dv_bl_signal_compatibility_id==6)&&(!c||c->dv_bl_signal_compatibility_id==6));
    int64_t delta=av_rescale_q(r->seek_us,AV_TIME_BASE_Q,v->time_base);
    REQ(delta>=0&&v->start_time<=INT64_MAX-delta);target=v->start_time+delta;
    if(r->seek_us){
        // Decode a bounded preroll instead of treating a non-random-access TS packet as a picture.
        int64_t lead=av_rescale_q(5,(AVRational){1,1},v->time_base);
        int64_t from=delta>lead?target-lead:v->start_time;
        lim.deadline=GetTickCount64()+r->io_timeout_ms;
        REQ(av_seek_frame(f,in.bl,from,AVSEEK_FLAG_BACKWARD)>=0);
    }
    REQ((hw=v8_device(r->device))!=NULL);bl.device=el.device=hw;
    REQ(d_init(&bl,v,in.split?NULL:"bl_rpu")&&d_init(&el,z,in.split?NULL:"el")&&(p=av_packet_alloc()));
    for(;;){
        lim.deadline=GetTickCount64()+r->io_timeout_ms;
        REQ(!film_interrupt(&lim));int rd=av_read_frame(f,p);bool eof=rd==AVERROR_EOF;
        if(rd<0&&!eof){s->averror=rd;REQ(0);}
        if(eof||p->stream_index==in.bl){
            REQ(eof||film_record(&lb,p->pts,last));s->bl_packets+=!eof;REQ(feed(&bl,eof?NULL:p));
        }
        if(eof||p->stream_index==(in.split?in.el:in.bl)){
            REQ(eof||!in.split||film_record(&le,p->pts,last));s->el_packets+=!eof;REQ(feed(&el,eof?NULL:p));
        }
        PEAK(s->bl_queue_peak,bl.n);PEAK(s->el_queue_peak,el.n);
        PEAK(s->bl_ledger_peak,lb.n);PEAK(s->el_ledger_peak,le.n);
        av_packet_unref(p);
        while(bl.n&&el.n){
            b=pop(&bl);e=pop(&el);int64_t pts=b->best_effort_timestamp,ep=e->best_effort_timestamp;
            // A TS seek may begin on nonmatching decoder preroll. Never repair or
            // discard a mismatched pair in the requested playback interval.
            if(r->seek_us&&!s->pairs&&(pts<target||ep<target)){
                if(pts<=ep){REQ(film_consume(&lb,pts));av_frame_free(&b);}
                else{memmove(bl.q+1,bl.q,bl.n*sizeof(*bl.q));bl.q[0]=b;++bl.n;b=NULL;}
                if(ep<=pts){REQ(!in.split||film_consume(&le,ep));av_frame_free(&e);}
                else{memmove(el.q+1,el.q,el.n*sizeof(*el.q));el.q[0]=e;++el.n;e=NULL;}
                ++s->preroll;continue;
            }
            REQ(pts>=target&&(last==AV_NOPTS_VALUE||pts>last)&&pts==ep&&pts==b->pts&&pts==e->pts);
            int64_t nominal=av_rescale_q(1,(AVRational){1001,24000},v->time_base);
            REQ(nominal>0); // each presentation may round up or down by one tick
            if(last!=AV_NOPTS_VALUE)REQ(pts-last>=nominal-1&&pts-last<=nominal+1);
            else REQ(pts-target<=nominal+1);
            REQ(film_consume(&lb,pts)&&(!in.split||film_consume(&le,pts)));
            D3D11_TEXTURE2D_DESC bd,ed;
            REQ(film_pair_proof(b,e,in.split,!s->pairs)&&profile6(b)&&v8_surface(b,r->device,&bd)&&v8_surface(e,r->device,&ed));
            REQ(!b->decode_error_flags&&!e->decode_error_flags&&!(b->flags&AV_FRAME_FLAG_CORRUPT)&&!(e->flags&AV_FRAME_FLAG_CORRUPT));
            int64_t abs=av_rescale_q(pts,v->time_base,AV_TIME_BASE_Q);
            int ac=r->poll(r->opaque);if(ac){lim.cause=ac==P1_REQUEST_SEEK?2:ac==P1_REQUEST_STOP?1:4;goto done;}
            ac=r->pair(r->opaque,r->epoch,b,e,abs,av_rescale_q(pts-v->start_time,v->time_base,AV_TIME_BASE_Q));
            REQ(ac==P1_CONTINUE||ac==P1_REQUEST_STOP||ac==P1_REQUEST_SEEK);
            if(!s->pairs)s->first_us=abs;s->last_us=abs;++s->pairs;last=pts;
            av_frame_free(&b);av_frame_free(&e);
            if(ac){out=ac==P1_REQUEST_STOP?P1_STOP:P1_SEEK;goto done;}
        }
        if(eof){
            // A random-access TS seek can drop pre-target packets before the first clean IDR.
            // Any unconsumed packet in the actual playback range is an incomplete drain.
            for(unsigned j=0;j<lb.n;j++)REQ(r->seek_us&&lb.v[j]<target);
            for(unsigned j=0;j<le.n;j++)REQ(r->seek_us&&le.v[j]<target);
            REQ(!bl.n&&!el.n&&s->pairs);out=P1_EOF;break;
        }
    }
done:
    if(lim.cause)out=lim.cause==1?P1_STOP:lim.cause==2?P1_SEEK:lim.cause==3?P1_IO_TIMEOUT:P1_REJECT;
    av_frame_free(&b);av_frame_free(&e);av_packet_free(&p);
    dispose(&bl);dispose(&el);av_buffer_unref(&hw);avformat_close_input(&f);return out;
}
