/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline 4K P7 FEL sample transport. Synthetic fixtures ONLY. No swapchain,
 * no window, no display or driver SET. Same device for CB1 and packing.
 * Pairing comes from a single demux PTS ledger, not a nearest-frame estimate.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#if defined(TVLED_V8_FEL_ORACLE) || defined(TVLED_V8_DUAL_FILM)
#include <stdbool.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#endif
#ifdef TVLED_V8_FEL_ORACLE
static bool v8_hw_copy; // dedicated offline QA executable only
#endif
#include <libplacebo/d3d11.h>
#include <libplacebo/utils/libav.h>
#include "cb1_master_reference.h"
#include "dvbridge_core.h"
#include "dvbridge_metadata.h"
#include <stdio.h>
#include <inttypes.h>
#include <math.h>

#define FAIL(x) do { if(x){fprintf(stderr,"failed at %d: %s\n",__LINE__,#x);goto done;} }while(0)
#define HR(x) do{HRESULT hr=(x);if(FAILED(hr)){fprintf(stderr,"D3D11 line %d: %08lx\n",__LINE__,(unsigned long)hr);goto done;}}while(0)
#define RELEASE(type,x) do {if(x){type##_Release(x);x=NULL;}}while(0)
enum { Q=12 };
struct decoder { AVCodecContext *dec; AVBSFContext *bsf; AVFrame *q[Q]; unsigned n;
#ifdef TVLED_V8_DUAL_FILM
    AVBufferRef *device; // borrowed until avcodec_open2; decoder takes its own ref
#endif
};
#ifdef TVLED_V8_DUAL_FILM
enum v8_decode {V8_SOFT,V8_NATIVE,V8_COPY};
#endif
struct snap { uint64_t bl,el,rpu,packet,image; unsigned count; int64_t pts; };
struct output { pl_d3d11 dx; pl_renderer renderer; struct dvbridge_context *bridge;
    ID3D11ComputeShader *shader; ID3D11DeviceContext *ctx; uint64_t pixels,bits;
    uint64_t epoch,picture;
#ifdef TVLED_V8_DUAL_FILM
    enum v8_decode decode;
    ID3D11Texture2D *stage[2];
    unsigned uploads[2],downloads[2],gpu_copies[2],gpu_direct[2];
    bool audit_only; unsigned audit_skip;
#endif
    void *sink;
    // Called only with the just-reconstructed, CRC-verified same-frame carrier.
    // The sink owns native Present admission. No state commit before its ACK.
    bool (*present)(struct output *, ID3D11Texture2D *, unsigned, unsigned, int64_t, unsigned);
    bool (*committed)(struct output *);
    bool (*poll)(struct output *);
    bool (*end_run)(struct output *,bool success,bool final);
};
struct constants { uint32_t width,height,count,zero,bytes[640]; };
_Static_assert(sizeof(struct constants)==2576,"cbuf");
static uint64_t fnv(uint64_t h,const uint8_t *p,size_t n){while(n--) h=(h^*p++)*UINT64_C(1099511628211);return h;}
static const uint64_t seed=UINT64_C(14695981039346656037);
static uint64_t frame_hash(const AVFrame *f) {
    uint64_t h=seed;const AVPixFmtDescriptor *d=av_pix_fmt_desc_get(f->format);
#ifdef TVLED_V8_FEL_ORACLE
    if(d && f->format==AV_PIX_FMT_P010LE) {
        // Normalize hardware copyback layout to the same canonical hash as
        // planar 10-bit software decode. Read only the visible coded samples.
        for(int c=0;c<3;c++)
            for(int y=0;y<(c?f->height/2:f->height);y++)
                for(int x=0;x<(c?f->width/2:f->width);x++) {
                    const uint8_t *p=f->data[!!c]+(ptrdiff_t)y*f->linesize[!!c]+(c?4*x+2*(c-1):2*x);
                    unsigned code=(p[0]+256*p[1])>>6;
                    uint8_t a[]={code,code>>8}; h=fnv(h,a,2);
                }
        return h;
    }
#endif
    if(!d||f->format!=AV_PIX_FMT_YUV420P10LE)return 0;
    for(int p=0;p<3;p++){
        int n=av_image_get_linesize(f->format,f->width,p);
        if(n<=0)return 0;
        for(int y=0;y<(p?AV_CEIL_RSHIFT(f->height,d->log2_chroma_h):f->height);y++)
            h=fnv(h,f->data[p]+(ptrdiff_t)y*f->linesize[p],n);
    }return h;
}
#ifdef TVLED_V8_FEL_ORACLE
static enum AVPixelFormat v8_hw_format(AVCodecContext *ctx,const enum AVPixelFormat *p) {
    for(;*p!=AV_PIX_FMT_NONE;p++) if(*p==AV_PIX_FMT_D3D11)return *p;
    return AV_PIX_FMT_NONE; // QA hard requirement, never silently fall back
}
static bool v8_hw_download(AVFrame **fp) {
    AVFrame *f=*fp,*sw=NULL;
    AVHWFramesContext *h=f->hw_frames_ctx?(void*)f->hw_frames_ctx->data:NULL;
    if(f->format!=AV_PIX_FMT_D3D11||!h||!h->device_ctx||
       h->device_ctx->type!=AV_HWDEVICE_TYPE_D3D11VA||
       h->format!=AV_PIX_FMT_D3D11||h->sw_format!=AV_PIX_FMT_P010LE||
       !f->data[0]||!f->buf[0])return false;
    ID3D11Texture2D *t=(void*)f->data[0];
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc(t,&td);
    if(td.Format!=DXGI_FORMAT_P010||(uintptr_t)f->data[1]>=td.ArraySize)return false;
    sw=av_frame_alloc();if(!sw)return false;
    if(av_hwframe_transfer_data(sw,f,0)<0||sw->format!=AV_PIX_FMT_P010LE||
       av_frame_copy_props(sw,f)<0) {av_frame_free(&sw);return false;}
    fprintf(stderr,"P5_DUAL_HW pts=%"PRId64" size=%dx%d device=d3d11va frames=d3d11 texture=P010 download=p010le\n",
            f->best_effort_timestamp,f->width,f->height);
    av_frame_free(fp);*fp=sw;return true;
}
#endif
#ifdef TVLED_V8_DUAL_FILM
#include "windows-tvled-v8-dual-film.h"
#endif
static bool d_init(struct decoder *d,const AVStream *s,const char *mode) {
    const AVCodecParameters *par=s->codecpar;
    // A demuxer-qualified pair of native HEVC tracks is already split.
    if(mode){
        const AVBitStreamFilter *filter=av_bsf_get_by_name("dovi_split");
        if(!filter||av_bsf_alloc(filter,&d->bsf)<0||avcodec_parameters_copy(d->bsf->par_in,par)<0)return false;
        d->bsf->time_base_in=s->time_base;
        if(av_opt_set(d->bsf,"mode",mode,AV_OPT_SEARCH_CHILDREN)<0||av_bsf_init(d->bsf)<0)return false;
        par=d->bsf->par_out;
    }
    const AVCodec *codec=avcodec_find_decoder(par->codec_id);
    if(!codec||!(d->dec=avcodec_alloc_context3(codec))||avcodec_parameters_to_context(d->dec,par)<0)return false;
    d->dec->pkt_timebase=s->time_base;d->dec->thread_count=2;
#ifdef TVLED_V8_FEL_ORACLE
    if(v8_hw_copy) {
        d->dec->thread_count=1;
        d->dec->get_format=v8_hw_format;
        d->dec->extra_hw_frames=Q;
        if(av_hwdevice_ctx_create(&d->dec->hw_device_ctx,AV_HWDEVICE_TYPE_D3D11VA,NULL,NULL,0)<0)return false;
    }
#endif
#ifdef TVLED_V8_DUAL_FILM
    if(d->device){
        d->dec->thread_count=1;d->dec->extra_hw_frames=Q;
        d->dec->get_format=v8_decode_format;
        if(!(d->dec->hw_device_ctx=av_buffer_ref(d->device)))return false;
    }
#endif
    return avcodec_open2(d->dec,codec,NULL)>=0;
}
static bool receive(struct decoder *d) {
    for(;;){
        AVFrame *f=av_frame_alloc();if(!f)return false;
        int r=avcodec_receive_frame(d->dec,f);
        if(r<0){av_frame_free(&f);return r==AVERROR(EAGAIN)||r==AVERROR_EOF;}
#ifdef TVLED_V8_FEL_ORACLE
        if(v8_hw_copy&&!v8_hw_download(&f)){av_frame_free(&f);return false;}
#endif
        if(d->n==Q||f->best_effort_timestamp==AV_NOPTS_VALUE||
          (d->n && f->best_effort_timestamp<=d->q[d->n-1]->best_effort_timestamp)){av_frame_free(&f);return false;}
        d->q[d->n++]=f;
    }
}
static bool feed(struct decoder *d,const AVPacket *pkt){
    if(!d->bsf)return avcodec_send_packet(d->dec,pkt)>=0&&receive(d);
    AVPacket *p=av_packet_alloc();bool ok=false;if(!p)return false;
    if(pkt && av_packet_ref(p,pkt)<0)goto end;
    if(av_bsf_send_packet(d->bsf,pkt?p:NULL)<0)goto end;
    for(;;){int r=av_bsf_receive_packet(d->bsf,p);
        if(r==AVERROR(EAGAIN)||r==AVERROR_EOF)break;
        if(r<0)goto end;
        int send=avcodec_send_packet(d->dec,p);av_packet_unref(p);
        if(send<0||!receive(d))goto end;}
    if(!pkt && (avcodec_send_packet(d->dec,NULL)<0||!receive(d)))goto end;
    ok=true;
end:av_packet_free(&p);return ok;
}
static void clear(struct decoder *d) {
    for(unsigned i=0;i<d->n;i++)av_frame_free(&d->q[i]);d->n=0;
    if(d->dec) avcodec_flush_buffers(d->dec);if(d->bsf) av_bsf_flush(d->bsf);
}
static void dispose(struct decoder *d){clear(d);avcodec_free_context(&d->dec);av_bsf_free(&d->bsf);}
static AVFrame *pop(struct decoder *d) {
    AVFrame *f=d->q[0];--d->n;memmove(d->q,d->q+1,d->n*sizeof(f));return f;
}
static unsigned parity(unsigned y,unsigned c){unsigned p=c&1;for(unsigned b=1;b<12;b++)p^=(c>>b)&1;for(unsigned b=0;b<12;b++)p^=(y>>b)&1;return p;}
#ifdef TVLED_V8_FEL_ORACLE
static bool v8_test_wrong_phase,v8_test_swap;
#include "windows-tvled-v8-oracle.h"
static bool v8_test_top;
#endif
static bool render_pair(struct output *o,AVFrame *bl,AVFrame *el,AVRational tb,struct snap *out,bool first) {
    bool ok=false,bmap=false,emap=false,mismatch=false;
    pl_tex bt[4]={0},et[4]={0},dest=NULL;struct pl_frame bi={0},ei={0};
    ID3D11Texture2D *src=NULL,*pack=NULL,*read=NULL,*rawread=NULL;
    ID3D11ShaderResourceView *srv=NULL;ID3D11UnorderedAccessView *uav=NULL;
    ID3D11Buffer *buf=NULL;D3D11_MAPPED_SUBRESOURCE a={0},b={0};
    struct dvbridge_candidate *cand=NULL;
    AVFrameSideData *m=av_frame_get_side_data(bl,AV_FRAME_DATA_DOVI_METADATA);
    AVFrameSideData *raw=av_frame_get_side_data(bl,AV_FRAME_DATA_DOVI_RPU_BUFFER);
    const AVDOVIMetadata *md=m?(const void*)m->data:NULL;
    int w=bl->width,h=bl->height;
    int64_t pts=bl->best_effort_timestamp;
    FAIL(o->poll&&!o->poll(o));
    FAIL(!el||pts!=el->best_effort_timestamp||pts==AV_NOPTS_VALUE||!tb.num||!tb.den||
         w<2||h<1||(w&1)||w>3840||h>2160);
    FAIL(!raw||!raw->size||!m||!dvbridge_dv_bounds(md,m->size)||!cb1_master_reference_transport(md,m->size));
    FAIL(av_dovi_get_header(md)->disable_residual_flag||dvbridge_dv_is_mel(md));
    int scale=av_dovi_get_header(md)->el_spatial_resampling_filter_flag?2:1;
    FAIL(el->width*scale!=w||el->height*scale!=h);
    fprintf(stderr,"paired %dx%d + %dx%d PTS=%" PRId64 "\n",w,h,el->width,el->height,pts);
    struct pl_cb1_dovi_reference ref;
    FAIL(cb1_master_reference_map(&ref,md,m->size,false)==CB1_MASTER_READY);
    FAIL(cb1_master_reference_map(&ref,md,m->size,true)!=CB1_MASTER_READY||!ref.residual);
#ifdef TVLED_V8_FEL_ORACLE
    if(v8_test_top) bl->chroma_location=el->chroma_location=AVCHROMA_LOC_TOPLEFT;
#endif
#ifdef TVLED_V8_DUAL_FILM
    FAIL(!v8_map_layer(o,0,bl,&bi,bt,&bmap));
    FAIL(!v8_map_layer(o,1,el,&ei,et,&emap));
#else
    FAIL(!pl_map_avframe_ex(o->dx->gpu,&bi,pl_avframe_params(.frame=bl,.tex=bt)));bmap=true;
    FAIL(!pl_map_avframe_ex(o->dx->gpu,&ei,pl_avframe_params(.frame=el,.tex=et,.map_dovi=false)));emap=true;
#endif
    bi.enhancement_layer=&ei;
    ID3D11Device *d=o->dx->device;ID3D11DeviceContext *ctx=o->ctx;
    D3D11_TEXTURE2D_DESC td={.Width=w,.Height=h,.MipLevels=1,.ArraySize=1,.Format=DXGI_FORMAT_R32G32B32A32_FLOAT,
        .SampleDesc={1,0},.Usage=D3D11_USAGE_DEFAULT,.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET};
    HR(ID3D11Device_CreateTexture2D(d,&td,NULL,&src));
    dest=pl_d3d11_wrap(o->dx->gpu,pl_d3d11_wrap_params(.tex=(ID3D11Resource*)src));
    FAIL(!dest);
    double t=pts*av_q2d(tb);
    enum cb1_master_status st=cb1_master_reconstruct(o->renderer,&bi,md,m->size,t,t,dest,NULL,NULL,NULL);
    if(st!=CB1_MASTER_READY)fprintf(stderr,"master=%d\n",st);
    FAIL(st!=CB1_MASTER_READY);
    struct pl_render_errors err=pl_renderer_get_errors(o->renderer);
    pl_gpu_finish(o->dx->gpu);FAIL(err.errors||err.num_disabled_hooks||pl_gpu_is_failed(o->dx->gpu));
    struct dvbridge_geometry g={.source_width=w,.source_height=h,.width=w,.height=h,.target_width=w,.target_height=h};
    cand=dvbridge_prepare_master_source_output(o->bridge,md,m->size,t,g,true,first);
    FAIL(!cand);
    struct constants c={.width=w,.height=h};
    const uint32_t *packets=dvbridge_packets(cand,&c.count);
    FAIL(!packets||!c.count||c.count>5||w*h<3072u*c.count);
    uint8_t bytes[640];for(unsigned i=0;i<c.count*128;i++){FAIL(packets[i]>255);c.bytes[i]=bytes[i]=packets[i];}
    for(unsigned i=0;i<c.count;i++)FAIL(dvbridge_dv_crc(bytes+128*i,128));
    HR(ID3D11Device_CreateShaderResourceView(d,(ID3D11Resource*)src,NULL,&srv));
    td.Format=DXGI_FORMAT_R8G8B8A8_UNORM;td.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
    HR(ID3D11Device_CreateTexture2D(d,&td,NULL,&pack));
    HR(ID3D11Device_CreateUnorderedAccessView(d,(ID3D11Resource*)pack,NULL,&uav));
    D3D11_BUFFER_DESC bd={.ByteWidth=sizeof(c),.Usage=D3D11_USAGE_IMMUTABLE,.BindFlags=D3D11_BIND_CONSTANT_BUFFER};
    D3D11_SUBRESOURCE_DATA sd={.pSysMem=&c};HR(ID3D11Device_CreateBuffer(d,&bd,&sd,&buf));
    ID3D11DeviceContext_CSSetShader(ctx,o->shader,NULL,0);
    ID3D11DeviceContext_CSSetShaderResources(ctx,1,1,&srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx,0,1,&uav,NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(ctx,0,1,&buf);
    ID3D11DeviceContext_Dispatch(ctx,(w+15)/16,(h+15)/16,1);
    ID3D11ShaderResourceView *nullsrv=NULL;ID3D11UnorderedAccessView *nulluav=NULL;ID3D11Buffer *nullbuf=NULL;
    ID3D11DeviceContext_CSSetShaderResources(ctx,1,1,&nullsrv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx,0,1,&nulluav,NULL);
    ID3D11DeviceContext_CSSetConstantBuffers(ctx,0,1,&nullbuf);
    ID3D11DeviceContext_CSSetShader(ctx,NULL,NULL,0);
    if(o->present){
        // Present route: no CPU map/download, no further color processing.
        // Any failed Present aborts the whole transaction, including metadata.
        out->pts=pts;out->rpu=fnv(seed,raw->data,raw->size);
        out->packet=fnv(seed,bytes,c.count*128);out->count=c.count;
        FAIL(!o->present(o,pack,w,h,pts,c.count));
        FAIL(!dvbridge_commit(o->bridge,cand));
        FAIL(o->committed && !o->committed(o));
#ifdef TVLED_V8_DUAL_FILM
        if(o->audit_only)printf("OFFSCREEN DM=%016" PRIx64 " RPU=%016" PRIx64 " pts=%" PRId64 "\n",out->packet,out->rpu,pts);
        else
#endif
        printf("present acknowledged epoch=%" PRIu64 " picture=%" PRIu64 " pts=%" PRId64 " DM=%016" PRIx64 " packets=%u\n",
              o->epoch,o->picture,pts,out->packet,out->count);
        ok=true;goto done;
    }
    td.Usage=D3D11_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    HR(ID3D11Device_CreateTexture2D(d,&td,NULL,&read));
    td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;HR(ID3D11Device_CreateTexture2D(d,&td,NULL,&rawread));
    ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)read,(ID3D11Resource*)pack);
    ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)rawread,(ID3D11Resource*)src);
    HR(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)read,0,D3D11_MAP_READ,0,&a));
    HR(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)rawread,0,D3D11_MAP_READ,0,&b));
#ifdef TVLED_V8_FEL_ORACLE
    FAIL(!v8_oracle(bl,el,md,&b,bi.planes[1].shift_y == -.5f));
#endif
    uint64_t image=seed,bitcounts=0;
    for(unsigned y=0;y<(unsigned)h&&!mismatch;y++){
        const uint8_t *row=(uint8_t*)a.pData+y*a.RowPitch;
        const float *f=(float*)((uint8_t*)b.pData+y*b.RowPitch);
        for(unsigned x=0;x<(unsigned)w;x++){
            unsigned i=y*w+x;const uint8_t *p=row+4*x;
            unsigned yy=(p[1]<<4)|(p[2]&15),cc=(p[0]<<4)|(p[2]>>4);
            unsigned k=x&1?2:1;
            for(unsigned j=0;j<3;j++)if(!isfinite(f[4*x+j])||f[4*x+j]<0||f[4*x+j]>1){mismatch=true;break;}
            if(mismatch)break;
            unsigned ey=(unsigned)floorf(4095.f*f[4*x]+.5f);
            unsigned ec=(unsigned)floorf(2047.5f*(f[4*x+k]+f[4*(x^1)+k])+.5f);
            bool covered=i<c.count*3072u;
            if(p[3]!=255||yy!=ey||(cc^ec)>(unsigned)covered){mismatch=true;break;}
            if(covered){unsigned q=i%1024;unsigned v=bytes[(i/3072)*128+q/8];
                if(parity(yy,cc)!=((v>>(7-q%8))&1)){mismatch=true;break;}bitcounts++;}
            uint8_t unpatched[]={ey,ey>>8,ec,ec>>8};image=fnv(image,unpatched,4);
        }
    }
    FAIL(mismatch);
    /* A separate CRC-verified synthetic L1 change exercises per-picture packet
     * regeneration. This is NOT new source RPU or authored metadata. */
    if(first){
        AVDOVIMetadata *modified=av_memdup(md,m->size);FAIL(!modified);
        bool changed=false;
        for(unsigned i=0;i<modified->num_ext_blocks;i++){AVDOVIDmData *x=av_dovi_get_ext(modified,i);
            if(x->level==1 && x->l1.max_pq>x->l1.min_pq){
                unsigned avg=x->l1.avg_pq;
                x->l1.avg_pq=avg<x->l1.max_pq?avg+1:avg-1;changed=true;break;}}
        struct dvbridge_candidate *next=changed?dvbridge_prepare_master_source_output(o->bridge,modified,m->size,t,g,true,true):NULL;
        av_free(modified);FAIL(!next);
        unsigned n=0;const uint32_t *nextp=dvbridge_packets(next,&n);
        bool different=n!=c.count||memcmp(packets,nextp,n*128*sizeof(uint32_t));
        bool crc=true;for(unsigned j=0;j<n;j++){uint8_t q[128];for(unsigned k=0;k<128;k++)q[k]=nextp[j*128+k];
                    crc=crc&&!dvbridge_dv_crc(q,128);}
        dvbridge_candidate_destroy(next);FAIL(!different||!crc);
    }
    out->bl=frame_hash(bl);out->el=frame_hash(el);out->rpu=fnv(seed,raw->data,raw->size);
    out->packet=fnv(seed,bytes,c.count*128);out->image=image;out->count=c.count;out->pts=pts;
    FAIL(!out->bl||!out->el);
    FAIL(!dvbridge_commit(o->bridge,cand)); // private offscreen transaction only
    o->pixels+=(uint64_t)w*h;o->bits+=bitcounts;
    printf("PTS=%" PRId64 " BL=%016" PRIx64 " EL=%016" PRIx64 " RPU=%016" PRIx64 " DM=%016" PRIx64
           " source=%016" PRIx64 " count=%u pixel/DM-exact\n",pts,out->bl,out->el,out->rpu,out->packet,out->image,out->count);
    ok=true;
done:
    if(!ok && o->end_run)o->end_run(o,false,false); // freeze before per-frame GPU cleanup
    if(a.pData)ID3D11DeviceContext_Unmap(o->ctx,(ID3D11Resource*)read,0);
    if(b.pData)ID3D11DeviceContext_Unmap(o->ctx,(ID3D11Resource*)rawread,0);
    dvbridge_candidate_destroy(cand);
    if(dest)pl_tex_destroy(o->dx->gpu,&dest);
    if(bmap)pl_unmap_avframe(o->dx->gpu,&bi);
    if(emap)pl_unmap_avframe(o->dx->gpu,&ei);
    for(int i=0;i<4;i++){pl_tex_destroy(o->dx->gpu,&bt[i]);pl_tex_destroy(o->dx->gpu,&et[i]);}
    RELEASE(ID3D11Buffer,buf);RELEASE(ID3D11ShaderResourceView,srv);RELEASE(ID3D11UnorderedAccessView,uav);
    RELEASE(ID3D11Texture2D,read);RELEASE(ID3D11Texture2D,rawread);RELEASE(ID3D11Texture2D,pack);RELEASE(ID3D11Texture2D,src);
    return ok;
}
static bool run(struct output *o,const char *path,unsigned epochs,unsigned frames,struct snap *snaps) {
    AVFormatContext *f=NULL;AVPacket *p=NULL;AVFrame *b=NULL,*e=NULL;
    struct decoder bl={0},el={0};bool ok=false;int stream;
    FAIL(avformat_open_input(&f,path,NULL,NULL)<0||avformat_find_stream_info(f,NULL)<0);
    stream=av_find_best_stream(f,AVMEDIA_TYPE_VIDEO,-1,-1,NULL,0);FAIL(stream<0);
    AVStream *s=f->streams[stream];
    FAIL(!d_init(&bl,s,"bl_rpu")||!d_init(&el,s,"el"));
    FAIL(!(p=av_packet_alloc()));
    for(unsigned ep=0;ep<epochs;ep++) {
        FAIL(o->poll&&!o->poll(o));
        FAIL(o->epoch==UINT64_MAX);o->epoch++;o->picture=0;
        dvbridge_reset(o->bridge);pl_renderer_flush_cache(o->renderer);
        if(ep){FAIL(av_seek_frame(f,stream,0,AVSEEK_FLAG_BACKWARD)<0);clear(&bl);clear(&el);}
        int64_t ledger[128];unsigned used=0,doneframes=0;
        for(unsigned i=0;i<128 && doneframes<frames;i++){
            FAIL(o->poll&&!o->poll(o));
            int rd=av_read_frame(f,p);
            FAIL(rd<0&&rd!=AVERROR_EOF);
            if(rd>=0 && p->stream_index!=stream){av_packet_unref(p);continue;}
            if(rd>=0){FAIL(p->pts==AV_NOPTS_VALUE||used>=128);
                for(unsigned j=0;j<used;j++)FAIL(ledger[j]==p->pts);
                ledger[used++]=p->pts;}
            FAIL(!feed(&bl,rd>=0?p:NULL)||!feed(&el,rd>=0?p:NULL));av_packet_unref(p);
            while(bl.n&&el.n&&doneframes<frames){
                b=pop(&bl);e=pop(&el);int64_t pts=b->best_effort_timestamp;
                bool belongs=false;for(unsigned j=0;j<used;j++)belongs|=ledger[j]==pts;
                FAIL(!belongs||pts!=e->best_effort_timestamp||(doneframes&&pts<=snaps[doneframes-1].pts));
                struct snap v={0};
                o->picture=doneframes+1;
                FAIL(!render_pair(o,b,e,s->time_base,&v,!doneframes));
                av_frame_free(&b);av_frame_free(&e);
                if(ep){const struct snap *a=&snaps[doneframes];FAIL(v.pts!=a->pts||v.bl!=a->bl||v.el!=a->el||v.rpu!=a->rpu||v.packet!=a->packet||v.image!=a->image||v.count!=a->count);}
                else snaps[doneframes]=v;
                doneframes++;
            }
            if(rd<0)break;
        }
        FAIL(doneframes!=frames);
        printf("epoch %u: %u dual-decoder pairs (%s)\n",ep+1,doneframes,ep?"after seek":"initial");
    }
    ok=true;
done:if(o->end_run)ok=o->end_run(o,ok,true); // disarmed before decoder destruction on EOF/error
    av_frame_free(&b);av_frame_free(&e);av_packet_free(&p);dispose(&bl);dispose(&el);avformat_close_input(&f);return ok;
}
int main(int argc,char **argv){
    struct output o={0};pl_log log=NULL;ID3DBlob *bin=NULL,*err=NULL;FILE *shader=NULL;char *source=NULL;
    struct snap a[2]={0},b[1]={0};int rc=1;
#ifdef TVLED_V8_FEL_ORACLE
    if(argc==5){
        if(!strcmp(argv[4],"--synthetic-top-left"))      v8_test_top=true;
        else if(!strcmp(argv[4],"--fault-chroma-swap")) v8_test_swap=true;
        else if(!strcmp(argv[4],"--fault-chroma-phase"))v8_test_wrong_phase=true;
        else if(!strcmp(argv[4],"--hardware-copy"))v8_hw_copy=true;
        else return 2;
        argc--;
    }
#endif
    if(argc!=4){fprintf(stderr,"usage: fel.exe shader.hlsl synthetic-main.mp4 same-BL-other-EL.mp4\n");return 2;}
    FAIL(!(shader=fopen(argv[1],"rb")));FAIL(fseek(shader,0,SEEK_END));long n=ftell(shader);
    FAIL(n<=0||n>65536||fseek(shader,0,SEEK_SET)||!(source=malloc(n))||fread(source,1,n,shader)!=(size_t)n);
    HRESULT c=D3DCompile(source,n,argv[1],NULL,NULL,"pack_reconstructed","cs_5_0",D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&bin,&err);
    if(err)fwrite(ID3D10Blob_GetBufferPointer(err),1,ID3D10Blob_GetBufferSize(err),stderr);
    FAIL(FAILED(c));
    bool software=getenv("TVLED_LAB_WARP")!=NULL;
    log=pl_log_create(PL_API_VER,pl_log_params(.log_cb=pl_log_simple,.log_priv=stderr,.log_level=PL_LOG_INFO));
    o.dx=pl_d3d11_create(log,pl_d3d11_params(.allow_software=software,.force_software=software));FAIL(!o.dx||o.dx->software!=software);
    ID3D11Device_GetImmediateContext(o.dx->device,&o.ctx);
    HR(ID3D11Device_CreateComputeShader(o.dx->device,ID3D10Blob_GetBufferPointer(bin),ID3D10Blob_GetBufferSize(bin),NULL,&o.shader));
    o.renderer=pl_renderer_create(log,o.dx->gpu);o.bridge=dvbridge_create();FAIL(!o.renderer||!o.bridge);
    FAIL(!run(&o,argv[2],2,2,a)||!run(&o,argv[3],1,1,b));
    FAIL(a[0].pts!=b[0].pts||a[0].bl!=b[0].bl||a[0].rpu!=b[0].rpu||a[0].packet!=b[0].packet||
         a[0].el==b[0].el||a[0].image==b[0].image);
    printf("PASS: 5 UHD FEL frames, actual same-PTS/BL/RPU with different EL yields different source codes; %" PRIu64 " pixels, %" PRIu64 " metadata copies; offline, no display\n",o.pixels,o.bits);
    rc=0;
done:if(shader)fclose(shader);free(source);RELEASE(ID3D10Blob,bin);RELEASE(ID3D10Blob,err);
    dvbridge_destroy(o.bridge);pl_renderer_destroy(&o.renderer);RELEASE(ID3D11ComputeShader,o.shader);
    RELEASE(ID3D11DeviceContext,o.ctx);pl_d3d11_destroy(&o.dx);pl_log_destroy(&log);return rc;
}
