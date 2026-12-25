// SPDX-License-Identifier: GPL-2.0-or-later
// Standalone offline conformance. No HWND, swapchain, vendor API or display modes.
// Run from mpv root; optional binary packet file from windows-tvled-packets.c.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>
#include <string>

template<typename T> struct Com {
    T *p = nullptr;
    ~Com() { if (p) p->Release(); }
    Com() = default; Com(const Com&) = delete; Com& operator=(const Com&) = delete;
};
static void check(HRESULT hr, const char *name) {
    if (FAILED(hr)) { std::fprintf(stderr,"%s: %08lx\n", name, (unsigned long)hr);
                      throw std::runtime_error(name); }
}
struct Frame { uint32_t w,h,count,reserved,bytes[640]; };
static bool shape(unsigned w,unsigned h,unsigned n) {
    return w && h && w <= 16384 && h <= 16384 && !(w & 1) && n && n <= 5
            && uint64_t(w)*h >= n*3072;
}
static_assert(sizeof(Frame)==2576,"HLSL Frame layout");

// Recover each bit independently by counting ones in separately enumerated
// components; deliberately not the divide-and-pack expression in the shader.
static unsigned transported_bit(unsigned y,unsigned ch) {
    unsigned parity=ch&1;
    for(unsigned b=1;b<12;++b) parity ^= (ch>>b)&1;
    for(unsigned b=0;b<12;++b) parity ^= (y>>b)&1;
    return parity;
}
struct Row { uint32_t epoch,index;uint64_t pts;unsigned num,den,w,h,count;
             std::vector<uint8_t> packets;std::vector<uint16_t> words; };
static uint32_t crc_mpeg(const uint8_t *p) {
    uint32_t v=0xffffffffu;
    for(unsigned i=0;i<128;i++){v^=uint32_t(p[i])<<24;for(unsigned k=0;k<8;k++)
      v=(v&0x80000000u)?(v<<1)^0x04c11db7u:v<<1;}
    return v;
}
static std::vector<Row> read_sequence(const char *file) {
    std::ifstream f(file,std::ios::binary);if(!f)throw std::runtime_error("open sequence");
    std::vector<Row> rows;
    for(unsigned i=0;i<6;i++){
        uint32_t a[10]; if(!f.read((char*)a,sizeof(a)))throw std::runtime_error("short sequence");
        Row r{a[1],a[2],a[3]|uint64_t(a[4])<<32,a[5],a[6],a[7],a[8],a[9],{},{}};
        if(a[0]!=0x31565559 || r.index!=i%3 || r.epoch!=1+i/3 || !r.num||!r.den
         || !shape(r.w,r.h,r.count)|| uint64_t(r.w)*r.h>1920*1080
         || (r.index && (r.pts<=rows.back().pts||r.num!=rows.back().num||r.den!=rows.back().den)))
            throw std::runtime_error("unsupported, stale, out-of-order, or invalid frame");
        r.packets.resize(r.count*128);r.words.resize(2*r.w*r.h);
        if(!f.read((char*)r.packets.data(),r.packets.size())||
           !f.read((char*)r.words.data(),2*r.words.size()))throw std::runtime_error("truncated frame");
        for(unsigned n=0;n<r.count;n++)
            if(crc_mpeg(r.packets.data()+128*n))throw std::runtime_error("invalid CB1 packet CRC");
        for(auto x:r.words)if(x>4095)throw std::runtime_error("invalid source code");
        if(r.epoch==2){const auto& first=rows[r.index];
            if(r.pts!=first.pts || r.num!=first.num || r.den!=first.den || r.packets!=first.packets
             || r.w!=first.w||r.h!=first.h||r.words!=first.words)
                throw std::runtime_error("unmatched picture or metadata on seek/redecode");}
        if(r.index && r.words==rows.back().words)throw std::runtime_error("expected moving synthetic fixture");
        rows.push_back(std::move(r));
    }
    if(f.peek()!=EOF)throw std::runtime_error("trailing data");
    return rows;
}

int main(int argc,char** argv) try {
    const bool hardware=argc>1 && std::string(argv[argc-1])=="--nvidia-offscreen";
    if(hardware) --argc;
    const bool source=argc==4 && std::string(argv[2])=="--sequence";
    if((argc<2||argc>3) && !source) { std::fprintf(stderr,"usage: tvled-warp.exe shader.hlsl [packet.bin | --sequence records.bin] [--nvidia-offscreen]\n");return 2; }
    if(shape(1,2160,1)||shape(3840,2160,0)||shape(1920,1080,6)||shape(16,16,1)||
       shape(0xffffffff,0xffffffff,1)||!shape(256,60,5)) return 3;
    std::ifstream sh(argv[1],std::ios::binary);
    std::vector<char> code((std::istreambuf_iterator<char>(sh)),{});
    if(code.empty()) return 4;
    std::vector<Row> rows;if(source)rows=read_sequence(argv[3]);
    std::vector<uint8_t> external;
    if(argc==3){std::ifstream f(argv[2],std::ios::binary);
        external.assign(std::istreambuf_iterator<char>(f),{});
        if(external.empty() || external.size()%128 || external.size()>640) return 5;}
    Com<ID3DBlob> bin,err;
    HRESULT compiled=D3DCompile(code.data(),code.size(),argv[1],nullptr,nullptr,"main","cs_5_0",
                                D3DCOMPILE_WARNINGS_ARE_ERRORS|D3DCOMPILE_ENABLE_STRICTNESS,0,&bin.p,&err.p);
    if(err.p) std::fwrite(err.p->GetBufferPointer(),1,err.p->GetBufferSize(),stderr);
    check(compiled,"D3DCompile");
    Com<ID3D11Device> d;Com<ID3D11DeviceContext> ctx; D3D_FEATURE_LEVEL requested=D3D_FEATURE_LEVEL_11_0,actual;
    check(D3D11CreateDevice(nullptr,hardware?D3D_DRIVER_TYPE_HARDWARE:D3D_DRIVER_TYPE_WARP,nullptr,0,&requested,1,D3D11_SDK_VERSION,
                            &d.p,&actual,&ctx.p),"D3D11CreateDevice(offscreen)");
    Com<IDXGIDevice> dx; Com<IDXGIAdapter> adapter; DXGI_ADAPTER_DESC desc{};
    check(d.p->QueryInterface(__uuidof(IDXGIDevice), (void**)&dx.p),"IDXGI device");
    check(dx.p->GetAdapter(&adapter.p),"adapter"); check(adapter.p->GetDesc(&desc),"description");
    if(hardware && desc.VendorId!=0x10de){std::fprintf(stderr,"default D3D11 GPU is not NVIDIA; refusing\n");return 8;}
    std::printf("Adapter: %ls (vendor=%04x device=%04x)\n",desc.Description,desc.VendorId,desc.DeviceId);
    Com<ID3D11ComputeShader> shader;
    check(d.p->CreateComputeShader(bin.p->GetBufferPointer(),bin.p->GetBufferSize(),nullptr,&shader.p),"shader");

    uint64_t pixels=0,bits=0; unsigned cases=0;
    for(unsigned tc=0;tc<(source?unsigned(rows.size()):external.empty()?4U:5U);tc++){
        const unsigned w=source?rows[tc].w:258,h=source?rows[tc].h:62;
        Frame frame{};frame.w=w;frame.h=h;frame.count=source?rows[tc].count:tc==4?unsigned(external.size()/128):tc==3?5:tc+1;
        if(!shape(w,h,frame.count)) return 6;
        for(unsigned j=0;j<frame.count*128;++j) frame.bytes[j]=source?rows[tc].packets[j]:tc==4?external[j]
              :tc==0?0:tc==1?255:((j*37u+(j>>2)*41u+tc)&255u);
        std::vector<uint16_t> in(2*w*h);
        for(unsigned i=0;i<w*h;i++){in[2*i]=(i*137u+tc*71u)&4095; in[2*i+1]=(i*167u+tc*257u)&4095;}
        // Known 0xABC,0x123 -> R=0x12,G=0xab,B=0x3c in the *unpatched* tail.
        if(source) in=rows[tc].words;
        else {in[in.size()-2]=0xabc;in.back()=0x123;}
        D3D11_TEXTURE2D_DESC t{};t.Width=w;t.Height=h;t.MipLevels=1;t.ArraySize=1;t.SampleDesc.Count=1;
        t.Usage=D3D11_USAGE_IMMUTABLE;t.Format=DXGI_FORMAT_R16G16_UINT;t.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA s{in.data(),4*w,0};
        Com<ID3D11Texture2D> words,rgba,read;Com<ID3D11ShaderResourceView> srv;
        Com<ID3D11UnorderedAccessView> uav;Com<ID3D11Buffer> buf;
        check(d.p->CreateTexture2D(&t,&s,&words.p),"R16G16_UINT");
        check(d.p->CreateShaderResourceView(words.p,nullptr,&srv.p),"SRV");
        t.Usage=D3D11_USAGE_DEFAULT;t.Format=DXGI_FORMAT_R8G8B8A8_UNORM;t.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
        check(d.p->CreateTexture2D(&t,nullptr,&rgba.p),"RGBA8");
        check(d.p->CreateUnorderedAccessView(rgba.p,nullptr,&uav.p),"UAV");
        t.Usage=D3D11_USAGE_STAGING;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;t.BindFlags=0;
        check(d.p->CreateTexture2D(&t,nullptr,&read.p),"staging");
        D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(frame);b.Usage=D3D11_USAGE_IMMUTABLE;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA constants{&frame,0,0};
        check(d.p->CreateBuffer(&b,&constants,&buf.p),"frame");
        ctx.p->CSSetShader(shader.p,nullptr,0);ctx.p->CSSetShaderResources(0,1,&srv.p);
        ctx.p->CSSetUnorderedAccessViews(0,1,&uav.p,nullptr);ctx.p->CSSetConstantBuffers(0,1,&buf.p);
        ctx.p->Dispatch((w+15)/16,(h+15)/16,1);
        ctx.p->ClearState();
        ctx.p->CopyResource(read.p,rgba.p);D3D11_MAPPED_SUBRESOURCE m{};
        check(ctx.p->Map(read.p,0,D3D11_MAP_READ,0,&m),"readback");
        bool good=true;
        for(unsigned j=0;j<h;j++){const auto* row=(uint8_t*)m.pData+j*m.RowPitch;
            for(unsigned i=0;i<w;i++,pixels++){unsigned r=j*w+i;auto p=row+4*i;
                unsigned yy=(p[1]<<4)|(p[2]&15), cc=(p[0]<<4)|(p[2]>>4);
                bool embedded=r<3072*frame.count;
                good&=p[3]==255 && yy==in[2*r] && ((cc^in[2*r+1]) <= unsigned(embedded));
                if(embedded){unsigned within=r%3072%1024; unsigned byte=frame.bytes[(r/3072)*128+within/8];
                    good &= transported_bit(yy,cc)==((byte>>(7-within%8))&1);bits++;}
                if(!source && r+1==w*h) good&=p[0]==0x12&&p[1]==0xab&&p[2]==0x3c;
            }}
        ctx.p->Unmap(read.p,0); if(!good) return 7;cases++;
        if(source) std::printf("epoch=%u frame=%u pts=%llu timebase=%u/%u reconstructed=%ux%u packet_count=%u RGB8 readback=exact\n",rows[tc].epoch,rows[tc].index,(unsigned long long)rows[tc].pts,rows[tc].num,rows[tc].den,w,h,frame.count);
    }
    std::printf("PASS D3D11 %s FL=0x%x cases=%u pixels=%llu metadata_bit_copies=%llu external_bytes=%zu; no presentation\n",
                hardware?"NVIDIA offscreen":"WARP",unsigned(actual),cases,(unsigned long long)pixels,(unsigned long long)bits,external.size());return 0;
} catch(const std::exception& e) {std::fprintf(stderr,"FAIL %s\n",e.what());return 1;}
