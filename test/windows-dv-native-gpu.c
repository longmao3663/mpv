/* SPDX-License-Identifier: GPL-2.0-or-later
 * Offscreen actual public libmpv gpu-next render API. No swapchain/window/SET.
 * Only synthetic input fixtures. Readback exact output hash, not input frames.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <mpv/render_d3d11.h>

#define CHECK(x) do { if (!(x)) {fprintf(stderr,"failed line %d: %s\n",__LINE__,#x);goto done;} }while(0)
#define HR(x) CHECK(SUCCEEDED(x))
static bool prop(mpv_handle *m,const char *k,const char *expect)
{
    char *v=mpv_get_property_string(m,k);
    bool ok=v&&strcmp(v,expect)==0;
    mpv_free(v);return ok;
}
static const mpv_node *node_key(const mpv_node *n,const char *key)
{
    if(n->format!=MPV_FORMAT_NODE_MAP||!n->u.list)return NULL;
    for(int i=0;i<n->u.list->num;i++)
        if(!strcmp(n->u.list->keys[i],key))return &n->u.list->values[i];
    return NULL;
}
static const char *node_str(const mpv_node *n,const char *key)
{
    const mpv_node *v=node_key(n,key);return v&&v->format==MPV_FORMAT_STRING?v->u.string:NULL;
}
static bool node_flag(const mpv_node *n,const char *key)
{
    const mpv_node *v=node_key(n,key);return v&&v->format==MPV_FORMAT_FLAG&&v->u.flag;
}
static bool frame_ready(mpv_handle *m,double at,const char *mode,char **bl,char **el)
{
    double pos=-1;
    int seeking=1;
    if(mpv_get_property(m,"time-pos",MPV_FORMAT_DOUBLE,&pos)<0 ||
       mpv_get_property(m,"seeking",MPV_FORMAT_FLAG,&seeking)<0 ||
       seeking || fabs(pos-at)>1e-5 ||
       !prop(m,"video-frame-info/dolby-vision-el-associated","yes"))return false;
    const char *decoder=!strcmp(mode,"software")?"software":
                        !strcmp(mode,"copyback")?"d3d11va-copy":"d3d11va";
    const char *surface=!strcmp(mode,"software")?"yuv420p10le":"p010le";
    mpv_node n={0};
    if(mpv_get_property(m,"video-frame-info",MPV_FORMAT_NODE,&n)<0)return false;
    const char *bd=node_str(&n,"dolby-vision-bl-decoder");
    const char *ed=node_str(&n,"dolby-vision-el-decoder");
    const char *bs=node_str(&n,"dolby-vision-bl-decoder-surface");
    const char *es=node_str(&n,"dolby-vision-el-decoder-surface");
    const char *bt=node_str(&n,"dolby-vision-bl-transfer");
    const char *et=node_str(&n,"dolby-vision-el-transfer");
    const char *kind=node_str(&n,"dolby-vision-el-type-signaled");
    bool proof=bd&&ed&&bs&&es&&bt&&et&&kind &&
        !strcmp(bd,decoder)&&!strcmp(ed,decoder)&&!strcmp(bs,surface)&&!strcmp(es,surface)&&!strcmp(kind,"FEL")&&
        node_flag(&n,"dolby-vision-el-associated")&&node_flag(&n,"dolby-vision-bl-rpu-buffer")&&
        node_flag(&n,"dolby-vision-mapped-metadata");
    if(proof){*bl=strdup(bt);*el=strdup(et);}
    mpv_free_node_contents(&n);
    if(!proof||!*bl||!*el)goto fail;
    const char *want=!strcmp(mode,"software")?"software-upload":
                     !strcmp(mode,"copyback")?"cpu-copyback-upload":"gpu-copy";
    bool b=!strcmp(*bl,want),e=!strcmp(*el,want);
    if(!strcmp(mode,"native")){b|=!strcmp(*bl,"gpu-direct");e|=!strcmp(*el,"gpu-direct");}
    if(b&&e)return true;
fail:free(*bl);free(*el);*bl=*el=NULL;return false;
}
static uint64_t pixels(ID3D11DeviceContext *ctx,ID3D11Texture2D *dst,ID3D11Texture2D *staging)
{
    uint64_t h=UINT64_C(14695981039346656037);
    ID3D11DeviceContext_CopyResource(ctx,(ID3D11Resource*)staging,(ID3D11Resource*)dst);
    D3D11_MAPPED_SUBRESOURCE src;
    if(FAILED(ID3D11DeviceContext_Map(ctx,(ID3D11Resource*)staging,0,D3D11_MAP_READ,0,&src)))return 0;
    unsigned nonzero=0,different=0; unsigned char first=((unsigned char*)src.pData)[0];
    for(int y=0;y<216;y++){
       const uint8_t *row=(uint8_t*)src.pData+y*src.RowPitch;
       for(int x=0;x<384*4;x++){
           h=(h^row[x])*UINT64_C(1099511628211);
           if(x%4!=3){nonzero+=row[x]!=0;different+=row[x]!=first;}
       }
    }
    ID3D11DeviceContext_Unmap(ctx,(ID3D11Resource*)staging,0);
    return nonzero>1000&&different>1000?h:0;
}
int main(int argc,char **argv)
{
    if((argc!=4 && argc!=5)||strcmp(argv[1],"software")&&strcmp(argv[1],"copyback")&&strcmp(argv[1],"stage")&&strcmp(argv[1],"native")){
        fprintf(stderr,"usage: qa.exe software|copyback|stage|native synthetic-p7.mp4 log-path\n");return 2;
    }
    const char *mode=argv[1];int rc=1;
    ID3D11Device *dev=NULL;ID3D11DeviceContext *ctx=NULL;
    ID3D11Texture2D *dst=NULL,*staging=NULL;
    mpv_handle *m=NULL;mpv_render_context *render=NULL;
    D3D_FEATURE_LEVEL level;
    HR(D3D11CreateDevice(NULL,D3D_DRIVER_TYPE_HARDWARE,NULL,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                        NULL,0,D3D11_SDK_VERSION,&dev,&level,&ctx));
    D3D11_TEXTURE2D_DESC td={.Width=384,.Height=216,.MipLevels=1,.ArraySize=1,
        .Format=DXGI_FORMAT_R8G8B8A8_UNORM,.SampleDesc={1,0},.Usage=D3D11_USAGE_DEFAULT,
        .BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE};
    HR(ID3D11Device_CreateTexture2D(dev,&td,NULL,&dst));
    td.Usage=D3D11_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    HR(ID3D11Device_CreateTexture2D(dev,&td,NULL,&staging));
    CHECK(m=mpv_create());
    const char *hw=!strcmp(mode,"software")?"no":!strcmp(mode,"copyback")?"d3d11va-copy":"d3d11va";
    const char *opts[][2]={{"config","no"},{"load-scripts","no"},{"vo","libmpv"},{"ao","null"},{"aid","no"},{"sid","no"},
                         {"terminal","no"},{"pause","yes"},{"keep-open","yes"},{"keepaspect","yes"},
                         {"hwdec",hw},{"d3d11va-zero-copy",!strcmp(mode,"native")?"yes":"no"},
                         {"cb1-reference","off"},{"target-trc","gamma2.2"},{"target-prim","bt.709"},
                         {"target-peak","80"},{"hdr-compute-peak","no"},{"dither-depth","no"},
                         {"interpolation","no"},{"osd-level","0"},{"osc","no"},
                         {"msg-level","all=v,libmpv_render=trace"},{"log-file",argv[3]}};
    for(int i=0;i<sizeof(opts)/sizeof(opts[0]);i++)CHECK(mpv_set_option_string(m,opts[i][0],opts[i][1])>=0);
    CHECK(mpv_initialize(m)>=0);
    mpv_d3d11_init_params init={dev};
    mpv_render_param initp[]={{MPV_RENDER_PARAM_API_TYPE,MPV_RENDER_API_TYPE_D3D11},
                             {MPV_RENDER_PARAM_RENDERER,MPV_RENDER_RENDERER_GPU_NEXT},
                             {MPV_RENDER_PARAM_D3D11_INIT_PARAMS,&init},{0}};
    CHECK(mpv_render_context_create(&render,m,initp)>=0);
    const char *load[]={"loadfile",argv[2],NULL};CHECK(mpv_command_async(m,1,load)>=0);
    mpv_d3d11_fbo fbo={dst};int block=0;
    mpv_render_param rp[]={{MPV_RENDER_PARAM_D3D11_FBO,&fbo},{MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME,&block},{0}};
    double pts[]={1,4,2,3};
    if(argc==5 && !strcmp(argv[4],"--short")) {pts[0]=0;pts[1]=.5;pts[2]=1;pts[3]=.25;}
    for(int i=-1;i<4;i++){
        uint64_t start=GetTickCount64(), next_redraw=0;bool ready=false;
        if(i>=0){char seek[32];snprintf(seek,sizeof seek,"%.3f",pts[i]);
            const char *cmd[]={"seek",seek,"absolute+exact",NULL};CHECK(mpv_command_async(m,i+2,cmd)>=0);}
        while(GetTickCount64()-start<20000){
            // No Present; the actual public render API writes a local texture.
            if(mpv_render_context_update(render)&MPV_RENDER_UPDATE_FRAME)
                CHECK(mpv_render_context_render(render,rp)>=0);
            if(i<0){if(prop(m,"vo-configured","yes")){ready=true;break;}}
            else{
                // libmpv may advance next_frame to retained cur_frame after
                // its bounded consumer timeout, without having rendered it.
                // Request an actual redraw of the exact paused frame rather
                // than expecting a missing transfer receipt to turn positive
                // without GPU work.
                double at = -1;
                if(GetTickCount64()>=next_redraw &&
                   mpv_get_property(m,"time-pos",MPV_FORMAT_DOUBLE,&at)>=0 &&
                   fabs(at-pts[i])<1e-5 && prop(m,"seeking","no")) {
                    CHECK(mpv_render_context_render(render,rp)>=0);
                    next_redraw=GetTickCount64()+100;
                }
                char *bl=NULL,*el=NULL;
                if(frame_ready(m,pts[i],mode,&bl,&el)){
                    // QA-only final target download after rendering. Not a
                    // decoded source download or performance benchmark.
                    uint64_t hash=pixels(ctx,dst,staging);
                    printf("NATIVE_RENDER mode=%s pts=%.3f BL=%s EL=%s fnv64=%016"PRIx64"\n",mode,pts[i],bl,el,hash);
                    free(bl);free(el);CHECK(hash);ready=true;break;
                }
            }
            mpv_event *ev=mpv_wait_event(m,0);
            if(ev->event_id==MPV_EVENT_SHUTDOWN||ev->event_id==MPV_EVENT_END_FILE) break;
            Sleep(3);
        }
        if(!ready){
            const char *keys[]={"time-pos","seeking","vo-configured",
                "video-frame-info/dolby-vision-el-associated","video-frame-info/dolby-vision-layered-source",
                "video-frame-info/dolby-vision-bl-decoder","video-frame-info/dolby-vision-el-decoder",
                "video-frame-info/dolby-vision-bl-decoder-surface","video-frame-info/dolby-vision-el-decoder-surface",
                "video-frame-info/dolby-vision-bl-transfer","video-frame-info/dolby-vision-el-transfer",NULL};
            for(int k=0;keys[k];k++){char *v=mpv_get_property_string(m,keys[k]);fprintf(stderr,"%s=%s\n",keys[k],v?v:"missing");mpv_free(v);}
        }
        CHECK(ready);
    }
    rc=0;
done:
    if (render && m) {
        const char *stop[] = {"stop", NULL};
        mpv_command_async(m, 999, stop);
        uint64_t deadline = GetTickCount64()+4000;
        while(GetTickCount64()<deadline) {
            if(mpv_render_context_update(render)&MPV_RENDER_UPDATE_FRAME) {
                mpv_d3d11_fbo fbo={dst};int block=0;
                mpv_render_param rp[]={{MPV_RENDER_PARAM_D3D11_FBO,&fbo},{MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME,&block},{0}};
                mpv_render_context_render(render,rp);
            }
            mpv_event *ev=mpv_wait_event(m,0);
            if(ev->event_id==MPV_EVENT_END_FILE||ev->event_id==MPV_EVENT_SHUTDOWN)break;
            Sleep(3);
        }
    }
    if(render)mpv_render_context_free(render);
    if(m)mpv_terminate_destroy(m);
    if(staging)ID3D11Texture2D_Release(staging);
    if(dst)ID3D11Texture2D_Release(dst);
    if(ctx)ID3D11DeviceContext_Release(ctx);
    if(dev)ID3D11Device_Release(dev);
    return rc;
}
