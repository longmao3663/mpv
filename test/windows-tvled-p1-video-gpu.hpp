// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "tvled/renderer.hpp"
extern "C" {
#include <libavutil/frame.h>
}
#include <chrono>
#include <thread>
// Synchronous, render-thread-only. Preserves surface refs until GPU fence.
// The borrowed BGRA carrier must be consumed before the next render; never
// store or composite it. Caller owns all HDMI policy and presentation.
class P1VideoGpu {
    template<class T>using Ptr=Microsoft::WRL::ComPtr<T>;
    Ptr<ID3D11Device> d; Ptr<ID3D11DeviceContext> dc; Ptr<ID3D11Query> fence;
    Ptr<ID3D11Texture2D> staging[2], out;
    tvled::carrier::Preparer prepare; tvled::carrier::OffscreenRenderer gpu;
    bool tex(Ptr<ID3D11Texture2D>& t,UINT w,UINT h,DXGI_FORMAT fmt,UINT flags){
        D3D11_TEXTURE2D_DESC desc{w,h,1,1,fmt,{1,0},D3D11_USAGE_DEFAULT,flags};
        return SUCCEEDED(d->CreateTexture2D(&desc,nullptr,&t));
    }
    bool surface(AVFrame *f,unsigned i,DVTUNNEL::DvPicture& pic){
        if(!f||f->format!=AV_PIX_FMT_D3D11||!f->data[0]||f->width<=0||f->height<=0)return false;
        auto *s=reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
        auto slice=uintptr_t(f->data[1]);Ptr<ID3D11Device> own;s->GetDevice(&own);
        D3D11_TEXTURE2D_DESC x{};s->GetDesc(&x);
        UINT w=UINT(f->width),h=UINT(f->height);
        if(own.Get()!=d.Get()||slice>=x.ArraySize||x.MipLevels!=1||x.Format!=DXGI_FORMAT_P010||w>x.Width||h>x.Height)return false;
        if(x.Width==w&&x.Height==h&&(x.BindFlags&D3D11_BIND_SHADER_RESOURCE)){
            pic={s,UINT(slice),w,h};++direct[i];return true;
        }
        if(!staging[i]&&!tex(staging[i],w,h,DXGI_FORMAT_P010,D3D11_BIND_SHADER_RESOURCE))return false;
        D3D11_TEXTURE2D_DESC dst{};staging[i]->GetDesc(&dst);if(dst.Width!=w||dst.Height!=h)return false;
        D3D11_BOX box{0,0,0,w,h,1};dc->CopySubresourceRegion(staging[i].Get(),0,0,0,0,s,UINT(slice),&box);
        pic={staging[i].Get(),0,w,h};++copies[i];return true;
    }
public:
    uint64_t direct[2]{},copies[2]{},completed{};
    unsigned epoch=0;
    bool open(ID3D11Device* dev,unsigned e){
        if(!dev||!e||d)return false;
        d=dev;epoch=e;d->GetImmediateContext(&dc);HRESULT hr{};std::string msg;
        D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
        return dc&&gpu.initialize(d.Get(),hr,msg)&&gpu.composer_available()&&
            SUCCEEDED(d->CreateQuery(&q,&fence))&&tex(out,3840,2160,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_RENDER_TARGET);
    }
    template<class Alive>
    ID3D11Texture2D* render(unsigned e,AVFrame* b,AVFrame* el,int64_t absolute_us,Alive alive){
        if(!e||e!=epoch||!b||!el||!out||!alive())return nullptr;
        auto meta=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
        if(!meta)return nullptr;
        auto frame=prepare.prepare({{meta->data,meta->size},3840,2160,7,6,absolute_us/1e6},true);
        DVTUNNEL::DvPicture bp{},ep{};
        if(!frame||!frame->tables.residual||!surface(b,0,bp)||!surface(el,1,ep)||
           !gpu.render(*frame,bp,&ep,b->chroma_location==AVCHROMA_LOC_TOPLEFT,out.Get()))return nullptr;
        dc->End(fence.Get());dc->Flush();
        auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
        HRESULT hr;
        while((hr=dc->GetData(fence.Get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH))==S_FALSE){
            if(!alive()||std::chrono::steady_clock::now()>=end)return nullptr;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if(hr!=S_OK||FAILED(d->GetDeviceRemovedReason())||!alive())return nullptr;
        ++completed;return out.Get();
    }
};
