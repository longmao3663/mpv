/* SPDX-License-Identifier: GPL-2.0-or-later
 * V8 experimental D3D11 TV-led child, ported from the private V7.7
 * preplay renderer (lab/windows-tvled-v77-preplay) and sharing V8's FEL transport implementation.
 * Default build DISARMS all live HDMI. Mock and offscreen modes never create
 * a window, enter fullscreen, or request a display change.
 * No NVAPI SET or display configuration setter exists in this child.
 */
#define TVLED_V8_DUAL_FILM 1
#define main tvled_readback_main
#include "windows-tvled-fel.c"
#undef main
#include <dxgi1_5.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <limits.h>
#include <ctype.h>
#include "windows-tvled-dpi.h"
#include "windows-tvled-lease.h"
#include "windows-tvled-ready.h"
#include "windows-tvled-overlay.h"
#include "windows-tvled-taskbar.h"
// Only the dedicated V8 build opts in. The existing V8 offline targets
// and the default player remain disarmed even under legacy build flags.
#ifndef TVLED_V8_GUARDED_RENDERER
#define TVLED_V8_GUARDED_RENDERER 0
#endif
#ifdef TVLED_V8_FEL_ORACLE
#error The synthetic oracle and the guarded renderer are separate targets.
#endif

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
    DISPLAYCONFIG_PIXELFORMAT source_fmt;
    DISPLAYCONFIG_SCANLINE_ORDERING path_scan;
    bool film,film_cc_granted,film_cc_verified,film_cc_stopped;
    uint8_t film_cc;
};
struct io_guard {
    HANDLE pipe;
    char nonce[65];
    struct target_id target;
    bool mock, first, native_authenticated, arm_granted, ipc_lost;
    HANDLE peer;
    DWORD peer_pid;
    uint64_t peer_birth, precheck_until, recovery_until;
};
#ifndef TVLED_V8_SHELL_EXPERIMENT
#define TVLED_V8_SHELL_EXPERIMENT 0
#endif
// Explicit local manual experiment. Public/default/ordinary player remains strict.
struct shell_taskbar_evidence {
    struct tvled_taskbar_preflight_facts facts;
    enum tvled_taskbar_preflight state;
    HWND tray,registered,shell;
    DWORD tray_pid,shell_pid;
    UINT edge;
    UINT_PTR shell_state;
};
enum mock_ready_case { MOCK_READY_STABLE, MOCK_READY_TRANSIENT, MOCK_READY_OVERLAP, MOCK_READY_TIMEOUT, MOCK_READY_STOP, MOCK_READY_NONRENDERING,
    MOCK_READY_TASKBAR_CLEAR, MOCK_READY_TASKBAR_MARK_FAIL, MOCK_READY_TASKBAR_REMAINS,
    MOCK_READY_ORDER_DIAGNOSTIC, MOCK_READY_ORDER_UNKNOWN, MOCK_READY_ORDER_FOREIGN,
    MOCK_READY_ORDER_FSE_DRIFT, MOCK_READY_SHELL_DIAGNOSTIC };
struct sink {
    enum mock_ready_case ready_mock;
    IDXGISwapChain1 *sc;
    IDXGIOutput *monitor;
    HWND hwnd;
    ITaskbarList2 *taskbar_list;
    struct tvled_taskbar_marker taskbar_marker;
    uint64_t taskbar_session;
    bool taskbar_com_initialized,taskbar_baseline_bound;
    struct shell_taskbar_evidence taskbar_baseline;
    struct io_guard *guard;
    bool physical, verify_copy, failed, carrier_prepared, notice_ok, ack_checked, ack_ok,film;
    bool film_clock_bound,film_clean_limit,film_cc_mismatch_mock;
    bool film_present_issued;
    // Distinguish actual driver submission from metadata/IPC acknowledgment.
    unsigned native_attempted, native_accepted;
    bool native_unknown;
    AVRational film_tb;
    int64_t film_pts0;
    uint64_t film_clock0;
    struct tvled_lease lease;
    unsigned width,height;
    unsigned presented, verified, committed_frames, fault;
    uint64_t surface_generation;
};
static bool token_ok(const char *p) {
    if(!p||strlen(p)<32||strlen(p)>64)return false;
    for(;*p;p++)if(!isxdigit((unsigned char)*p))return false;
    return true;
}
static uint64_t creation_time(HANDLE p) {
    FILETIME born, ended, kernel, user;
    if(!p||!GetProcessTimes(p,&born,&ended,&kernel,&user))return 0;
    return ((uint64_t)born.dwHighDateTime<<32)|born.dwLowDateTime;
}
static bool peer_live(const struct io_guard *g) {
    return g->mock||(!g->ipc_lost&&g->peer&&WaitForSingleObject(g->peer,0)==WAIT_TIMEOUT);
}
// A cancelled overlapped I/O must not retain stack storage. On a stalled
// cancellation keep the single heap request alive until process termination;
// invalidate this session permanently and never reactivate it.
struct pipe_request { OVERLAPPED op; char bytes[MAX_LINE]; };
static bool native_pipe_io(struct io_guard *g,bool write,char *buf,DWORD len,uint64_t until) {
    if(!peer_live(g)||!len||len>MAX_LINE||GetTickCount64()>=until)return false;
    struct pipe_request *q=calloc(1,sizeof(*q));if(!q)return false;
    q->op.hEvent=CreateEventW(NULL,TRUE,FALSE,NULL);
    if(!q->op.hEvent){free(q);return false;}
    if(write)memcpy(q->bytes,buf,len);
    DWORD n=0;
    BOOL done=write?WriteFile(g->pipe,q->bytes,len,&n,&q->op):ReadFile(g->pipe,q->bytes,len,&n,&q->op);
    bool pending=!done&&GetLastError()==ERROR_IO_PENDING;
    if(pending)while(peer_live(g)&&GetTickCount64()<until){
        uint64_t now=GetTickCount64(), left=until>now?until-now:0;
        if(WaitForSingleObject(q->op.hEvent,(DWORD)(left>50?50:left))==WAIT_OBJECT_0){
            done=GetOverlappedResult(g->pipe,&q->op,&n,FALSE);pending=false;break;
        }
    }
    if(pending){
        CancelIoEx(g->pipe,&q->op);
        if(WaitForSingleObject(q->op.hEvent,100)!=WAIT_OBJECT_0){g->ipc_lost=true;return false;}
    }
    bool ok=done&&n==len&&GetTickCount64()<until&&peer_live(g);
    if(ok&&!write)memcpy(buf,q->bytes,len);
    CloseHandle(q->op.hEvent);free(q);
    if(!ok)g->ipc_lost=true;
    return ok;
}
static bool send_line(struct io_guard *g,const char *code,const char *suffix) {
    if(!g || !g->pipe)return true;
    char buf[MAX_LINE];DWORD n=0;
    int len=snprintf(buf,sizeof(buf),"%s %s%s%s\n",code,g->nonce,suffix?" ":"",suffix?suffix:"");
    if(len<=0||len>=(int)sizeof(buf))return false;
    if(g->mock)return WriteFile(g->pipe,buf,len,&n,NULL)&&n==(DWORD)len;
    uint64_t limit=g->arm_granted?g->recovery_until:g->precheck_until;
    if(g->arm_granted&&(!strcmp(code,"CARRIER_READY")||!strcmp(code,"FIRST_PRESENT")))
        limit=g->target.deadline>3000?g->target.deadline-3000:0;
    uint64_t until=GetTickCount64()+500;if(until>limit)until=limit;
    return native_pipe_io(g,true,buf,(DWORD)len,until);
}
static bool read_line(struct io_guard *g,char out[MAX_LINE],uint64_t until) {
    unsigned len=0;
    for(;GetTickCount64()<until;){
        if(!peer_live(g))return false;
        DWORD queued=0;if(!PeekNamedPipe(g->pipe,NULL,0,NULL,&queued,NULL))return false;
        if(!queued){Sleep(5);continue;}
        char c=0;DWORD n=0;
        if(g->mock){if(!ReadFile(g->pipe,&c,1,&n,NULL)||n!=1)return false;}
        else if(!native_pipe_io(g,false,&c,1,until))return false;
        if(c=='\n'){out[len]=0;return len!=0;}
        if(c<' '||c>'~'||len+1>=MAX_LINE)return false;
        out[len++]=c;
    }return false;
}
// ARM bytes are parsed before the target is used. Keep every field bounded
// and reject signs, overflow, trailing tokens and already expired grants.
static bool arm_number(const char *s, unsigned radix, uint64_t limit, uint64_t *value)
{
    if (!*s) return false;
    uint64_t n = 0;
    for (; *s; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        else return false;
        if (d >= radix || n > (limit - d) / radix) return false;
        n = n * radix + d;
    }
    *value = n;
    return true;
}

static bool parse_arm(struct io_guard *g, char *line, uint64_t now)
{
    char *field[9], *cursor = line;
    for (unsigned i = 0; i < 9; i++) {
        field[i] = cursor;
        char *sep = strchr(cursor, ' ');
        if ((i < 8) != (sep != NULL) || !*cursor) return false;
        if (sep) {
            *sep = 0;
            cursor = sep + 1;
        }
    }
    if (strcmp(field[0], "ARM") || !token_ok(g->nonce) || strcmp(field[1], g->nonce))
        return false;
    uint64_t hi, lo, source, target, id, deadline, monitor;
    const char *gdi = field[7];
    if (strlen(field[2]) > 8 || strlen(field[3]) > 8 ||
        !arm_number(field[2], 16, UINT32_MAX, &hi) ||
        !arm_number(field[3], 16, UINT32_MAX, &lo) ||
        !arm_number(field[4], 10, UINT32_MAX, &source) ||
        !arm_number(field[5], 10, UINT32_MAX, &target) ||
        !arm_number(field[6], 10, UINT32_MAX, &id) || !id ||
        strncmp(gdi, "\\\\.\\DISPLAY", 11) || strlen(gdi) >= sizeof(g->target.gdi) ||
        !arm_number(gdi + 11, 10, UINT32_MAX, &monitor) || !monitor ||
        !arm_number(field[8], 10, UINT64_MAX, &deadline) ||
        deadline <= now || deadline - now > 15000) return false;

    g->target = (struct target_id){
        .adapter = {(DWORD)lo, (LONG)hi}, .source = source, .target = target,
        .display = id, .deadline = deadline,
    };
    memcpy(g->target.gdi, gdi, strlen(gdi) + 1);
    return true;
}

static bool same_active_path(struct target_id *t,bool capture);
static bool precheck_read_only(struct target_id *t);
static bool target_identity_equal(const struct target_id *a,const struct target_id *b) {
    return a->adapter.HighPart==b->adapter.HighPart&&a->adapter.LowPart==b->adapter.LowPart&&
        a->source==b->source&&a->target==b->target&&a->display==b->display&&!strcmp(a->gdi,b->gdi);
}
// Original ARM parser retained for nonphysical legacy mock only.
static bool parse_precheck(struct io_guard *g,char *line,uint64_t now) {
    if(g->native_authenticated||g->arm_granted||strncmp(line,"PRECHECK ",9))return false;
    char arm[MAX_LINE];
    int n=snprintf(arm,sizeof(arm),"ARM %s",line+9);
    if(n<=0||n>=(int)sizeof(arm))return false;
    if(!parse_arm(g,arm,now)||g->target.deadline-now>6000)return false;
    g->precheck_until=g->target.deadline;
    return true;
}
static bool parse_native_arm(struct io_guard *g,char *line,uint64_t now) {
    if(!g->native_authenticated||g->arm_granted||!g->precheck_until||now>=g->precheck_until)return false;
    char *last=strrchr(line,' ');
    uint64_t recovery;
    if(!last||!arm_number(last+1,10,UINT64_MAX,&recovery))return false;
    *last=0;
    struct io_guard parsed={0};memcpy(parsed.nonce,g->nonce,strlen(g->nonce)+1);
    if(!parse_arm(&parsed,line,now)||!target_identity_equal(&g->target,&parsed.target)||
       recovery<=parsed.target.deadline||recovery-parsed.target.deadline>8000||
       recovery-now>23000||parsed.target.deadline-now<=3000)return false;
    g->target.deadline=parsed.target.deadline;g->recovery_until=recovery;g->arm_granted=true;
    return true;
}
static bool format_identity(const struct target_id *t,char *body,size_t cap) {
    int n=snprintf(body,cap,"%08lX %08lX %u %u %u %s",
             (unsigned long)(DWORD)t->adapter.HighPart,(unsigned long)t->adapter.LowPart,
             t->source,t->target,t->display,t->gdi);
    return n>0&&(size_t)n<cap;
}
static bool armed(struct io_guard *g,const char *path,const char *nonce,bool mock,DWORD pid,uint64_t born) {
    if(!token_ok(nonce)||!path||strncmp(path,"\\\\.\\pipe\\",9))return false;
    memcpy(g->nonce,nonce,strlen(nonce)+1);g->mock=mock;
    if(!path[9]||strpbrk(path+9,"/\\:"))return false;
    if(!WaitNamedPipeA(path,4000))return false;
    if(!mock&&(!pid||!born))return false;
    HANDLE h=CreateFileA(path,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,
       FILE_ATTRIBUTE_NORMAL|SECURITY_SQOS_PRESENT|SECURITY_IDENTIFICATION|(mock?0:FILE_FLAG_OVERLAPPED),NULL);
    if(h==INVALID_HANDLE_VALUE)return false;
    g->pipe=h;
    char line[MAX_LINE];
    if(mock){
        if(!read_line(g,line,GetTickCount64()+5000)||!parse_arm(g,line,GetTickCount64()))return false;
        g->arm_granted=true;g->recovery_until=g->target.deadline;return true;
    }
    ULONG server=0;
    if(!GetNamedPipeServerProcessId(h,&server)||server!=pid)return false;
    g->peer=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
    if(!g->peer||creation_time(g->peer)!=born||!peer_live(g))return false;
    g->peer_pid=pid;g->peer_birth=born;
    if(!read_line(g,line,GetTickCount64()+5000)||!parse_precheck(g,line,GetTickCount64())||
       !precheck_read_only(&g->target)||GetTickCount64()>=g->precheck_until)return false;
    g->native_authenticated=true;
    char identity[256],body[384];
    uint64_t self_birth=creation_time(GetCurrentProcess());
    if(!self_birth||!format_identity(&g->target,identity,sizeof(identity)))return false;
    int n=snprintf(body,sizeof(body),"%s %lu %" PRIu64,identity,(unsigned long)GetCurrentProcessId(),self_birth);
    if(n<=0||n>=(int)sizeof(body)||!send_line(g,"PRECHECK_OK",body))return false;
    if(!read_line(g,line,g->precheck_until)||!parse_native_arm(g,line,GetTickCount64()))return false;
    return peer_live(g);
}
static bool send_ready(struct io_guard *g) {
    char body[256];
    return g->arm_granted&&format_identity(&g->target,body,sizeof(body))&&
        send_line(g,g->mock?"READY":"CARRIER_READY",body);
}
static bool stopped(struct sink *s,enum tvled_reason reason) {
    const bool new_stop=s->lease.phase<TVLED_STOPPING;
    tvled_stop(&s->lease,reason);
    if(s->guard&&s->film){s->guard->target.film_cc_stopped=true;s->guard->target.film_cc_verified=false;}
    if (new_stop && !s->lease.ready_sent && s->lease.phase == TVLED_STOPPING && s->physical)
        fprintf(stderr,"v7.1 pre-READY stop t=%llu reason=%s no mode7 permission\n",
                (unsigned long long)GetTickCount64(),tvled_reason_name(s->lease.reason));
    // A WindowProc may latch STOP during a blocking/re-entrant DXGI or COM
    // call. It is NOT a quiescent receipt until that call has returned.
    return false;
}
static void publish_stop_receipt(struct sink *s) {
    // Called only from quiesce on the single rendering thread after return
    // from its last local mode/Present operation. This freezes future
    // submissions; an already accepted Present may still be queued.
    // Owner may prepare SDR before CARRIER_READY; acknowledge native ARM
    // failures as well, without claiming hardware scanout has ceased.
    bool native_armed=s->guard&&!s->guard->mock&&s->guard->arm_granted;
    bool notice=native_armed?(s->lease.phase==TVLED_STOPPING&&!s->lease.stop_announced):
                              tvled_claim_stop_notice(&s->lease);
    if (notice) {
        s->lease.stop_announced=true;
        char body[128];
        snprintf(body,sizeof(body),"%s %u %u %u",tvled_reason_name(s->lease.reason),
             s->native_attempted,s->native_accepted,(unsigned)s->native_unknown);
        s->notice_ok = !s->guard || send_line(s->guard,"STOP_REQUIRED",
             native_armed?body:tvled_reason_name(s->lease.reason));
        fprintf(stderr,"v6 stop-latched t=%llu reason=%s notice=%d frames=%u\n",
                (unsigned long long)GetTickCount64(),tvled_reason_name(s->lease.reason),
                s->notice_ok,s->presented);
    }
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
    if(s->failed||!pump_window(s)){
        if(s->physical)fprintf(stderr,"v7.1 ongoing t=%llu failed=%d phase=%u reason=%s\n",
            (unsigned long long)GetTickCount64(),s->failed,(unsigned)s->lease.phase,
            tvled_reason_name(s->lease.reason));
        return false;
    }
    if(!s->guard)return true;
    struct io_guard *g=s->guard;DWORD n=0;
    if(GetTickCount64()>=render_until(g))return stopped(s,TVLED_LEASE);
    if(!peer_live(g)||!PeekNamedPipe(g->pipe,NULL,0,NULL,&n,NULL))return stopped(s,TVLED_IPC);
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
    LONG sizes=GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&pn,&mn);
    if(sizes!=ERROR_SUCCESS||pn>128||mn>512||!pn||!mn){
        fprintf(stderr,"v7.1 path t=%llu failed=buffer_sizes status=%ld paths=%u modes=%u\n",
                (unsigned long long)GetTickCount64(),sizes,pn,mn);return false;
    }
    DISPLAYCONFIG_PATH_INFO *paths=calloc(pn,sizeof(*paths));DISPLAYCONFIG_MODE_INFO *modes=calloc(mn,sizeof(*modes));
    bool ok=false;const char *why="allocation";LONG status=ERROR_SUCCESS;
    if(!paths||!modes)goto done;
    why="query";status=QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&pn,paths,&mn,modes,NULL);
    if(status!=ERROR_SUCCESS)goto done;
    // Single active path, no clone/ambiguous desktop compositing in this lab.
    why="path_count";if(pn!=1)goto done;
    why="adapter_source_target";DISPLAYCONFIG_PATH_INFO *p=&paths[0];
    if(!luid_equal(t->adapter,p->sourceInfo.adapterId)||!luid_equal(t->adapter,p->targetInfo.adapterId)||
       t->source!=p->sourceInfo.id||t->target!=p->targetInfo.id)goto done;
    DISPLAYCONFIG_SOURCE_DEVICE_NAME sn={.header={.type=DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
        .size=sizeof(sn),.adapterId=t->adapter,.id=t->source}};
    DISPLAYCONFIG_TARGET_DEVICE_NAME tn={.header={.type=DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,
        .size=sizeof(tn),.adapterId=t->adapter,.id=t->target}};
    why="device_names";status=DisplayConfigGetDeviceInfo(&sn.header);
    if(status!=ERROR_SUCCESS)goto done;
    status=DisplayConfigGetDeviceInfo(&tn.header);
    if(status!=ERROR_SUCCESS||!tn.monitorDevicePath[0])goto done;
    why="gdi_name";char gdi[64];if(!WideCharToMultiByte(CP_UTF8,0,sn.viewGdiDeviceName,-1,gdi,sizeof(gdi),NULL,NULL)||
       strcmp(gdi,t->gdi))goto done;
    why="mode_indices_identity_rotation_refresh_hdmi";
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
    why="source_signal_geometry";
    if(sm->width!=active->cx||sm->height!=active->cy)goto done;
    why="saved_target_geometry_timing";
    if(capture){
        wcscpy(t->monitor_path,tn.monitorDevicePath);
        t->width=sm->width;t->height=sm->height;
        t->origin=sm->position;t->signal=*signal;
        t->rotation=p->targetInfo.rotation;t->scaling=p->targetInfo.scaling;
        t->source_fmt=sm->pixelFormat;t->path_scan=p->targetInfo.scanLineOrdering;
        t->refresh_n=p->targetInfo.refreshRate.Numerator;t->refresh_d=p->targetInfo.refreshRate.Denominator;
    }else if(wcscmp(t->monitor_path,tn.monitorDevicePath)||t->width!=sm->width||t->height!=sm->height||
       t->origin.x!=sm->position.x||t->origin.y!=sm->position.y||
       t->rotation!=p->targetInfo.rotation||t->scaling!=p->targetInfo.scaling||
       t->source_fmt!=sm->pixelFormat||t->path_scan!=p->targetInfo.scanLineOrdering||
       !signal_equal(&t->signal,signal)||
       (uint64_t)t->refresh_n*p->targetInfo.refreshRate.Denominator!=
       (uint64_t)t->refresh_d*p->targetInfo.refreshRate.Numerator)goto done;
    ok=true;
done:
    if(!ok)fprintf(stderr,"v7.1 path t=%llu failed=%s status=%ld paths=%u modes=%u\n",
        (unsigned long long)GetTickCount64(),why,status,pn,mn);
    free(paths);free(modes);return ok;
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
struct nv_evidence {
    int init_status,id_status,hdr_status,color_status,unload_status;
    LONG adv_status;
    uint32_t id;
    struct nv_hdr_get hdr;
    struct nv_color_get color;
    struct adv2_get adv;
    bool complete,prepared,competing,ok;
};
static void nv_trace(const struct nv_evidence *e,enum nv_expect expect,const char *stage) {
    fprintf(stderr,"v7.1 nv t=%llu stage=%s expect=%u init=%d id=%d hdr_get=%d cc_get=%d adv_get=%ld unload=%d "
        "complete=%d prepared=%d competing=%d ok=%d NV_mode=%u HDR_fmt=%u HDR_range=%u HDR_bpc=%u "
        "CC_fmt=%u CC_colorimetry=%u CC_range=%u CC_bpc=%u OS_flags=%08x OS_mode=%u OS_encoding=%u OS_bpc=%u\n",
        (unsigned long long)GetTickCount64(),stage,(unsigned)expect,e->init_status,e->id_status,e->hdr_status,
        e->color_status,e->adv_status,e->unload_status,e->complete,e->prepared,e->competing,e->ok,
        e->hdr.mode,e->hdr.format,e->hdr.range,e->hdr.bpc,(unsigned)e->color.format,(unsigned)e->color.colorimetry,
        (unsigned)e->color.range,e->color.bpc,e->adv.flags,e->adv.active_mode,e->adv.encoding,e->adv.bpc);
}
static bool nv_read(struct target_id *t,enum nv_expect expect,struct nv_evidence *e) {
    *e=(struct nv_evidence){.init_status=-999,.id_status=-999,.hdr_status=-999,.color_status=-999,
       .unload_status=-999,.adv_status=ERROR_NOT_READY,.hdr={.version=sizeof(e->hdr)|(2u<<16),.cmd=0},
       .color={.version=sizeof(e->color)|(5u<<16),.size=sizeof(e->color),.cmd=1},
       .adv={.header={.type=(DISPLAYCONFIG_DEVICE_INFO_TYPE)15,.size=sizeof(e->adv),
                      .adapterId=t->adapter,.id=t->target}}};
    bool adv_sampled=false;
    HMODULE dll=LoadLibraryExW(L"nvapi64.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!dll)goto end;
    nv_query q=(nv_query)(void*)GetProcAddress(dll,"nvapi_QueryInterface");
    if(!q)goto done;
    int (__cdecl *init)(void)=q(0x0150e828),(__cdecl *unload)(void)=q(0xd22bdd7e);
    int (__cdecl *display_id)(const char*,uint32_t*)=q(0xae457190);
    int (__cdecl *get_hdr)(uint32_t,struct nv_hdr_get*)=q(0x351da224);
    int (__cdecl *get_color)(uint32_t,struct nv_color_get*)=q(0x92f9d80d);
    if(!init||!unload||!display_id||!get_hdr||!get_color)goto done;
    e->init_status=init();if(e->init_status!=0)goto done;
    e->id_status=display_id(t->gdi,&e->id);
    if(e->id_status==0&&e->id==t->display){
        // Evaluate GETs independently rather than short-circuiting away evidence.
        e->hdr_status=get_hdr(e->id,&e->hdr);
        if(expect!=NV_DISARMED)e->color_status=get_color(e->id,&e->color);
    }
    // Preserve existing GET order for successful driver init: querying OS
    // advanced color before releasing this temporary read-only NVAPI session.
    if(expect!=NV_DISARMED){
        e->adv_status=DisplayConfigGetDeviceInfo(&e->adv.header);adv_sampled=true;
    }
    e->unload_status=unload();
done:FreeLibrary(dll);
end:
    if(expect!=NV_DISARMED&&!adv_sampled)
        e->adv_status=DisplayConfigGetDeviceInfo(&e->adv.header);
    bool target=e->id_status==0&&e->id==t->display;
    bool have_hdr=target&&e->hdr_status==0;
    e->complete=have_hdr&&e->color_status==0&&e->adv_status==ERROR_SUCCESS;
    bool os_sdr=e->adv_status==ERROR_SUCCESS&&
        tvled_sdr_rgb8(e->adv.flags,e->adv.active_mode,e->adv.encoding,e->adv.bpc);
    bool rgb8=e->color_status==0&&e->color.format==0&&e->color.range==0&&e->color.bpc==2;
    bool neutral=rgb8&&e->color.colorimetry==0;
    // Only the explicitly selected private film lease may observe either
    // measured reference CC0 or CC8. No setter, no production relaxation.
    bool active_color=neutral||(TVLED_V8_GUARDED_RENDERER==1&&t->film&&rgb8&&e->color.colorimetry==8);
    e->prepared=e->complete&&os_sdr&&neutral&&e->hdr.mode==0;
    // Positive conflicting mode or a different NV display is not a transient
    // carrier-settling event. Unknown GET may be observed only within READY
    // budget, never authorizing a frame or additional setter.
    e->competing=(e->id_status==0&&!target)||
        (have_hdr&&expect==NV_PREPARED&&e->hdr.mode!=0)||
        (e->adv_status==ERROR_SUCCESS&&expect==NV_PREPARED&&
           ((e->adv.flags&((1u<<3)|(1u<<5)|(1u<<7)))||e->adv.active_mode!=0));
    if(expect==NV_DISARMED){
        // The independent guard owns the stronger V7 SDR0/restore proof.
        // Child never resumes frames after this acknowledgment.
        e->ok=have_hdr&&(e->hdr.mode==0||e->hdr.mode==2);
    }else if(expect==NV_PREPARED)e->ok=e->prepared;
    else e->ok=e->complete&&os_sdr&&active_color&&e->hdr.mode==7&&
        e->hdr.format==0&&e->hdr.range==0&&e->hdr.bpc==2;
    return e->ok;
}
static bool precheck_read_only(struct target_id *t) {
    // Immutable target identity while HDR may still be active. No window,
    // device, carrier, or SDR0 dependency. NV_DISARMED only reads.
    struct nv_evidence e;
    return same_active_path(t,true)&&nv_read(t,NV_DISARMED,&e);
}
static bool film_owner_color_matches(bool granted,uint8_t expected,uint8_t observed){
    // The V8 guard grants only PLAY <nonce> 0. CC8 is an observed mismatch,
    // never an alternate owner grant or an implicit regrant.
    return granted&&expected==0&&observed==0;
}
static bool nv_check(struct target_id *t,enum nv_expect expect) {
    struct nv_evidence e;
    bool ok=nv_read(t,expect,&e);
    if(ok&&TVLED_V8_GUARDED_RENDERER==1&&t->film&&expect==NV_DV_ACTIVE){
        // Exact immutable CC comes from the authenticated owner's PLAY grant.
        // Even a different independently valid CC0/8 must reject BEFORE
        // first Present; no child-selected variant and no setter.
        if(t->film_cc_stopped||
           !film_owner_color_matches(t->film_cc_granted,t->film_cc,e.color.colorimetry)){
            fprintf(stderr,"v7.5 owner CC mismatch grant=%d expected=%u observed=%u\n",
                t->film_cc_granted,(unsigned)t->film_cc,(unsigned)e.color.colorimetry);
            ok=false;
        }else if(!t->film_cc_verified){
            Sleep(100);
            struct nv_evidence next={0};
            if(!same_active_path(t,false)){
                fprintf(stderr,"v7.5 film owner CC second check path changed; no GET performed\n");
                ok=false;
            }else{
                ok=nv_read(t,expect,&next)&&film_owner_color_matches(t->film_cc_granted,t->film_cc,next.color.colorimetry);
                if(!ok)nv_trace(&next,expect,"film-owner-CC-second-failed");
            }
            if(ok){t->film_cc_verified=true;
                fprintf(stderr,"v7.5 owner granted CC=%u confirmed by two real GETs; no CC SET\n",(unsigned)t->film_cc);}
        }
    }
    if(!ok)nv_trace(&e,expect,"check-failed");
    return ok;
}
// Read-only overlay proof. Never special-case HWND class, PID, rect size,
// WS_EX_TRANSPARENT or color-key/per-pixel guesses. Only Win32/DWM affirmative
// evidence of zero visible contribution can exclude an intersecting window.
struct overlay_observation {
    struct tvled_overlay_facts facts;
    HWND hwnd,owner;
    DWORD thread_id,pid,owner_pid;
    uint64_t begin_tick,end_tick;
    bool style_known,frame_known;
    LONG_PTR style,ex_style;
    HRESULT cloak_rc,frame_rc;
    int region_rc;
    RECT rect,frame,region_rect,overlap,frame_overlap;
};
typedef HRESULT (WINAPI *dwm_read_attr)(HWND,DWORD,PVOID,DWORD);
static HRESULT read_dwm_attr(HWND w,DWORD attr,void *value,DWORD size) {
    // GET-only official API; no DWM setter, no foreign window operation.
    static bool resolved=false;
    static dwm_read_attr read_attr=NULL;
    if(!resolved){
        HMODULE mod=GetModuleHandleW(L"dwmapi.dll");
        if(!mod)mod=LoadLibraryExW(L"dwmapi.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(mod)read_attr=(dwm_read_attr)(void*)GetProcAddress(mod,"DwmGetWindowAttribute");
        resolved=true;
    }
    return read_attr?read_attr(w,attr,value,size):E_NOTIMPL;
}
static bool rect_nonempty(RECT r){return r.left<r.right&&r.top<r.bottom;}
static LONG_PTR read_style(HWND w,int which,bool *known){
    SetLastError(ERROR_SUCCESS);
    LONG_PTR x=GetWindowLongPtrW(w,which);
    *known=x!=0||GetLastError()==ERROR_SUCCESS;return x;
}
static void overlay_capture(HWND w,const RECT *monitor,struct overlay_observation *o){
    *o=(struct overlay_observation){.hwnd=w,.cloak_rc=E_FAIL,.frame_rc=E_FAIL,.begin_tick=GetTickCount64()};
    struct tvled_overlay_facts *f=&o->facts;
    if(!w||!IsWindow(w)){o->end_tick=GetTickCount64();return;}
    o->thread_id=GetWindowThreadProcessId(w,&o->pid);
    if(!o->thread_id||!o->pid){o->end_tick=GetTickCount64();return;}
    o->owner=GetWindow(w,GW_OWNER);if(o->owner)GetWindowThreadProcessId(o->owner,&o->owner_pid);
    f->visible=IsWindowVisible(w)!=FALSE;f->visibility_known=true;
    f->iconic=IsIconic(w)!=FALSE;f->iconic_known=true;
    f->rect_known=GetWindowRect(w,&o->rect)!=FALSE;
    f->rect_nonempty=f->rect_known&&rect_nonempty(o->rect);
    f->intersects=f->rect_nonempty&&IntersectRect(&o->overlap,&o->rect,monitor);
    // Use the conservative union of raw and OS-reported actual frame bounds;
    // never use an empty or unavailable extended frame as proof of invisibility.
    if(f->visible&&!f->iconic){
        o->frame_rc=read_dwm_attr(w,DWMWA_EXTENDED_FRAME_BOUNDS,&o->frame,sizeof(o->frame));
        o->frame_known=SUCCEEDED(o->frame_rc)&&rect_nonempty(o->frame);
        if(o->frame_known&&IntersectRect(&o->frame_overlap,&o->frame,monitor))f->intersects=true;
        if(f->intersects||!f->rect_nonempty){
            o->style=read_style(w,GWL_STYLE,&o->style_known);
            o->ex_style=read_style(w,GWL_EXSTYLE,&f->ex_style_known);
            f->layered=f->ex_style_known&&(o->ex_style&WS_EX_LAYERED)!=0;
            DWORD cloaked=0;
            o->cloak_rc=read_dwm_attr(w,DWMWA_CLOAKED,&cloaked,sizeof(cloaked));
            f->cloak_known=SUCCEEDED(o->cloak_rc);f->cloak_flags=cloaked;
            if(f->layered){
                COLORREF key=0;BYTE alpha=255;DWORD flags=0;
                f->layered_attrs_known=GetLayeredWindowAttributes(w,&key,&alpha,&flags)!=FALSE;
                // A color-key cannot prove all pixels invisible; no read of
                // unrelated window content or screenshots is needed.
                f->alpha=alpha;f->layered_flags=flags;
            }
            o->region_rc=GetWindowRgnBox(w,&o->region_rect);
            f->region_known=o->region_rc==NULLREGION||o->region_rc==SIMPLEREGION||o->region_rc==COMPLEXREGION;
            f->region=f->region_known?(enum tvled_overlay_region)o->region_rc:TVLED_OVERLAY_REGION_UNKNOWN;
        }
    }
    DWORD pid=0;DWORD tid=GetWindowThreadProcessId(w,&pid);
    f->facts_current=IsWindow(w)&&tid==o->thread_id&&pid==o->pid;
    o->end_tick=GetTickCount64();
}
static bool overlay_same(const struct overlay_observation *a,const struct overlay_observation *b){
    const struct tvled_overlay_facts *x=&a->facts,*y=&b->facts;
    // A changed or vanished HWND is unknown, not a successful invisible proof.
    // Re-read all relevant fields before relying on any non-rendering proof.
    return x->facts_current&&y->facts_current&&a->hwnd==b->hwnd&&a->thread_id==b->thread_id&&
        a->pid==b->pid&&a->owner==b->owner&&a->owner_pid==b->owner_pid&&
        x->visibility_known==y->visibility_known&&x->visible==y->visible&&
        x->iconic_known==y->iconic_known&&x->iconic==y->iconic&&
        x->rect_known==y->rect_known&&x->rect_nonempty==y->rect_nonempty&&x->intersects==y->intersects&&
        (!x->rect_known||EqualRect(&a->rect,&b->rect))&&a->frame_known==b->frame_known&&
        (!a->frame_known||EqualRect(&a->frame,&b->frame))&&a->frame_rc==b->frame_rc&&
        a->style_known==b->style_known&&(!a->style_known||a->style==b->style)&&
        x->ex_style_known==y->ex_style_known&&(!x->ex_style_known||a->ex_style==b->ex_style)&&
        x->layered==y->layered&&x->layered_attrs_known==y->layered_attrs_known&&
        (!x->layered_attrs_known||(x->alpha==y->alpha&&x->layered_flags==y->layered_flags))&&
        x->cloak_known==y->cloak_known&&a->cloak_rc==b->cloak_rc&&(!x->cloak_known||x->cloak_flags==y->cloak_flags)&&
        x->region_known==y->region_known&&(!x->region_known||
            (x->region==y->region&&EqualRect(&a->region_rect,&b->region_rect)));
}
static void log_overlay_name(HWND w,DWORD pid,char klass[256],char image[256],uint64_t *created){
    DWORD current_pid=0;GetWindowThreadProcessId(w,&current_pid);
    if(!IsWindow(w)||!pid||current_pid!=pid){
        strcpy(klass,"(vanished-or-changed)");strcpy(image,"(unknown)");*created=0;return;
    }
    wchar_t c[128]={0};wcscpy(c,L"(unknown)");
    if(GetClassNameW(w,c,sizeof(c)/sizeof(c[0]))==0)wcscpy(c,L"(unknown)");
    if(!WideCharToMultiByte(CP_UTF8,0,c,-1,klass,256,NULL,NULL))strcpy(klass,"(unknown)");
    strcpy(image,"(unknown)");*created=0;
    if(!pid)return;
    HANDLE proc=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!proc)return;
    FILETIME start={0},exit={0},kernel={0},user={0};
    if(GetProcessTimes(proc,&start,&exit,&kernel,&user))
        *created=((uint64_t)start.dwHighDateTime<<32)|start.dwLowDateTime;
    wchar_t path[1024];DWORD n=sizeof(path)/sizeof(path[0]);
    if(QueryFullProcessImageNameW(proc,0,path,&n)&&n<sizeof(path)/sizeof(path[0])){
        path[n]=0;
        const wchar_t *base=wcsrchr(path,L'\\');base=base?base+1:path;
        // Only image basename, HWND class, and timestamps; no private path,
        // arbitrary title, command line or other window content.
        if(!WideCharToMultiByte(CP_UTF8,0,base,-1,image,256,NULL,NULL))strcpy(image,"(unknown)");
    }
    CloseHandle(proc);
}
static void overlay_trace(const struct overlay_observation *o,enum tvled_overlay_action action,unsigned step,const char *stage){
    const struct tvled_overlay_facts *f=&o->facts;
    char klass[256],image[256];uint64_t created=0;
    log_overlay_name(o->hwnd,o->pid,klass,image,&created);
    fprintf(stderr,"v7.2 overlap t=%llu read_begin=%llu read_end=%llu stage=%s step=%u action=%u hwnd=%p tid=%lu pid=%lu owner=%p owner_pid=%lu "
        "class=%s image=%s process_start_filetime=%llu current=%d visible=%d iconic=%d rect_known=%d nonempty=%d intersects=%d "
        "style_known=%d style=0x%llx ex_known=%d ex_style=0x%llx cloak_rc=0x%08lx cloak_known=%d cloak=0x%x "
        "layered=%d layer_get=%d alpha=%u layer_flags=0x%x region_rc=%d region_known=%d region=%u frame_rc=0x%08lx "
        "rect=%ld,%ld,%ld,%ld frame=%ld,%ld,%ld,%ld region_rect=%ld,%ld,%ld,%ld overlap=%ld,%ld,%ld,%ld "
        "frame_overlap=%ld,%ld,%ld,%ld\n",
        (unsigned long long)GetTickCount64(),(unsigned long long)o->begin_tick,(unsigned long long)o->end_tick,
        stage,step,(unsigned)action,(void*)o->hwnd,o->thread_id,o->pid,(void*)o->owner,o->owner_pid,
        klass,image,(unsigned long long)created,f->facts_current,f->visible,f->iconic,f->rect_known,f->rect_nonempty,f->intersects,
        o->style_known,(unsigned long long)o->style,f->ex_style_known,(unsigned long long)o->ex_style,
        (unsigned long)o->cloak_rc,f->cloak_known,(unsigned)f->cloak_flags,f->layered,f->layered_attrs_known,
        (unsigned)f->alpha,(unsigned)f->layered_flags,o->region_rc,f->region_known,(unsigned)f->region,(unsigned long)o->frame_rc,
        o->rect.left,o->rect.top,o->rect.right,o->rect.bottom,o->frame.left,o->frame.top,o->frame.right,o->frame.bottom,
        o->region_rect.left,o->region_rect.top,o->region_rect.right,o->region_rect.bottom,
        o->overlap.left,o->overlap.top,o->overlap.right,o->overlap.bottom,
        o->frame_overlap.left,o->frame_overlap.top,o->frame_overlap.right,o->frame_overlap.bottom);
}
// Read the registered primary shell taskbar. Strict builds require complete
// absence; the explicitly local experiment also diagnoses known shell order.
static void shell_taskbar_read(const RECT *monitor,HMONITOR output,bool primary,struct shell_taskbar_evidence *b){
    *b=(struct shell_taskbar_evidence){.edge=UINT_MAX};
    b->tray=FindWindowW(L"Shell_TrayWnd",NULL);
    b->shell=GetShellWindow();
    if(b->tray)GetWindowThreadProcessId(b->tray,&b->tray_pid);
    if(b->shell)GetWindowThreadProcessId(b->shell,&b->shell_pid);
    b->facts.owner_verified=b->tray&&b->shell&&b->tray_pid&&b->tray_pid==b->shell_pid&&IsWindow(b->tray);
    b->facts.primary_target_known=primary&&output&&b->tray&&
        MonitorFromWindow(b->tray,MONITOR_DEFAULTTONEAREST)==output;
    if(!b->facts.owner_verified||!b->facts.primary_target_known){b->state=TVLED_TASKBAR_UNKNOWN;return;}
    APPBARDATA a={.cbSize=sizeof(a)};
    // Official GET messages only. Never use ABM_SETSTATE/SETAUTOHIDEBAR,
    // ShowWindow on Explorer, registry, keyboard shortcuts or cursor movement.
    b->shell_state=SHAppBarMessage(ABM_GETSTATE,&a);
    b->facts.state_known=(b->shell_state&~(UINT_PTR)(ABS_AUTOHIDE|ABS_ALWAYSONTOP))==0;
    b->facts.auto_hide_enabled=(b->shell_state&ABS_AUTOHIDE)!=0;
    for(UINT edge=ABE_LEFT;edge<=ABE_BOTTOM;edge++){
        APPBARDATA query={.cbSize=sizeof(query),.uEdge=edge,.rc=*monitor};
        HWND bar=(HWND)(uintptr_t)SHAppBarMessage(ABM_GETAUTOHIDEBAREX,&query);
        if(bar==b->tray){b->registered=bar;b->edge=edge;break;}
    }
    b->facts.registration_known=b->registered!=NULL;
    b->facts.taskbar_matches_registration=b->registered==b->tray&&b->registered!=NULL;
    b->state=tvled_taskbar_preflight(&b->facts);
}
static bool shell_taskbar_same(const struct shell_taskbar_evidence *a,const struct shell_taskbar_evidence *b){
    return a->state==b->state&&a->tray==b->tray&&a->registered==b->registered&&a->shell==b->shell&&
        a->tray_pid==b->tray_pid&&a->shell_pid==b->shell_pid&&a->edge==b->edge&&a->shell_state==b->shell_state&&
        a->facts.state_known==b->facts.state_known&&a->facts.primary_target_known==b->facts.primary_target_known&&
        a->facts.registration_known==b->facts.registration_known&&a->facts.owner_verified==b->facts.owner_verified;
}
static void shell_taskbar_trace(const struct shell_taskbar_evidence *b,const char *stage){
    fprintf(stderr,"v7.3 taskbar-proof t=%llu stage=%s state=%u ABM_GETSTATE=%llu auto_hide=%d primary=%d "
        "owner_verified=%d registration_known=%d same_registration=%d tray=%p registered=%p tray_pid=%lu shell_pid=%lu edge=%u\n",
        (unsigned long long)GetTickCount64(),stage,(unsigned)b->state,(unsigned long long)b->shell_state,b->facts.auto_hide_enabled,
        b->facts.primary_target_known,b->facts.owner_verified,b->facts.registration_known,b->facts.taskbar_matches_registration,
        (void*)b->tray,(void*)b->registered,b->tray_pid,b->shell_pid,b->edge);
}
struct coverage_evidence {
    HRESULT fs_rc,actual_desc_rc,expected_desc_rc;
    bool fullscreen,attached,same_output,visible,iconic,foreground,geometry,
         overlays_clear,child_present,cursor_known,cursor_in_target,cursor_clear;
    DWORD foreground_pid,overlay_pid,cursor_flags;
    unsigned overlay_steps,overlap_checked,overlap_nonrendering,overlap_blocked,taskbar_blocked;
    bool z_order_stable,taskbar_proof_stable,z_order_only_proven;
    struct shell_taskbar_evidence taskbar;
    RECT desktop,expected,window,monitor,client_screen,overlap_rect;
    POINT cursor;
    enum tvled_reason reason;
};
static void coverage_trace(const struct coverage_evidence *e,const char *stage) {
    fprintf(stderr,"v7.1 coverage t=%llu stage=%s reason=%s fs_rc=0x%08lx actual_desc=0x%08lx expected_desc=0x%08lx "
        "FSE=%d attached=%d same_output=%d visible=%d iconic=%d foreground=%d foreground_pid=%lu geometry=%d "
        "child=%d overlaps_clear=%d overlay_pid=%lu overlay_steps=%u checked=%u proven_nonrendering=%u blocked=%u "
        "taskbar_blocked=%u taskbar_proof=%d z_order_stable=%d "
        "cursor_get=%d cursor_flags=%lu cursor_in_target=%d cursor_clear=%d "
        "desktop=%ld,%ld,%ld,%ld expected=%ld,%ld,%ld,%ld window=%ld,%ld,%ld,%ld monitor=%ld,%ld,%ld,%ld "
        "client_screen=%ld,%ld,%ld,%ld overlap=%ld,%ld,%ld,%ld cursor=%ld,%ld\n",
        (unsigned long long)GetTickCount64(),stage,e->reason==TVLED_NONE?"NONE":tvled_reason_name(e->reason),(unsigned long)e->fs_rc,
        (unsigned long)e->actual_desc_rc,(unsigned long)e->expected_desc_rc,e->fullscreen,e->attached,e->same_output,
        e->visible,e->iconic,e->foreground,e->foreground_pid,e->geometry,e->child_present,e->overlays_clear,
        e->overlay_pid,e->overlay_steps,e->overlap_checked,e->overlap_nonrendering,e->overlap_blocked,
        e->taskbar_blocked,e->taskbar_proof_stable,e->z_order_stable,
        e->cursor_known,e->cursor_flags,e->cursor_in_target,e->cursor_clear,
        e->desktop.left,e->desktop.top,e->desktop.right,e->desktop.bottom,
        e->expected.left,e->expected.top,e->expected.right,e->expected.bottom,
        e->window.left,e->window.top,e->window.right,e->window.bottom,
        e->monitor.left,e->monitor.top,e->monitor.right,e->monitor.bottom,
        e->client_screen.left,e->client_screen.top,e->client_screen.right,e->client_screen.bottom,
        e->overlap_rect.left,e->overlap_rect.top,e->overlap_rect.right,e->overlap_rect.bottom,e->cursor.x,e->cursor.y);
}
static void coverage_classify_window(struct coverage_evidence *e,HWND hwnd,unsigned step,
        const char *stage,bool trace,bool query_taskbar){
    struct overlay_observation first,second;
    overlay_capture(hwnd,&e->monitor,&first);
    overlay_capture(hwnd,&e->monitor,&second);
    second.facts.facts_current=overlay_same(&first,&second);
    enum tvled_overlay_action act=tvled_overlay_classify(&second.facts);
    bool interesting=first.facts.intersects||second.facts.intersects||
        (second.facts.visible&&!second.facts.iconic&&!second.facts.rect_nonempty)||act==TVLED_OVERLAY_BLOCK;
    if(interesting){
        ++e->overlap_checked;
        if(act==TVLED_OVERLAY_SKIP_NONRENDERING)++e->overlap_nonrendering;
        if(trace||act==TVLED_OVERLAY_BLOCK)overlay_trace(&second,act,step,stage);
    }
    if(act==TVLED_OVERLAY_BLOCK){
        if(!e->overlap_blocked){
            e->overlay_pid=second.pid?second.pid:first.pid;
            e->overlap_rect=rect_nonempty(second.overlap)?second.overlap:second.frame_overlap;
        }
        ++e->overlap_blocked;e->overlays_clear=false;
        // Never a generic HWND/class/size whitelist. Only exact primary Shell
        // owner with complete/current intersecting facts is the lab exception.
        if(query_taskbar&&second.facts.facts_current&&second.facts.intersects&&
           e->taskbar.state!=TVLED_TASKBAR_UNKNOWN&&e->taskbar.facts.owner_verified&&
           second.hwnd==e->taskbar.tray&&second.pid==e->taskbar.tray_pid&&
           (e->taskbar.state==TVLED_TASKBAR_DISABLED||second.hwnd==e->taskbar.registered))++e->taskbar_blocked;
    }
}
static void z_order_difference_trace(const char *stage,unsigned step,HWND before,HWND after){
    DWORD bp=0,ap=0;char bc[256],bi[256],ac[256],ai[256];uint64_t bt=0,at=0;
    if(before)GetWindowThreadProcessId(before,&bp);
    if(after)GetWindowThreadProcessId(after,&ap);
    log_overlay_name(before,bp,bc,bi,&bt);log_overlay_name(after,ap,ac,ai,&at);
    fprintf(stderr,"v7.4 z-order diff t=%llu stage=%s index=%u before=%p pid=%lu class=%s image=%s after=%p pid=%lu class=%s image=%s\n",
        (unsigned long long)GetTickCount64(),stage,step,(void*)before,bp,bc,bi,(void*)after,ap,ac,ai);
}
static bool local_shell_experiment(const struct sink *s){
    return TVLED_V8_SHELL_EXPERIMENT==1&&s->physical&&s->guard&&!s->guard->mock;
}
static bool coverage_shell_only(const struct coverage_evidence *e){
    return e->geometry&&!e->child_present&&e->taskbar_proof_stable&&
        tvled_taskbar_preflight_known(e->taskbar.state)&&
        e->overlap_blocked<=1&&e->overlap_blocked==e->taskbar_blocked&&
        (e->z_order_stable||e->z_order_only_proven);
}
static bool coverage_allowed(const struct sink *s,const struct coverage_evidence *e){
    if(!local_shell_experiment(s))return e->overlays_clear;
    // Even the experiment admits ONLY known-shell/reorder evidence. It does
    // not attest zero physical layers, DWM scanout, or arbitrary composition.
    return coverage_shell_only(e)&&(!s->taskbar_baseline_bound||
        shell_taskbar_same(&s->taskbar_baseline,&e->taskbar));
}
static enum tvled_reason coverage_read(struct sink *s,struct coverage_evidence *e,const char *stage,bool trace,bool query_taskbar) {
    *e=(struct coverage_evidence){.fs_rc=E_FAIL,.actual_desc_rc=E_FAIL,.expected_desc_rc=E_FAIL};
    if(!s->physical)return TVLED_NONE;
    BOOL fs=FALSE;IDXGIOutput *out=NULL;
    e->fs_rc=IDXGISwapChain1_GetFullscreenState(s->sc,&fs,&out);
    e->fullscreen=SUCCEEDED(e->fs_rc)&&fs&&out;
    DXGI_OUTPUT_DESC a={0},b={0};
    if(out)e->actual_desc_rc=IDXGIOutput_GetDesc(out,&a);
    if(s->monitor)e->expected_desc_rc=IDXGIOutput_GetDesc(s->monitor,&b);
    RELEASE(IDXGIOutput,out);
    e->attached=SUCCEEDED(e->actual_desc_rc)&&SUCCEEDED(e->expected_desc_rc)&&a.AttachedToDesktop&&b.AttachedToDesktop;
    e->same_output=e->fullscreen&&e->attached&&a.Monitor==b.Monitor&&!wcscmp(a.DeviceName,b.DeviceName);
    e->desktop=a.DesktopCoordinates;e->expected=b.DesktopCoordinates;
    HWND foreground=GetForegroundWindow();
    if(foreground)GetWindowThreadProcessId(foreground,&e->foreground_pid);
    e->visible=s->hwnd&&IsWindowVisible(s->hwnd);
    e->iconic=s->hwnd&&IsIconic(s->hwnd);
    e->foreground=s->hwnd&&foreground&&GetAncestor(foreground,GA_ROOT)==s->hwnd;
    if(!e->same_output){e->reason=TVLED_FULLSCREEN;return e->reason;}
    struct target_id *t=&s->guard->target;
    RECT client={0};MONITORINFO mi={.cbSize=sizeof(mi)};
    if(s->hwnd&&tvled_is_pmv2()&&MonitorFromWindow(s->hwnd,MONITOR_DEFAULTTONULL)==a.Monitor&&
       GetClientRect(s->hwnd,&client)&&GetWindowRect(s->hwnd,&e->window)&&GetMonitorInfoW(a.Monitor,&mi)){
        e->monitor=mi.rcMonitor;
        POINT p={client.left,client.top},q={client.right,client.bottom};
        if(ClientToScreen(s->hwnd,&p)&&ClientToScreen(s->hwnd,&q)){
            e->client_screen=(RECT){p.x,p.y,q.x,q.y};
            e->geometry=EqualRect(&a.DesktopCoordinates,&b.DesktopCoordinates)&&
               EqualRect(&a.DesktopCoordinates,&mi.rcMonitor)&&EqualRect(&e->window,&mi.rcMonitor)&&
               tvled_rect_exact(p.x,p.y,q.x,q.y,t->origin.x,t->origin.y,t->width,t->height)&&
               p.x==mi.rcMonitor.left&&p.y==mi.rcMonitor.top&&q.x==mi.rcMonitor.right&&q.y==mi.rcMonitor.bottom&&
               t->width==s->width&&t->height==s->height;
        }
    }
    e->child_present=s->hwnd&&GetWindow(s->hwnd,GW_CHILD)!=NULL;
    CURSORINFO ci={.cbSize=sizeof(ci)};
    e->cursor_known=GetCursorInfo(&ci);
    if(e->cursor_known){e->cursor_flags=ci.flags;e->cursor=ci.ptScreenPos;
        e->cursor_in_target=PtInRect(&e->monitor,ci.ptScreenPos);
        e->cursor_clear=e->geometry&&(!(ci.flags&CURSOR_SHOWING)||!e->cursor_in_target);}
    // Snapshot all higher z-order HWNDs and independently sample each twice.
    // A disappearing/changed window or changing z-order is unknown, never
    // an implicit invisible exception. Continue after the FIRST block to
    // preserve evidence of every overlapping window (bounded at 256).
    e->overlays_clear=e->geometry&&!e->child_present;
    e->z_order_stable=e->overlays_clear;
    if(query_taskbar&&e->geometry)shell_taskbar_read(&e->monitor,a.Monitor,(mi.dwFlags&MONITORINFOF_PRIMARY)!=0,&e->taskbar);
    if(e->overlays_clear){
        HWND seen[256];unsigned count=0;
        for(HWND z=GetWindow(s->hwnd,GW_HWNDPREV);z;z=GetWindow(z,GW_HWNDPREV)){
            if(count>=sizeof(seen)/sizeof(seen[0])){e->z_order_stable=false;break;}
            bool repeated=false;for(unsigned i=0;i<count;i++)if(seen[i]==z){repeated=true;break;}
            if(repeated){e->z_order_stable=false;break;}
            seen[count++]=z;
        }
        const bool first_complete=e->z_order_stable;
        e->overlay_steps=count;
        for(unsigned i=0;i<count;i++)coverage_classify_window(e,seen[i],i+1,stage,trace,query_taskbar);
        // Independently enumerate every second-list member. In the local
        // experiment, newly seen windows are also classified with TWO reads;
        // any foreign/stale/unknown facts prohibit entry. Bound both lists.
        HWND second_seen[256];unsigned second_count=0;bool second_complete=true,diff_logged=false;
        for(HWND z=GetWindow(s->hwnd,GW_HWNDPREV);z;z=GetWindow(z,GW_HWNDPREV)){
            if(second_count>=sizeof(second_seen)/sizeof(second_seen[0])||!IsWindow(z)){
                second_complete=false;break;}
            bool repeated=false;for(unsigned j=0;j<second_count;j++)if(second_seen[j]==z){repeated=true;break;}
            if(repeated){second_complete=false;break;}
            HWND before=second_count<count?seen[second_count]:NULL;
            if(z!=before){
                e->z_order_stable=false;
                if(!diff_logged){z_order_difference_trace(stage,second_count,before,z);diff_logged=true;}
            }
            bool known=false;for(unsigned j=0;j<count;j++)if(seen[j]==z){known=true;break;}
            second_seen[second_count++]=z;
            if(!known&&query_taskbar)coverage_classify_window(e,z,count+second_count,stage,true,query_taskbar);
        }
        if(second_count!=count){
            e->z_order_stable=false;
            if(!diff_logged)z_order_difference_trace(stage,second_count,second_count<count?seen[second_count]:NULL,NULL);
        }
        if(!second_complete)e->z_order_stable=false;
        e->z_order_only_proven=first_complete&&second_complete&&!e->z_order_stable&&query_taskbar&&
            e->overlap_blocked<=1&&e->overlap_blocked==e->taskbar_blocked;
        if(query_taskbar){
            struct shell_taskbar_evidence after;
            shell_taskbar_read(&e->monitor,a.Monitor,(mi.dwFlags&MONITORINFOF_PRIMARY)!=0,&after);
            e->taskbar_proof_stable=shell_taskbar_same(&e->taskbar,&after);
            if(!e->taskbar_proof_stable){e->taskbar.state=TVLED_TASKBAR_UNKNOWN;e->taskbar_blocked=0;e->z_order_only_proven=false;}
            shell_taskbar_trace(&e->taskbar,stage);
        }
        if(!e->z_order_stable){
            fprintf(stderr,"v7.2 overlap t=%llu stage=%s z_order_changed_or_unknown=1 count=%u\n",
                    (unsigned long long)GetTickCount64(),stage,count);
            e->overlays_clear=false;
        }
    }
    if(!e->geometry)e->reason=TVLED_GEOMETRY;
    else if(!e->visible||e->iconic||!e->foreground)e->reason=TVLED_FOCUS;
    else if(!e->cursor_known||!e->cursor_clear||!e->overlays_clear)e->reason=TVLED_OCCLUDED;
    else e->reason=TVLED_NONE;
    return e->reason;
}
static enum tvled_reason physical_coverage(struct sink *s) {
    struct coverage_evidence e;
    enum tvled_reason r=coverage_read(s,&e,"active-check",false,local_shell_experiment(s));
    if(local_shell_experiment(s)&&(r==TVLED_OCCLUDED||r==TVLED_NONE)){
        bool allowed=e.cursor_known&&e.cursor_clear&&e.same_output&&e.geometry&&e.visible&&!e.iconic&&
            e.foreground&&s->taskbar_baseline_bound&&coverage_allowed(s,&e);
        if(allowed&&!e.overlays_clear)
            fprintf(stderr,"v7.4 local-shell diagnostic active: known_shell_or_order_only=1 zero_external_layers_attested=0\n");
        r=allowed?TVLED_NONE:TVLED_OCCLUDED;
    }
    if(r!=TVLED_NONE)coverage_trace(&e,"active-check-failed");
    return r;
}
// Before FSE, allow the user-launched visible child to gain foreground by
// normal Windows input activation. No SetForegroundWindow/AttachThreadInput,
// cursor movement, topmost hack, rendering, or mode7 request in this stage.
static bool wait_own_focus(struct sink *s) {
    if(!s->guard||s->guard->mock||!s->physical)return false;
    uint64_t end=GetTickCount64()+1000;
    if(end>render_until(s->guard))end=render_until(s->guard);
    unsigned samples=0;
    while(GetTickCount64()<end){
        if(!ongoing(s))return false;
        if(!same_active_path(&s->guard->target,false))return stopped(s,TVLED_TOPOLOGY);
        if(!nv_check(&s->guard->target,NV_PREPARED))return stopped(s,TVLED_TRANSPORT);
        bool visible=IsWindowVisible(s->hwnd),iconic=IsIconic(s->hwnd);
        HWND fg=GetForegroundWindow();DWORD pid=0;
        if(fg)GetWindowThreadProcessId(fg,&pid);
        bool own=fg&&GetAncestor(fg,GA_ROOT)==s->hwnd;
        fprintf(stderr,"v7.1 focus-pre-FSE t=%llu sample=%u visible=%d iconic=%d foreground_own=%d foreground_pid=%lu\n",
                (unsigned long long)GetTickCount64(),++samples,visible,iconic,own,pid);
        if(!visible||iconic)return stopped(s,TVLED_FOCUS);
        if(own){SetCursor(NULL);return true;} // own application's cursor only
        Sleep(25);
    }
    return stopped(s,TVLED_FOCUS);
}
static bool collect_taskbar_sample(struct sink *s,struct tvled_taskbar_sample *sample,const char *stage,
        bool *transient_order_only,bool *shell_only_or_order_only,struct shell_taskbar_evidence *shell){
    *transient_order_only=false;*shell_only_or_order_only=false;*shell=(struct shell_taskbar_evidence){0};
    *sample=(struct tvled_taskbar_sample){0};
    if(!s->physical||!s->guard||s->guard->mock||s->lease.phase!=TVLED_PREPARING||
       s->lease.ready_sent||s->presented||s->committed_frames||!ongoing(s))return false;
    const bool path=same_active_path(&s->guard->target,false);
    struct coverage_evidence c;coverage_read(s,&c,stage,true,true);
    struct nv_evidence n;nv_read(&s->guard->target,NV_PREPARED,&n);
    uint64_t now=GetTickCount64();
    *shell=c.taskbar;
    const bool foreign=c.child_present||c.overlap_blocked>1||c.overlap_blocked!=c.taskbar_blocked;
    *transient_order_only=c.z_order_only_proven&&!foreign&&c.taskbar_proof_stable;
    *shell_only_or_order_only=coverage_shell_only(&c);
    *sample=(struct tvled_taskbar_sample){
        .pre_ready=s->lease.phase==TVLED_PREPARING&&!s->lease.ready_sent&&!s->presented&&!s->committed_frames,
        .lease_current=now<render_until(s->guard),.ongoing=ongoing(s),.foreground=c.foreground,
        .identity_timing_ok=path,.fse_geometry_ok=c.same_output&&c.geometry&&c.visible&&!c.iconic,
        .read_complete=n.complete,.prepared_nv0_sdr0=n.prepared,.competing=n.competing,
        .cursor_clear=c.cursor_known&&c.cursor_clear,
        .preflight=c.taskbar_proof_stable?c.taskbar.state:TVLED_TASKBAR_UNKNOWN,
        .overlaps=foreign?TVLED_TASKBAR_OVERLAP_FOREIGN:
            !c.z_order_stable?TVLED_TASKBAR_OVERLAP_UNKNOWN:
            c.overlays_clear?TVLED_TASKBAR_OVERLAP_CLEAR:
            (c.overlap_blocked==1&&c.taskbar_blocked==1&&c.taskbar_proof_stable)?
                TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY:TVLED_TASKBAR_OVERLAP_UNKNOWN};
    fprintf(stderr,"v7.3 taskbar-sample t=%llu stage=%s pre_ready=%d lease=%d ongoing=%d focus=%d "
        "path=%d FSE_geometry=%d complete=%d prepared=%d competing=%d cursor_clear=%d preflight=%u overlaps=%u "
        "blocked=%u registered_only=%u\n",(unsigned long long)GetTickCount64(),stage,
        sample->pre_ready,sample->lease_current,sample->ongoing,sample->foreground,sample->identity_timing_ok,
        sample->fse_geometry_ok,sample->read_complete,sample->prepared_nv0_sdr0,sample->competing,sample->cursor_clear,
        (unsigned)sample->preflight,(unsigned)sample->overlaps,c.overlap_blocked,c.taskbar_blocked);
    fprintf(stderr,"v7.4 sample diagnostics order_only=%d shell_or_order_only=%d actual_zero=%d\n",
        *transient_order_only,*shell_only_or_order_only,c.overlays_clear);
    coverage_trace(&c,stage);nv_trace(&n,NV_PREPARED,stage);
    return true;
}
static bool own_window_current(struct sink *s){
    DWORD pid=0;DWORD thread=s->hwnd?GetWindowThreadProcessId(s->hwnd,&pid):0;
    return s->hwnd&&IsWindow(s->hwnd)&&pid==GetCurrentProcessId()&&thread==GetCurrentThreadId();
}
static uint64_t taskbar_session_id(const struct io_guard *g){
    if(!g||strlen(g->nonce)<16)return 0;
    char first[17];memcpy(first,g->nonce,16);first[16]=0;
    char *end=NULL;uint64_t v=strtoull(first,&end,16);return end&&!*end?v:0;
}
// Official application-own-window lifecycle, identical purpose to the normal
// mpv w32 implementation: notify Shell this actual HWND is fullscreen so the
// taskbar belongs below it in z-order. Not a global auto-hide setting, not
// ShowWindow/SetWindowPos on Explorer, and not bypassing any coverage check.
// https://learn.microsoft.com/en-us/windows/win32/api/shobjidl_core/nf-shobjidl_core-itaskbarlist2-markfullscreenwindow
static bool mark_own_fullscreen(struct sink *s,uint64_t deadline){
    if(!s->physical||!s->guard||s->guard->mock||!own_window_current(s)||s->taskbar_list)return false;
    HRESULT init=CoInitializeEx(NULL,COINIT_APARTMENTTHREADED);
    s->taskbar_com_initialized=SUCCEEDED(init);
    if(FAILED(init)&&init!=RPC_E_CHANGED_MODE){
        fprintf(stderr,"v7.3 taskbar COM init failed hr=0x%08lx\n",(unsigned long)init);
        return stopped(s,TVLED_RENDER);
    }
    HRESULT create=CoCreateInstance(&CLSID_TaskbarList,NULL,CLSCTX_INPROC_SERVER,&IID_ITaskbarList2,(void**)&s->taskbar_list);
    if(FAILED(create)||!s->taskbar_list){
        fprintf(stderr,"v7.3 own TaskbarList2 create failed hr=0x%08lx\n",(unsigned long)create);
        return stopped(s,TVLED_RENDER);
    }
    HRESULT hr=ITaskbarList2_HrInit(s->taskbar_list);
    if(FAILED(hr)){
        fprintf(stderr,"v7.3 own TaskbarList2 HrInit failed hr=0x%08lx\n",(unsigned long)hr);
        return stopped(s,TVLED_RENDER);
    }
    struct tvled_taskbar_sample sample;
    struct tvled_taskbar_premark gate={0};
    struct shell_taskbar_evidence baseline={0},shell={0};
    bool baseline_bound=false,order_only=false,shell_diag=false;
    const bool manual=local_shell_experiment(s);
    if(!tvled_taskbar_premark_begin_policy(&gate,GetTickCount64(),deadline,true,manual))
        return stopped(s,TVLED_LEASE);
    for(;;){
        if(!collect_taskbar_sample(s,&sample,"pre-own-fullscreen-mark",&order_only,&shell_diag,&shell))return false;
        if(baseline_bound&&!shell_taskbar_same(&baseline,&shell))return stopped(s,TVLED_OCCLUDED);
        if(!baseline_bound){baseline=shell;baseline_bound=true;}
        enum tvled_taskbar_premark_result r=tvled_taskbar_premark_observe_policy(&gate,GetTickCount64(),
            &sample,order_only,shell_diag,(uint64_t)(uintptr_t)shell.tray,shell.tray_pid);
        fprintf(stderr,"v7.4 premark decision=%u order_only=%d shell_diag=%d manual=%d no_mode7=1\n",
            (unsigned)r,order_only,shell_diag,manual);
        if(r==TVLED_TASKBAR_MARK_ELIGIBLE)break;
        if(r==TVLED_TASKBAR_PREMARK_REJECT)return stopped(s,TVLED_OCCLUDED);
        if(GetTickCount64()>=deadline)return stopped(s,TVLED_LEASE);
        Sleep(25);
    }
    // Recheck actual foreground immediately before this own-window call.
    HWND fg=GetForegroundWindow();
    sample.foreground=sample.foreground&&fg&&GetAncestor(fg,GA_ROOT)==s->hwnd;
    sample.ongoing=sample.ongoing&&ongoing(s);
    sample.lease_current=GetTickCount64()<render_until(s->guard);
    s->taskbar_session=taskbar_session_id(s->guard);
    if(!tvled_taskbar_claim_mark_stable_policy(&s->taskbar_marker,&gate,(uint64_t)(uintptr_t)s->hwnd,s->taskbar_session,
       own_window_current(s),true,&sample,GetTickCount64(),(uint64_t)(uintptr_t)shell.tray,shell.tray_pid,order_only,shell_diag)){
        fprintf(stderr,"v7.3 own fullscreen mark rejected by prepared/own/foreground/overlap gate\n");
        return stopped(s,TVLED_OCCLUDED);
    }
    if(!ongoing(s))return false;
    hr=ITaskbarList2_MarkFullscreenWindow(s->taskbar_list,s->hwnd,TRUE);
    bool recorded=tvled_taskbar_record_mark(&s->taskbar_marker,(uint64_t)(uintptr_t)s->hwnd,s->taskbar_session,
        own_window_current(s),SUCCEEDED(hr));
    fprintf(stderr,"v7.3 own fullscreen mark t=%llu hwnd=%p TRUE hr=0x%08lx receipt=%d no_grant=1\n",
        (unsigned long long)GetTickCount64(),(void*)s->hwnd,(unsigned long)hr,recorded);
    if(!recorded||FAILED(hr))return stopped(s,TVLED_RENDER);
    if(!ongoing(s))return false;
    s->taskbar_baseline=baseline;s->taskbar_baseline_bound=true;
    return true;
}
static bool release_own_fullscreen_mark(struct sink *s,bool disarmed){
    bool ok=true;
    if(s->taskbar_list){
        const bool native_armed=s->guard&&!s->guard->mock&&s->guard->arm_granted;
        const bool ready_never_sent=!s->lease.ready_sent&&!native_armed;
        const bool uncertain=(s->lease.ready_sent||native_armed)&&!disarmed;
        if(tvled_taskbar_claim_unmark(&s->taskbar_marker,(uint64_t)(uintptr_t)s->hwnd,s->taskbar_session,
            own_window_current(s),ready_never_sent,disarmed,uncertain)){
            HRESULT hr=ITaskbarList2_MarkFullscreenWindow(s->taskbar_list,s->hwnd,FALSE);
            bool recorded=tvled_taskbar_record_unmark(&s->taskbar_marker,(uint64_t)(uintptr_t)s->hwnd,s->taskbar_session,
                own_window_current(s),SUCCEEDED(hr));
            fprintf(stderr,"v7.3 own fullscreen mark t=%llu hwnd=%p FALSE hr=0x%08lx receipt=%d\n",
                (unsigned long long)GetTickCount64(),(void*)s->hwnd,(unsigned long)hr,recorded);
            ok=recorded&&SUCCEEDED(hr);
        }else if(uncertain){
            // Do not voluntarily bring Shell above a still-active DV tunnel.
            // Final own-HWND teardown remains isolated; never another setter.
            fprintf(stderr,"v7.3 own fullscreen mark: unmark withheld (mode7 not confirmed disarmed)\n");
        }
        RELEASE(ITaskbarList2,s->taskbar_list);
    }
    if(s->taskbar_com_initialized){CoUninitialize();s->taskbar_com_initialized=false;}
    return ok;
}
static bool wait_taskbar_clear(struct sink *s,uint64_t deadline) {
    const uint64_t start=GetTickCount64();
    struct tvled_taskbar_waiter waiter={0};
    struct tvled_taskbar_sample sample;
    struct shell_taskbar_evidence shell;bool order_only=false,shell_diag=false;
    if(!collect_taskbar_sample(s,&sample,"taskbar-wait-initial",&order_only,&shell_diag,&shell))return false;
    if(!s->taskbar_baseline_bound||!shell_taskbar_same(&s->taskbar_baseline,&shell))return stopped(s,TVLED_OCCLUDED);
    if(!tvled_taskbar_begin_marked(&waiter,&s->taskbar_marker,(uint64_t)(uintptr_t)s->hwnd,s->taskbar_session,
        own_window_current(s),start,deadline,true,sample.preflight)){
        fprintf(stderr,"v7.3 taskbar-wait refused preflight=%u reason=%u\n",(unsigned)sample.preflight,(unsigned)waiter.reason);
        return stopped(s,TVLED_OCCLUDED);
    }
    for(;;){
        const uint64_t now=GetTickCount64();
        const enum tvled_taskbar_result r=tvled_taskbar_observe_marked_resampling_policy(&waiter,&s->taskbar_marker,now,
            &sample,order_only,shell_diag,(uint64_t)(uintptr_t)shell.tray,shell.tray_pid);
        fprintf(stderr,"v7.3 taskbar-wait t=%llu elapsed=%llu decision=%u reason=%u wait_samples=%u\n",
            (unsigned long long)now,(unsigned long long)(now-start),(unsigned)r,(unsigned)waiter.reason,waiter.wait_samples);
        if(r==TVLED_TASKBAR_PROCEED_TO_READY)return true;
        if(r==TVLED_TASKBAR_EXPERIMENT_SHELL_ONLY&&local_shell_experiment(s)){
            fprintf(stderr,"v7.4 manual experiment shell/order diagnostics accepted after stable evidence; zero_external_layers_attested=0; no mode7 grant yet\n");
            return true;
        }
        if(r==TVLED_TASKBAR_REJECT){
            if(!sample.lease_current)return stopped(s,TVLED_LEASE);
            if(!sample.identity_timing_ok)return stopped(s,TVLED_TOPOLOGY);
            if(!sample.fse_geometry_ok)return stopped(s,TVLED_FULLSCREEN);
            if(!sample.foreground)return stopped(s,TVLED_FOCUS);
            if(!sample.read_complete||!sample.prepared_nv0_sdr0||sample.competing)return stopped(s,TVLED_TRANSPORT);
            return stopped(s,TVLED_OCCLUDED);
        }
        Sleep(25);
        if(GetTickCount64()>=waiter.deadline){
            fprintf(stderr,"v7.3 taskbar-wait timeout: verified shell bar has not retired from upper z-order; no READY, no mode7\n");
            return stopped(s,TVLED_OCCLUDED);
        }
        if(!collect_taskbar_sample(s,&sample,"taskbar-wait-poll",&order_only,&shell_diag,&shell))return false;
        if(!shell_taskbar_same(&s->taskbar_baseline,&shell))return stopped(s,TVLED_OCCLUDED);
    }
}
static enum tvled_reason ready_failure_reason(const struct tvled_ready_gate *gate,
    const struct coverage_evidence *c,const struct nv_evidence *n) {
    uint32_t bits=gate->last_mask;
    if(bits&TVLED_READY_BLOCK_LEASE)return TVLED_LEASE;
    if(bits&TVLED_READY_BLOCK_IDENTITY)return TVLED_TOPOLOGY;
    if(bits&TVLED_READY_BLOCK_GEOMETRY){
        if(!c->same_output)return TVLED_FULLSCREEN;
        if(!c->visible||c->iconic)return TVLED_FOCUS;
        return TVLED_GEOMETRY;
    }
    if(bits&TVLED_READY_BLOCK_COMPETING)return TVLED_TRANSPORT;
    if(bits&TVLED_READY_BLOCK_OVERLAYS)return TVLED_OCCLUDED;
    if(bits&TVLED_READY_BLOCK_FOREGROUND)return TVLED_FOCUS;
    if(bits&TVLED_READY_BLOCK_CURSOR)return TVLED_OCCLUDED;
    if(bits&(TVLED_READY_BLOCK_READBACK|TVLED_READY_BLOCK_CARRIER)||!n->prepared)return TVLED_TRANSPORT;
    return TVLED_RENDER;
}
// Observe the prepared path only BEFORE READY. A single shared bounded
// deadline covers the checks before and after final color-space/metadata
// setters, so retries cannot turn into another lease.
static bool stabilize_prepared(struct sink *s,uint64_t deadline,const char *stage) {
    if(!s->physical||!s->guard||s->guard->mock||s->lease.ready_sent||
       s->lease.phase!=TVLED_PREPARING)return stopped(s,TVLED_STALE);
    struct tvled_ready_gate gate={0};
    if(!tvled_ready_begin(&gate,GetTickCount64(),deadline,true))return stopped(s,TVLED_LEASE);
    unsigned samples=0;
    while(GetTickCount64()<gate.deadline){
        // No driver reads or window manipulations after a noticed STOP.
        bool run=ongoing(s);
        if(!run){
            fprintf(stderr,"v7.1 ready t=%llu stage=%s ongoing=0 reason=%s other_checks=not_sampled\n",
                    (unsigned long long)GetTickCount64(),stage,tvled_reason_name(s->lease.reason));
            return false;
        }
        bool path=same_active_path(&s->guard->target,false);
        struct coverage_evidence c;coverage_read(s,&c,stage,true,local_shell_experiment(s));
        struct nv_evidence n;nv_read(&s->guard->target,NV_PREPARED,&n);
        uint64_t now=GetTickCount64();
        struct tvled_ready_sample sample={
            .lease_current=now<render_until(s->guard),
            .ongoing=ongoing(s),.identity_timing_ok=path,
            .fse_geometry_ok=c.same_output&&c.geometry&&c.visible&&!c.iconic,
            .foreground=c.foreground,.no_overlays=coverage_allowed(s,&c),.cursor_clear=c.cursor_clear,
            .read_complete=n.complete,.prepared_nv0_sdr0=n.prepared,.competing=n.competing};
        now=GetTickCount64();
        enum tvled_ready_result result=tvled_ready_observe(&gate,now,&sample);
        fprintf(stderr,"v7.1 ready t=%llu stage=%s sample=%u ongoing=%d path=%d FSE_geometry=%d "
            "prepared=%d read_complete=%d competing=%d focus=%d overlay_clear=%d cursor_clear=%d "
            "mask=%03x ever=%03x stable_reads=%u decision=%u reason=%u\n",
            (unsigned long long)now,stage,++samples,sample.ongoing,path,sample.fse_geometry_ok,
            n.prepared,n.complete,n.competing,c.foreground,c.overlays_clear,c.cursor_clear,
            gate.last_mask,gate.ever_mask,gate.stable_reads,(unsigned)result,(unsigned)gate.reason);
        coverage_trace(&c,stage);nv_trace(&n,NV_PREPARED,stage);
        if(local_shell_experiment(s)){
            fprintf(stderr,"v7.4 READY diagnostics permitted=%d actual_zero=%d physical_scanout_attested=0\n",sample.no_overlays,c.overlays_clear);
            if(!sample.no_overlays)return stopped(s,TVLED_OCCLUDED);
        }
        if(result==TVLED_READY_ACCEPT)return true;
        if(result==TVLED_READY_REJECT)return stopped(s,ready_failure_reason(&gate,&c,&n));
        // A visible own cursor may settle after WM_SETCURSOR. Only suppress the
        // cursor when our actual window is foreground; no global cursor count.
        if(c.foreground&&c.visible&&!c.iconic&&!c.cursor_clear)SetCursor(NULL);
        if(GetTickCount64()<gate.deadline)Sleep(25);
    }
    fprintf(stderr,"v7.1 ready t=%llu stage=%s timeout mask=%03x ever=%03x samples=%u\n",
            (unsigned long long)GetTickCount64(),stage,gate.last_mask,gate.ever_mask,samples);
    if(gate.last_mask&TVLED_READY_BLOCK_FOREGROUND)return stopped(s,TVLED_FOCUS);
    if(gate.last_mask&(TVLED_READY_BLOCK_CURSOR|TVLED_READY_BLOCK_OVERLAYS))return stopped(s,TVLED_OCCLUDED);
    if(gate.last_mask&(TVLED_READY_BLOCK_CARRIER|TVLED_READY_BLOCK_READBACK))return stopped(s,TVLED_TRANSPORT);
    return stopped(s,TVLED_LEASE);
}
// The V8 guard grants one immutable CC0 lease and never accepts a regrant.
// Before the FIRST Present, both observations must equal that exact grant.
// A mismatch is fail-closed and does not mutate the owner grant.
static bool film_cc_can_present(const struct target_id *t){
    return !t->film_cc_stopped&&t->film_cc_granted&&t->film_cc_verified&&t->film_cc==0;
}
static bool film_v8_verify_reads(struct target_id *t,uint8_t first,uint8_t second,
                                 bool present_issued){
    if(!t||present_issued||t->film_cc_stopped||t->film_cc_verified)return false;
    if(!film_owner_color_matches(t->film_cc_granted,t->film_cc,first)||
       !film_owner_color_matches(t->film_cc_granted,t->film_cc,second))return false;
    t->film_cc_verified=true;
    return film_cc_can_present(t);
}
static int film_v8_cc_selftest(void){
    unsigned cases=0;
    for(unsigned grant=0;grant<2;grant++)
    for(unsigned cc=0;cc<10;cc++)
    for(unsigned verified=0;verified<2;verified++)
    for(unsigned stopped=0;stopped<2;stopped++){
        struct target_id t={.film=true,.film_cc_granted=grant,.film_cc=cc,
                            .film_cc_verified=verified,.film_cc_stopped=stopped};
        if(film_cc_can_present(&t)!=(grant&&cc==0&&verified&&!stopped))return 1;
        cases++;
    }
    for(unsigned grant=0;grant<2;grant++)
    for(unsigned cc=0;cc<10;cc++)
    for(unsigned first=0;first<10;first++)
    for(unsigned second=0;second<10;second++)
    for(unsigned issued=0;issued<2;issued++){
        struct target_id t={.film=true,.film_cc_granted=grant,.film_cc=cc};
        bool want=grant&&cc==0&&first==0&&second==0&&!issued;
        if(film_v8_verify_reads(&t,first,second,issued)!=want||
           t.film_cc_verified!=want||
           t.film_cc!=cc||t.film_cc_granted!=grant)return 2;
        cases++;
    }
    struct target_id stopped={.film=true,.film_cc_granted=true,.film_cc_stopped=true};
    if(film_v8_verify_reads(&stopped,0,0,false)||stopped.film_cc_verified)return 3;
    cases++;
    struct target_id verified={.film=true,.film_cc_granted=true,.film_cc_verified=true};
    if(film_v8_verify_reads(&verified,0,0,false))return 4;
    cases++;
    struct target_id accepted={.film=true,.film_cc_granted=true};
    if(!film_v8_verify_reads(&accepted,0,0,false)||!film_cc_can_present(&accepted))return 5;
    accepted.film_cc=8;
    if(film_cc_can_present(&accepted))return 6;
    accepted.film_cc=0;accepted.film_cc_stopped=true;
    if(film_cc_can_present(&accepted))return 7;
    cases+=3;
    printf("PASS %u V8 strict PLAY0 / observed CC0 / immutable no-regrant cases\n",cases);
    return 0;
}
// All active path/coverage/transport checks survive admission. Only exact
// observed CC0 can establish the two-read proof. No SET, HOLD or regrant exists.
static bool film_cc_observe(struct sink *s,uint8_t *cc){
    struct io_guard *g=s->guard;
    if(!g||!pump_window(s)||GetTickCount64()>=render_until(g))return false;
    if(g->mock){
        *cc=s->film_cc_mismatch_mock?8:0;
        return !s->physical;
    }
    if(!s->physical||physical_coverage(s)!=TVLED_NONE||
       !same_active_path(&g->target,false)||!s->carrier_prepared)return false;
    struct nv_evidence e={0};
    if(!nv_read(&g->target,NV_DV_ACTIVE,&e)){
        nv_trace(&e,NV_DV_ACTIVE,"v77-preplay-transport-rejected");return false;
    }
    *cc=(uint8_t)e.color.colorimetry;
    return *cc==0||*cc==8;
}
static bool film_cc_preplay(struct sink *s){
    struct target_id *t=&s->guard->target;
    if(!t->film_cc_granted||t->film_cc_stopped||s->film_present_issued)
        return stopped(s,TVLED_TRANSPORT);
    if(!ongoing(s))return false;
    if(t->film_cc_verified)return film_cc_can_present(t)?true:stopped(s,TVLED_TRANSPORT);
    uint8_t a=255,b=255;
    if(!film_cc_observe(s,&a))return stopped(s,TVLED_TRANSPORT);
    if(!film_owner_color_matches(t->film_cc_granted,t->film_cc,a)){
        fprintf(stderr,"v8 preplay owner CC mismatch first=%u expected=%u; fail closed, strict CC0 only\n",
                (unsigned)a,(unsigned)t->film_cc);
        return stopped(s,TVLED_TRANSPORT);
    }
    uint64_t first=GetTickCount64();
    if(first+100>=render_until(s->guard))return stopped(s,TVLED_LEASE);
    while(GetTickCount64()<first+100){if(!ongoing(s))return false;Sleep(10);}
    if(!ongoing(s)||!film_cc_observe(s,&b))return stopped(s,TVLED_TRANSPORT);
    if(!film_owner_color_matches(t->film_cc_granted,t->film_cc,b)){
        fprintf(stderr,"v8 preplay owner CC mismatch second=%u expected=%u; fail closed, strict CC0 only\n",
                (unsigned)b,(unsigned)t->film_cc);
        return stopped(s,TVLED_TRANSPORT);
    }
    if(!film_v8_verify_reads(t,a,b,s->film_present_issued))
        return stopped(s,TVLED_TRANSPORT);
    fprintf(stderr,"v8 owner grant CC=%u verified by two complete reads >=100ms; strict CC0 only\n",
            (unsigned)t->film_cc);
    return film_cc_can_present(t);
}
static enum tvled_reason physical_check(struct sink *s,enum nv_expect expect) {
    if(!s->physical)return TVLED_NONE;
    enum tvled_reason r=physical_coverage(s);
    if(r!=TVLED_NONE)return r;
    if(!same_active_path(&s->guard->target,false))return TVLED_TOPOLOGY;
    if(!s->carrier_prepared)return TVLED_TRANSPORT;
    if(TVLED_V8_GUARDED_RENDERER&&s->film&&expect==NV_DV_ACTIVE&&!s->film_present_issued)
        return film_cc_preplay(s)?TVLED_NONE:TVLED_TRANSPORT;
    if(!nv_check(&s->guard->target,expect))return TVLED_TRANSPORT;
    return TVLED_NONE;
}
static bool exact(struct sink *s) {
    enum tvled_reason r=physical_check(s,NV_DV_ACTIVE);
    return r==TVLED_NONE?true:stopped(s,r);
}
// Strict exact nonce + immutable CC0 owner grant. A late PLAY is not
// activation once STOP has been latched. No arbitrary CC or suffix.
static bool film_play_grant(const char *line,const char *nonce,uint8_t *cc){
    char a[MAX_LINE];
    if(!line||!nonce||!token_ok(nonce)||!cc)return false;
    snprintf(a,sizeof(a),"PLAY %s 0",nonce);
    if(!strcmp(line,a)){*cc=0;return true;}
    return false;
}
static int film_play_proof_selftest(void){
    const char *n="0123456789abcdef0123456789abcdef";char line[MAX_LINE];uint8_t cc=99;
    unsigned cases=0;
    snprintf(line,sizeof(line),"PLAY %s 0",n);if(!film_play_grant(line,n,&cc)||cc!=0)return 2;cases++;
    const char *bad[]={" 8"," 1"," 00"," 08"," 0 trailing"," 0 "," -1",""};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++){
        snprintf(line,sizeof(line),"PLAY %s%s",n,bad[i]);if(film_play_grant(line,n,&cc))return 2;cases++;}
    snprintf(line,sizeof(line),"PLAY %s 0",n);
    if(film_play_grant(line,"ffffffffffffffffffffffffffffffff",&cc))return 2;
    cases++;
    for(unsigned i=0;i<=9;i++)for(unsigned j=0;j<=9;j++)for(unsigned g=0;g<2;g++){
        bool want=g&&i==0&&j==0;
        if(film_owner_color_matches(g,i,j)!=want)return 2;
        cases++;
    }
    printf("PASS %u strict authenticated PLAY0/CC0 CPU cases; no display\n",cases);return 0;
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
        if(!peer_live(g)||!PeekNamedPipe(g->pipe,NULL,0,NULL,&n,NULL))return stopped(s,TVLED_IPC);
        if(n){
            if(!read_line(g,line,until))return stopped(s,TVLED_IPC);
            if(s->film){
                uint8_t cc;
                if(g->target.film_cc_granted||!film_play_grant(line,g->nonce,&cc))
                    return stopped(s,TVLED_USER_STOP);
                g->target.film_cc=cc;g->target.film_cc_granted=true;
                fprintf(stderr,"v7.5 film authenticated PLAY owner_CC=%u mock=%d\n",(unsigned)cc,g->mock);
                // Mock admission exercises the same strict two-read gate.
                // An injected observed CC8 is a zero-render negative.
                if(g->mock)return film_cc_preplay(s);
            }else if(strcmp(line,want))return stopped(s,TVLED_USER_STOP);
            return true;
        }
        Sleep(5);
    }
    return stopped(s,TVLED_LEASE);
}
// Exercise the same pure V7.1 readiness state gate in the real guarded
// no-window child. Only synthetic facts are injected; no display or NVAPI
// command is made by this path. STOP and lease come from the actual IPC.
// Exercise the actual marker and waiter contracts in the same no-window
// guarded binary; never call ITaskbarList2 or any native shell API here.
static bool test_mock_order_policy(struct sink *s){
    if(s->ready_mock<MOCK_READY_ORDER_DIAGNOSTIC)return false;
    if(s->physical||!s->guard||!s->guard->mock||TVLED_V8_SHELL_EXPERIMENT!=1)return false;
    const uint64_t hwnd=1,session=1,tray=2;const uint32_t pid=3;
    const uint64_t end=GetTickCount64()+600; // targeted fault test, production 3s
    struct tvled_taskbar_premark g={0};struct tvled_taskbar_sample f={.pre_ready=true,.lease_current=true,
        .ongoing=true,.foreground=true,.identity_timing_ok=true,.fse_geometry_ok=true,.read_complete=true,
        .prepared_nv0_sdr0=true,.cursor_clear=true,.preflight=TVLED_TASKBAR_DISABLED};
    if(!tvled_taskbar_premark_begin_policy(&g,GetTickCount64(),end,true,true))return false;
    bool order=false,affirmed=false;
    const uint64_t start=GetTickCount64();
    for(;;){
        uint64_t now=GetTickCount64(),elapsed=now-start;
        f.ongoing=ongoing(s);f.lease_current=now<render_until(s->guard);
        f.overlaps=TVLED_TASKBAR_OVERLAP_UNKNOWN;
        order=true;affirmed=true;
        if(s->ready_mock==MOCK_READY_ORDER_UNKNOWN)affirmed=false;
        if(s->ready_mock==MOCK_READY_ORDER_FOREIGN){order=false;affirmed=false;f.overlaps=TVLED_TASKBAR_OVERLAP_FOREIGN;}
        if(s->ready_mock==MOCK_READY_ORDER_FSE_DRIFT&&elapsed>=40)f.fse_geometry_ok=false;
        if(s->ready_mock==MOCK_READY_SHELL_DIAGNOSTIC){order=false;f.overlaps=TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY;}
        enum tvled_taskbar_premark_result r=tvled_taskbar_premark_observe_policy(&g,now,&f,order,affirmed,tray,pid);
        fprintf(stderr,"v7.4 mock premark case=%u elapsed=%llu order=%d affirmed=%d decision=%u no_COM=1 frames=%u\n",
            (unsigned)s->ready_mock,(unsigned long long)elapsed,order,affirmed,(unsigned)r,s->presented);
        if(r==TVLED_TASKBAR_MARK_ELIGIBLE)break;
        if(r==TVLED_TASKBAR_PREMARK_REJECT)return stopped(s,TVLED_OCCLUDED);
        Sleep(25);
    }
    if(!tvled_taskbar_claim_mark_stable_policy(&s->taskbar_marker,&g,hwnd,session,true,true,&f,GetTickCount64(),
       tray,pid,order,affirmed)||!tvled_taskbar_record_mark(&s->taskbar_marker,hwnd,session,true,true))
        return stopped(s,TVLED_RENDER);
    struct tvled_taskbar_waiter w={0};
    if(!tvled_taskbar_begin_marked(&w,&s->taskbar_marker,hwnd,session,true,GetTickCount64(),end,true,f.preflight))
        return stopped(s,TVLED_OCCLUDED);
    for(;;){
        uint64_t now=GetTickCount64();f.ongoing=ongoing(s);f.lease_current=now<render_until(s->guard);
        enum tvled_taskbar_result r=tvled_taskbar_observe_marked_resampling_policy(&w,&s->taskbar_marker,now,&f,order,affirmed,tray,pid);
        fprintf(stderr,"v7.4 mock postmark case=%u order=%d affirmed=%d decision=%u no_COM=1 frames=%u\n",
            (unsigned)s->ready_mock,order,affirmed,(unsigned)r,s->presented);
        if(r==TVLED_TASKBAR_EXPERIMENT_SHELL_ONLY||r==TVLED_TASKBAR_PROCEED_TO_READY)return true;
        if(r==TVLED_TASKBAR_REJECT)return stopped(s,TVLED_OCCLUDED);
        Sleep(25);
    }
}
static bool test_mock_taskbar(struct sink *s){
    if(s->ready_mock>=MOCK_READY_ORDER_DIAGNOSTIC)return test_mock_order_policy(s);
    if(s->ready_mock<MOCK_READY_TASKBAR_CLEAR)return true;
    if(s->physical||!s->guard||!s->guard->mock)return false;
    const uint64_t fake_hwnd=1,session=1;
    struct tvled_taskbar_sample f={.pre_ready=true,.lease_current=true,.ongoing=ongoing(s),
        .foreground=true,.identity_timing_ok=true,.fse_geometry_ok=true,.read_complete=true,
        .prepared_nv0_sdr0=true,.cursor_clear=true,
        .preflight=s->ready_mock==MOCK_READY_TASKBAR_CLEAR?TVLED_TASKBAR_DISABLED:TVLED_TASKBAR_ENABLED,
        .overlaps=TVLED_TASKBAR_OVERLAP_PRIMARY_ONLY};
    if(!tvled_taskbar_claim_mark(&s->taskbar_marker,fake_hwnd,session,true,true,&f))return false;
    bool injected=s->ready_mock!=MOCK_READY_TASKBAR_MARK_FAIL;
    bool marked=tvled_taskbar_record_mark(&s->taskbar_marker,fake_hwnd,session,true,injected);
    fprintf(stderr,"v7.3 mock-taskbar case=%u preflight=%u mark_receipt=%d no_COM=1 no_HDMI=1\n",
            (unsigned)s->ready_mock,(unsigned)f.preflight,marked);
    if(!marked)return stopped(s,TVLED_RENDER);
    struct tvled_taskbar_waiter w={0};
    const uint64_t start=GetTickCount64();
    if(!tvled_taskbar_begin_marked(&w,&s->taskbar_marker,fake_hwnd,session,true,start,
        render_until(s->guard),true,f.preflight))return false;
    while(GetTickCount64()<w.deadline){
        uint64_t now=GetTickCount64();
        f.ongoing=ongoing(s);f.lease_current=now<render_until(s->guard);
        // Even a successful own mark is NOT sufficient; only actual CLEAR.
        if(s->ready_mock==MOCK_READY_TASKBAR_CLEAR&&now-start>=100)
            f.overlaps=TVLED_TASKBAR_OVERLAP_CLEAR;
        enum tvled_taskbar_result result=tvled_taskbar_observe(&w,now,&f);
        fprintf(stderr,"v7.3 mock-taskbar case=%u elapsed=%llu overlaps=%u decision=%u no_COM=1 frames=%u\n",
            (unsigned)s->ready_mock,(unsigned long long)(now-start),(unsigned)f.overlaps,(unsigned)result,s->presented);
        if(result==TVLED_TASKBAR_PROCEED_TO_READY)return true;
        if(result==TVLED_TASKBAR_REJECT)return stopped(s,TVLED_OCCLUDED);
        Sleep(25);
    }
    fprintf(stderr,"v7.3 mock-taskbar timeout; visible taskbar remains, no READY\n");
    return stopped(s,TVLED_OCCLUDED);
}
static bool test_mock_ready(struct sink *s) {
    if(s->physical||!s->guard||!s->guard->mock||s->lease.ready_sent)return false;
    struct tvled_ready_gate gate={0};
    const uint64_t start=GetTickCount64();
    if(!tvled_ready_begin(&gate,start,render_until(s->guard),true))return stopped(s,TVLED_LEASE);
    unsigned samples=0;
    while(GetTickCount64()<gate.deadline){
        bool run=ongoing(s);
        const uint64_t now=GetTickCount64();
        struct tvled_ready_sample o={.lease_current=now<render_until(s->guard),.ongoing=run,
            .identity_timing_ok=true,.fse_geometry_ok=true,.foreground=true,.no_overlays=true,
            .cursor_clear=true,.read_complete=true,.prepared_nv0_sdr0=true};
        if(s->ready_mock==MOCK_READY_TRANSIENT&&now-start<100){
            o.foreground=o.cursor_clear=o.read_complete=o.prepared_nv0_sdr0=false;
        }else if(s->ready_mock==MOCK_READY_OVERLAP||s->ready_mock==MOCK_READY_NONRENDERING){
            // Replica of the visible 1x1 overlap: size is deliberately not
            // represented in the classifier. Only affirmative proof differs.
            struct tvled_overlay_facts f={.facts_current=true,.visibility_known=true,.visible=true,
                .iconic_known=true,.rect_known=true,.rect_nonempty=true,.intersects=true};
            if(s->ready_mock==MOCK_READY_NONRENDERING){
                f.cloak_known=true;f.cloak_flags=TVLED_OVERLAY_CLOAK_APP;
            }
            enum tvled_overlay_action a=tvled_overlay_classify(&f);
            o.no_overlays=a!=TVLED_OVERLAY_BLOCK;
            fprintf(stderr,"v7.2 mock-overlay case=%u action=%u proof_cloak=%d unknown_visible_pixel=%d\n",
                (unsigned)s->ready_mock,(unsigned)a,f.cloak_known,!f.cloak_known);
        }else if(s->ready_mock==MOCK_READY_TIMEOUT)o.prepared_nv0_sdr0=false;
        enum tvled_ready_result r=tvled_ready_observe(&gate,now,&o);
        fprintf(stderr,"v7.1 mock-ready case=%u sample=%u elapsed=%llu mask=%03x decision=%u reason=%u no_window=1 no_hdmi=1 frames=%u\n",
            (unsigned)s->ready_mock,++samples,(unsigned long long)(now-start),gate.last_mask,(unsigned)r,(unsigned)gate.reason,s->presented);
        if(r==TVLED_READY_ACCEPT)
            return s->ready_mock==MOCK_READY_STABLE||s->ready_mock==MOCK_READY_TRANSIENT||
                   s->ready_mock==MOCK_READY_NONRENDERING||s->ready_mock==MOCK_READY_TASKBAR_CLEAR||
                   s->ready_mock==MOCK_READY_ORDER_DIAGNOSTIC||s->ready_mock==MOCK_READY_SHELL_DIAGNOSTIC;
        if(r==TVLED_READY_REJECT)
            return stopped(s,o.no_overlays?TVLED_USER_STOP:TVLED_OCCLUDED);
        Sleep(20);
    }
    fprintf(stderr,"v7.1 mock-ready case=%u timeout samples=%u mask=%03x frames=%u\n",
            (unsigned)s->ready_mock,samples,gate.last_mask,s->presented);
    return stopped(s,TVLED_TRANSPORT);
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
        if(s->guard){FAIL(!test_mock_taskbar(s));FAIL(!test_mock_ready(s));}
    }else{
        FAIL(!TVLED_V8_GUARDED_RENDERER||!s->guard||s->guard->mock||!tvled_is_pmv2());
        struct target_id *t=&s->guard->target;
        DXGI_ADAPTER_DESC ad={0};
        HR(IDXGIAdapter_GetDesc(adapter,&ad));
        // Re-capture prepared carrier geometry after owner preparation on
        // the same physical monitor. HDR/SDR source format may differ.
        wchar_t before[128];memcpy(before,t->monitor_path,sizeof(before));
        FAIL(ad.VendorId!=0x10de||!luid_equal(ad.AdapterLuid,t->adapter)||
             !same_active_path(t,true)||wcscmp(before,t->monitor_path)||!nv_check(t,NV_PREPARED));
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
        RECT client={0};
        FAIL(!tvled_is_pmv2()||!GetClientRect(s->hwnd,&client)||
             client.right-client.left!=(LONG)w||client.bottom-client.top!=(LONG)h||
             MonitorFromWindow(s->hwnd,MONITOR_DEFAULTTONULL)!=od.Monitor);
        // User launch may leave PowerShell as foreground. Give normal input
        // activation a bounded opportunity while HDMI is still prepared SDR.
        FAIL(!wait_own_focus(s));
        FAIL(!ongoing(s));
        HR(IDXGIFactory2_MakeWindowAssociation(factory,s->hwnd,DXGI_MWA_NO_ALT_ENTER));
        FAIL(!ongoing(s));
        HR(IDXGIFactory2_CreateSwapChainForHwnd(factory,(IUnknown*)d,s->hwnd,&desc,NULL,s->monitor,&s->sc));
        FAIL(!ongoing(s));
        HR(IDXGISwapChain1_QueryInterface(s->sc,&IID_IDXGISwapChain3,(void**)&sc3));
        UINT support=0;
        HR(IDXGISwapChain3_CheckColorSpaceSupport(sc3,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,&support));
        FAIL(!(support&DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT));

        // Only after supervised ARM; never request a custom refresh/mode.
        FAIL(!ongoing(s));
        HR(IDXGISwapChain1_SetFullscreenState(s->sc,TRUE,s->monitor));
        FAIL(!ongoing(s));
        HR(IDXGISwapChain1_ResizeBuffers(s->sc,0,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0));
        FAIL(!ongoing(s));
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
        bool path_ok=same_active_path(t,false);
        fprintf(stderr,"v7.1 FSE t=%llu fs_rc=0x%08lx fullscreen=%d same=%d buffer_rc=0x%08lx "
            "buffer=%ux%u format=%u samples=%u path=%d\n",(unsigned long long)GetTickCount64(),
            (unsigned long)fs,fullscreen,same,(unsigned long)br,b.Width,b.Height,(unsigned)b.Format,b.SampleDesc.Count,path_ok);
        FAIL(!same||FAILED(br)||b.Width!=w||b.Height!=h||
             b.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||b.SampleDesc.Count!=1||!path_ok);
        // The shell can take time to retire its taskbar after our own mark.
        // Auto-hide is merely the immutable observed user preference. This
        // bounded wait is only in ordinary SDR before READY. It never treats
        // the visible activation strip as harmless and never permits a frame.
        uint64_t shell_until=GetTickCount64()+3000;
        if(shell_until>render_until(s->guard))shell_until=render_until(s->guard);
        FAIL(!mark_own_fullscreen(s,shell_until));
        FAIL(!wait_taskbar_clear(s,shell_until));
        uint64_t ready_until=GetTickCount64()+TVLED_READY_LIMIT_MS;
        if(ready_until>render_until(s->guard))ready_until=render_until(s->guard);
        FAIL(!stabilize_prepared(s,ready_until,"post-FSE-pre-color"));
        // Configure the FINAL native RGB8 swapchain, while desktop is SDR and
        // NV mode is still 0. Never repeat these setters after sending READY.
        FAIL(!ongoing(s));
        HR(IDXGISwapChain3_SetColorSpace1(sc3,DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709));
        FAIL(!ongoing(s));
        HR(IDXGISwapChain1_QueryInterface(s->sc,&IID_IDXGISwapChain4,(void**)&sc4));
        FAIL(!ongoing(s));
        HR(IDXGISwapChain4_SetHDRMetaData(sc4,DXGI_HDR_METADATA_TYPE_NONE,0,NULL));
        FAIL(!ongoing(s));
        s->carrier_prepared=true;
        FAIL(!stabilize_prepared(s,ready_until,"post-final-color"));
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
// Final pure admission and conservative receipt accounting are shared with
// the contract-only target. No late return can erase submission evidence.
static bool begin_native_submission(struct sink *s,uint64_t now,uint64_t until) {
    if(s->lease.phase!=TVLED_ACTIVE||!s->lease.pending||s->native_unknown||
       s->native_attempted==UINT_MAX||now>=until)return false;
    s->native_attempted++;
    s->native_unknown=true;
    return true;
}
static void finish_native_submission(struct sink *s,HRESULT result) {
    if(s->native_unknown&&result==S_OK){
        s->native_accepted++;s->native_unknown=false;
    }
}
static bool submit(struct output *o,ID3D11Texture2D *pack,unsigned w,unsigned h,int64_t pts,unsigned count){
    struct sink *s=o->sink;ID3D11Texture2D *back=NULL;bool ok=false;
    D3D11_TEXTURE2D_DESC src={0},dst={0};DXGI_SWAP_CHAIN_DESC1 sc={0};
    FAIL(!pack||!count||count>5||!o->epoch||!o->picture||!ongoing(s));
    ID3D11Texture2D_GetDesc(pack,&src);
    FAIL(src.Width!=w||src.Height!=h||src.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||
         src.SampleDesc.Count!=1||src.MipLevels!=1);
    if(!s->sc){FAIL(!first_pack_complete(o,s));}
    if(!s->sc)fprintf(stderr,"v6 GPU-complete prepared packed first-frame epoch=%" PRIu64 " picture=%" PRIu64 " pts=%" PRId64 " dims=%ux%u packets=%u; zero OWN overlays\n",o->epoch,o->picture,pts,w,h,count);
    if(!s->sc){FAIL(!set_up_swap(o,s,w,h));s->surface_generation=1;}
    if(s->film&&s->physical){
        const uint64_t now=GetTickCount64();
        if(!s->film_clock_bound){s->film_clock_bound=true;s->film_clock0=now;s->film_pts0=pts;}
        FAIL(pts<s->film_pts0||!s->film_tb.num||!s->film_tb.den);
        // Never present faster than the actual media PTS. A slow software
        // decoder is reported as slow; keep strict picture/RPU ordering.
        const int64_t dt=av_rescale_q(pts-s->film_pts0,s->film_tb,(AVRational){1,1000});
        FAIL(dt<0||dt>15000);
        uint64_t due=s->film_clock0+(uint64_t)dt;
        if(now>due+250){s->film_clock0+=now-due;due=now;} // no catch-up burst
        if(due>=render_until(s->guard)){s->film_clean_limit=true;goto done;}
        while(GetTickCount64()<due){
            if(!ongoing(s)||!exact(s))goto done;
            Sleep(5);
        }
    }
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
    // exact() may block in driver GET; deadline and STOP must be rechecked
    // after the last GET, immediately before any Present attempt.
    FAIL(!ongoing(s));
    if(s->film&&s->guard){
        // Once Present can be attempted, even a failed/ambiguous Present
        // must never cause negotiation or a grant replacement in this lease.
        FAIL(!film_cc_can_present(&s->guard->target));
        s->film_present_issued=true;
    }
    HRESULT pr;
    if(s->fault==1)pr=DXGI_STATUS_OCCLUDED;
    else if(s->fault==2)pr=DXGI_ERROR_DEVICE_REMOVED;
    else {
        // Fault injection is not a native submission. A non-S_OK native
        // return is ambiguous; S_OK remains accepted even after late STOP.
        uint64_t until=s->guard?render_until(s->guard):UINT64_MAX;
        FAIL(begin_native_submission(s,GetTickCount64(),until)==false);
        pr=IDXGISwapChain1_Present(s->sc,s->physical?1:0,0);
        finish_native_submission(s,pr);
    }
    // Fault inputs are synthetic negative tests; they never call Present.
    // DXGI_STATUS_OCCLUDED is success-coded but is not presentation.
    if(pr==DXGI_STATUS_OCCLUDED){stopped(s,TVLED_OCCLUDED);goto done;}
    if(pr==DXGI_ERROR_DEVICE_REMOVED||pr==DXGI_ERROR_DEVICE_RESET||
       FAILED(ID3D11Device_GetDeviceRemovedReason(o->dx->device))){
        stopped(s,TVLED_DEVICE_REMOVED);goto done;
    }
    FAIL(!ongoing(s));
    FAIL(!tvled_frame_presented(&s->lease,pr==S_OK,physical_check(s,NV_DV_ACTIVE)));
    FAIL(!ongoing(s)); // final GET/driver return may have crossed the stop deadline
    s->presented++;
    ok=true;
done:if(!ok){
        if(s->film_clean_limit)stopped(s,TVLED_NORMAL);
        else{s->failed=true;stopped(s,TVLED_RENDER);}
    }
    RELEASE(ID3D11Texture2D,back);
    return ok;
}
static bool committed(struct output *o){
    struct sink *s=o->sink;
    // No late FIRST acknowledgment on expiry/STOP. STOP receipt still
    // carries the actual accepted native submission count.
    if(!ongoing(s)||!tvled_frame_commit(&s->lease))return false;
    s->committed_frames++;
    if(s->guard&&!s->guard->first){
        if(!send_line(s->guard,"FIRST_PRESENT",NULL))return false;
        s->guard->first=true;
    }
    return true;
}
static bool await_disarmed(struct sink *s) {
    struct io_guard *g=s->guard;
    if(!g||(!s->lease.ready_sent&&!(g->arm_granted&&!g->mock)))return true;
    const uint64_t now=GetTickCount64();
    uint64_t until=g->mock?(now+3000):g->recovery_until;
    if(g->mock&&until>g->target.deadline)until=g->target.deadline;
    if(!s->notice_ok){
        if(s->physical)while(GetTickCount64()<until)Sleep(10);
        return false;
    }
    char line[MAX_LINE],want[MAX_LINE],stop[MAX_LINE],play[MAX_LINE];
    snprintf(want,sizeof(want),"DISARMED %s",g->nonce);
    snprintf(stop,sizeof(stop),"STOP %s",g->nonce);
    snprintf(play,sizeof(play),"PLAY %s",g->nonce);
    // The guard now owns mode-off. Never reactivate on a queued PLAY.
    // A stale STOP/PLAY may be in flight; only a valid DISARMED concludes.
    while(GetTickCount64()<until){
        if(!read_line(g,line,until)){
            if(s->physical)while(GetTickCount64()<until)Sleep(10);
            return false;
        }
        if(!strcmp(line,want)){
            // Restored original HDR timing/format need not equal the SDR
            // carrier. Guard owns exact complete-baseline comparison.
            struct target_id check=g->target;
            bool verified=!s->physical||(same_active_path(&check,true)&&
                 !wcscmp(check.monitor_path,g->target.monitor_path)&&nv_check(&check,NV_DISARMED));
            if(!verified&&s->physical)while(GetTickCount64()<until)Sleep(10);
            return verified&&GetTickCount64()<until;
        }
        uint8_t ignored=0;
        // A stale authenticated PLAY cannot resurrect output; normalize its
        // exact V8 CC0 form while draining toward DISARMED.
        if(strcmp(line,stop)&&strcmp(line,play)&&
           !(s->film&&film_play_grant(line,g->nonce,&ignored))){
            if(s->physical)while(GetTickCount64()<until)Sleep(10);
            return false;
        }
    }
    return false;
}
static bool quiesce(struct sink *s,bool success){
    stopped(s,success?TVLED_NORMAL:TVLED_RENDER);
    publish_stop_receipt(s);
    if(!s->ack_checked){
        s->ack_checked=true;s->ack_ok=await_disarmed(s);
        fprintf(stderr,"v6 stop-ack t=%llu disarmed=%d before teardown\n",
                (unsigned long long)GetTickCount64(),s->ack_ok);
    }
    return s->ack_ok;
}
static bool end_run(struct output *o,bool success,bool final){
    struct sink *s=o->sink;
    if(success && final && s->physical && !s->film) {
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
    if(s->physical&&s->guard&&s->guard->arm_granted&&!disarmed)ok=false;
    fprintf(stderr,"lease stopped: %s orderly_disarm=%d attempted=%u accepted=%u unknown=%u\n",
            tvled_reason_name(s->lease.reason),disarmed,s->native_attempted,s->native_accepted,s->native_unknown);
    if(s->physical&&!disarmed)fprintf(stderr,"UNVERIFIED_TEARDOWN: no further Present; bounded own-resource release is NOT physical recovery\n");

    if(s->sc&&s->physical){BOOL still=TRUE;
        // Never voluntarily expose a windowed carrier while mode7 is uncertain.
        // On failure no further Present; isolated guard/sentinel owns recovery.
        HRESULT leave=disarmed?IDXGISwapChain1_SetFullscreenState(s->sc,FALSE,NULL):E_ABORT;
        // With uncertain disarm, do not initiate another synchronous DXGI
        // call. Releasing our COM/window references is unavoidable at the
        // bounded deadline and is not a successful physical restoration.
        HRESULT check=disarmed?IDXGISwapChain1_GetFullscreenState(s->sc,&still,NULL):E_ABORT;
        ok=ok&&SUCCEEDED(leave)&&SUCCEEDED(check)&&!still;
    }
    if(!s->physical&&s->guard&&s->guard->mock&&s->taskbar_marker.mark_attempted){
        bool claim=tvled_taskbar_claim_unmark(&s->taskbar_marker,1,1,true,!s->lease.ready_sent,disarmed,
            s->lease.ready_sent&&!disarmed);
        bool cleared=claim&&tvled_taskbar_record_unmark(&s->taskbar_marker,1,1,true,true);
        fprintf(stderr,"v7.3 mock-taskbar cleanup unmark_claim=%d receipt=%d no_COM=1\n",claim,cleared);
        if(disarmed&&!cleared)ok=false;
    }
    if(!release_own_fullscreen_mark(s,disarmed))ok=false;
    RELEASE(IDXGISwapChain1,s->sc);RELEASE(IDXGIOutput,s->monitor);
    if(s->hwnd){if(!DestroyWindow(s->hwnd))ok=false;s->hwnd=NULL;}
    return ok;
}
static bool decode_poll(struct output *o){return ongoing(o->sink);}

/* CPU probe and experimental renderer share the identical input/decode gate.
 * Single track: declared P7 plus BL/EL/RPU, dovi_split as before.
 * Separate tracks: only FFmpeg's real Dolby Vision group, never guessed by
 * dimensions or file extension. Container profile may be undeclared.
 * Every displayed pair needs exact PTS and real FEL/metadata, no fallback.
 */
struct film_io_limit { struct sink *sink; uint64_t deadline; };
static int film_interrupt(void *opaque){
    struct film_io_limit *q=opaque;
    return GetTickCount64()>=q->deadline||(q->sink&&!ongoing(q->sink));
}
static bool local_film_path(const char *p){
    if(!p||strlen(p)<4||!isalpha((unsigned char)p[0])||p[1]!=':'||(p[2]!='\\'&&p[2]!='/'))return false;
    return !strchr(p+2,':')&&!strchr(p,'\r')&&!strchr(p,'\n');
}
struct film_input { int bl,el; bool split; unsigned profile; };
static const AVDOVIDecoderConfigurationRecord *film_config(const AVCodecParameters *c){
    const AVPacketSideData *sd=av_packet_side_data_get(c->coded_side_data,c->nb_coded_side_data,AV_PKT_DATA_DOVI_CONF);
    return sd&&sd->size>=sizeof(AVDOVIDecoderConfigurationRecord)?(void*)sd->data:NULL;
}
static bool film_video(const AVStream *s){
    return s&&s->codecpar->codec_type==AVMEDIA_TYPE_VIDEO&&!(s->disposition&AV_DISPOSITION_ATTACHED_PIC);
}
static bool film_rate(AVFormatContext *f,AVStream *s,AVRational *fps){
    *fps=av_guess_frame_rate(f,s,NULL);
    double rate=av_q2d(*fps);
    return s->time_base.num>0&&s->time_base.den>0&&rate>=23.95&&rate<=24.01;
}
static bool film_open(AVFormatContext **f,const char *path,struct film_io_limit *limit,struct film_input *in){
    AVDictionary *options=NULL;
    *in=(struct film_input){.bl=-1,.el=-1};
    if(!local_film_path(path)||!(*f=avformat_alloc_context()))return false;
    (*f)->interrupt_callback=(AVIOInterruptCB){film_interrupt,limit};
    (*f)->probesize=32*1024*1024;(*f)->max_analyze_duration=3000000;
    av_dict_set(&options,"protocol_whitelist","file",0);
    av_dict_set(&options,"format_whitelist","mov,matroska,mpegts",0);
    int rd=avformat_open_input(f,path,NULL,&options);av_dict_free(&options);
    if(rd<0||avformat_find_stream_info(*f,NULL)<0)return false;
    unsigned tracks=0;
    for(unsigned i=0;i<(*f)->nb_streams;i++)if(film_video((*f)->streams[i])){++tracks;in->bl=(int)i;}
    if(tracks==2){
        unsigned groups=0;
        for(unsigned i=0;i<(*f)->nb_stream_groups;i++){
            const AVStreamGroup *g=(*f)->stream_groups[i];
            if(g->type!=AV_STREAM_GROUP_PARAMS_DOLBY_VISION)continue;
            ++groups;
            if(g->nb_entries!=2||!g->params.layered_video||g->params.layered_video->el_index>1||!g->entries||
               !g->entries[0]||!g->entries[1]||g->entries[0]->type!=AV_STREAM_GROUP_ENTRY_STREAM||
               g->entries[1]->type!=AV_STREAM_GROUP_ENTRY_STREAM)return false;
            unsigned e=g->params.layered_video->el_index;
            AVStream *bs=g->entries[1-e]->stream,*es=g->entries[e]->stream;
            if(!film_video(bs)||!film_video(es)||bs==es||bs->index<0||es->index<0||
               (unsigned)bs->index>=(*f)->nb_streams||(unsigned)es->index>=(*f)->nb_streams||
               (*f)->streams[bs->index]!=bs||(*f)->streams[es->index]!=es)return false;
            in->bl=bs->index;in->el=es->index;
        }
        if(groups!=1||in->el<0)return false;
        in->split=true;
    }else if(tracks!=1||in->bl<0)return false;
    AVStream *s=(*f)->streams[in->bl];const AVCodecParameters *c=s->codecpar;
    const AVDOVIDecoderConfigurationRecord *dv=film_config(c);
    AVRational fp={0},efp={0};
    bool eligible=c->codec_id==AV_CODEC_ID_HEVC&&c->width==3840&&c->height==2160&&film_rate(*f,s,&fp);
    in->profile=dv?dv->dv_profile:0;
    if(in->split){
        AVStream *es=(*f)->streams[in->el];const AVCodecParameters *ec=es->codecpar;
        const AVDOVIDecoderConfigurationRecord *edv=film_config(ec);
        if(!in->profile&&edv)in->profile=edv->dv_profile;
        // No profile is invented for an undeclared optical source. Reject
        // contradictory declaration, non-HEVC, differing frame/time bases.
        eligible=eligible&&ec->codec_id==AV_CODEC_ID_HEVC&&film_rate(*f,es,&efp)&&
            av_cmp_q(fp,efp)==0&&av_cmp_q(s->time_base,es->time_base)==0&&
            ((ec->width==1920&&ec->height==1080)||(ec->width==3840&&ec->height==2160))&&
            (!dv||dv->dv_profile==7)&&(!edv||edv->dv_profile==7)&&
            (s->start_time==AV_NOPTS_VALUE||es->start_time==AV_NOPTS_VALUE||s->start_time==es->start_time);
        fprintf(stderr,"v7.6 split qualification group=%d BL=%dx%d EL=%dx%d declared_profile=%u fps=%d/%d tb=%d/%d eligible=%d (group only, not FEL proof)\n",
                in->split,c->width,c->height,ec->width,ec->height,in->profile,fp.num,fp.den,s->time_base.num,s->time_base.den,eligible);
    }else{
        eligible=eligible&&dv&&dv->dv_profile==7&&dv->bl_present_flag&&dv->el_present_flag&&dv->rpu_present_flag;
        fprintf(stderr,"v7.6 single qualification hevc=%d dims=%dx%d profile=%u BL=%u EL=%u RPU=%u fps=%d/%d qualified=%d (metadata only)\n",
                c->codec_id==AV_CODEC_ID_HEVC,c->width,c->height,in->profile,dv?dv->bl_present_flag:0,dv?dv->el_present_flag:0,dv?dv->rpu_present_flag:0,fp.num,fp.den,eligible);
    }
    return eligible;
}
static bool film_copy_meta(AVFrame *bl,const AVFrameSideData *src){
    if(!src||!src->size)return false;
    AVFrameSideData *d=av_frame_new_side_data(bl,src->type,src->size);
    if(!d)return false;
    memcpy(d->data,src->data,src->size);
    return true;
}
// For independently decoded M2TS pairs, RPU may reside on EL. Only copy exact
// side data from this frame; no previous-frame metadata, no synthesized RPU.
static bool film_pair_proof(AVFrame *b,AVFrame *e,bool split,bool first){
    if(!b||!e)return false;
    const AVFrameSideData *bm=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
    const AVFrameSideData *br=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_RPU_BUFFER);
    const AVFrameSideData *em=av_frame_get_side_data(e,AV_FRAME_DATA_DOVI_METADATA);
    const AVFrameSideData *er=av_frame_get_side_data(e,AV_FRAME_DATA_DOVI_RPU_BUFFER);
    if(b->best_effort_timestamp==AV_NOPTS_VALUE||b->best_effort_timestamp!=e->best_effort_timestamp||
       b->width!=3840||b->height!=2160||b->format!=e->format||
       (b->format!=AV_PIX_FMT_YUV420P10LE&&b->format!=AV_PIX_FMT_D3D11))
        return false;
    if(split){
        // Reject incomplete or conflicting metadata instead of guessing layer
        // ownership. If both declare RPU, the raw same-picture units must agree.
        if((bm!=NULL)!=(br!=NULL)||(em!=NULL)!=(er!=NULL))return false;
        if(br&&er&&(br->size!=er->size||memcmp(br->data,er->data,br->size)))return false;
        if(!bm){
            if(!em||!er||!film_copy_meta(b,em)||!film_copy_meta(b,er))return false;
            bm=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_METADATA);
            br=av_frame_get_side_data(b,AV_FRAME_DATA_DOVI_RPU_BUFFER);
            if(first)fprintf(stderr,"v7.6 split: same-PTS original EL RPU and parsed metadata copied exactly to BL\n");
        }
    }
    const AVDOVIMetadata *m=bm?(void*)bm->data:NULL;
    if(!br||!br->size||!m||!dvbridge_dv_bounds(m,bm->size)||!cb1_master_reference_transport(m,bm->size))return false;
    if(av_dovi_get_header(m)->disable_residual_flag||dvbridge_dv_is_mel(m))return false;
    int scale=av_dovi_get_header(m)->el_spatial_resampling_filter_flag?2:1;
    if(e->width*scale!=b->width||e->height*scale!=b->height)return false;
    struct pl_cb1_dovi_reference ref;
    return cb1_master_reference_map(&ref,m,bm->size,true)==CB1_MASTER_READY&&ref.residual;
}
enum {FILM_LEDGER=256};
struct film_ledger { int64_t v[FILM_LEDGER]; unsigned n; };
static bool film_record(struct film_ledger *q,int64_t pts,int64_t last){
    if(pts==AV_NOPTS_VALUE||q->n>=FILM_LEDGER||(last!=AV_NOPTS_VALUE&&pts<=last))return false;
    for(unsigned i=0;i<q->n;i++)if(q->v[i]==pts)return false;
    q->v[q->n++]=pts;return true;
}
static bool film_consume(struct film_ledger *q,int64_t pts){
    for(unsigned i=0;i<q->n;i++)if(q->v[i]==pts){q->v[i]=q->v[--q->n];return true;}
    return false;
}
static int film_pair_proof_selftest(void){
    struct film_ledger bl={0},el={0};
    // Distinct exact decode ledgers support B-frame reorder but never match a
    // missing, duplicated or stale AU; decoder order itself must be increasing.
    if(!film_record(&bl,300,AV_NOPTS_VALUE)||!film_record(&bl,100,AV_NOPTS_VALUE)||
       !film_record(&el,100,AV_NOPTS_VALUE)||!film_record(&el,300,AV_NOPTS_VALUE))return 1;
    if(film_record(&bl,100,AV_NOPTS_VALUE)||film_record(&el,AV_NOPTS_VALUE,0)||
       film_record(&el,100,100)||film_consume(&bl,200)||film_consume(&el,200))return 2;
    if(!film_consume(&bl,100)||!film_consume(&el,100)||!film_consume(&bl,300)||!film_consume(&el,300)||bl.n||el.n)return 3;
    if(film_pair_proof(NULL,NULL,true,true))return 4;
    for(unsigned i=0;i<FILM_LEDGER;i++)if(!film_record(&bl,i,AV_NOPTS_VALUE))return 5;
    if(film_record(&bl,FILM_LEDGER,AV_NOPTS_VALUE))return 6;
    puts("V7.6 separate-PTS ledger and null-proof: 6 groups PASS (no display)");
    return 0;
}
// The CPU-only preflight reaches the same exact pairing/metadata gate as the
// renderer. No output/device is created. Only two frames, bounded decode time.
static bool run_film(struct output *o,const char *path,unsigned frame_limit){
    struct sink *sink=o?o->sink:NULL;
    AVFormatContext *f=NULL;AVPacket *p=NULL;AVFrame *b=NULL,*e=NULL;
    struct decoder bl={0},el={0};
    const uint64_t boundary=sink&&sink->guard?render_until(sink->guard):GetTickCount64()+(o&&o->audit_only&&o->audit_skip?120000:8000);
    struct film_io_limit limit={sink,boundary};struct film_input in={0};
    struct film_ledger lb={0},le={0};
    int64_t last=AV_NOPTS_VALUE;unsigned doneframes=0,skipped=0;
    bool ok=false,eof=false,clean_limit=false;
    AVBufferRef *shared=NULL;
    if(o&&o->decode!=V8_SOFT){FAIL(!(shared=v8_device(o->dx->device)));bl.device=el.device=shared;}
    FAIL(!film_open(&f,path,&limit,&in));
    AVStream *s=f->streams[in.bl],*es=in.split?f->streams[in.el]:s;
    if(sink)sink->film_tb=s->time_base;
    FAIL(!d_init(&bl,s,in.split?NULL:"bl_rpu")||!d_init(&el,es,in.split?NULL:"el"));
    FAIL(!(p=av_packet_alloc()));
    if(o){o->epoch=1;o->picture=0;dvbridge_reset(o->bridge);pl_renderer_flush_cache(o->renderer);}
    fprintf(stderr,"V8 %s %s HEVC BL/EL decode, exact same-PTS actual FEL; %s; no audio\n",
            in.split?"separate-track":"single-track",v8_decode_name(o?o->decode:V8_SOFT),o?"GPU CB1 Master render":"CPU-only probe");
    // Multi-audio Blu-rays can emit >100k OTHER-stream packets in one minute.
    // Preserve the original live cap; only silent offline sampling gets the
    // longer bounded budget. Still deadline-limited inside the demux.
    const unsigned demux_cap=o&&o->audit_only&&o->audit_skip?2000000:100000;
    unsigned packets_read=0;
    for(;!eof&&doneframes<frame_limit&&packets_read<demux_cap;packets_read++){
        if(sink&&sink->physical&&doneframes&&GetTickCount64()+150>=boundary){clean_limit=true;break;}
        FAIL(GetTickCount64()>=boundary||(sink&&!ongoing(sink)));
        int rd=av_read_frame(f,p);
        FAIL(rd<0&&rd!=AVERROR_EOF);eof=rd<0;
        if(!eof&&p->stream_index!=in.bl&&(!in.split||p->stream_index!=in.el)){av_packet_unref(p);continue;}
        if(!eof){
            if(p->stream_index==in.bl){FAIL(!film_record(&lb,p->pts,last));}
            if(in.split&&p->stream_index==in.el){FAIL(!film_record(&le,p->pts,last));}
        }
        if(eof||!in.split||p->stream_index==in.bl){FAIL(!feed(&bl,eof?NULL:p));}
        if(eof||!in.split||p->stream_index==in.el){FAIL(!feed(&el,eof?NULL:p));}
        av_packet_unref(p);
        while(bl.n&&el.n&&doneframes<frame_limit){
            if(sink&&sink->physical&&doneframes&&GetTickCount64()+150>=boundary){clean_limit=true;break;}
            b=pop(&bl);e=pop(&el);int64_t pts=b->best_effort_timestamp;
            FAIL(pts!=e->best_effort_timestamp||(last!=AV_NOPTS_VALUE&&pts<=last)||
                 !film_consume(&lb,pts)||(in.split&&!film_consume(&le,pts)));
            FAIL(!film_pair_proof(b,e,in.split,!doneframes&&!skipped));
            // Only the isolated audit can skip leading pairs; decode from the
            // start to retain both reference chains, and never relax pairing.
            if(o&&o->audit_only&&skipped<o->audit_skip){
                ++skipped;last=pts;av_frame_free(&b);av_frame_free(&e);continue;
            }
            if(o){
                struct snap v={0};o->picture=doneframes+1;
                if(!render_pair(o,b,e,s->time_base,&v,!doneframes)){
                    if(sink->film_clean_limit&&doneframes){clean_limit=true;break;}
                    goto done;
                }
            }else fprintf(stderr,"v7.6 CPU paired valid FEL picture=%u pts=%" PRId64" BL=%dx%d EL=%dx%d\n",
                          doneframes+1,pts,b->width,b->height,e->width,e->height);
            last=pts;doneframes++;av_frame_free(&b);av_frame_free(&e);
        }
        if(clean_limit)break;
    }
    if(o&&o->audit_only)fprintf(stderr,"OFFSCREEN PRE-ROLL requested=%u skipped=%u demux_packets=%u cap=%u eof=%d\n",
            o->audit_skip,skipped,packets_read,demux_cap,eof);
    FAIL(!doneframes);
    if(eof&&!clean_limit&&doneframes<frame_limit)FAIL(bl.n||el.n||lb.n||le.n);
    if(!eof&&!clean_limit&&doneframes!=frame_limit)goto done;
    if(!o&&doneframes<frame_limit)goto done;
    ok=true;
 done:
    fprintf(stderr,"v7.6 film result split=%d actual_pairs=%u rendered=%u committed=%u normal=%d limit=%d no_audio=1\n",
            in.split,doneframes,sink?sink->presented:0,sink?sink->committed_frames:0,ok,clean_limit||doneframes==frame_limit);
    if(o&&o->end_run)ok=o->end_run(o,ok,true);
    av_frame_free(&b);av_frame_free(&e);av_packet_free(&p);
    dispose(&bl);dispose(&el);av_buffer_unref(&shared);avformat_close_input(&f);
    if(o)fprintf(stderr,"V8 BL/EL requested=%s paired=%u gpu_direct=%u/%u gpu_copy=%u/%u cpu_download=%u/%u cpu_upload=%u/%u\n",
            v8_decode_name(o->decode),doneframes,o->gpu_direct[0],o->gpu_direct[1],o->gpu_copies[0],o->gpu_copies[1],
            o->downloads[0],o->downloads[1],o->uploads[0],o->uploads[1]);
    return ok;
}
static int film_probe(const char *path){
    bool ok=run_film(NULL,path,2);
    printf("{\"film_metadata_qualified\":%s,\"real_fel_verified\":%s,\"no_gpu\":true,\"no_hdmi\":true}\n",
           ok?"true":"false",ok?"true":"false");
    return ok?0:3;
}
// Output-only readback for the bounded offscreen audit; never a real Present.
static bool audit_pack(struct output *o,ID3D11Texture2D *pack,unsigned w,unsigned h,int64_t pts,unsigned count){
    struct sink *s=o->sink;
    if(!o->audit_only||s->physical||s->guard||s->sc||!count)return false;
    ID3D11Texture2D *st=NULL;D3D11_MAPPED_SUBRESOURCE data={0};
    D3D11_TEXTURE2D_DESC td;ID3D11Texture2D_GetDesc(pack,&td);
    if(td.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||td.Width!=w||td.Height!=h)return false;
    td.Usage=D3D11_USAGE_STAGING;td.BindFlags=0;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    bool ok=false;HR(ID3D11Device_CreateTexture2D(o->dx->device,&td,NULL,&st));
    ID3D11DeviceContext_CopyResource(o->ctx,(ID3D11Resource*)st,(ID3D11Resource*)pack);
    HR(ID3D11DeviceContext_Map(o->ctx,(ID3D11Resource*)st,0,D3D11_MAP_READ,0,&data));
    uint64_t hash=seed;unsigned ymin=4095,ymax=0;
    for(unsigned y=0;y<h;y++){
        const uint8_t *row=(uint8_t*)data.pData+(size_t)y*data.RowPitch;
        hash=fnv(hash,row,4*w);
        for(unsigned x=0;x<w;x++){
            unsigned yc=(row[4*x+1]<<4)|(row[4*x+2]&15);
            if(yc<ymin)ymin=yc;
            if(yc>ymax)ymax=yc;
        }
    }
    printf("OFFSCREEN RGB8=%016" PRIx64 " pts=%" PRId64 " packets=%u Y12=%u..%u\n",hash,pts,count,ymin,ymax);
    ++s->verified;ok=true;
done:
    if(data.pData)ID3D11DeviceContext_Unmap(o->ctx,(ID3D11Resource*)st,0);
    RELEASE(ID3D11Texture2D,st);return ok;
}
static int tvled_hdmi_main(int argc,char **argv){
    if(argc==2&&!strcmp(argv[1],"--film-play-proof-selftest"))return film_play_proof_selftest();
    if(argc==2&&!strcmp(argv[1],"--film-v8-cc-selftest"))return film_v8_cc_selftest();
    if(argc==2&&!strcmp(argv[1],"--film-pair-proof-selftest"))return film_pair_proof_selftest();
    if(argc==3&&!strcmp(argv[1],"--film-probe"))return film_probe(argv[2]);
    // Reject non-film live modes, malformed invocations and missing guard
    // credentials before DPI, window, GPU or display discovery.
    if(argc<2)return 2;
    const bool film_audit=!strcmp(argv[1],"--offscreen-film-verify");
    enum v8_decode decode=V8_SOFT;
    if(argc>=4&&!strcmp(argv[argc-2],"--film-decode")){
        if(!film_audit&&strcmp(argv[1],"--guarded-film")&&strcmp(argv[1],"--guarded-film-mock"))return 2;
        if(!v8_parse_decode(argv[argc-1],&decode))return 2;
        argc-=2;
    }
    unsigned skip=0;
    if(film_audit&&argc==7&&!strcmp(argv[5],"--audit-skip-pairs")){
        uint64_t n=0;if(!arm_number(argv[6],10,2880,&n))return 2;skip=(unsigned)n;argc-=2;
    }
    if(!strcmp(argv[1],"--guarded-hdmi"))return 3;
    if(!strcmp(argv[1],"--guarded-film")){
        if(TVLED_V8_GUARDED_RENDERER!=1)return 3;
        if(argc!=12||strcmp(argv[4],"--guard-pipe")||strcmp(argv[6],"--nonce")||
           strcmp(argv[8],"--guard-pid")||strcmp(argv[10],"--guard-birth")||
           !token_ok(argv[7])||!local_film_path(argv[3]))return 2;
    }
    // Establish the true pixel coordinate system before ANY display / D3D /
    // guard or window work. A 200% desktop must not appear as 1920x1080.
    if(!tvled_init_pmv2()){fputs("PMv2 process coordinate admission failed\n",stderr);return 4;}
    struct output o={.decode=decode,.audit_only=film_audit,.audit_skip=skip};struct io_guard guard={0};struct sink sink={0};
    pl_log log=NULL;ID3DBlob *bin=NULL,*err=NULL;FILE *shader=NULL;char *source=NULL;
    struct snap *snaps=NULL;unsigned frames=0,epochs=1;int rc=1;
    if(argc<5){fputs("V8 renderer requires supervisor credentials and a local FEL input.\n",stderr);return 2;}
    sink.film_cc_mismatch_mock=!strcmp(argv[1],"--guarded-film-cc-mismatch-mock");

    sink.film=film_audit||!strcmp(argv[1],"--guarded-film")||!strcmp(argv[1],"--guarded-film-mock")||
              sink.film_cc_mismatch_mock;

    bool mock_mode=!strcmp(argv[1],"--guarded-mock")||!strcmp(argv[1],"--guarded-film-mock")||
                   sink.film_cc_mismatch_mock;
    if(sink.film&&mock_mode)sink.verify_copy=true;
    if(!strcmp(argv[1],"--guarded-mock-ready-stable")){mock_mode=true;sink.ready_mock=MOCK_READY_STABLE;}
    if(!strcmp(argv[1],"--guarded-mock-ready-transient")){mock_mode=true;sink.ready_mock=MOCK_READY_TRANSIENT;}
    if(!strcmp(argv[1],"--guarded-mock-ready-overlap")){mock_mode=true;sink.ready_mock=MOCK_READY_OVERLAP;}
    if(!strcmp(argv[1],"--guarded-mock-ready-timeout")){mock_mode=true;sink.ready_mock=MOCK_READY_TIMEOUT;}
    if(!strcmp(argv[1],"--guarded-mock-ready-stop")){mock_mode=true;sink.ready_mock=MOCK_READY_STOP;}
    if(!strcmp(argv[1],"--guarded-mock-ready-nonrendering")){mock_mode=true;sink.ready_mock=MOCK_READY_NONRENDERING;}
    if(!strcmp(argv[1],"--guarded-mock-taskbar-clear")){mock_mode=true;sink.ready_mock=MOCK_READY_TASKBAR_CLEAR;}
    if(!strcmp(argv[1],"--guarded-mock-taskbar-mark-fail")){mock_mode=true;sink.ready_mock=MOCK_READY_TASKBAR_MARK_FAIL;}
    if(!strcmp(argv[1],"--guarded-mock-taskbar-remains")){mock_mode=true;sink.ready_mock=MOCK_READY_TASKBAR_REMAINS;}
    if(!strcmp(argv[1],"--guarded-mock-order-diagnostic")){mock_mode=true;sink.ready_mock=MOCK_READY_ORDER_DIAGNOSTIC;}
    if(!strcmp(argv[1],"--guarded-mock-order-unknown")){mock_mode=true;sink.ready_mock=MOCK_READY_ORDER_UNKNOWN;}
    if(!strcmp(argv[1],"--guarded-mock-order-foreign")){mock_mode=true;sink.ready_mock=MOCK_READY_ORDER_FOREIGN;}
    if(!strcmp(argv[1],"--guarded-mock-order-fse-drift")){mock_mode=true;sink.ready_mock=MOCK_READY_ORDER_FSE_DRIFT;}
    if(!strcmp(argv[1],"--guarded-mock-shell-diagnostic")){mock_mode=true;sink.ready_mock=MOCK_READY_SHELL_DIAGNOSTIC;}
    bool guarded=!strcmp(argv[1],"--guarded-film")||mock_mode;
    if(guarded){
        sink.physical=!strcmp(argv[1],"--guarded-film");
        if(sink.physical&&!TVLED_V8_GUARDED_RENDERER){fputs("live HDMI disarmed at build time\n",stderr);return 3;}
        if(argc!=(sink.physical?12:8)||strcmp(argv[4],"--guard-pipe")||strcmp(argv[6],"--nonce"))return 2;
        uint64_t pid=0,born=0;
        if(sink.physical&&(!arm_number(argv[9],10,UINT32_MAX,&pid)||!pid||
                          !arm_number(argv[11],10,UINT64_MAX,&born)||!born))return 2;
        if(!armed(&guard,argv[5],argv[7],!sink.physical,(DWORD)pid,born)){
            if(guard.arm_granted)sink.guard=&guard;
            fputs("guard PRECHECK/ARM missing/invalid\n",stderr);goto done;
        }
        sink.guard=&guard;guard.target.film=sink.film&&sink.physical;
        frames=sink.physical?300:2;
    }else{
        if(!strcmp(argv[1],"--offscreen-fault")){
            if(argc!=6)return 2;
            sink.fault=!strcmp(argv[5],"occluded")?1:!strcmp(argv[5],"removed")?2:!strcmp(argv[5],"stale")?3:0;
            if(!sink.fault)return 2;
        }else if(argc!=5|| (!film_audit&&strcmp(argv[1],"--offscreen")&&strcmp(argv[1],"--offscreen-verify")))return 2;
        sink.verify_copy=!strcmp(argv[1],"--offscreen-verify");char *end=NULL;
        unsigned long n=strtoul(argv[4],&end,10);if(!end||*end||!n||n>6)return 2;
        frames=(unsigned)n;epochs=2; // prove seek/new metadata generation offscreen
    }
    if(!sink.film){FAIL(!(snaps=calloc(frames,sizeof(*snaps))));}
    FAIL(!(shader=fopen(argv[2],"rb")));FAIL(fseek(shader,0,SEEK_END));long n=ftell(shader);
    FAIL(n<=0||n>65536||fseek(shader,0,SEEK_SET)||!(source=malloc(n))||fread(source,1,n,shader)!=(size_t)n);
    HRESULT c=D3DCompile(source,n,argv[2],NULL,NULL,"pack_reconstructed","cs_5_0",D3DCOMPILE_WARNINGS_ARE_ERRORS,0,&bin,&err);
    if(err)fwrite(ID3D10Blob_GetBufferPointer(err),1,ID3D10Blob_GetBufferSize(err),stderr);
    FAIL(FAILED(c));
    log=pl_log_create(PL_API_VER,pl_log_params(.log_cb=pl_log_simple,.log_priv=stderr,.log_level=PL_LOG_WARN));
    o.dx=pl_d3d11_create(log,pl_d3d11_params(.allow_software=false,.flags=decode==V8_SOFT?0:D3D11_CREATE_DEVICE_VIDEO_SUPPORT));FAIL(!o.dx||o.dx->software);
    ID3D11Device_GetImmediateContext(o.dx->device,&o.ctx);
    HR(ID3D11Device_CreateComputeShader(o.dx->device,ID3D10Blob_GetBufferPointer(bin),ID3D10Blob_GetBufferSize(bin),NULL,&o.shader));
    o.renderer=pl_renderer_create(log,o.dx->gpu);o.bridge=dvbridge_create();FAIL(!o.renderer||!o.bridge);
    o.sink=&sink;o.present=submit;o.committed=committed;
    o.poll=decode_poll;o.end_run=end_run;
    if(film_audit){o.present=audit_pack;o.committed=NULL;o.end_run=NULL;}
    bool ran=sink.film?run_film(&o,argv[3],frames):run(&o,argv[3],epochs,frames,snaps);
    if(film_audit){
        FAIL(!ran||sink.verified!=frames||sink.native_attempted||sink.sc||sink.physical);
        printf("PASS V8 FILM OFFSCREEN verified=%u NO HDMI NO PRESENT\n",sink.verified);rc=0;goto done;
    }
    if(sink.fault){
        FAIL(ran||sink.presented||sink.committed_frames||!sink.failed);
        printf("PASS injected fault=%u, no native present or metadata commit\n",sink.fault);rc=0;goto done;
    }
    FAIL(!ran||!sink.presented||(!sink.film&&sink.presented!=epochs*frames)||
         (sink.film&&!sink.physical&&(sink.presented!=frames||sink.verified!=frames))||sink.committed_frames!=sink.presented);
    printf("PASS %u native Present S_OK, %u verify-copy frames, no app color processing after pack; %s\n",
          sink.presented,sink.verified,sink.physical?"guarded physical (not TV OSD proof)":"unattached swapchain, NO HDMI");
    rc=0;
done:
    if(!film_audit&&!close_sink(&sink,rc==0))rc=1;
    if(guard.pipe){
        send_line(&guard,rc?"ERROR":"EXIT",rc?"RENDER_OR_ADMISSION":NULL);
        CloseHandle(guard.pipe);
    }
    if(guard.peer)CloseHandle(guard.peer);
    free(snaps);if(shader)fclose(shader);free(source);RELEASE(ID3D10Blob,bin);RELEASE(ID3D10Blob,err);
    RELEASE(ID3D11Texture2D,o.stage[0]);RELEASE(ID3D11Texture2D,o.stage[1]);
    dvbridge_destroy(o.bridge);pl_renderer_destroy(&o.renderer);RELEASE(ID3D11ComputeShader,o.shader);
    RELEASE(ID3D11DeviceContext,o.ctx);pl_d3d11_destroy(&o.dx);pl_log_destroy(&log);return rc;
}

// Contract test build has a single, fixed CPU-only entry. It cannot open
// a player, decode a file, connect to a pipe, construct a window or call D3D.
#if defined(TVLED_V8_CONTRACT_ONLY)
#if TVLED_V8_GUARDED_RENDERER
#error Build the contract runner without live admission.
#endif
static int arm_selftest(void)
{
    struct io_guard g = {.nonce = "0123456789abcdef0123456789abcdef"};
    char line[MAX_LINE];
    static const char *suffixes[] = {
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 16000",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 16001",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 1000",
        "00000000 89ABCDEF 0 4 0 \\\\.\\DISPLAY1 11000",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 11000 extra",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 18446744073709551616",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 -100",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 11000 ",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY 11000",
        "00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1x 11000",
        "00000000 89ABCDEF 0 4294967296 123 \\\\.\\DISPLAY1 11000",
        "00000000 89ABCDEF -1 4 123 \\\\.\\DISPLAY1 11000",
        "00000000 89ABCDEG 0 4 123 \\\\.\\DISPLAY1 11000",
        "000000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1 11000",
    };
    const unsigned count = sizeof(suffixes) / sizeof(*suffixes);
    for (unsigned i = 0; i < count; ++i) {
        snprintf(line, sizeof(line), "ARM %s %s", g.nonce, suffixes[i]);
        if (parse_arm(&g, line, 1000) != (i == 0)) return 1;
        if (g.target.deadline != 16000 || g.target.display != 123 ||
            g.target.adapter.LowPart != 0x89abcdefu || g.target.target != 4 ||
            strcmp(g.target.gdi, "\\\\.\\DISPLAY1")) return 2;
    }
    snprintf(line, sizeof(line), "ARM ffffffffffffffffffffffffffffffff %s", suffixes[0]);
    if (parse_arm(&g, line, 1000)) return 3;
    printf("PASS %u V8 ARM identity, nonce and lease parser cases\n", count + 1);
    return 0;
}
static int native_protocol_selftest(void) {
    const char *n="0123456789abcdef0123456789abcdef";
    const char *id="00000000 89ABCDEF 0 4 123 \\\\.\\DISPLAY1";
    struct io_guard g={0};char line[MAX_LINE];unsigned cases=0;
    memcpy(g.nonce,n,strlen(n)+1);
    snprintf(line,sizeof(line),"ARM %s %s 16000 24000",n,id);
    if(parse_native_arm(&g,line,1000))return 1;cases++;
    snprintf(line,sizeof(line),"PRECHECK %s %s 7001",n,id);
    if(parse_precheck(&g,line,1000))return 1;cases++;
    snprintf(line,sizeof(line),"PRECHECK ffffffffffffffffffffffffffffffff %s 6000",id);
    if(parse_precheck(&g,line,1000))return 1;cases++;
    snprintf(line,sizeof(line),"PRECHECK %s %s 6000",n,id);
    if(!parse_precheck(&g,line,1000)||g.precheck_until!=6000||g.arm_granted)return 1;cases++;
    g.native_authenticated=true;
    static const char *bad[]={"15000","15000 15000","15000 23001","15000 24000 extra","15000 -1","1001 9001","4000 12000","20000 28000"};
    for(unsigned i=0;i<sizeof(bad)/sizeof(bad[0]);i++){
        snprintf(line,sizeof(line),"ARM %s %s %s",n,id,bad[i]);
        if(parse_native_arm(&g,line,1000)||g.arm_granted)return 1;cases++;
    }
    snprintf(line,sizeof(line),"ARM %s 00000000 89ABCDEF 0 4 124 \\\\.\\DISPLAY1 16000 24000",n);
    if(parse_native_arm(&g,line,1000))return 1;cases++;
    snprintf(line,sizeof(line),"ARM ffffffffffffffffffffffffffffffff %s 16000 24000",id);
    if(parse_native_arm(&g,line,1000))return 1;cases++;
    snprintf(line,sizeof(line),"ARM %s %s 16000 24000",n,id);
    if(parse_native_arm(&g,line,6000))return 1;cases++;
    snprintf(line,sizeof(line),"ARM %s %s 16000 24000",n,id);
    if(!parse_native_arm(&g,line,1000)||!g.arm_granted||g.recovery_until!=24000)return 1;cases++;
    snprintf(line,sizeof(line),"ARM %s %s 16000 24000",n,id);
    if(parse_native_arm(&g,line,1000))return 1;cases++;
    struct sink s={0};
    if(begin_native_submission(&s,1,2))return 1;cases++;
    s.lease.phase=TVLED_ACTIVE;s.lease.pending=true;
    if(begin_native_submission(&s,2,2))return 1;cases++; // GET ended at expiry
    if(!begin_native_submission(&s,1,2)||s.native_attempted!=1||!s.native_unknown||
       s.native_accepted||begin_native_submission(&s,1,2))return 1;cases++;
    stopped(&s,TVLED_LEASE); // re-entrant stop must not publish a receipt
    if(s.lease.stop_announced||!s.native_unknown)return 1;cases++;
    finish_native_submission(&s,S_OK); // late S_OK
    if(s.native_attempted!=1||s.native_accepted!=1||s.native_unknown||
       begin_native_submission(&s,1,2))return 1;cases++;
    memset(&s,0,sizeof(s));s.lease.phase=TVLED_ACTIVE;s.lease.pending=true;
    if(!begin_native_submission(&s,1,2))return 1;
    finish_native_submission(&s,DXGI_STATUS_OCCLUDED);
    if(!s.native_unknown||s.native_accepted||s.native_attempted!=1||
       begin_native_submission(&s,1,2))return 1;cases++;
    printf("PASS %u native PRECHECK, frozen identity, dual deadline, late/unknown submission CPU cases\n",cases);
    return 0;
}
int main(void)
{
    if (arm_selftest() || native_protocol_selftest() || film_play_proof_selftest() || film_v8_cc_selftest() ||
        film_pair_proof_selftest()) return 1;
    puts("V8 CPU contract PASS; no media, device, guard launch, window or Present");
    return 0;
}
#elif TVLED_V8_GUARDED_RENDERER
int wmain(int argc,wchar_t **wargv){
    char **argv=calloc((size_t)argc+1,sizeof(*argv));if(!argv)return 2;
    int rc=2;
    for(int i=0;i<argc;i++){
        int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wargv[i],-1,NULL,0,NULL,NULL);
        if(n<=0||!(argv[i]=malloc(n))||!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wargv[i],-1,argv[i],n,NULL,NULL))goto done;
    }
    rc=tvled_hdmi_main(argc,argv);
done:
    for(int i=0;i<argc;i++)free(argv[i]);
    free(argv);return rc;
}
#else
int main(int argc,char **argv){return tvled_hdmi_main(argc,argv);}
#endif
