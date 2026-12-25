/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline synthetic-fixture P8.1 source-domain sequence. NO presentation.
 * Decode and use the SAME AVFrame, RPU, original PTS, and source-domain map for
 * its reconstructed picture and output metadata. Using D3D11 WARP for both
 * source reconstruction and the subsequent packing test needs no GPU access.
 * Output contains reconstructed synthetic fixture pixels; never use on movies.
 */
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libplacebo/d3d11.h>
#include <libplacebo/utils/libav.h>
#include "cb1_master_reference.h"
#include "dvbridge_core.h"
#include "dvbridge_metadata.h"
#include <stdint.h>
#include <stdio.h>
#define FAILIF(x) do{if(x){fprintf(stderr,"failed line %d: %s\n",__LINE__,#x);goto end;}}while(0)
struct Run { pl_d3d11 dx; pl_renderer renderer; struct dvbridge_context *cb;
             uint32_t epoch,index; int64_t last; FILE *out; };
static bool word(FILE *f,uint32_t v){uint8_t a[]={v,v>>8,v>>16,v>>24};return fwrite(a,1,4,f)==4;}
static bool process(struct Run *r,AVFrame *av,AVRational tb)
{
    const int w=av->width,h=av->height;
    const int64_t pts=av->best_effort_timestamp;
    AVFrameSideData *sd=av_frame_get_side_data(av,AV_FRAME_DATA_DOVI_METADATA);
    AVFrameSideData *raw=av_frame_get_side_data(av,AV_FRAME_DATA_DOVI_RPU_BUFFER);
    pl_tex uploaded[4]={0},dst=NULL;struct pl_frame image={0};bool mapped=false,ok=false;
    struct dvbridge_candidate *cand=NULL;float *px=NULL;uint16_t *yc=NULL;
    FAILIF(!sd||!raw||raw->size<=0||pts==AV_NOPTS_VALUE||(r->index && pts<=r->last));
    FAILIF(w<2 || h<1 || (w&1) || (size_t)w*h>1920*1080);
    const AVDOVIMetadata *m=(const void*)sd->data;
    FAILIF(!dvbridge_dv_bounds(m,sd->size)||!av_dovi_get_header(m)->disable_residual_flag);
    FAILIF(!cb1_master_reference_transport(m,sd->size));
    const double t=pts*av_q2d(tb);
    struct dvbridge_geometry geo={.source_width=w,.source_height=h,.width=w,.height=h,
                                   .target_width=w,.target_height=h};
    cand=dvbridge_prepare_source_output(r->cb,m,sd->size,t,geo,false,!r->index);
    FAILIF(!cand);
    unsigned count=0;const uint32_t *packets=dvbridge_packets(cand,&count);
    FAILIF(!packets||count<1||count>5||w*h<3072u*count);
    uint8_t bytes[640];for(unsigned j=0;j<count*128;j++){
        FAILIF(packets[j]>255);bytes[j]=packets[j];}
    for(unsigned j=0;j<count;j++)FAILIF(dvbridge_dv_crc(bytes+128*j,128));
    FAILIF(!pl_map_avframe_ex(r->dx->gpu,&image,pl_avframe_params(.frame=av,.tex=uploaded)));
    mapped=true;
    pl_fmt fmt=pl_find_named_fmt(r->dx->gpu,"rgba32f");FAILIF(!fmt);
    dst=pl_tex_create(r->dx->gpu,pl_tex_params(.w=w,.h=h,.format=fmt,.renderable=true,.host_readable=true));
    FAILIF(!dst);
    enum cb1_master_status st=cb1_master_reconstruct(r->renderer,&image,m,sd->size,t,t,dst,NULL,NULL,NULL);
    if(st!=CB1_MASTER_READY)fprintf(stderr,"CB1 reconstructor status=%d\n",st);
    FAILIF(st!=CB1_MASTER_READY);
    struct pl_render_errors er=pl_renderer_get_errors(r->renderer);
    FAILIF(er.errors||er.num_disabled_hooks||pl_gpu_is_failed(r->dx->gpu));
    px=malloc((size_t)w*h*4*sizeof(float));yc=malloc((size_t)w*h*2*sizeof(*yc));FAILIF(!px||!yc);
    FAILIF(!pl_tex_download(r->dx->gpu,pl_tex_transfer_params(.tex=dst,.ptr=px)));
    /* Same transport quantization as CB1 cb1_transport_glsl.h: each picture
     * stays in source opponent coordinates; never use mapped display RGB. */
    for (unsigned i=0;i<(unsigned)w*h;i++){
        for(unsigned c=0;c<3;c++)FAILIF(!isfinite(px[4*i+c])||px[4*i+c]<0||px[4*i+c]>1);
        yc[2*i]=(uint16_t)floorf(4095*px[4*i]+.5f);
        unsigned c=(i&1)?2:1;
        yc[2*i+1]=(uint16_t)floorf(2047.5f*(px[4*i+c]+px[4*(i^1)+c])+.5f);
    }
    FILE *o=r->out;
    bool wr=word(o,0x31565559) && word(o,r->epoch)&&word(o,r->index)&&word(o,(uint32_t)pts)&&
            word(o,(uint64_t)pts>>32)&&word(o,tb.num)&&word(o,tb.den)&&word(o,w)&&word(o,h)&&word(o,count)&&
            fwrite(bytes,128,count,o)==count && fwrite(yc,4,(size_t)w*h,o)==(size_t)w*h;
    FAILIF(!wr);
    /* Commit to the private QA fixture sequence only, after the full record
     * is written. This context is never shared with a player or real sink. */
    FAILIF(!dvbridge_commit(r->cb,cand));r->last=pts;r->index++;ok=true;
end:
    dvbridge_candidate_destroy(cand);free(px);free(yc);
    if(dst)pl_tex_destroy(r->dx->gpu,&dst);
    if(mapped)pl_unmap_avframe(r->dx->gpu,&image);
    for(int i=0;i<4;i++)pl_tex_destroy(r->dx->gpu,&uploaded[i]);
    return ok;
}
int main(int argc,char **argv){
    if(argc!=3){fprintf(stderr,"usage: sequence synthetic_p81.mp4 new_sequence_file\n");return 2;}
    struct Run r={0};AVFormatContext *fmt=NULL;AVCodecContext *dec=NULL;AVFrame *f=NULL;AVPacket *p=NULL;
    int ret=1,idx;const AVCodec *codec=NULL;
    FAILIF(avformat_open_input(&fmt,argv[1],NULL,NULL)<0||avformat_find_stream_info(fmt,NULL)<0);
    idx=av_find_best_stream(fmt,AVMEDIA_TYPE_VIDEO,-1,-1,&codec,0);
    FAILIF(idx<0 || !codec || !(dec=avcodec_alloc_context3(codec)));
    FAILIF(avcodec_parameters_to_context(dec,fmt->streams[idx]->codecpar)<0);
    dec->thread_count=1;dec->pkt_timebase=fmt->streams[idx]->time_base;
    FAILIF(avcodec_open2(dec,codec,NULL)<0||!(p=av_packet_alloc())||!(f=av_frame_alloc()));
    r.dx=pl_d3d11_create(NULL,pl_d3d11_params(.force_software=true,.allow_software=true));
    FAILIF(!r.dx||!r.dx->software);
    r.renderer=pl_renderer_create(NULL,r.dx->gpu);r.cb=dvbridge_create();FAILIF(!r.renderer||!r.cb);
    r.out=fopen(argv[2],"wbx");FAILIF(!r.out);
    for(r.epoch=1;r.epoch<=2;r.epoch++){
        if(r.epoch==2){FAILIF(av_seek_frame(fmt,idx,0,AVSEEK_FLAG_BACKWARD)<0);
            avcodec_flush_buffers(dec);pl_renderer_flush_cache(r.renderer);dvbridge_reset(r.cb);}
        r.index=0;r.last=AV_NOPTS_VALUE;
        for(unsigned n=0;n<4096 && r.index<3;n++){
            int rd=av_read_frame(fmt,p);FAILIF(rd<0&&rd!=AVERROR_EOF);
            if(rd>=0 && p->stream_index!=idx){av_packet_unref(p);continue;}
            int sent=avcodec_send_packet(dec,rd==AVERROR_EOF?NULL:p);av_packet_unref(p);
            FAILIF(sent<0&&sent!=AVERROR_EOF);
            int got=0;
            while(r.index<3 && (got=avcodec_receive_frame(dec,f))>=0){
                FAILIF(!process(&r,f,fmt->streams[idx]->time_base));av_frame_unref(f);}
            FAILIF(r.index<3&&got!=AVERROR(EAGAIN)&&got!=AVERROR_EOF);
            if(rd==AVERROR_EOF)break;
        }
        FAILIF(r.index!=3);
    }
    printf("PASS 2 epochs x 3 actual decoded PTS; CB1 reconstructed source planes + CRC metadata in same records (software D3D11, never presented)\n");
    ret=0;
end:
    if(r.out){if(fclose(r.out))ret=1; if(ret)remove(argv[2]);}
    dvbridge_destroy(r.cb);pl_renderer_destroy(&r.renderer);pl_d3d11_destroy(&r.dx);
    av_frame_free(&f);av_packet_free(&p);avcodec_free_context(&dec);avformat_close_input(&fmt);return ret;
}
