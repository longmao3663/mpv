/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offline Windows fixture adapter: decode one single-stream DV picture, then
 * serialize real parsed metadata using the pinned CB1 packet writer.
 * Does not render pixels, claim enhancement-layer processing, or present HDMI.
 * Build with the matching CB1-patched libavutil ABI (not stock FFmpeg headers).
 */
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include "dvbridge_metadata.h"

static int capture(AVFrame *f, AVRational time_base, const char *out)
{
    AVFrameSideData *sd=av_frame_get_side_data(f,AV_FRAME_DATA_DOVI_METADATA);
    if (!sd || f->best_effort_timestamp == AV_NOPTS_VALUE) return 0;
    const AVDOVIMetadata *m=(const AVDOVIMetadata *)sd->data;
    if (!dvbridge_dv_bounds(m,sd->size) || !av_dovi_get_header(m)->disable_residual_flag)
        return 0; /* this tool cannot prove paired FEL; never derive it from RPU alone */
    struct dvbridge_dv state={0};
    unsigned margins[4]={0};
    if (!dvbridge_dv_geometry(&state,f->width,f->height,0,0,f->width,f->height) ||
        !dvbridge_dv_metadata(&state,m,f->best_effort_timestamp*av_q2d(time_base),margins) ||
        !state.count || state.count>5) return 0;
    uint8_t bytes[640];
    for (unsigned i=0;i<state.count*128;i++) {
        if(state.packets[i]>255) return -1;
        bytes[i]=(uint8_t)state.packets[i];
    }
    for(unsigned i=0;i<state.count;i++) if(dvbridge_dv_crc(bytes+128*i,128)) return -1;
    FILE *o=fopen(out,"wbx"); /* never overwrite an existing artifact */
    if(!o) {perror("open new packet capture");return -1;}
    int complete=fwrite(bytes,128,state.count,o)==state.count;
    if(fclose(o)||!complete) return -1;
    printf("CB1 valid packet train: pts=%lld time_base=%d/%d source=%dx%d packets=%u metadata_size=%zu; no display\n",
        (long long)f->best_effort_timestamp,time_base.num,time_base.den,
        f->width,f->height,state.count,sd->size);
    return 1;
}
int main(int argc,char **argv)
{
    if(argc!=3){fprintf(stderr,"usage: tvled-packets synthetic_p81.mp4 new_file.bin\n");return 2;}
    AVFormatContext *fmt=NULL; AVCodecContext *dec=NULL;AVFrame *f=NULL;AVPacket *p=NULL;
    const AVCodec *codec=NULL;int idx,ret=-1,found=0;
    if(avformat_open_input(&fmt,argv[1],NULL,NULL)<0 || avformat_find_stream_info(fmt,NULL)<0)goto end;
    idx=av_find_best_stream(fmt,AVMEDIA_TYPE_VIDEO,-1,-1,&codec,0);
    if(idx<0 || !codec || !(dec=avcodec_alloc_context3(codec)))goto end;
    if(avcodec_parameters_to_context(dec,fmt->streams[idx]->codecpar)<0)goto end;
    dec->thread_count=2;
    if(avcodec_open2(dec,codec,NULL)<0 || !(p=av_packet_alloc()) || !(f=av_frame_alloc())) goto end;
    for(unsigned n=0;n<4096 && !found;n++){
        int status=av_read_frame(fmt,p);
        if(status<0 && status!=AVERROR_EOF)goto end;
        if(status>=0 && p->stream_index!=idx){av_packet_unref(p);continue;}
        ret=avcodec_send_packet(dec,status==AVERROR_EOF?NULL:p);
        av_packet_unref(p);
        if(ret<0 && ret!=AVERROR_EOF)goto end;
        while ((ret=avcodec_receive_frame(dec,f))>=0){
            found=capture(f,fmt->streams[idx]->time_base,argv[2]);av_frame_unref(f);
            if(found)break;
        }
        if(status==AVERROR_EOF)break;
        if(!found && ret!=AVERROR(EAGAIN) && ret!=AVERROR_EOF)goto end;
    }
end:
    av_packet_free(&p);av_frame_free(&f);avcodec_free_context(&dec);avformat_close_input(&fmt);
    if(found!=1)fprintf(stderr,"no admissible packet train (rc=%d, found=%d)\n",ret,found);
    return found==1?0:1;
}
