// SPDX-License-Identifier: GPL-2.0-or-later
static bool local_film_path(const char *p){
    if(!p||strlen(p)<4||!isalpha((unsigned char)p[0])||p[1]!=':'||(p[2]!='\\'&&p[2]!='/'))return false;
    return !strchr(p+2,':')&&!strchr(p,'\r')&&!strchr(p,'\n');
}
struct film_input { int bl,el; bool split; unsigned profile; };
static const AVDOVIDecoderConfigurationRecord *film_config(const AVCodecParameters *c){
    const AVPacketSideData *sd=av_packet_side_data_get(c->coded_side_data,c->nb_coded_side_data,AV_PKT_DATA_DOVI_CONF);
    return sd&&sd->size>=sizeof(AVDOVIDecoderConfigurationRecord)?(void*)sd->data:NULL;
}
static bool film_video(const AVStream *s){
    return s&&s->codecpar->codec_type==AVMEDIA_TYPE_VIDEO&&!(s->disposition&AV_DISPOSITION_ATTACHED_PIC);
}
static bool film_rate(AVFormatContext *f,AVStream *s,AVRational *fps){
    *fps=av_guess_frame_rate(f,s,NULL);
    double rate=av_q2d(*fps);
    return s->time_base.num>0&&s->time_base.den>0&&rate>=23.95&&rate<=24.01;
}
static bool film_open(AVFormatContext **f,const char *path,struct film_io_limit *limit,struct film_input *in){
    AVDictionary *options=NULL;
    *in=(struct film_input){.bl=-1,.el=-1};
    if(!local_film_path(path)||!(*f=avformat_alloc_context()))return false;
    (*f)->interrupt_callback=(AVIOInterruptCB){film_interrupt,limit};
    (*f)->probesize=32*1024*1024;(*f)->max_analyze_duration=3000000;
    av_dict_set(&options,"protocol_whitelist","file",0);
    av_dict_set(&options,"format_whitelist","mov,matroska,mpegts",0);
    int rd=avformat_open_input(f,path,NULL,&options);av_dict_free(&options);
    if(rd<0||avformat_find_stream_info(*f,NULL)<0)return false;
    unsigned tracks=0;
    for(unsigned i=0;i<(*f)->nb_streams;i++)if(film_video((*f)->streams[i])){++tracks;in->bl=(int)i;}
    if(tracks==2){
        unsigned groups=0;
        for(unsigned i=0;i<(*f)->nb_stream_groups;i++){
            const AVStreamGroup *g=(*f)->stream_groups[i];
            if(g->type!=AV_STREAM_GROUP_PARAMS_DOLBY_VISION)continue;
            ++groups;
            if(g->nb_entries!=2||!g->params.layered_video||g->params.layered_video->el_index>1||!g->entries||
               !g->entries[0]||!g->entries[1]||g->entries[0]->type!=AV_STREAM_GROUP_ENTRY_STREAM||
               g->entries[1]->type!=AV_STREAM_GROUP_ENTRY_STREAM)return false;
            unsigned e=g->params.layered_video->el_index;
            AVStream *bs=g->entries[1-e]->stream,*es=g->entries[e]->stream;
            if(!film_video(bs)||!film_video(es)||bs==es||bs->index<0||es->index<0||
               (unsigned)bs->index>=(*f)->nb_streams||(unsigned)es->index>=(*f)->nb_streams||
               (*f)->streams[bs->index]!=bs||(*f)->streams[es->index]!=es)return false;
            in->bl=bs->index;in->el=es->index;
        }
        if(groups!=1||in->el<0)return false;
        in->split=true;
    }else if(tracks!=1||in->bl<0)return false;
    AVStream *s=(*f)->streams[in->bl];const AVCodecParameters *c=s->codecpar;
    const AVDOVIDecoderConfigurationRecord *dv=film_config(c);
    AVRational fp={0},efp={0};
    bool eligible=c->codec_id==AV_CODEC_ID_HEVC&&c->width==3840&&c->height==2160&&film_rate(*f,s,&fp);
    in->profile=dv?dv->dv_profile:0;
    if(in->split){
        AVStream *es=(*f)->streams[in->el];const AVCodecParameters *ec=es->codecpar;
        const AVDOVIDecoderConfigurationRecord *edv=film_config(ec);
        if(!in->profile&&edv)in->profile=edv->dv_profile;
        // No profile is invented for an undeclared optical source. Reject
        // contradictory declaration, non-HEVC, differing frame/time bases.
        eligible=eligible&&ec->codec_id==AV_CODEC_ID_HEVC&&film_rate(*f,es,&efp)&&
            av_cmp_q(fp,efp)==0&&av_cmp_q(s->time_base,es->time_base)==0&&
            ((ec->width==1920&&ec->height==1080)||(ec->width==3840&&ec->height==2160))&&
            (!dv||dv->dv_profile==7)&&(!edv||edv->dv_profile==7)&&
            (s->start_time==AV_NOPTS_VALUE||es->start_time==AV_NOPTS_VALUE||s->start_time==es->start_time);
        fprintf(stderr,"v7.6 split qualification group=%d BL=%dx%d EL=%dx%d declared_profile=%u fps=%d/%d tb=%d/%d eligible=%d (group only, not FEL proof)\n",
                in->split,c->width,c->height,ec->width,ec->height,in->profile,fp.num,fp.den,s->time_base.num,s->time_base.den,eligible);
    }else{
        eligible=eligible&&dv&&dv->dv_profile==7&&dv->bl_present_flag&&dv->el_present_flag&&dv->rpu_present_flag;
        fprintf(stderr,"v7.6 single qualification hevc=%d dims=%dx%d profile=%u BL=%u EL=%u RPU=%u fps=%d/%d qualified=%d (metadata only)\n",
                c->codec_id==AV_CODEC_ID_HEVC,c->width,c->height,in->profile,dv?dv->bl_present_flag:0,dv?dv->el_present_flag:0,dv?dv->rpu_present_flag:0,fp.num,fp.den,eligible);
    }
    return eligible;
}
static bool film_copy_meta(AVFrame *bl,const AVFrameSideData *src){
    if(!src||!src->size)return false;
    AVFrameSideData *d=av_frame_new_side_data(bl,src->type,src->size);
    if(!d)return false;
    memcpy(d->data,src->data,src->size);
    return true;
}
// For independently decoded M2TS pairs, RPU may reside on EL. Only copy exact
// side data from this frame; no previous-frame metadata, no synthesized RPU.
static bool film_pair_proof(AVFrame *b,AVFrame *e,bool split,bool first){
    if(!b||!e)return false;
    const AVFrameSideData *bm=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
    const AVFrameSideData *br=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_RPU_BUFFER);
    const AVFrameSideData *em=av_frame_get_side_data(e,AV_FRAME_DATA_DOVI_METADATA);
    const AVFrameSideData *er=av_frame_get_side_data(e,AV_FRAME_DATA_DOVI_RPU_BUFFER);
    if(b->best_effort_timestamp==AV_NOPTS_VALUE||b->best_effort_timestamp!=e->best_effort_timestamp||
       b->width!=3840||b->height!=2160||b->format!=e->format||
       (b->format!=AV_PIX_FMT_YUV420P10LE&&b->format!=AV_PIX_FMT_D3D11))
        return false;
    if(split){
        // Reject incomplete or conflicting metadata instead of guessing layer
        // ownership. If both declare RPU, the raw same-picture units must agree.
        if((bm!=NULL)!=(br!=NULL)||(em!=NULL)!=(er!=NULL))return false;
        if(br&&er&&(br->size!=er->size||memcmp(br->data,er->data,br->size)))return false;
        if(!bm){
            if(!em||!er||!film_copy_meta(b,em)||!film_copy_meta(b,er))return false;
            bm=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
            br=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_RPU_BUFFER);
            if(first)fprintf(stderr,"v7.6 split: same-PTS original EL RPU and parsed metadata copied exactly to BL\n");
        }
    }
    const AVDOVIMetadata *m=bm?(void*)bm->data:NULL;
    if(!br||!br->size||!m||!dvbridge_dv_bounds(m,bm->size))return false;
    if(av_dovi_get_header(m)->disable_residual_flag||dvbridge_dv_is_mel(m))return false;
    int scale=av_dovi_get_header(m)->el_spatial_resampling_filter_flag?2:1;
    if(e->width*scale!=b->width||e->height*scale!=b->height)return false;
#ifdef TVLED_V9_KODI
    // Kodi Preparer validates the mapping and transport in this consumer.
    return scale==2;
#else
    if(!cb1_master_reference_transport(m,bm->size))return false;
    struct pl_cb1_dovi_reference ref;
    return cb1_master_reference_map(&ref,m,bm->size,true)==CB1_MASTER_READY&&ref.residual;
#endif
}
enum {FILM_LEDGER=256};
struct film_ledger { int64_t v[FILM_LEDGER]; unsigned n; };
static bool film_record(struct film_ledger *q,int64_t pts,int64_t last){
    if(pts==AV_NOPTS_VALUE||q->n>=FILM_LEDGER||(last!=AV_NOPTS_VALUE&&pts<=last))return false;
    for(unsigned i=0;i<q->n;i++)if(q->v[i]==pts)return false;
    q->v[q->n++]=pts;return true;
}
static bool film_consume(struct film_ledger *q,int64_t pts){
    for(unsigned i=0;i<q->n;i++)if(q->v[i]==pts){q->v[i]=q->v[--q->n];return true;}
    return false;
}
