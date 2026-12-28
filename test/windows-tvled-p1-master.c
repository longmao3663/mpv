// SPDX-License-Identifier: GPL-2.0-or-later
// Reuse the FEL oracle's D3D11 pipeline. No display state or HDMI calls here.
#define P1_CB1_ENGINE 1
#define TVLED_V8_DUAL_FILM 1
#include "windows-tvled-fel.c"
#include "p1-carrier-source.inc"
#include "p1-kodi-shaders.inc"

struct master {
    struct output o;
    ID3D11Texture2D *bgra;
    ID3D11CommandList *copy;
    int64_t last_us;
    unsigned packets;
};

// Adapted from Team Kodi, DvGpuCarrier.cpp DrawFullscreen/Submit (GPL-2.0+).
// Textures and geometry are immutable for the lifetime of this master.
// Record the copy once. The list retains the shaders, views and rasterizer.
static bool prepare_copy(struct master *m,ID3D11Device *d)
{
    ID3D11DeviceContext *deferred=NULL;
    ID3D11ShaderResourceView *srv=NULL;
    ID3D11RenderTargetView *rtv=NULL;
    ID3D11VertexShader *vs=NULL;
    ID3D11PixelShader *ps=NULL;
    ID3D11RasterizerState *rs=NULL;
    ID3DBlob *bin=NULL;
    bool ok=false;
    HR(ID3D11Device_CreateDeferredContext(d,0,&deferred));
    HR(ID3D11Device_CreateShaderResourceView(d,(ID3D11Resource*)m->o.pack32,NULL,&srv));
    HR(ID3D11Device_CreateRenderTargetView(d,(ID3D11Resource*)m->bgra,NULL,&rtv));
    HR(D3DCompile(dovi_fullscreen_vs,sizeof(dovi_fullscreen_vs),"dovi_fullscreen_vs",NULL,NULL,
                  "main","vs_5_0",D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&bin,NULL));
    HR(ID3D11Device_CreateVertexShader(d,ID3D10Blob_GetBufferPointer(bin),ID3D10Blob_GetBufferSize(bin),NULL,&vs));
    RELEASE(ID3D10Blob,bin);
    HR(D3DCompile(dovi_copy_ps,sizeof(dovi_copy_ps),"dovi_copy_ps",NULL,NULL,
                  "main","ps_5_0",D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&bin,NULL));
    HR(ID3D11Device_CreatePixelShader(d,ID3D10Blob_GetBufferPointer(bin),ID3D10Blob_GetBufferSize(bin),NULL,&ps));
    D3D11_RASTERIZER_DESC rd={.FillMode=D3D11_FILL_SOLID,.CullMode=D3D11_CULL_NONE,.DepthClipEnable=TRUE};
    HR(ID3D11Device_CreateRasterizerState(d,&rd,&rs));
    const D3D11_VIEWPORT viewport={0,0,3840,2160,0,1};
    ID3D11DeviceContext_PSSetShaderResources(deferred,0,1,&srv);
    ID3D11DeviceContext_IASetPrimitiveTopology(deferred,D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(deferred,vs,NULL,0);
    ID3D11DeviceContext_PSSetShader(deferred,ps,NULL,0);
    ID3D11DeviceContext_RSSetState(deferred,rs);
    ID3D11DeviceContext_RSSetViewports(deferred,1,&viewport);
    ID3D11DeviceContext_OMSetRenderTargets(deferred,1,&rtv,NULL);
    ID3D11DeviceContext_Draw(deferred,3,0);
    ID3D11ShaderResourceView *none=NULL;
    ID3D11DeviceContext_PSSetShaderResources(deferred,0,1,&none);
    ID3D11DeviceContext_OMSetRenderTargets(deferred,0,NULL,NULL);
    HR(ID3D11DeviceContext_FinishCommandList(deferred,FALSE,&m->copy));
    ok=true;
done:
    RELEASE(ID3D10Blob,bin);
    RELEASE(ID3D11RasterizerState,rs);
    RELEASE(ID3D11VertexShader,vs);
    RELEASE(ID3D11PixelShader,ps);
    RELEASE(ID3D11ShaderResourceView,srv);
    RELEASE(ID3D11RenderTargetView,rtv);
    RELEASE(ID3D11DeviceContext,deferred);
    return ok;
}

static bool stage(struct output *o,ID3D11Texture2D *pack,unsigned w,unsigned h,
                  int64_t pts,unsigned count)
{
    struct master *m=o->sink;
    if(w!=3840 || h!=2160 || pts==AV_NOPTS_VALUE)return false;
    if(pack!=o->pack32||!m->copy)return false;
    ID3D11DeviceContext_ExecuteCommandList(o->ctx,m->copy,TRUE);
    m->packets=count;
    return ID3D11Device_GetDeviceRemovedReason(o->dx->device)==S_OK;
}

#define API __declspec(dllexport)
API void master_close(struct master *m)
{
    if(!m)return;
    struct output *o=&m->o;
    dvbridge_candidate_destroy(o->pending);
    dvbridge_destroy(o->bridge);
    pl_renderer_destroy(&o->renderer);
    RELEASE(ID3D11Texture2D,o->stage[0]);
    RELEASE(ID3D11Texture2D,o->stage[1]);
    RELEASE(ID3D11CommandList,m->copy);
    RELEASE(ID3D11ShaderResourceView,o->reconstructed_view);
    RELEASE(ID3D11UnorderedAccessView,o->pack_view);
    RELEASE(ID3D11Buffer,o->frame_constants);
    RELEASE(ID3D11Texture2D,o->reconstructed);
    RELEASE(ID3D11Texture2D,o->pack32);
    RELEASE(ID3D11Texture2D,m->bgra);
    RELEASE(ID3D11ComputeShader,o->shader);
    RELEASE(ID3D11DeviceContext,o->ctx);
    pl_d3d11_destroy(&o->dx);
    free(m);
}

API struct master *master_open(ID3D11Device *device)
{
    struct master *m=calloc(1,sizeof(*m));
    if(!device||!m){free(m);return NULL;}
    struct output *o=&m->o;
    ID3DBlob *bin=NULL;
    o->dx=pl_d3d11_create(NULL,pl_d3d11_params(.device=device));
    FAIL(!o->dx||o->dx->device!=device);
    ID3D11Device_GetImmediateContext(device,&o->ctx);
    const D3D_SHADER_MACRO defs[]={{"KODI_PACKED_UINT","1"},{NULL,NULL}};
    HR(D3DCompile(source,sizeof(source),"carrier",defs,NULL,"pack_reconstructed","cs_5_0",
                  D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&bin,NULL));
    HR(ID3D11Device_CreateComputeShader(device,ID3D10Blob_GetBufferPointer(bin),
        ID3D10Blob_GetBufferSize(bin),NULL,&o->shader));
    D3D11_TEXTURE2D_DESC td={.Width=3840,.Height=2160,.MipLevels=1,.ArraySize=1,
        .Format=DXGI_FORMAT_R32G32B32A32_FLOAT,.SampleDesc={1,0},.Usage=D3D11_USAGE_DEFAULT,
        .BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET};
    HR(ID3D11Device_CreateTexture2D(device,&td,NULL,&o->reconstructed));
    HR(ID3D11Device_CreateShaderResourceView(device,(ID3D11Resource*)o->reconstructed,NULL,&o->reconstructed_view));
    td.Format=DXGI_FORMAT_R32_UINT;
    td.BindFlags=D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE;
    HR(ID3D11Device_CreateTexture2D(device,&td,NULL,&o->pack32));
    HR(ID3D11Device_CreateUnorderedAccessView(device,(ID3D11Resource*)o->pack32,NULL,&o->pack_view));
    D3D11_BUFFER_DESC bd={.ByteWidth=sizeof(struct constants),.Usage=D3D11_USAGE_DEFAULT,.BindFlags=D3D11_BIND_CONSTANT_BUFFER};
    HR(ID3D11Device_CreateBuffer(device,&bd,NULL,&o->frame_constants));
    td.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    td.Usage=D3D11_USAGE_DEFAULT;
    td.CPUAccessFlags=0;
    td.BindFlags=D3D11_BIND_RENDER_TARGET;
    HR(ID3D11Device_CreateTexture2D(device,&td,NULL,&m->bgra));
    FAIL(!prepare_copy(m,device));
    o->renderer=pl_renderer_create(NULL,o->dx->gpu);
    o->bridge=dvbridge_create();
    FAIL(!o->renderer||!o->bridge);
    o->sink=m;
    o->present=stage;
    o->defer_commit=true;
    o->decode=V8_NATIVE;
    RELEASE(ID3D10Blob,bin);
    return m;
done:
    RELEASE(ID3D10Blob,bin);
    master_close(m);
    return NULL;
}

API ID3D11Texture2D *master_render(struct master *m,AVFrame *b,AVFrame *e,int64_t us,
                                  unsigned stats[5])
{
    if(!m||!b||!e||!stats||m->o.pending||us==AV_NOPTS_VALUE||
       (m->o.picture && us<=m->last_us)||b->width!=3840||b->height!=2160||
       e->width!=1920||e->height!=1080||b->pts!=e->pts||b->pts!=b->best_effort_timestamp)return NULL;
    struct output *o=&m->o;
    struct snap snap={0};
    o->absolute_seconds=us/1e6;
    if(!render_pair(o,b,e,AV_TIME_BASE_Q,&snap,!o->picture)||!o->pending)return NULL;
    m->last_us=us;
    for(int i=0;i<2;i++){
        stats[i]=o->gpu_direct[i];
        stats[i+2]=o->gpu_copies[i];
    }
    stats[4]=m->packets;
    return m->bgra;
}

// Decoder queues have drained at a PlayItem boundary. Keep compiled GPU
// resources but start a new DM sequence with a forced refresh.
API int master_refresh(struct master *m)
{
    if(!m||m->o.pending)return 0;
    dvbridge_reset(m->o.bridge);
    pl_renderer_flush_cache(m->o.renderer);
    m->o.picture=0;
    return 1;
}

API int master_commit(struct master *m,int64_t us)
{
    if(!m||!m->o.pending||m->last_us!=us||!dvbridge_commit(m->o.bridge,m->o.pending))return 0;
    dvbridge_candidate_destroy(m->o.pending);
    m->o.pending=NULL;
    ++m->o.picture;
    return 1;
}
