/* SPDX-License-Identifier: GPL-2.0-or-later
 * V8 film decoder transport. No display APIs. Like mpv's hwdec_d3d11va
 * mapper, use exact-size SRVs or copy a visible rectangle on the same GPU.
 * Caller retains the two AVFrames through synchronous CB1 reconstruction.
 */
static const char *v8_decode_name(enum v8_decode s)
{
    return s==V8_NATIVE?"d3d11va":s==V8_COPY?"d3d11va-copy":"software";
}
static bool v8_parse_decode(const char *s,enum v8_decode *out)
{
    for(enum v8_decode i=V8_SOFT;i<=V8_COPY;i++)
        if(!strcmp(s,v8_decode_name(i))){*out=i;return true;}
    return false;
}
static enum AVPixelFormat v8_decode_format(AVCodecContext *ctx,const enum AVPixelFormat *list)
{
    (void)ctx;
    for(;*list!=AV_PIX_FMT_NONE;list++)if(*list==AV_PIX_FMT_D3D11)return *list;
    return AV_PIX_FMT_NONE; // strict request: no software masquerading as hardware
}
static AVBufferRef *v8_device(ID3D11Device *device)
{
    AVBufferRef *r=av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if(!r)return NULL;
    AVHWDeviceContext *hw=(void*)r->data;
    AVD3D11VADeviceContext *dx=hw->hwctx;
    ID3D11Device_AddRef(device); dx->device=device; // FFmpeg owns this reference
    if(av_hwdevice_ctx_init(r)<0)av_buffer_unref(&r);
    return r;
}
static bool v8_surface(const AVFrame *f,ID3D11Device *expected,D3D11_TEXTURE2D_DESC *desc)
{
    if(!f||f->format!=AV_PIX_FMT_D3D11||!f->hw_frames_ctx||!f->buf[0]||!f->data[0])return false;
    const AVHWFramesContext *h=(void*)f->hw_frames_ctx->data;
    if(!h||!h->device_ctx||h->device_ctx->type!=AV_HWDEVICE_TYPE_D3D11VA||
       h->format!=AV_PIX_FMT_D3D11||h->sw_format!=AV_PIX_FMT_P010LE||
       f->width<=0||f->height<=0||((f->width|f->height)&1))return false;
    ID3D11Texture2D *t=(void*)f->data[0];ID3D11Device *actual=NULL;
    ID3D11Texture2D_GetDevice(t,&actual);bool same=actual&&actual==expected;
    RELEASE(ID3D11Device,actual);ID3D11Texture2D_GetDesc(t,desc);
    return same&&desc->Format==DXGI_FORMAT_P010&&desc->MipLevels==1&&desc->SampleDesc.Count==1&&
        (uintptr_t)f->data[1]<desc->ArraySize&&desc->Width>=(UINT)f->width&&desc->Height>=(UINT)f->height;
}
static bool v8_wrap(pl_gpu gpu,ID3D11Texture2D *t,UINT slice,int w,int h,pl_tex tex[4])
{
    tex[0]=pl_d3d11_wrap(gpu,pl_d3d11_wrap_params(.tex=(ID3D11Resource*)t,.array_slice=slice,
                 .fmt=DXGI_FORMAT_R16_UNORM,.w=w,.h=h));
    if(tex[0])tex[1]=pl_d3d11_wrap(gpu,pl_d3d11_wrap_params(.tex=(ID3D11Resource*)t,.array_slice=slice,
                 .fmt=DXGI_FORMAT_R16G16_UNORM,.w=w/2,.h=h/2));
    if(tex[0]&&tex[1]&&tex[0]->params.sampleable&&tex[1]->params.sampleable)return true;
    pl_tex_destroy(gpu,&tex[1]);pl_tex_destroy(gpu,&tex[0]);return false;
}
static bool v8_map_layer(struct output *o,unsigned layer,AVFrame *f,struct pl_frame *out,
                         pl_tex tex[4],bool *unmap)
{
    if(layer>1)return false;
    pl_gpu gpu=o->dx->gpu;
    if(o->decode==V8_SOFT){
        if(f->format!=AV_PIX_FMT_YUV420P10LE)return false;
        *unmap=pl_map_avframe_ex(gpu,out,pl_avframe_params(.frame=f,.tex=tex,.map_dovi=!layer));
        if(*unmap)o->uploads[layer]++;
        return *unmap;
    }
    D3D11_TEXTURE2D_DESC d;
    if(!v8_surface(f,o->dx->device,&d))return false;
    ID3D11Texture2D *src=(void*)f->data[0];UINT slice=(UINT)(uintptr_t)f->data[1];
    if(o->decode==V8_COPY){
        AVFrame *s=av_frame_alloc();
        bool ok=s&&av_hwframe_transfer_data(s,f,0)>=0;
        if(ok)o->downloads[layer]++;
        ok=ok&&s->width==f->width&&s->height==f->height&&s->format==AV_PIX_FMT_P010LE&&
           av_frame_copy_props(s,f)>=0&&pl_map_avframe_ex(gpu,out,pl_avframe_params(.frame=s,.tex=tex,.map_dovi=!layer));
        if(ok){*unmap=true;o->uploads[layer]++;}
        av_frame_free(&s);return ok;
    }
    if(o->decode!=V8_NATIVE)return false;
    int w=f->width,h=f->height;
    bool direct=d.Width==(UINT)w&&d.Height==(UINT)h&&(d.BindFlags&D3D11_BIND_SHADER_RESOURCE)&&
                v8_wrap(gpu,src,slice,w,h,tex);
    if(!direct){
        ID3D11Texture2D **scratch=&o->stage[layer];D3D11_TEXTURE2D_DESC existing;
        if(*scratch){
            ID3D11Texture2D_GetDesc(*scratch,&existing);
            if(existing.Width!=(UINT)w||existing.Height!=(UINT)h)RELEASE(ID3D11Texture2D,*scratch);
        }
        if(!*scratch){
            const D3D11_TEXTURE2D_DESC visible={.Width=w,.Height=h,.MipLevels=1,.ArraySize=1,.Format=DXGI_FORMAT_P010,
                             .SampleDesc={1,0},.Usage=D3D11_USAGE_DEFAULT,.BindFlags=D3D11_BIND_SHADER_RESOURCE};
            if(FAILED(ID3D11Device_CreateTexture2D(o->dx->device,&visible,NULL,scratch)))return false;
        }
        D3D11_BOX box={0,0,0,(UINT)w,(UINT)h,1};
        ID3D11DeviceContext_CopySubresourceRegion(o->ctx,(ID3D11Resource*)*scratch,0,0,0,0,(ID3D11Resource*)src,slice,&box);
        o->gpu_copies[layer]++;
        if(!v8_wrap(gpu,*scratch,0,w,h,tex))return false;
    }else o->gpu_direct[layer]++;
    pl_frame_from_avframe(out,f);
    if(out->num_planes!=2||out->planes[0].components!=1||out->planes[1].components!=2)return false;
    out->repr.bits=(struct pl_bit_encoding){.sample_depth=16,.color_depth=10,.bit_shift=6};
    out->planes[0].texture=tex[0];out->planes[1].texture=tex[1];
    return true;
}
