// SPDX-License-Identifier: GPL-2.0-or-later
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
