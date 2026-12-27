/* SPDX-License-Identifier: GPL-2.0-or-later
 * V8 film decoder transport. No display APIs. Like mpv's hwdec_d3d11va
 * mapper, use exact-size SRVs or copy a visible rectangle on the same GPU.
 * Caller retains the two AVFrames through synchronous CB1 reconstruction.
 */
#include "windows-tvled-v8-surface.h"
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
