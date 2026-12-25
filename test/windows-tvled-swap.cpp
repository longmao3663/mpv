// SPDX-License-Identifier: GPL-2.0-or-later
// A real, unbound DXGI composition swapchain. Never attaches a DirectComposition
// visual or HWND, never sets a display mode, never represents an HDMI receipt.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <stdexcept>
#include "../video/out/d3d11/tvled_present_guard.h"
template<class T> struct Ptr {T*p=nullptr;~Ptr(){if(p)p->Release();}};
#define CK(x) do{HRESULT hr=(x); if(FAILED(hr)){std::fprintf(stderr,"failed %d hr=%08lx\n",__LINE__,(unsigned long)hr);return 1;}}while(0)
#define MUST(x) do{if(!(x)){std::fprintf(stderr,"failed condition %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(){
    using namespace tvled_lab;
    Ptr<ID3D11Device> dev;Ptr<ID3D11DeviceContext> ctx;Ptr<IDXGIDevice> dx;
    Ptr<IDXGIAdapter> a;Ptr<IDXGIFactory2> factory;Ptr<IDXGISwapChain1> swap;
    CK(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,&dev.p,nullptr,&ctx.p));
    CK(dev.p->QueryInterface(__uuidof(IDXGIDevice),(void**)&dx.p));CK(dx.p->GetAdapter(&a.p));
    CK(a.p->GetParent(__uuidof(IDXGIFactory2),(void**)&factory.p));
    DXGI_SWAP_CHAIN_DESC1 d{};d.Width=384;d.Height=256;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count=1;d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=2;
    d.Scaling=DXGI_SCALING_STRETCH;d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;d.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
    CK(factory.p->CreateSwapChainForComposition(dev.p,&d,nullptr,&swap.p));
    Guard guard;
    MUST(guard.bind(11,1,44,384,256)); Stamp one{11,1,44,1,0,384,256},bad=one;
    bad.surface++; MUST(!guard.stage(one,bad));bad=one;bad.pts++;MUST(!guard.stage(one,bad));
    MUST(guard.stage(one,one));MUST(!guard.stage(one,one));
    HRESULT receipt=swap.p->Present(0,0);
    std::printf("WARP unattached composition swapchain Present: 0x%08lx\n",(unsigned long)receipt);
    // Unattached swapchain can legitimately return OCCLUDED; do not convert
    // this into success. Exercise real status and both paths on synthetic ACKs.
    if(receipt!=S_OK && receipt!=DXGI_STATUS_OCCLUDED){CK(receipt);return 2;}
    MUST(guard.finish(one,receipt)==(receipt==S_OK));
    MUST(!guard.finish(one,0));MUST(!guard.bind(11,1,44,384,256));
    MUST(guard.bind(11,2,44,384,256));one.epoch=2;MUST(guard.stage(one,one));
    MUST(!guard.finish(bad,S_OK));MUST(!guard.finish(one,DXGI_STATUS_OCCLUDED));MUST(!guard.stage(one,one));
    MUST(guard.bind(11,3,44,384,256));one.epoch=3;MUST(guard.stage(one,one));
    MUST(!guard.finish(one,DXGI_ERROR_DEVICE_REMOVED));MUST(!guard.stage(one,one));
    MUST(guard.bind(11,4,44,384,256));one.epoch=4;MUST(guard.stage(one,one));
    guard.invalidate();MUST(!guard.finish(one,S_OK)); // seek while a frame is queued
    CK(swap.p->ResizeBuffers(2,640,360,DXGI_FORMAT_R8G8B8A8_UNORM,0));
    MUST(guard.bind(11,5,55,640,360));MUST(!guard.stage(one,one));
    Stamp newframe{11,5,55,1,0,640,360};MUST(guard.stage(newframe,newframe));MUST(guard.finish(newframe,S_OK));
    MUST(!guard.stage(newframe,newframe)); newframe.picture++;MUST(!guard.stage(newframe,newframe));
    newframe.pts=1000;MUST(guard.stage(newframe,newframe));MUST(guard.finish(newframe,S_OK));
    std::puts("PASS: S_OK only, stale picture/PTS/epoch/surface, failed/occluded Present, pending seek, resize, rebind; never attached to a monitor.");
}
