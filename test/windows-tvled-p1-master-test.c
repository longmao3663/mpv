// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic ST-DL input. No HWND, swapchain, NVAPI or audio.
#include "windows-tvled-p1-master.c"
static bool verify(struct master *m)
{
    bool ok=false;
    ID3D11Texture2D *copy=NULL,*packed=NULL;
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE a={0},b={0};
    ID3D11DeviceContext *ctx=m->o.ctx;
    unsigned n=0;
    const uint32_t *dm=dvbridge_packets(m->o.pending,&n);
    FAIL(!dm||!n||n!=m->packets);
    ID3D11Texture2D_GetDesc(m->o.pack32,&td);
    FAIL(td.Format!=DXGI_FORMAT_R32_UINT);
    td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;td.BindFlags=0;
    HR(ID3D11Device_CreateTexture2D(m->o.dx->device,&td,NULL,&packed));
    ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)packed,(ID3D11Resource*)m->o.pack32);
    td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    HR(ID3D11Device_CreateTexture2D(m->o.dx->device,&td,NULL,&copy));
    ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)copy,(ID3D11Resource*)m->bgra);
    HR(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)copy,0,D3D11_MAP_READ,0,&a));
    HR(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)packed,0,D3D11_MAP_READ,0,&b));
    uint64_t hash=seed;
    for(unsigned y=0;y<td.Height;y++){
        const uint8_t *p=(uint8_t*)a.pData+y*a.RowPitch,*r=(uint8_t*)b.pData+y*b.RowPitch;
        hash=fnv(hash,p,td.Width*4);
        for(unsigned x=0;x<td.Width;x++,p+=4,r+=4){
            FAIL(memcmp(p,r,4)||p[3]!=255);
            unsigned i=y*td.Width+x;
            if(i<n*3072u){
                unsigned bit=i%1024;
                FAIL(parity((p[1]<<4)|(p[0]&15),(p[2]<<4)|(p[0]>>4))!=
                     ((dm[i/3072*128+bit/8]>>(7-bit%8))&1));
            }
        }
    }
    printf("BGRA=%016" PRIx64 " pixels=%u DM=%u parity=%u\n",hash,td.Width*td.Height,n,n*3072);
    ok=true;
done:
    if(a.pData)ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource*)copy,0);
    if(b.pData)ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource*)packed,0);
    RELEASE(ID3D11Texture2D,packed);
    RELEASE(ID3D11Texture2D,copy);
    return ok;
}
int main(int argc,char **argv)
{
    int rc=1;
    ID3D11Device *device=NULL;
    AVFormatContext *fmt=NULL;
    AVBufferRef *hw=NULL;
    AVFrame *b=NULL,*e=NULL;
    AVPacket *pkt=av_packet_alloc();
    struct decoder bl={0},el={0};
    struct master *m=NULL;
    FAIL(argc!=2||!pkt);
    HR(D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                         NULL,0,D3D11_SDK_VERSION,&device,NULL,NULL));
    FAIL(!(m=master_open(device))||!(hw=v8_device(device)));
    bl.device=el.device=hw;
    FAIL(avformat_open_input(&fmt,argv[1],NULL,NULL)<0||avformat_find_stream_info(fmt,NULL)<0);
    AVStream *s=fmt->streams[0];
    FAIL(!d_init(&bl,s,"bl_rpu")||!d_init(&el,s,"el"));
    unsigned frames=0;
    while(frames<3){
        int rd=av_read_frame(fmt,pkt);
        FAIL(rd<0&&rd!=AVERROR_EOF);
        FAIL(!feed(&bl,rd<0?NULL:pkt)||!feed(&el,rd<0?NULL:pkt));
        av_packet_unref(pkt);
        while(bl.n&&el.n&&frames<3){
            b=pop(&bl);e=pop(&el);
            int64_t us=av_rescale_q(b->pts,s->time_base,AV_TIME_BASE_Q);
            unsigned stats[5];
            FAIL(master_render(m,b,NULL,us,stats)||!master_render(m,b,e,us,stats)||!verify(m));
            FAIL(master_commit(m,us+1)||master_render(m,b,e,us,stats));
            if(frames<2){
                FAIL(!master_commit(m,us)||master_commit(m,us)||master_render(m,b,e,us,stats));
            }
            ++frames;
            av_frame_free(&b);av_frame_free(&e);
        }
        if(rd<0)break;
    }
    FAIL(frames!=3||m->o.picture!=2||!m->o.pending);
    puts("PASS: D3D11VA FEL, 2 commits, 1 cancelled, no physical output");
    rc=0;
done:
    av_frame_free(&b);av_frame_free(&e);av_packet_free(&pkt);
    dispose(&bl);dispose(&el);avformat_close_input(&fmt);av_buffer_unref(&hw);
    master_close(m);RELEASE(ID3D11Device,device);
    return rc;
}
