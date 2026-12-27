// SPDX-License-Identifier: GPL-2.0-or-later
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
