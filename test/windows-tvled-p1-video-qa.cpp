// SPDX-License-Identifier: GPL-2.0-or-later
#include "windows-tvled-p1-video-session.h"
#include "windows-tvled-p1-video-gpu.hpp"
#include <cstdio>
#include <charconv>
#include <string_view>
using Microsoft::WRL::ComPtr;
struct Sample {
    P1VideoGpu gpu;
    uint64_t n=0,limit=0;
    int end=P1_REQUEST_STOP;
    int64_t last=-1,first=-1,seek=0;
    unsigned epoch=0;
    static int poll(void*){return P1_CONTINUE;}
    static int pair(void *ptr,unsigned e,AVFrame*b,AVFrame*el,int64_t abs,int64_t rel)noexcept{
        try{
            auto& x=*static_cast<Sample*>(ptr);
            if(e!=x.epoch||rel<x.seek||(x.n&&(rel-x.last<41600||rel-x.last>41900))||
                !x.gpu.render(e,b,el,abs,[]{return true;}))return P1_SINK_ERROR;
            if(!x.n)x.first=rel;x.last=rel;
            ++x.n;return x.limit&&x.n==x.limit?x.end:P1_CONTINUE;
        }catch(...){return P1_SINK_ERROR;}
    }
};
static bool number(std::string_view s,uint64_t& n){
    auto [p,e]=std::from_chars(s.data(),s.data()+s.size(),n);
    return p==s.data()+s.size()&&e==std::errc{};
}
int main(int argc,char**argv){
    // Runtime entry is OFFSCREEN ONLY. Seek arguments in seconds and frame
    // budget only for QA. The library has no fixed number of frames/deadline.
    if(argc!=6||std::string_view(argv[1])!="--offscreen-native")return 64;
    uint64_t seek=0,frames=0;if(!number(argv[3],seek)||!number(argv[4],frames)||seek>604800||frames>1000000)return 64;
    std::string_view type=argv[5];if(type!="stop"&&type!="seek"&&type!="eof")return 64;
    if((!frames)!=(type=="eof"))return 64;
    ComPtr<ID3D11Device> dev;D3D_FEATURE_LEVEL fl;
    if(FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT|
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT,nullptr,0,D3D11_SDK_VERSION,&dev,&fl,nullptr)))return 2;
    Sample t;t.limit=frames;t.seek=seek*1000000;t.epoch=3;t.end=type=="seek"?P1_REQUEST_SEEK:P1_REQUEST_STOP;
    if(!t.gpu.open(dev.Get(),t.epoch))return 3;
    p1_video_request r{argv[2],dev.Get(),t.seek,t.epoch,10000,&t,Sample::poll,Sample::pair};
    p1_video_receipt q{};auto tick=GetTickCount64();auto status=p1_video_run(&r,&q);
    auto elapsed=GetTickCount64()-tick;
    printf("{\"status\":%d,\"line\":%d,\"averror\":%d,\"pairs\":%llu,\"first_media_us\":%lld,\"last_media_us\":%lld,"
           "\"wall_ms\":%llu,\"preroll\":%llu,\"gpu_direct_bl\":%llu,\"gpu_direct_el\":%llu,"
           "\"gpu_copy_bl\":%llu,\"gpu_copy_el\":%llu,\"bl_queue_peak\":%u,\"el_queue_peak\":%u,"
           "\"bl_ledger_peak\":%u,\"el_ledger_peak\":%u,\"source_bytes_cpu_readback\":0,\"hdmi\":false}\n",
           int(status),q.line,q.averror,q.pairs,t.first,t.last,elapsed,q.preroll,t.gpu.direct[0],t.gpu.direct[1],
           t.gpu.copies[0],t.gpu.copies[1],q.bl_queue_peak,q.el_queue_peak,q.bl_ledger_peak,q.el_ledger_peak);
    return (frames?t.n==frames:t.n>0)&&t.n==q.pairs&&q.pairs==t.gpu.completed&&
        status==(type=="eof"?P1_EOF:type=="seek"?P1_SEEK:P1_STOP)?0:1;
}
