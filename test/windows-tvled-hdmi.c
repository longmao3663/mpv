/* SPDX-License-Identifier: GPL-2.0-or-later
 * Experimental same-device native D3D11 TV-led submission lab.
 * Default build DISARMS all live HDMI. Mock and offscreen modes never create
 * a window, enter fullscreen, or request a display change.
 * No NVAPI SET or display configuration setter exists in this child.
 */
#define main tvled_readback_main
#include "windows-tvled-fel.c"
#undef main
#include <dxgi1_5.h>
#include <ctype.h>
#include "windows-tvled-dpi.h"
#include "windows-tvled-lease.h"
/* Published QA build: hard-disarmed, including when supplied a build flag.
 * Keep the physical-path source for review; never enable live output here. */
#undef TVLED_EXPERIMENTAL_LIVE
#define TVLED_EXPERIMENTAL_LIVE 0

enum { MAX_LINE=1024 };
struct target_id {
    LUID adapter;
    UINT32 source,target,display;
    char gdi[64];
    wchar_t monitor_path[128];
    uint64_t deadline;
    UINT32 width,height,refresh_n,refresh_d;
    POINTL origin;
    DISPLAYCONFIG_VIDEO_SIGNAL_INFO signal;
    DISPLAYCONFIG_ROTATION rotation;
    DISPLAYCONFIG_SCALING scaling;
};
struct io_guard {
    HANDLE pipe;
    char nonce[65];
    struct target_id target;
    bool mock, first;
};
struct sink {
    IDXGISwapChain1 *sc;
    IDXGIOutput *monitor;
    HWND hwnd;
    struct io_guard *guard;
    bool physical, verify_copy, failed, carrier_prepared, notice_ok, ack_checked, ack_ok;
    struct tvled_lease lease;
    unsigned width,height;
    unsigned presented, verified, committed_frames, fault;
    uint64_t surface_generation;
};
static bool token_ok(const char *p) {
    if(strlen(p)<32||strlen(p)>64)return false;
    for(;*p;p++)if(!isxdigit((unsigned char)*p))return false;
    return true;
}
static bool send_line(struct io_guard *g,const char *code,const char *suffix) {
    if(!g || !g->pipe)return true;
    char buf[MAX_LINE];DWORD n=0;
    int len=snprintf(buf,sizeof(buf),"%s %s%s%s\n",code,g->nonce,suffix?" ":"",suffix?suffix:"");
    return len>0&&len<(int)sizeof(buf)&&WriteFile(g->pipe,buf,len,&n,NULL)&&n==(DWORD)len;
}
static bool read_line(struct io_guard *g,char out[MAX_LINE],uint64_t until) {
    unsigned len=0;
    for(;GetTickCount64()<until;){
        DWORD queued=0;if(!PeekNamedPipe(g->pipe,NULL,0,NULL,&queued,NULL))return false;
        if(!queued){Sleep(5);continue;}
        char c=0;DWORD n=0;
        if(!ReadFile(g->pipe,&c,1,&n,NULL)||n!=1)return false;
        if(c=='\n'){out[len]=0;return len!=0;}
        if(c<' '||c>'~'||len+1>=MAX_LINE)return false;
        out[len++]=c;
    }return false;
}
static bool armed(struct io_guard *g,const char *path,const char *nonce,bool mock) {
    if(!token_ok(nonce)||strncmp(path,"\\\\.\\pipe\\",9))return false;
    memcpy(g->nonce,nonce,strlen(nonce)+1);g->mock=mock;
    if(!WaitNamedPipeA(path,4000))return false;
    HANDLE h=CreateFileA(path,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(h==INVALID_HANDLE_VALUE)return false;
    g->pipe=h;
    char line[MAX_LINE],kind[8],proof[65],gdi[64],extra;unsigned hi,lo,source,target,did;
    unsigned long long deadline;
    if(!read_line(g,line,GetTickCount64()+5000))return false;
    if(sscanf(line,"%7s %64s %8x %8x %u %u %u %63s %llu %c",kind,proof,&hi,&lo,&source,&target,&did,gdi,&deadline,&extra)!=9||
       strcmp(kind,"ARM")||strcmp(proof,nonce)||!did||strncmp(gdi,"\\\\.\\DISPLAY",11)||
       deadline<=GetTickCount64()||deadline-GetTickCount64()>15000)return false;
    g->target=(struct target_id){.adapter={(DWORD)lo,(LONG)hi},.source=source,.target=target,.display=did,.deadline=deadline};
    memcpy(g->target.gdi,gdi,strlen(gdi)+1);
    return true;
}
static bool send_ready(struct io_guard *g) {
    const struct target_id *t=&g->target;char body[256];
    snprintf(body,sizeof(body),"%08lX %08lX %u %u %u %s",
             (unsigned long)(DWORD)t->adapter.HighPart,(unsigned long)t->adapter.LowPart,
             t->source,t->target,t->display,t->gdi);
    return send_line(g,"READY",body);
}
static bool stopped(struct sink *s,enum tvled_reason reason) {
    tvled_stop(&s->lease,reason);
    if (tvled_claim_stop_notice(&s->lease)) {
        s->notice_ok = !s->guard || send_line(s->guard,"STOP_REQUIRED",tvled_reason_name(s->lease.reason));
        fprintf(stderr,"v6 stop-latched t=%llu reason=%s notice=%d frames=%u\n",
                (unsigned long long)GetTickCount64(),tvled_reason_name(s->lease.reason),
                s->notice_ok,s->presented);
    }
    return false;
}
static bool pump_window(struct sink *s) {
    if(s->lease.phase>=TVLED_STOPPING)return false;
    if(!s->physical)return true;
    MSG m;while(PeekMessageW(&m,NULL,0,0,PM_REMOVE)){
        if(m.message==WM_QUIT)return stopped(s,TVLED_USER_STOP);
        TranslateMessage(&m);DispatchMessageW(&m);
        if(s->lease.phase>=TVLED_STOPPING)return false;
    }
    if((GetAsyncKeyState(VK_ESCAPE)&0x8000)!=0)return stopped(s,TVLED_USER_STOP);
    return true;
}
// Reserve time for the orderly mode-off handshake, before the independent
// absolute deadline. The safety sentinel remains authoritative on failure.
static uint64_t render_until(const struct io_guard *g) {
    return g->target.deadline>3000?g->target.deadline-3000:0;
}
static bool ongoing(struct sink *s) {
    if(s->failed||!pump_window(s))return false;
    if(!s->guard)return true;
    struct io_guard *g=s->guard;DWORD n=0;
    if(GetTickCount64()>=render_until(g))return stopped(s,TVLED_LEASE);
    if(!PeekNamedPipe(g->pipe,NULL,0,NULL,&n,NULL))return stopped(s,TVLED_IPC);
    // After PLAY, even a partial or unexpected inbound message stops output.
    if(n)return stopped(s,TVLED_USER_STOP);
    return true;
}
static bool luid_equal(LUID a,LUID b){return a.HighPart==b.HighPart&&a.LowPart==b.LowPart;}
static bool rates_equal(DISPLAYCONFIG_RATIONAL a, DISPLAYCONFIG_RATIONAL b) {
    return a.Denominator&&b.Denominator&&
           (uint64_t)a.Numerator*b.Denominator==(uint64_t)b.Numerator*a.Denominator;
}
static bool signal_equal(const DISPLAYCONFIG_VIDEO_SIGNAL_INFO *a,const DISPLAYCONFIG_VIDEO_SIGNAL_INFO *b) {
    return a->pixelRate==b->pixelRate&&rates_equal(a->hSyncFreq,b->hSyncFreq)&&
      rates_equal(a->vSyncFreq,b->vSyncFreq)&&a->activeSize.cx==b->activeSize.cx&&
      a->activeSize.cy==b->activeSize.cy&&a->totalSize.cx==b->totalSize.cx&&
      a->totalSize.cy==b->totalSize.cy&&a->videoStandard==b->videoStandard&&
      a->scanLineOrdering==b->scanLineOrdering;
}
static bool same_active_path(struct target_id *t,bool capture) {
    UINT32 pn=0,mn=0;
    if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&pn,&mn)!=ERROR_SUCCESS||
       pn>128||mn>512||!pn||!mn)return false;
    DISPLAYCONFIG_PATH_INFO *paths=calloc(pn,sizeof(*paths));DISPLAYCONFIG_MODE_INFO *modes=calloc(mn,sizeof(*modes));
    bool ok=false;if(!paths||!modes)goto done;
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&pn,paths,&mn,modes,NULL)!=ERROR_SUCCESS)goto done;
    // Single active path, no clone/ambiguous desktop compositing in this lab.
    if(pn!=1)goto done;
    DISPLAYCONFIG_PATH_INFO *p=&paths[0];
    if(!luid_equal(t->adapter,p->sourceInfo.adapterId)||!luid_equal(t->adapter,p->targetInfo.adapterId)||
       t->source!=p->sourceInfo.id||t->target!=p->targetInfo.id)goto done;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn={.header={.type=DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
        .size=sizeof(sn),.adapterId=t->adapter,.id=t->source}};
    DISPLAYCONFIG_TARGET_DEVICE_NAME tn={.header={.type=DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,
        .size=sizeof(tn),.adapterId=t->adapter,.id=t->target}};
    if(DisplayConfigGetDeviceInfo(&sn.header)!=ERROR_SUCCESS||DisplayConfigGetDeviceInfo(&tn.header)!=ERROR_SUCCESS||
       !tn.monitorDevicePath[0])goto done;
    char gdi[64];if(!WideCharToMultiByte(CP_UTF8,0,sn.viewGdiDeviceName,-1,gdi,sizeof(gdi),NULL,NULL)||
       strcmp(gdi,t->gdi))goto done;
    UINT32 mode_idx=p->sourceInfo.modeInfoIdx,target_idx=p->targetInfo.modeInfoIdx;
    if(mode_idx>=mn||target_idx>=mn||modes[mode_idx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE||
       modes[target_idx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET||
       !luid_equal(modes[mode_idx].adapterId,t->adapter)||modes[mode_idx].id!=t->source||
       !luid_equal(modes[target_idx].adapterId,t->adapter)||modes[target_idx].id!=t->target||
       p->targetInfo.rotation!=DISPLAYCONFIG_ROTATION_IDENTITY||
       !p->targetInfo.refreshRate.Numerator||!p->targetInfo.refreshRate.Denominator||
       p->targetInfo.outputTechnology!=DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI)goto done;
    DISPLAYCONFIG_SOURCE_MODE *sm=&modes[mode_idx].sourceMode;
    const DISPLAYCONFIG_VIDEO_SIGNAL_INFO *signal=&modes[target_idx].targetMode.targetVideoSignalInfo;
    const DISPLAYCONFIG_2DREGION *active=&signal->activeSize;
    // Reject GPU scaling or a changed physical HDMI timing: all carrier pixels
    // must correspond to exactly one native output pixel.
    if(sm->width!=active->cx||sm->height!=active->cy)goto done;
    if(capture){
        wcscpy(t->monitor_path,tn.monitorDevicePath);
        t->width=sm->width;t->height=sm->height;
        t->origin=sm->position;t->signal=*signal;
        t->rotation=p->targetInfo.rotation;t->scaling=p->targetInfo.scaling;
        t->refresh_n=p->targetInfo.refreshRate.Numerator;t->refresh_d=p->targetInfo.refreshRate.Denominator;
    }else if(wcscmp(t->monitor_path,tn.monitorDevicePath)||t->width!=sm->width||t->height!=sm->height||
       t->origin.x!=sm->position.x||t->origin.y!=sm->position.y||
       t->rotation!=p->targetInfo.rotation||t->scaling!=p->targetInfo.scaling||
       !signal_equal(&t->signal,signal)||
       (uint64_t)t->refresh_n*p->targetInfo.refreshRate.Denominator!=
       (uint64_t)t->refresh_d*p->targetInfo.refreshRate.Numerator)goto done;
    ok=true;
done:free(paths);free(modes);return ok;
}
/* NVAPI public SDK ABI, same layout as the read-only preflight. Only GET. */
struct nv_hdr_get {
    uint32_t version,cmd,mode,type;
    uint16_t mastering[12];
    uint32_t format,range,bpc;
};
_Static_assert(sizeof(struct nv_hdr_get)==52,"NV_HDR_COLOR_DATA_V2");
struct nv_color_get {
    uint32_t version;
    uint16_t size;
    uint8_t cmd,pad;
    uint8_t format,colorimetry,range,pad2;
    uint32_t bpc,policy,depth;
};
_Static_assert(sizeof(struct nv_color_get)==24 && offsetof(struct nv_color_get,format)==8 &&
               offsetof(struct nv_color_get,bpc)==12,"NV_COLOR_DATA_V5");
typedef void *(__cdecl *nv_query)(uint32_t);
/* Windows SDK wingdi.h 10.0.26100, GET_ADVANCED_COLOR_INFO_2 = 15.
 * Local GET-only ABI for toolchains that predate this public SDK struct.
 * Flags: active=bit1, limited-by-policy=bit3, HDR user=bit5, WCG user=bit7.
 */
struct adv2_get {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    uint32_t flags, encoding, bpc, active_mode;
};
_Static_assert(sizeof(struct adv2_get)==36 && offsetof(struct adv2_get,flags)==20,
               "DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2");
enum nv_expect { NV_PREPARED, NV_DV_ACTIVE, NV_DISARMED };
static bool desktop_rgb8_sdr(const struct target_id *t) {
    struct adv2_get a={.header={.type=(DISPLAYCONFIG_DEVICE_INFO_TYPE)15,
        .size=sizeof(a),.adapterId=t->adapter,.id=t->target}};
    // HDR off alone is not SDR: WCG independently keeps FP16 scRGB active.
    return DisplayConfigGetDeviceInfo(&a.header)==ERROR_SUCCESS&&
        tvled_sdr_rgb8(a.flags,a.active_mode,a.encoding,a.bpc);
}
static bool nv_check(struct target_id *t,enum nv_expect expect) {
    HMODULE dll=LoadLibraryExW(L"nvapi64.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!dll)return false;
    nv_query q=(nv_query)(void*)GetProcAddress(dll,"nvapi_QueryInterface");
    bool ok=false;
    if(!q)goto done;
    int (__cdecl *init)(void)=q(0x0150e828),(__cdecl *unload)(void)=q(0xd22bdd7e);
    int (__cdecl *display_id)(const char*,uint32_t*)=q(0xae457190);
    int (__cdecl *get_hdr)(uint32_t,struct nv_hdr_get*)=q(0x351da224);
    int (__cdecl *get_color)(uint32_t,struct nv_color_get*)=q(0x92f9d80d);
    if(!init||!unload||!display_id||!get_hdr||!get_color||init()!=0)goto done;
    uint32_t id=0;struct nv_hdr_get hdr={.version=sizeof(hdr)|(2u<<16),.cmd=0};
    struct nv_color_get color={.version=sizeof(color)|(5u<<16),.size=sizeof(color),.cmd=1};
    ok=display_id(t->gdi,&id)==0&&id==t->display&&get_hdr(id,&hdr)==0;
    if(expect==NV_DISARMED){
        // Once a mode-off acknowledgement arrives, do not require carrier
        // RGB8 anymore. The supervisor may already be restoring saved HDR10.
        ok=ok&&(hdr.mode==0||hdr.mode==2);
    }else{
        ok=ok&&get_color(id,&color)==0&&color.format==0&&color.colorimetry==0&&
            color.range==0&&color.bpc==2&&desktop_rgb8_sdr(t);
        ok=ok&&(expect==NV_PREPARED?hdr.mode==0:
            hdr.mode==7&&hdr.format==0&&hdr.range==0&&hdr.bpc==2);
    }
    unload();
done:FreeLibrary(dll);return ok;
}
static enum tvled_reason physical_coverage(struct sink *s) {
    if(!s->physical)return TVLED_NONE;
    BOOL fs=FALSE;IDXGIOutput *out=NULL;
    HRESULT result=IDXGISwapChain1_GetFullscreenState(s->sc,&fs,&out);
    DXGI_OUTPUT_DESC a={0},b={0};
    bool same=SUCCEEDED(result)&&fs&&out&&
        SUCCEEDED(IDXGIOutput_GetDesc(out,&a))&&
        SUCCEEDED(IDXGIOutput_GetDesc(s->monitor,&b))&&a.Monitor==b.Monitor&&
        a.AttachedToDesktop&&b.AttachedToDesktop&&!wcscmp(a.DeviceName,b.DeviceName);
    RELEASE(IDXGIOutput,out);
    if(!same)return TVLED_FULLSCREEN;
    if(!s->hwnd||!IsWindowVisible(s->hwnd)||IsIconic(s->hwnd)||
        GetAncestor(GetForegroundWindow(),GA_ROOT)!=s->hwnd)
        return TVLED_FOCUS;
    struct target_id *t=&s->guard->target;
    RECT client={0},window={0};
    MONITORINFO mi={.cbSize=sizeof(mi)};
    if(!tvled_is_pmv2()||MonitorFromWindow(s->hwnd,MONITOR_DEFAULTTONULL)!=a.Monitor||
       !GetClientRect(s->hwnd,&client)||!GetWindowRect(s->hwnd,&window)||
       !GetMonitorInfoW(a.Monitor,&mi)||!EqualRect(&a.DesktopCoordinates,&b.DesktopCoordinates)||
       !EqualRect(&a.DesktopCoordinates,&mi.rcMonitor)||!EqualRect(&window,&mi.rcMonitor))
        return TVLED_GEOMETRY;
    POINT p={client.left,client.top},q={client.right,client.bottom};
    if(!ClientToScreen(s->hwnd,&p)||!ClientToScreen(s->hwnd,&q)||
        !tvled_rect_exact(p.x,p.y,q.x,q.y,t->origin.x,t->origin.y,t->width,t->height)||
        p.x!=mi.rcMonitor.left||p.y!=mi.rcMonitor.top||
        q.x!=mi.rcMonitor.right||q.y!=mi.rcMonitor.bottom||
        t->width!=s->width||t->height!=s->height)
        return TVLED_GEOMETRY;
    if(GetWindow(s->hwnd,GW_CHILD)!=NULL)return TVLED_OCCLUDED;
    // A foreground check misses non-activating, always-on-top popups. Reject
    // visible overlapping windows above ours conservatively (false reject is safe).
    CURSORINFO ci={.cbSize=sizeof(ci)};
    if(!GetCursorInfo(&ci)||((ci.flags&CURSOR_SHOWING)&&PtInRect(&mi.rcMonitor,ci.ptScreenPos)))return TVLED_OCCLUDED;
    unsigned steps=0; // z-order may change while walking; never spin indefinitely
    for(HWND z=GetWindow(s->hwnd,GW_HWNDPREV);z;z=GetWindow(z,GW_HWNDPREV)){
        if(++steps>256)return TVLED_OCCLUDED;
        if(!IsWindowVisible(z)||IsIconic(z))continue;
        RECT zr={0},overlap={0};
        if(!GetWindowRect(z,&zr)||IntersectRect(&overlap,&mi.rcMonitor,&zr))return TVLED_OCCLUDED;
    }
    return TVLED_NONE;
}
static enum tvled_reason physical_check(struct sink *s,enum nv_expect expect) {
    if(!s->physical)return TVLED_NONE;
    enum tvled_reason r=physical_coverage(s);
    if(r!=TVLED_NONE)return r;
    if(!same_active_path(&s->guard->target,false))return TVLED_TOPOLOGY;
    if(!s->carrier_prepared||!nv_check(&s->guard->target,expect))return TVLED_TRANSPORT;
    return TVLED_NONE;
}
static bool exact(struct sink *s) {
    enum tvled_reason r=physical_check(s,NV_DV_ACTIVE);
    return r==TVLED_NONE?true:stopped(s,r);
}
static bool await_play(struct sink *s) {
    struct io_guard *g=s->guard;
    if(!g)return true;
    const uint64_t until=render_until(g);
    char line[MAX_LINE],want[MAX_LINE];
    snprintf(want,sizeof(want),"PLAY %s",g->nonce);
    // READY is a hold, NOT permission to submit. Keep pumping the actual
    // window and watching coverage while the supervisor switches signaling.
    // Don't require mode0 during that transition or issue new color setters.
    while(GetTickCount64()<until) {
        if(!pump_window(s))return false;
        enum tvled_reason r=physical_coverage(s);
        if(r!=TVLED_NONE)return stopped(s,r);
        DWORD n=0;
        if(!PeekNamedPipe(g->pipe,NULL,0,NULL,&n,NULL))return stopped(s,TVLED_IPC);
        if(n){
            if(!read_line(g,line,until))return stopped(s,TVLED_IPC);
            if(strcmp(line,want))return stopped(s,TVLED_USER_STOP);
            return true;
        }
        Sleep(5);
    }
    return stopped(s,TVLED_LEASE);
}
static LRESULT CALLBACK test_wnd(HWND w,UINT m,WPARAM a,LPARAM b){
    if(m==WM_NCCREATE){
        const CREATESTRUCTW *cs=(const CREATESTRUCTW*)b;
        SetWindowLongPtrW(w,GWLP_USERDATA,(LONG_PTR)cs->lpCreateParams);
    }
    struct sink *s=(struct sink*)GetWindowLongPtrW(w,GWLP_USERDATA);
    if(s){
        // Class has no background brush, child windows, OSD, UI or cursor.
        // Hide only this window's pointer; do not alter global ShowCursor count.
        if(m==WM_SETCURSOR && LOWORD(b)==HTCLIENT){SetCursor(NULL);return TRUE;}
        if(m==WM_ERASEBKGND)return 1;
        if(m==WM_PAINT){PAINTSTRUCT ps;BeginPaint(w,&ps);EndPaint(w,&ps);return 0;}
        if(m==WM_CLOSE||(m==WM_KEYDOWN&&a==VK_ESCAPE)){
            stopped(s,TVLED_USER_STOP);return 0; // keep carrier until disarm/timeout
        }
        if(s->lease.phase>=TVLED_READY&&s->lease.phase<TVLED_STOPPING){
            if(m==WM_ACTIVATEAPP&&!a)stopped(s,TVLED_FOCUS);
            if(m==WM_SIZE&&(a==SIZE_MINIMIZED||LOWORD(b)!=s->width||HIWORD(b)!=s->height))
                stopped(s,a==SIZE_MINIMIZED?TVLED_FOCUS:TVLED_GEOMETRY);
            if(m==WM_DPICHANGED)stopped(s,TVLED_GEOMETRY);
        }
    }
    return DefWindowProcW(w,m,a,b);
}
static bool set_up_swap(struct output *o,struct sink *s,unsigned w,unsigned h) {
    IDXGIDevice *dx=NULL;IDXGIAdapter *adapter=NULL;IDXGIFactory2 *factory=NULL;
    IDXGISwapChain3 *sc3=NULL;IDXGISwapChain4 *sc4=NULL;IDXGIOutput *out=NULL;
    ID3D11Device *d=o->dx->device;bool ok=false;
    FAIL(!tvled_prepare(&s->lease,1));
    s->width=w;s->height=h;
    DXGI_SWAP_CHAIN_DESC1 desc={.Width=w,.Height=h,.Format=DXGI_FORMAT_R8G8B8A8_UNORM,
       .SampleDesc={1,0},.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT,.BufferCount=2,
       .Scaling=DXGI_SCALING_STRETCH,.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,.AlphaMode=DXGI_ALPHA_MODE_IGNORE};
    HR(ID3D11Device_QueryInterface(d,&IID_IDXGIDevice,(void**)&dx));
    HR(IDXGIDevice_GetAdapter(dx,&adapter));HR(IDXGIAdapter_GetParent(adapter,&IID_IDXGIFactory2,(void**)&factory));
    if(!s->physical){
        HR(IDXGIFactory2_CreateSwapChainForComposition(factory,(IUnknown*)d,&desc,NULL,&s->sc));
    }else{
        FAIL(!TVLED_EXPERIMENTAL_LIVE||!s->guard||s->guard->mock||!tvled_is_pmv2());
        struct target_id *t=&s->guard->target;
        DXGI_ADAPTER_DESC ad={0};
        HR(IDXGIAdapter_GetDesc(adapter,&ad));
        FAIL(ad.VendorId!=0x10de||!luid_equal(ad.AdapterLuid,t->adapter)||
             !same_active_path(t,true)||!nv_check(t,NV_PREPARED));
        DXGI_OUTPUT_DESC od={0};
        for(UINT i=0;IDXGIAdapter_EnumOutputs(adapter,i,&out)==S_OK;i++){
            char name[64]={0};
            if(SUCCEEDED(IDXGIOutput_GetDesc(out,&od))&&WideCharToMultiByte(CP_UTF8,0,od.DeviceName,-1,name,64,NULL,NULL)&&
               !strcmp(name,t->gdi)&&od.AttachedToDesktop){s->monitor=out;out=NULL;break;}
            RELEASE(IDXGIOutput,out);
        }
        if(!s->monitor){
            fprintf(stderr,"admission: no attached DXGI output matching GDI '%s' on the admitted NVIDIA adapter\n",t->gdi);
            goto done;
        }
        DEVMODEW dm={.dmSize=sizeof(dm)};
        FAIL(!EnumDisplaySettingsExW(od.DeviceName,ENUM_CURRENT_SETTINGS,&dm,0));
        long dw=od.DesktopCoordinates.right-od.DesktopCoordinates.left;
        long dh=od.DesktopCoordinates.bottom-od.DesktopCoordinates.top;
        fprintf(stderr,"admission: PMv2=%d GDI=%ls desktop=%ldx%ld physical=%lux%lu DisplayConfig=%ux%u carrier=%ux%u\n",
          tvled_is_pmv2(),od.DeviceName,dw,dh,(unsigned long)dm.dmPelsWidth,(unsigned long)dm.dmPelsHeight,
          t->width,t->height,w,h);
        FAIL(dw!=(long)w||dh!=(long)h||dm.dmPelsWidth!=w||dm.dmPelsHeight!=h||
             t->width!=w||t->height!=h);
        FAIL(!ongoing(s));
        const wchar_t *class=L"YU_TVLED_EXPERIMENTAL";
        WNDCLASSW wc={.lpfnWndProc=test_wnd,.hInstance=GetModuleHandleW(NULL),.lpszClassName=class};
        FAIL(!RegisterClassW(&wc));
        s->hwnd=CreateWindowExW(0,class,L"Experimental DV (Escape exits)",WS_POPUP|WS_VISIBLE,
             od.DesktopCoordinates.left,od.DesktopCoordinates.top,w,h,NULL,NULL,wc.hInstance,s);
        FAIL(!s->hwnd);
        SetCursor(NULL);
        RECT client={0};
        FAIL(!tvled_is_pmv2()||!GetClientRect(s->hwnd,&client)||
             client.right-client.left!=(LONG)w||client.bottom-client.top!=(LONG)h||
             MonitorFromWindow(s->hwnd,MONITOR_DEFAULTTONULL)!=od.Monitor);
        HR(IDXGIFactory2_MakeWindowAssociation(factory,s->hwnd,DXGI_MWA_NO_ALT_ENTER));
        HR(IDXGIFactory2_CreateSwapChainForHwnd(factory,(IUnknown*)d,s->hwnd,&desc,NULL,s->monitor,&s->sc));
        HR(IDXGISwapChain1_QueryInterface(s->sc,&IID_IDXGISwapChain3,(void**)&sc3));
        UINT support=0;
        HR(IDXGISwapChain3_CheckColorSpaceSupport(sc3,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,&support));
        FAIL(!(support&DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT));

        // Only after supervised ARM; never request a custom refresh/mode.
        HR(IDXGISwapChain1_SetFullscreenState(s->sc,TRUE,s->monitor));
        HR(IDXGISwapChain1_ResizeBuffers(s->sc,0,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0));
        BOOL fullscreen=FALSE;
        IDXGIOutput *fsoutput=NULL;
        HRESULT fs=IDXGISwapChain1_GetFullscreenState(s->sc,&fullscreen,&fsoutput);
        DXGI_OUTPUT_DESC fsdesc={0};
        bool same=SUCCEEDED(fs)&&fullscreen&&fsoutput&&
            SUCCEEDED(IDXGIOutput_GetDesc(fsoutput,&fsdesc))&&fsdesc.Monitor==od.Monitor&&
            !wcscmp(fsdesc.DeviceName,od.DeviceName);
        RELEASE(IDXGIOutput,fsoutput);
        ID3D11Texture2D *buffer=NULL;D3D11_TEXTURE2D_DESC b={0};
        HRESULT br=IDXGISwapChain1_GetBuffer(s->sc,0,&IID_ID3D11Texture2D,(void**)&buffer);
        if(SUCCEEDED(br)&&buffer)ID3D11Texture2D_GetDesc(buffer,&b);
        RELEASE(ID3D11Texture2D,buffer);
        FAIL(!same||FAILED(br)||b.Width!=w||b.Height!=h||
             b.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||b.SampleDesc.Count!=1||!same_active_path(t,false));
        FAIL(!ongoing(s)||!nv_check(t,NV_PREPARED)||physical_coverage(s)!=TVLED_NONE);
        // Configure the FINAL native RGB8 swapchain, while desktop is SDR and
        // NV mode is still 0. Never repeat these setters after sending READY.
        HR(IDXGISwapChain3_SetColorSpace1(sc3,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709));
        HR(IDXGISwapChain1_QueryInterface(s->sc,&IID_IDXGISwapChain4,(void**)&sc4));
        HR(IDXGISwapChain4_SetHDRMetaData(sc4,DXGI_HDR_METADATA_TYPE_NONE,0,NULL));
        s->carrier_prepared=true;
    }
    FAIL(!tvled_ready(&s->lease,physical_check(s,NV_PREPARED)));
    if(s->guard) {
        if(!send_ready(s->guard)){stopped(s,TVLED_IPC);goto done;}
        FAIL(!await_play(s));
    }
    // An explicit PLAY + actual mode7 is mandatory on the physical path.
    FAIL(!tvled_activate(&s->lease,true,physical_check(s,NV_DV_ACTIVE)));
    ok=true;
done:if(!ok)stopped(s,TVLED_RENDER); // revoke before COM unwind
    RELEASE(IDXGIOutput,out);RELEASE(IDXGISwapChain4,sc4);RELEASE(IDXGISwapChain3,sc3);
    RELEASE(IDXGIFactory2,factory);RELEASE(IDXGIAdapter,adapter);RELEASE(IDXGIDevice,dx);return ok;
}
static bool verify_copy(struct output *o,ID3D11Texture2D *pack,ID3D11Texture2D *back,unsigned w,unsigned h){
    ID3D11Texture2D *a=NULL,*b=NULL;D3D11_MAPPED_SUBRESOURCE x={0},y={0};bool ok=false;
    ID3D11Device *d=o->dx->device;ID3D11DeviceContext *c=o->ctx;
    D3D11_TEXTURE2D_DESC t;ID3D11Texture2D_GetDesc(pack,&t);
    t.Usage=D3D11_USAGE_STAGING;t.BindFlags=0;t.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    HR(ID3D11Device_CreateTexture2D(d,&t,NULL,&a));HR(ID3D11Device_CreateTexture2D(d,&t,NULL,&b));
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)a,(ID3D11Resource*)pack);
    ID3D11DeviceContext_CopyResource(c,(ID3D11Resource*)b,(ID3D11Resource*)back);
    HR(ID3D11DeviceContext_Map(c,(ID3D11Resource*)a,0,D3D11_MAP_READ,0,&x));
    HR(ID3D11DeviceContext_Map(c,(ID3D11Resource*)b,0,D3D11_MAP_READ,0,&y));
    for(unsigned i=0;i<h;i++)FAIL(memcmp((uint8_t*)x.pData+i*x.RowPitch,(uint8_t*)y.pData+i*y.RowPitch,w*4));
    ok=true;
done:if(x.pData)ID3D11DeviceContext_Unmap(c,(ID3D11Resource*)a,0);
    if(y.pData)ID3D11DeviceContext_Unmap(c,(ID3D11Resource*)b,0);
    RELEASE(ID3D11Texture2D,a);RELEASE(ID3D11Texture2D,b);return ok;
}
// Dispatch is asynchronous. For the first packed carrier only, require GPU
// completion (no CPU pixel readback) before publishing READY. Subsequent
// CopyResource and Present are ordered on the same immediate context.
static bool first_pack_complete(struct output *o,struct sink *s) {
    ID3D11Query *q=NULL;
    D3D11_QUERY_DESC desc={.Query=D3D11_QUERY_EVENT};
    if(FAILED(ID3D11Device_CreateQuery(o->dx->device,&desc,&q)))return false;
    ID3D11DeviceContext_End(o->ctx,(ID3D11Asynchronous*)q);
    ID3D11DeviceContext_Flush(o->ctx);
    const uint64_t until=GetTickCount64()+1000;
    bool ok=false;
    while(GetTickCount64()<until && ongoing(s)){
        BOOL completed=FALSE;
        HRESULT r=ID3D11DeviceContext_GetData(o->ctx,(ID3D11Asynchronous*)q,&completed,sizeof(completed),D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if(r==S_OK && completed){ok=true;break;}
        if(r!=S_FALSE)break;
        Sleep(1);
    }
    if(!ok)stopped(s,TVLED_RENDER);
    RELEASE(ID3D11Query,q);return ok;
}
static bool submit(struct output *o,ID3D11Texture2D *pack,unsigned w,unsigned h,int64_t pts,unsigned count){
    struct sink *s=o->sink;ID3D11Texture2D *back=NULL;bool ok=false;
    D3D11_TEXTURE2D_DESC src={0},dst={0};DXGI_SWAP_CHAIN_DESC1 sc={0};
    FAIL(!pack||!count||count>5||!o->epoch||!o->picture||!ongoing(s));
    ID3D11Texture2D_GetDesc(pack,&src);
    FAIL(src.Width!=w||src.Height!=h||src.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||
         src.SampleDesc.Count!=1||src.MipLevels!=1);
    if(!s->sc){FAIL(!first_pack_complete(o,s));}
    if(!s->sc)fprintf(stderr,"v6 GPU-complete prepared packed first-frame epoch=%" PRIu64 " picture=%" PRIu64 " pts=%" PRId64 " dims=%ux%u packets=%u; zero overlays\n",o->epoch,o->picture,pts,w,h,count);
    if(!s->sc){FAIL(!set_up_swap(o,s,w,h));s->surface_generation=1;}
    if(s->fault==3){stopped(s,TVLED_STALE);goto done;}
    FAIL(!ongoing(s));
    FAIL(!tvled_frame_begin(&s->lease,s->surface_generation,o->epoch,o->picture,
                            pts,count>0,physical_check(s,NV_DV_ACTIVE)));
    HR(IDXGISwapChain1_GetDesc1(s->sc,&sc));
    FAIL(sc.Width!=w||sc.Height!=h||sc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||sc.SampleDesc.Count!=1);
    HR(IDXGISwapChain1_GetBuffer(s->sc,0,&IID_ID3D11Texture2D,(void**)&back));
    ID3D11Texture2D_GetDesc(pack,&src);ID3D11Texture2D_GetDesc(back,&dst);
    FAIL(src.Width!=w||src.Height!=h||dst.Width!=w||dst.Height!=h||
       src.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||dst.Format!=src.Format||
       src.SampleDesc.Count!=1||dst.SampleDesc.Count!=1||src.MipLevels!=1||dst.MipLevels!=1);
    // Direct copy, no extra renderer/compositor/OSD in the app after pack.
    ID3D11DeviceContext_CopyResource(o->ctx,(ID3D11Resource*)back,(ID3D11Resource*)pack);
    if(s->verify_copy){FAIL(s->physical||!verify_copy(o,pack,back,w,h));s->verified++;}
    RELEASE(ID3D11Texture2D,back);
    FAIL(!ongoing(s)||!exact(s));
    HRESULT pr=s->fault==1?DXGI_STATUS_OCCLUDED:s->fault==2?DXGI_ERROR_DEVICE_REMOVED:
        IDXGISwapChain1_Present(s->sc,s->physical?1:0,0);
    // Fault inputs are synthetic negative tests; they never call Present.
    // DXGI_STATUS_OCCLUDED is success-coded but is not presentation.
    if(pr==DXGI_STATUS_OCCLUDED){stopped(s,TVLED_OCCLUDED);goto done;}
    if(pr==DXGI_ERROR_DEVICE_REMOVED||pr==DXGI_ERROR_DEVICE_RESET||
       FAILED(ID3D11Device_GetDeviceRemovedReason(o->dx->device))){
        stopped(s,TVLED_DEVICE_REMOVED);goto done;
    }
    FAIL(!ongoing(s));
    FAIL(!tvled_frame_presented(&s->lease,pr==S_OK,physical_check(s,NV_DV_ACTIVE)));
    s->presented++;
    ok=true;
done:if(!ok){s->failed=true;stopped(s,TVLED_RENDER);}
    RELEASE(ID3D11Texture2D,back);
    return ok;
}
static bool committed(struct output *o){
    struct sink *s=o->sink;
    // CB1 committed the matching metadata only after Present S_OK.
    if(!tvled_frame_commit(&s->lease))return false;
    s->committed_frames++;
    if(s->guard&&!s->guard->first){
        if(!send_line(s->guard,"FIRST_PRESENT",NULL))return false;
        s->guard->first=true;
    }
    return true;
}
static bool await_disarmed(struct sink *s) {
    struct io_guard *g=s->guard;
    if(!g||!s->lease.ready_sent)return true;
    const uint64_t now=GetTickCount64();
    uint64_t until=now+3000;
    if(until>g->target.deadline)until=g->target.deadline;
    if(!s->notice_ok)return false;
    char line[MAX_LINE],want[MAX_LINE],stop[MAX_LINE],play[MAX_LINE];
    snprintf(want,sizeof(want),"DISARMED %s",g->nonce);
    snprintf(stop,sizeof(stop),"STOP %s",g->nonce);
    snprintf(play,sizeof(play),"PLAY %s",g->nonce);
    // The guard now owns mode-off. Never reactivate on a queued PLAY.
    // A stale STOP/PLAY may be in flight; only a valid DISARMED concludes.
    while(GetTickCount64()<until){
        if(!read_line(g,line,until))return false;
        if(!strcmp(line,want))
            return !s->physical||(same_active_path(&g->target,false)&&
                                   nv_check(&g->target,NV_DISARMED));
        if(strcmp(line,stop)&&strcmp(line,play))return false;
    }
    return false;
}
static bool quiesce(struct sink *s,bool success){
    stopped(s,success?TVLED_NORMAL:TVLED_RENDER);
    if(!s->ack_checked){
        s->ack_checked=true;s->ack_ok=await_disarmed(s);
        fprintf(stderr,"v6 stop-ack t=%llu disarmed=%d before teardown\n",
                (unsigned long long)GetTickCount64(),s->ack_ok);
    }
    return s->ack_ok;
}
static bool end_run(struct output *o,bool success,bool final){
    struct sink *s=o->sink;
    if(success && final && s->physical) {
        uint64_t hold=GetTickCount64()+8000;
        if(hold>render_until(s->guard))hold=render_until(s->guard);
        while(GetTickCount64()<hold) {
            if(!ongoing(s)||!exact(s)){success=false;break;} Sleep(20);
        }
    }
    return quiesce(s,success)&&success;
}
static bool close_sink(struct sink *s,bool success){
    // Terminate frame admission BEFORE notifying supervisor. No more Present,
    // including ordinary or black frames, until independently restored.
    bool disarmed=quiesce(s,success);
    bool ok=tvled_close(&s->lease,disarmed);
    fprintf(stderr,"lease stopped: %s orderly_disarm=%d\n",
            tvled_reason_name(s->lease.reason),disarmed);

    if(s->sc&&s->physical){BOOL still=TRUE;
        // Never voluntarily expose a windowed carrier while mode7 is uncertain.
        // On failure no further Present; isolated guard/sentinel owns recovery.
        HRESULT leave=disarmed?IDXGISwapChain1_SetFullscreenState(s->sc,FALSE,NULL):E_ABORT;
        HRESULT check=IDXGISwapChain1_GetFullscreenState(s->sc,&still,NULL);
        ok=ok&&SUCCEEDED(leave)&&SUCCEEDED(check)&&!still;
    }
    RELEASE(IDXGISwapChain1,s->sc);RELEASE(IDXGIOutput,s->monitor);
    if(s->hwnd){if(!DestroyWindow(s->hwnd))ok=false;s->hwnd=NULL;}
    return ok;
}
static bool decode_poll(struct output *o){return ongoing(o->sink);}
int main(int argc,char **argv){
    // Establish the true pixel coordinate system before ANY display / D3D /
    // guard or window work. A 200% desktop must not appear as 1920x1080.
    if(!tvled_init_pmv2()){fputs("PMv2 process coordinate admission failed\n",stderr);return 4;}
    struct output o={0};struct io_guard guard={0};struct sink sink={0};
    pl_log log=NULL;ID3DBlob *bin=NULL,*err=NULL;FILE *shader=NULL;char *source=NULL;
    struct snap *snaps=NULL;unsigned frames=0,epochs=1;int rc=1;
    if(argc<5){fprintf(stderr,"usage: hdmi --offscreen|--offscreen-verify shader syntheticP7.mp4 frames\n"
            "or hdmi --guarded-hdmi|--guarded-mock shader syntheticP7.mp4 --guard-pipe name --nonce proof\n");return 2;}
    bool guarded=!strcmp(argv[1],"--guarded-hdmi")||!strcmp(argv[1],"--guarded-mock");
    if(guarded){
        sink.physical=!strcmp(argv[1],"--guarded-hdmi");
        if(sink.physical&&!TVLED_EXPERIMENTAL_LIVE){fputs("live HDMI disarmed at build time\n",stderr);return 3;}
        if(argc!=8||strcmp(argv[4],"--guard-pipe")||strcmp(argv[6],"--nonce"))return 2;
        if(!armed(&guard,argv[5],argv[7],!sink.physical)){fputs("guard ARM missing/invalid\n",stderr);goto done;}
        sink.guard=&guard;frames=sink.physical?6:2;
    }else{
        if(!strcmp(argv[1],"--offscreen-fault")){
            if(argc!=6)return 2;
            sink.fault=!strcmp(argv[5],"occluded")?1:!strcmp(argv[5],"removed")?2:!strcmp(argv[5],"stale")?3:0;
            if(!sink.fault)return 2;
        }else if(argc!=5|| (strcmp(argv[1],"--offscreen")&&strcmp(argv[1],"--offscreen-verify")))return 2;
        sink.verify_copy=!strcmp(argv[1],"--offscreen-verify");char *end=NULL;
        unsigned long n=strtoul(argv[4],&end,10);if(!end||*end||!n||n>6)return 2;
        frames=(unsigned)n;epochs=2; // prove seek/new metadata generation offscreen
    }
    FAIL(!(snaps=calloc(frames,sizeof(*snaps))));
    FAIL(!(shader=fopen(argv[2],"rb")));FAIL(fseek(shader,0,SEEK_END));long n=ftell(shader);
    FAIL(n<=0||n>65536||fseek(shader,0,SEEK_SET)||!(source=malloc(n))||fread(source,1,n,shader)!=(size_t)n);
    HRESULT c=D3DCompile(source,n,argv[2],NULL,NULL,"pack_reconstructed","cs_5_0",D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&bin,&err);
    if(err)fwrite(ID3D10Blob_GetBufferPointer(err),1,ID3D10Blob_GetBufferSize(err),stderr);
    FAIL(FAILED(c));
    log=pl_log_create(PL_API_VER,pl_log_params(.log_cb=pl_log_simple,.log_priv=stderr,.log_level=PL_LOG_WARN));
    o.dx=pl_d3d11_create(log,pl_d3d11_params(.allow_software=false));FAIL(!o.dx||o.dx->software);
    ID3D11Device_GetImmediateContext(o.dx->device,&o.ctx);
    HR(ID3D11Device_CreateComputeShader(o.dx->device,ID3D10Blob_GetBufferPointer(bin),ID3D10Blob_GetBufferSize(bin),NULL,&o.shader));
    o.renderer=pl_renderer_create(log,o.dx->gpu);o.bridge=dvbridge_create();FAIL(!o.renderer||!o.bridge);
    o.sink=&sink;o.present=submit;o.committed=committed;
    o.poll=decode_poll;o.end_run=end_run;
    bool ran=run(&o,argv[3],epochs,frames,snaps);
    if(sink.fault){
        FAIL(ran||sink.presented||sink.committed_frames||!sink.failed);
        printf("PASS injected fault=%u, no native present or metadata commit\n",sink.fault);rc=0;goto done;
    }
    FAIL(!ran||sink.presented!=epochs*frames||sink.committed_frames!=sink.presented);
    printf("PASS %u native Present S_OK, %u verify-copy frames, no app color processing after pack; %s\n",
          sink.presented,sink.verified,sink.physical?"guarded physical (not TV OSD proof)":"unattached swapchain, NO HDMI");
    rc=0;
done:
    if(!close_sink(&sink,rc==0))rc=1;
    if(guard.pipe){
        send_line(&guard,rc?"ERROR":"EXIT",rc?"RENDER_OR_ADMISSION":NULL);
        CloseHandle(guard.pipe);
    }
    free(snaps);if(shader)fclose(shader);free(source);RELEASE(ID3D10Blob,bin);RELEASE(ID3D10Blob,err);
    dvbridge_destroy(o.bridge);pl_renderer_destroy(&o.renderer);RELEASE(ID3D11ComputeShader,o.shader);
    RELEASE(ID3D11DeviceContext,o.ctx);pl_d3d11_destroy(&o.dx);pl_log_destroy(&log);return rc;
}
