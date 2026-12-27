// SPDX-License-Identifier: GPL-2.0-or-later
#define COBJMACROS
#define TVLED_V8_DUAL_FILM 1
#define TVLED_V9_KODI 1
#include <windows.h>
#include <d3d11.h>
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
enum v8_decode {V8_SOFT,V8_NATIVE,V8_COPY};
#include "windows-tvled-v8-surface.h"
#include "windows-tvled-v8-decoder.h"
static bool dvbridge_dv_bounds(const AVDOVIMetadata *m,size_t bytes){
    return dvbridge_metadata_bounds(m,bytes)&&m->num_ext_blocks>0;
}
struct film_io_limit { uint64_t deadline; int (*alive)(void*); void *opaque; };
static int film_interrupt(void *opaque){
    struct film_io_limit *l=opaque;
    return GetTickCount64()>=l->deadline||!l->alive(l->opaque);
}
#include "windows-tvled-v8-pair.h"
#define CHECK(x) do{if(!(x)){fprintf(stderr,"V9 rejected at %d: %s\n",__LINE__,#x);goto done;}}while(0)
// Callback borrows AVFrames until the GPU fence. No renderer or packer here.
int v9_decode(const char *path,const char *how,ID3D11Device *dev,unsigned count,
              int seek,void *ctx,int (*alive)(void*),
              int (*consume)(void*,AVFrame*,AVFrame*,AVRational,int,int)){
    enum v8_decode mode;
    AVFormatContext *f=NULL;AVPacket *p=NULL;AVFrame *b=NULL,*e=NULL;
    struct decoder bl={0},el={0};AVBufferRef *shared=NULL;
    #ifdef YU_V9_STREAM15
    struct film_io_limit limit={GetTickCount64()+46000,alive,ctx};
#else
    struct film_io_limit limit={GetTickCount64()+14000,alive,ctx};
#endif
    struct film_input in={0};struct film_ledger lb={0},le={0};
    int64_t last=AV_NOPTS_VALUE;unsigned n=0;int ok=0;
    CHECK(v8_parse_decode(how,&mode));
    if(mode!=V8_SOFT){CHECK((shared=v8_device(dev))!=NULL);bl.device=el.device=shared;}
    CHECK(film_open(&f,path,&limit,&in));
    AVStream *s=f->streams[in.bl],*es=in.split?f->streams[in.el]:s;
    CHECK(av_cmp_q(av_guess_frame_rate(f,s,NULL),(AVRational){24000,1001})==0);
    const AVDOVIDecoderConfigurationRecord *a=film_config(s->codecpar),*z=film_config(es->codecpar);
    CHECK((!a||a->dv_bl_signal_compatibility_id==6)&&(!z||z->dv_bl_signal_compatibility_id==6));
    int64_t target=AV_NOPTS_VALUE;
    if(seek){
        CHECK(s->start_time!=AV_NOPTS_VALUE);
        target=s->start_time+av_rescale_q(seek,(AVRational){1,1},s->time_base);
        CHECK(av_seek_frame(f,in.bl,target,AVSEEK_FLAG_BACKWARD)>=0);
    }
    CHECK(d_init(&bl,s,in.split?NULL:"bl_rpu")&&d_init(&el,es,in.split?NULL:"el"));
    CHECK((p=av_packet_alloc())!=NULL);
    for(unsigned i=0;i<100000&&n<count;i++){
        CHECK(!film_interrupt(&limit));
        int rd=av_read_frame(f,p);bool eof=rd==AVERROR_EOF;
        CHECK(eof||rd>=0);
        if(eof||p->stream_index==in.bl){
            CHECK(eof||film_record(&lb,p->pts,last));
            CHECK(feed(&bl,eof?NULL:p));
        }
        if(eof||p->stream_index==(in.split?in.el:in.bl)){
            CHECK(eof||!in.split||film_record(&le,p->pts,last));
            CHECK(feed(&el,eof?NULL:p));
        }
        av_packet_unref(p);
        while(bl.n&&el.n&&n<count){
            b=pop(&bl);e=pop(&el);int64_t pts=b->best_effort_timestamp;
            CHECK((last==AV_NOPTS_VALUE||pts>last)&&film_consume(&lb,pts)&&(!in.split||film_consume(&le,pts)));
            CHECK(film_pair_proof(b,e,in.split,n==0));
            CHECK(b->pts==pts&&e->pts==pts);
            if(mode==V8_SOFT){CHECK(b->format==AV_PIX_FMT_YUV420P10LE);}
            else {D3D11_TEXTURE2D_DESC d;CHECK(v8_surface(b,dev,&d)&&v8_surface(e,dev,&d));}
            // FFmpeg ff_dovi_guess_profile_hevc P7 branch plus PQ BT.2020 BL.
            const AVFrameSideData *sd=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
            const AVDOVIRpuDataHeader *h=av_dovi_get_header((const AVDOVIMetadata*)sd->data);
            CHECK(h->vdr_rpu_profile==1&&h->el_spatial_resampling_filter_flag&&
                  !h->disable_residual_flag&&h->vdr_bit_depth==12&&h->bl_bit_depth==10&&h->el_bit_depth==10);
            CHECK(b->color_trc==AVCOL_TRC_SMPTE2084&&b->color_primaries==AVCOL_PRI_BT2020&&
                  b->colorspace==AVCOL_SPC_BT2020_NCL&&!h->bl_video_full_range_flag);
            if(seek&&pts<target){last=pts;av_frame_free(&b);av_frame_free(&e);continue;}
            // Undeclared optical pairs use Kodi's P7/6 input convention only
            // after FEL and HDR10 BL checks. Never report it as container data.
            int profile=in.profile?in.profile:7;
            int compat=a?a->dv_bl_signal_compatibility_id:z?z->dv_bl_signal_compatibility_id:6;
            if(!n)fprintf(stderr,"profile=7 compatibility=6 source=%s seek_target=%lld\n",
                          a||z?"declared":"derived_fel_hdr10",target);
            CHECK(!film_interrupt(&limit)&&consume(ctx,b,e,s->time_base,profile,compat));
            last=pts;++n;av_frame_free(&b);av_frame_free(&e);
        }
        if(eof)break;
    }
    ok=n==count;
done:
    av_frame_free(&b);av_frame_free(&e);av_packet_free(&p);
    dispose(&bl);dispose(&el);av_buffer_unref(&shared);avformat_close_input(&f);
    return ok;
}
