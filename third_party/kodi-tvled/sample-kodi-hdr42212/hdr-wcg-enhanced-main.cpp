
// Real fixed host. The exact source above is unmodified. Its helpers retain their
// actual process names, arguments, return checks and mode-4 behaviour.
// The supervisor cannot certify recovery after kernel/driver failure or owner death.
#include "tvled/renderer.hpp"
#include "blob_fixture.hpp"
#include <bcrypt.h>
#include <tlhelp32.h>
#include <array>
#include <fstream>
#include <cwchar>
#include <sstream>
#ifndef KODI_EXACT_SAMPLE_LIVE
#define KODI_EXACT_SAMPLE_LIVE 0
#endif
namespace {
struct H {HANDLE h{};H()=default;explicit H(HANDLE x):h(x){};H(const H&)=delete;~H(){if(h&&h!=INVALID_HANDLE_VALUE)CloseHandle(h);} };
std::filesystem::path executable() {
 std::wstring p(32768,L'\0');auto n=GetModuleFileNameW(nullptr,p.data(),DWORD(p.size()));
 if(!n||n>=p.size())return {};p.resize(n);return p;
}
std::wstring env(const wchar_t* name){wchar_t s[256]{};auto n=GetEnvironmentVariableW(name,s,DWORD(std::size(s)));return n&&n<std::size(s)?std::wstring(s,n):std::wstring();}
std::wstring randomToken(){
 unsigned char b[16]{};if(BCryptGenRandom(nullptr,b,sizeof b,BCRYPT_USE_SYSTEM_PREFERRED_RNG)<0)return {};
 constexpr wchar_t hex[]=L"0123456789abcdef";std::wstring s;for(auto v:b){s+=hex[v>>4];s+=hex[v&15];}return s;
}
struct Lease {DWORD supervisor{},id{};uint64_t deadline{};std::wstring token;bool drsTemp{};};
std::filesystem::path journalPath(){return fixedhost::dataPath/L"kodi-exact-one-shot-pending.txt";}
bool saveLease(const Lease& a){
 // CREATE_NEW; never overwrite unresolved trials.
 H file(CreateFileW(journalPath().c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
 if(file.h==INVALID_HANDLE_VALUE)return false;
 auto s=std::to_string(a.supervisor)+" "+std::to_string(a.id)+" "+std::to_string(a.deadline)+" "+KODI::PLATFORM::WINDOWS::FromW(a.token)+" "+std::to_string(a.drsTemp)+"\n";DWORD n{};
 return WriteFile(file.h,s.data(),DWORD(s.size()),&n,nullptr)&&n==s.size()&&FlushFileBuffers(file.h);
}
std::optional<Lease> getLease(bool requireSupervisor=true) {
 std::ifstream f(journalPath());Lease a;std::string t;int temp=-1;if(!(f>>a.supervisor>>a.id>>a.deadline>>t>>temp)||t.size()!=32||(temp!=0&&temp!=1))return {};a.drsTemp=temp==1;
 a.token=std::wstring(t.begin(),t.end());
 if(a.token!=env(L"KODI_EXACT_SAMPLE_TOKEN")||!a.id||!a.supervisor)return {};
 if(requireSupervisor){H sup(OpenProcess(SYNCHRONIZE,FALSE,a.supervisor));if(!sup.h||WaitForSingleObject(sup.h,0)!=WAIT_TIMEOUT)return {};}
 return a;
}
uint64_t birth(HANDLE h) {
 FILETIME a{},b{},c{},d{};if(!GetProcessTimes(h,&a,&b,&c,&d))return 0;
 return (uint64_t(a.dwHighDateTime)<<32)|a.dwLowDateTime;
}
std::filesystem::path ownerPath(){return fixedhost::dataPath/L"kodi-exact-owner-pending.txt";}
bool saveOwner(const Lease& a){
 H f(CreateFileW(ownerPath().c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));if(f.h==INVALID_HANDLE_VALUE)return false;
 auto t=birth(GetCurrentProcess());if(!t)return false;
 std::string s=std::to_string(GetCurrentProcessId())+" "+std::to_string(t)+" "+KODI::PLATFORM::WINDOWS::FromW(a.token)+"\n";DWORD n=0;
 return WriteFile(f.h,s.data(),DWORD(s.size()),&n,nullptr)&&n==s.size()&&FlushFileBuffers(f.h);
}
DWORD parentPid(DWORD child){
 H snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0));if(snap.h==INVALID_HANDLE_VALUE)return 0;
 PROCESSENTRY32W e{};e.dwSize=sizeof e;
 if(!Process32FirstW(snap.h,&e))return 0;
 do{if(e.th32ProcessID==child)return e.th32ParentProcessID;}while(Process32NextW(snap.h,&e));return 0;
}
bool sameImage(HANDLE proc){
 wchar_t path[32768]{};DWORD n=DWORD(std::size(path));
 if(!QueryFullProcessImageNameW(proc,0,path,&n))return false;
 auto ours=executable().wstring();return !_wcsicmp(ours.c_str(),path);
}
bool authorizedCleanupHelper(const Lease& a,bool partner){
 std::ifstream f(ownerPath());DWORD pid{};uint64_t t{};std::string token;
 if(!(f>>pid>>t>>token)||token!=KODI::PLATFORM::WINDOWS::FromW(a.token))return false;
 H owner(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid));
 if(!owner.h||WaitForSingleObject(owner.h,0)!=WAIT_TIMEOUT||birth(owner.h)!=t||!sameImage(owner.h))return false;
 DWORD pp=parentPid(GetCurrentProcessId());
 if(!partner)return pp==pid;
 H first(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pp));
 return first.h&&sameImage(first.h)&&WaitForSingleObject(first.h,0)==WAIT_TIMEOUT&&parentPid(pp)==pid;
}

bool acknowledgeOwnerExit(const wchar_t* stage){ // report only; never clear a pending lease automatically
 std::printf("lease pending, stage=%ls; physical picture confirmation remains separate\n",stage);return false;
}
struct Baseline {
 NvU32 id{};NV_HDR_COLOR_DATA hdr{};NV_COLOR_DATA color{};NV_TIMING timing{};
};
bool equalTimingStrict(const NV_TIMING& a,const NV_TIMING& b){
 return a.HVisible==b.HVisible&&a.HBorder==b.HBorder&&a.HFrontPorch==b.HFrontPorch&&a.HSyncWidth==b.HSyncWidth&&a.HTotal==b.HTotal&&a.HSyncPol==b.HSyncPol&&
 a.VVisible==b.VVisible&&a.VBorder==b.VBorder&&a.VFrontPorch==b.VFrontPorch&&a.VSyncWidth==b.VSyncWidth&&a.VTotal==b.VTotal&&a.VSyncPol==b.VSyncPol&&a.interlaced==b.interlaced&&a.pclk==b.pclk&&
 a.etc.status==b.etc.status&&a.etc.rrx1k==b.etc.rrx1k&&a.etc.flag==b.etc.flag;
}
std::optional<Baseline> baseline(bool requireSDR) {
 if(!fixedhost::bound&&!fixedhost::bind())return {};
 if(!fixedhost::currentFixedMode())return {};
 auto target=OpenDisplay(fixedhost::gdi,false);if(!target)return {};
 auto hdr=GetHdr(*target);auto color=GetColour(*target);auto timing=GetTiming(*target,NV_TIMING_OVERRIDE_CURRENT);
 auto mode=GetActiveDisplay(fixedhost::gdi);bool sdr=ReportedSdr(*target);
 NV_GET_VRR_INFO v{};v.version=NV_GET_VRR_INFO_VER;auto vr=NvAPI_Disp_GetVRRInfo(*target,&v);
 NvAPI_Unload();
 if(!hdr||!color||!timing||!mode.hdmi||!mode.format||!IsMovieTiming(*timing,*mode.format)||(timing->etc.status&0xffff)==DOLBY_VISION_TIMING_STATUS)return {};
 if(requireSDR){DISPLAYCONFIG_PATH_INFO path{};DISPLAYCONFIG_MODE_INFO mi{};if(!fixedhost::ownedPath(path,mi))return {};
 DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 ac{};ac.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2,sizeof(ac),path.targetInfo.adapterId,path.targetInfo.id};
 if(DisplayConfigGetDeviceInfo(&ac.header)!=ERROR_SUCCESS||ac.activeColorMode!=DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR||ac.wideColorUserEnabled||ac.highDynamicRangeUserEnabled||ac.colorEncoding!=DISPLAYCONFIG_COLOR_ENCODING_RGB||ac.bitsPerColorChannel!=8)return {};}
 if(requireSDR&&(CWIN32Util::GetWindowsHDRStatus()!=HDR_STATUS::HDR_OFF||hdr->hdrMode!=NV_HDR_MODE_OFF||!sdr||color->data.colorFormat!=NV_COLOR_FORMAT_RGB||
                  color->data.bpc!=NV_BPC_8||color->data.dynamicRange!=NV_DYNAMIC_RANGE_VESA||vr!=NVAPI_OK||v.bIsDisplayInVRRMode||v.bIsVRRPossible))return {};
 return Baseline{*target,*hdr,*color,*timing};
}
bool matchBaseline(const Baseline& a,const Baseline& b) {
 const auto& x=a.hdr;const auto& y=b.hdr;
 return a.id==b.id&&equalTimingStrict(a.timing,b.timing)&&x.hdrMode==y.hdrMode&&x.hdrColorFormat==y.hdrColorFormat&&x.hdrDynamicRange==y.hdrDynamicRange&&x.hdrBpc==y.hdrBpc&&
 x.static_metadata_descriptor_id==y.static_metadata_descriptor_id&&!std::memcmp(&x.mastering_display_data,&y.mastering_display_data,sizeof x.mastering_display_data)&&
 a.color.data.colorFormat==b.color.data.colorFormat&&a.color.data.dynamicRange==b.color.data.dynamicRange&&a.color.data.bpc==b.color.data.bpc&&a.color.data.colorimetry==b.color.data.colorimetry&&
 a.color.data.depth==b.color.data.depth&&a.color.data.colorSelectionPolicy==b.color.data.colorSelectionPolicy;
}
struct DiskBaseline { uint32_t version{1},size{}; LUID luid{};UINT target{}; Baseline state{}; };
std::filesystem::path baselinePath(){return fixedhost::dataPath/L"kodi-exact-baseline-pending.bin";}
bool saveBaseline(const Baseline& b){
 DiskBaseline d{};d.size=sizeof d;d.luid=fixedhost::luid;d.target=fixedhost::target;d.state=b;
 H f(CreateFileW(baselinePath().c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));DWORD n{};
 return f.h!=INVALID_HANDLE_VALUE&&WriteFile(f.h,&d,sizeof d,&n,nullptr)&&n==sizeof d&&FlushFileBuffers(f.h);
}
bool matchSaved(const Baseline& b){
 DiskBaseline d{};H f(CreateFileW(baselinePath().c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));DWORD n{};
 return f.h!=INVALID_HANDLE_VALUE&&ReadFile(f.h,&d,sizeof d,&n,nullptr)&&n==sizeof d&&d.version==1&&d.size==sizeof d&&
 d.target==fixedhost::target&&d.luid.LowPart==fixedhost::luid.LowPart&&d.luid.HighPart==fixedhost::luid.HighPart&&matchBaseline(d.state,b);
}

LRESULT CALLBACK WndProc(HWND w,UINT m,WPARAM wp,LPARAM lp){
 switch(m) {
 case WM_SETCURSOR: SetCursor(nullptr);return TRUE;
 case WM_ERASEBKGND:return TRUE;
 case WM_CLOSE:fixedhost::playing=false;return 0; // no destruction before cleanup
 case WM_KEYDOWN:if(wp==VK_ESCAPE){fixedhost::playing=false;return 0;}break;
 }
 return DefWindowProcW(w,m,wp,lp);
}
bool makeNativeWindow(){
 if(!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)&&
    GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext())!=DPI_AWARENESS_PER_MONITOR_AWARE)return false;
 MONITORINFOEXW mon{};mon.cbSize=sizeof mon;
 struct Context{MONITORINFOEXW* m;bool found;}; Context a{&mon,false};
 EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM data)->BOOL{
   auto* x=reinterpret_cast<Context*>(data);MONITORINFOEXW i{};i.cbSize=sizeof i;
   if(GetMonitorInfoW(h,&i)&&!_wcsicmp(i.szDevice,fixedhost::gdi.c_str())){*x->m=i;x->found=true;return FALSE;}return TRUE;
 },reinterpret_cast<LPARAM>(&a));
 if(!a.found||mon.rcMonitor.right-mon.rcMonitor.left!=fixedhost::width||mon.rcMonitor.bottom-mon.rcMonitor.top!=fixedhost::height)return false;
 WNDCLASSW c{};c.hInstance=GetModuleHandleW(nullptr);c.lpfnWndProc=WndProc;c.lpszClassName=L"KodiExactSingleSample";
 if(!RegisterClassW(&c)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return false;
 fixedhost::window=CreateWindowExW(0,c.lpszClassName,L"Kodi exact experimental single test",WS_POPUP,
  mon.rcMonitor.left,mon.rcMonitor.top,fixedhost::width,fixedhost::height,nullptr,nullptr,c.hInstance,nullptr);
 if(!fixedhost::window)return false;
 ShowWindow(fixedhost::window,SW_SHOW);UpdateWindow(fixedhost::window); // never forced foreground activation
 return true;
}
void pump(){
 MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){if(msg.message==WM_QUIT)fixedhost::playing=false;TranslateMessage(&msg);DispatchMessageW(&msg);}
}
bool windowGate() {
 if(!fixedhost::window||GetForegroundWindow()!=fixedhost::window||!IsWindowVisible(fixedhost::window)||IsIconic(fixedhost::window)||!fixedhost::currentFixedMode())return false;
 RECT r{};POINT a{},b{};
 if(!GetClientRect(fixedhost::window,&r))return false;
 a={r.left,r.top};b={r.right,r.bottom};if(!ClientToScreen(fixedhost::window,&a)||!ClientToScreen(fixedhost::window,&b))return false;
 MONITORINFO i{};i.cbSize=sizeof i;if(!GetMonitorInfoW(MonitorFromWindow(fixedhost::window,MONITOR_DEFAULTTONEAREST),&i))return false;
 return a.x==i.rcMonitor.left&&a.y==i.rcMonitor.top&&b.x==i.rcMonitor.right&&b.y==i.rcMonitor.bottom;
}
std::vector<ComPtr<ID3D11Texture2D>> syntheticCarrier(DX::DeviceResources& r) {
 using namespace tvled::carrier;constexpr unsigned w=fixedhost::width,h=fixedhost::height;
 auto make=[&](unsigned x,unsigned y,bool residual){
  std::vector<uint16_t> p(size_t(x)*y*3/2);
  for(unsigned j=0;j<y;j++)for(unsigned i=0;i<x;i++)p[size_t(j)*x+i]=(residual?512u+((i/16+j/16)%7)*8u:64u+i*876u/x)<<6;
  for(size_t i=size_t(x)*y;i<p.size();i++)p[i]=512<<6;
  D3D11_TEXTURE2D_DESC d{};d.Width=x;d.Height=y;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_P010;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
  D3D11_SUBRESOURCE_DATA sd{};sd.pSysMem=p.data();sd.SysMemPitch=x*2;ComPtr<ID3D11Texture2D> t;
  if(FAILED(r.GetD3DDevice()->CreateTexture2D(&d,&sd,&t)))t.Reset();return t;
 };
 auto bl=make(w,h,false),el=make(w/2,h/2,true);
 if(!bl||!el)return {};
 fixture::CBlobBuilder b;b.AddResidual();auto bytes=b.Build();Preparer p;
 OffscreenRenderer carrier;HRESULT hr{};std::string msg;if(!carrier.initialize(r.GetD3DDevice(),hr,msg))return {};
 D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=d.ArraySize=d.SampleDesc.Count=1;d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_RENDER_TARGET;
 std::vector<ComPtr<ID3D11Texture2D>> frames;
 for(unsigned i=0;i<16;++i) {
   b.color.source_max_pq=3600+i;bytes=b.Build();auto meta=p.prepare({bytes,w,h,7,6,i/fixedhost::fps},true);if(!meta||meta->metadata_id!=(i&15))return {};
   ComPtr<ID3D11Texture2D> t;if(FAILED(r.GetD3DDevice()->CreateTexture2D(&d,nullptr,&t)))return {};
   DVTUNNEL::DvPicture bb{bl.Get(),0,w,h},ee{el.Get(),0,w/2,h/2};
   if(!carrier.render(*meta,bb,&ee,false,t.Get()))return {};
   frames.push_back(std::move(t));
 }
 return frames;
}


struct DrsProbe {bool valid{},noWrite{},appAbsent{},nameAbsent{},ourExact{};};
DrsProbe drsProbe(bool report) {
 DrsProbe o{};
 if(NvAPI_Initialize()!=NVAPI_OK)return o;
 NvDRSSessionHandle session{};auto create=NvAPI_DRS_CreateSession(&session);
 if(create==NVAPI_OK){
   auto load=NvAPI_DRS_LoadSettings(session);
   if(load==NVAPI_OK){
     NvAPI_UnicodeString exe{};CopyDrsString(exe,L"kodi.exe");
     NvAPI_UnicodeString name{};CopyDrsString(name,FIXED_REFRESH_PROFILE);
     NvDRSProfileHandle profile{},named{};NVDRS_APPLICATION application{};application.version=NVDRS_APPLICATION_VER;
     auto status=NvAPI_DRS_FindApplicationByName(session,exe,&profile,&application);
     auto byName=NvAPI_DRS_FindProfileByName(session,name,&named);
     o.appAbsent=status==NVAPI_EXECUTABLE_NOT_FOUND;
     o.nameAbsent=byName==NVAPI_PROFILE_NOT_FOUND;
     if(status==NVAPI_OK){
       NVDRS_PROFILE info{};info.version=NVDRS_PROFILE_VER;auto get=NvAPI_DRS_GetProfileInfo(session,profile,&info);
       o.valid=get==NVAPI_OK;o.noWrite=o.valid;
       if(o.valid&&byName==NVAPI_OK&&profile==named&&!info.isPredefined&&info.numOfApps==1&&info.numOfSettings==2&&!application.isPredefined&&
          !_wcsicmp(reinterpret_cast<const wchar_t*>(info.profileName),FIXED_REFRESH_PROFILE)&&
          !_wcsicmp(reinterpret_cast<const wchar_t*>(application.appName),L"kodi.exe")){
         o.ourExact=true;
         for(NvU32 setting:{VRR_APP_OVERRIDE_ID,VRR_APP_OVERRIDE_REQUEST_STATE_ID}){
           NVDRS_SETTING s{};s.version=NVDRS_SETTING_VER;
           if(NvAPI_DRS_GetSetting(session,profile,setting,&s)!=NVAPI_OK||s.settingType!=NVDRS_DWORD_TYPE||
              s.u32CurrentValue!=VRR_APP_OVERRIDE_FIXED_REFRESH||s.settingLocation!=NVDRS_CURRENT_PROFILE_LOCATION)o.ourExact=false;
         }
       }
       if(report)std::printf("DRS existing app profile info=%d app_named=%d apps=%u settings=%u exact_temp_shape=%d\n",int(get),byName==NVAPI_OK&&profile==named,info.numOfApps,info.numOfSettings,o.ourExact);
     }else if(o.appAbsent){
       NvDRSProfileHandle base{};NVDRS_SETTING s{};s.version=NVDRS_SETTING_VER;
       auto b=NvAPI_DRS_GetBaseProfile(session,&base);auto q=b==NVAPI_OK?NvAPI_DRS_GetSetting(session,base,VRR_MODE_ID,&s):b;
       o.valid=byName==NVAPI_OK||o.nameAbsent;o.noWrite=q==NVAPI_OK&&s.u32CurrentValue==VRR_MODE_DISABLED;
       if(report)std::printf("DRS app_absent=%d named_profile_absent=%d name_get=%d base_vrr_get=%d base_value=%u no_write=%d\n",o.appAbsent,o.nameAbsent,int(byName),int(q),s.u32CurrentValue,o.noWrite);
     }else if(report)std::printf("DRS app lookup failed=%d\n",int(status));
   }else if(report)std::printf("DRS LoadSettings=%d\n",int(load));
   NvAPI_DRS_DestroySession(session);
 }else if(report)std::printf("DRS CreateSession=%d\n",int(create));
 NvAPI_Unload();return o;
}
bool eligibleDrs(const DrsProbe& p,bool temp){return p.valid&&(temp?(!p.noWrite&&p.appAbsent&&p.nameAbsent):p.noWrite);}
bool cleanupDrs(bool temp){
 if(!temp)return true;
 auto before=drsProbe(true);
 if(before.valid&&before.appAbsent&&before.nameAbsent){fixedhost::note("temporary DRS profile already absent: verified");return true;}
 if(!before.ourExact){fixedhost::note("temporary DRS cleanup REFUSED; profile is no longer exactly the newly created shape");return false;}
 fixedhost::note("temporary profile cleanup: original Kodi SetFixedRefreshProfile(false), named single Kodi.exe app only");
 SetFixedRefreshProfile(false);
 auto after=drsProbe(true);
 bool ok=after.valid&&after.appAbsent&&after.nameAbsent;
 fixedhost::note(std::format("temporary DRS profile restored_absent={}",ok));return ok;
}

struct CompleteState {
 Baseline nv{};
 uint32_t acMode{},hdrUser{},wcgUser{},osEncoding{},osBpc{},outputMode{},vrrPossible{},vrrActive{},wcgSupported{},policyLimited{};
};
std::optional<CompleteState> readComplete(){
 if(!fixedhost::bound&&!fixedhost::bind())return {};
 auto v=baseline(false);if(!v)return {};
 DISPLAYCONFIG_PATH_INFO p{};DISPLAYCONFIG_MODE_INFO m{};if(!fixedhost::ownedPath(p,m))return {};
 DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 ac{};
 ac.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2,sizeof(ac),p.targetInfo.adapterId,p.targetInfo.id};
 if(DisplayConfigGetDeviceInfo(&ac.header)!=ERROR_SUCCESS||!ac.highDynamicRangeSupported)return {};
 if(NvAPI_Initialize()!=NVAPI_OK)return {};
 NV_DISPLAY_OUTPUT_MODE output{};auto rc=NvAPI_Disp_GetOutputMode(v->id,&output);NV_GET_VRR_INFO vr{};vr.version=NV_GET_VRR_INFO_VER;auto vrc=NvAPI_Disp_GetVRRInfo(v->id,&vr);NvAPI_Unload();if(rc!=NVAPI_OK||vrc!=NVAPI_OK)return {};
 return CompleteState{*v,uint32_t(ac.activeColorMode),uint32_t(ac.highDynamicRangeUserEnabled),uint32_t(ac.wideColorUserEnabled),uint32_t(ac.colorEncoding),ac.bitsPerColorChannel,uint32_t(output),uint32_t(vr.bIsVRRPossible),uint32_t(vr.bIsDisplayInVRRMode),uint32_t(ac.wideColorSupported),uint32_t(ac.advancedColorLimitedByPolicy)};
}
void logState(const char* label,const std::optional<CompleteState>& p) {
 if(!p){fixedhost::note(std::format("{} GET incomplete; no state inferred",label));return;}
 const auto& s=*p;
 fixedhost::note(std::format("{} nv_id={:#x} timing={:#x} pclk={} mHz={} HDRmode={} output={} hdrUser={} WCGuser={} activeColor={} osEncoding={} osBpc={} wireFormat={} wireRange={} wireBpc={} CC={} policy={} wcg_supported={} advanced_policy_limited={}",
 label,s.nv.id,s.nv.timing.etc.status,s.nv.timing.pclk,s.nv.timing.etc.rrx1k,int(s.nv.hdr.hdrMode),s.outputMode,s.hdrUser,s.wcgUser,s.acMode,s.osEncoding,s.osBpc,int(s.nv.color.data.colorFormat),int(s.nv.color.data.dynamicRange),int(s.nv.color.data.bpc),int(s.nv.color.data.colorimetry),int(s.nv.color.data.colorSelectionPolicy),s.wcgSupported,s.policyLimited));
}
bool hdr42212Exact(const CompleteState& s) {
 return !s.vrrPossible&&!s.vrrActive&&s.acMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR&&s.hdrUser&&s.osEncoding==DISPLAYCONFIG_COLOR_ENCODING_YCBCR422&&s.osBpc==12&&
 s.outputMode==NV_DISPLAY_OUTPUT_MODE_HDR10&&s.nv.hdr.hdrMode==NV_HDR_MODE_UHDA&&s.nv.hdr.hdrColorFormat==NV_COLOR_FORMAT_YUV422&&s.nv.hdr.hdrDynamicRange==NV_DYNAMIC_RANGE_CEA&&s.nv.hdr.hdrBpc==NV_BPC_12&&
 s.nv.color.data.colorFormat==NV_COLOR_FORMAT_YUV422&&s.nv.color.data.dynamicRange==NV_DYNAMIC_RANGE_CEA&&s.nv.color.data.bpc==NV_BPC_12&&s.nv.color.data.colorimetry==NV_COLOR_COLORIMETRY_BT2020YCC&&s.nv.color.data.colorSelectionPolicy==NV_COLOR_SELECTION_POLICY_USER;
}
bool sameComplete(const CompleteState& a,const CompleteState& b) {
 return matchBaseline(a.nv,b.nv)&&a.acMode==b.acMode&&a.hdrUser==b.hdrUser&&a.wcgUser==b.wcgUser&&a.osEncoding==b.osEncoding&&a.osBpc==b.osBpc&&a.outputMode==b.outputMode&&a.vrrPossible==b.vrrPossible&&a.vrrActive==b.vrrActive&&a.wcgSupported==b.wcgSupported&&a.policyLimited==b.policyLimited;
}
bool sameColor(const NV_COLOR_DATA& a,const NV_COLOR_DATA& b) {
 return a.data.colorFormat==b.data.colorFormat&&a.data.dynamicRange==b.data.dynamicRange&&a.data.bpc==b.data.bpc&&a.data.colorimetry==b.data.colorimetry&&a.data.colorSelectionPolicy==b.data.colorSelectionPolicy&&a.data.depth==b.data.depth;
}
bool rgb8(const CompleteState& s){
 return s.nv.color.data.colorFormat==NV_COLOR_FORMAT_RGB&&s.nv.color.data.dynamicRange==NV_DYNAMIC_RANGE_VESA&&s.nv.color.data.bpc==NV_BPC_8;
}
bool sameTargetTiming(const CompleteState& s,const CompleteState& original){
 return fixedhost::currentFixedMode()&&s.nv.id==original.nv.id&&equalTimingStrict(s.nv.timing,original.nv.timing);
}
bool normalSDR(const CompleteState& s){
 // Original Kodi's desktop HDR check treats active WCG as HDR_OFF. No independent SET_WCG.
 return !s.hdrUser&&s.acMode!=DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR&&s.nv.hdr.hdrMode==NV_HDR_MODE_OFF&&s.outputMode==NV_DISPLAY_OUTPUT_MODE_SDR;
}
bool normalHDR(const CompleteState& s){
 return s.hdrUser&&s.acMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR&&s.nv.hdr.hdrMode==NV_HDR_MODE_UHDA&&s.outputMode==NV_DISPLAY_OUTPUT_MODE_HDR10;
}
bool readyCarrier(const CompleteState& s,const CompleteState& original){
 return !s.vrrPossible&&!s.vrrActive&&normalSDR(s)&&!s.wcgUser&&s.acMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR&&rgb8(s)&&s.osEncoding==DISPLAYCONFIG_COLOR_ENCODING_RGB&&s.osBpc==8&&sameTargetTiming(s,original);
}
// Additional host policy only; no modification to original Kodi functions.
enum class WcgAction { noChange, setOff, setOn, refuse };
WcgAction decideWcg(bool targetMatches,bool normalMode,bool supported,bool policyLimited,bool current,bool want) {
 if(!targetMatches||!normalMode)return WcgAction::refuse;
 if(current==want)return WcgAction::noChange;
 if(!supported||policyLimited)return WcgAction::refuse;
 return want?WcgAction::setOn:WcgAction::setOff;
}
// Same procedure used by native path and injected CPU faults.
template<class Claim,class Apply,class Verify>
bool applyWcgDecision(WcgAction action,Claim claim,Apply apply,Verify verify) {
 if(action==WcgAction::refuse)return false;
 if(action==WcgAction::noChange)return true;
 if(!claim())return false;
 if(!apply(action==WcgAction::setOn))return false;
 return verify();
}
bool testWcgFaults() {
 using A=WcgAction;
 unsigned writes=0,claims=0,reads=0;bool consumed=false,current=false;
 auto claim=[&]{++claims;if(consumed)return false;consumed=true;return true;};
 auto set=[&](bool want){++writes;current=want;return true;};
 auto verify=[&]{++reads;return !current;};
 if(!applyWcgDecision(A::noChange,claim,set,verify)||claims||writes||reads)return false;
 // Entry from WCG on to actual WCG off, then failure of duplicate marker.
 current=true;
 if(!applyWcgDecision(A::setOff,claim,set,verify)||current||claims!=1||writes!=1||reads!=1)return false;
 if(applyWcgDecision(A::setOff,claim,set,verify)||claims!=2||writes!=1||reads!=1)return false;
 // Restore after driver silently reenables WCG when original was off.
 consumed=false;current=true;
 if(!applyWcgDecision(A::setOff,claim,set,verify)||current||writes!=2||reads!=2)return false;
 // No retries after a failed setter, including another owner.
 consumed=false;
 auto fail=[&](bool){++writes;return false;};
 if(applyWcgDecision(A::setOn,claim,fail,verify)||writes!=3||reads!=2)return false;
 if(applyWcgDecision(A::setOn,claim,set,verify)||writes!=3)return false;
 // Successful API but contradictory readback: fails and never sends twice.
 consumed=false;current=false;
 if(applyWcgDecision(A::setOn,claim,set,verify)||writes!=4||reads!=3)return false;
 if(applyWcgDecision(A::setOff,claim,set,verify)||writes!=4)return false;
 if(applyWcgDecision(A::refuse,claim,set,verify)||writes!=4)return false;
 return true;
}
#ifndef KODI_TEST_HDR_WCG_EXPECT
#define KODI_TEST_HDR_WCG_EXPECT -1
#endif
bool testOrigin(const CompleteState& s) {
 if constexpr(KODI_TEST_RATE_2997)
   return !s.vrrPossible&&!s.vrrActive&&normalSDR(s)&&s.acMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_SDR&&!s.wcgUser&&rgb8(s)&&s.osEncoding==DISPLAYCONFIG_COLOR_ENCODING_RGB&&s.osBpc==8;
 return hdr42212Exact(s)&&(!s.wcgUser||(s.wcgSupported&&!s.policyLimited))&&(KODI_TEST_HDR_WCG_EXPECT<0||s.wcgUser==KODI_TEST_HDR_WCG_EXPECT);
}
bool sameExceptWCG(const CompleteState& current,const CompleteState& origin) {
 auto compare=current;compare.wcgUser=origin.wcgUser;
 // Only SDR advanced-color composition is expected to change with WCG.
 if(!origin.hdrUser&&normalSDR(current))compare.acMode=origin.acMode;
 return sameComplete(compare,origin);
}
struct DiskHdrStart { uint32_t version{1},size{};LUID luid{};UINT target{};CompleteState state{}; };
std::filesystem::path hdrStartPath(){return fixedhost::dataPath/L"hdr42212-start-pending.bin";}
bool saveHdrStart(const CompleteState& s) {
 DiskHdrStart d{};d.size=sizeof d;d.luid=fixedhost::luid;d.target=fixedhost::target;d.state=s;
 H f(CreateFileW(hdrStartPath().c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));DWORD n{};
 return f.h!=INVALID_HANDLE_VALUE&&WriteFile(f.h,&d,sizeof d,&n,nullptr)&&n==sizeof d&&FlushFileBuffers(f.h);
}
bool matchSavedHDR(const CompleteState& s) {
 DiskHdrStart d{};H f(CreateFileW(hdrStartPath().c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));DWORD n{};
 return f.h!=INVALID_HANDLE_VALUE&&ReadFile(f.h,&d,sizeof d,&n,nullptr)&&n==sizeof d&&d.version==1&&d.size==sizeof d&&
 d.target==fixedhost::target&&d.luid.LowPart==fixedhost::luid.LowPart&&d.luid.HighPart==fixedhost::luid.HighPart&&sameComplete(d.state,s);
}
bool markOnce(const wchar_t* basename) {
 auto p=fixedhost::dataPath/basename;
 H f(CreateFileW(p.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
 return f.h!=INVALID_HANDLE_VALUE&&FlushFileBuffers(f.h);
}
std::optional<CompleteState> waitState(const char* label,std::function<bool(const CompleteState&)> accept,unsigned count=20) {
 for(unsigned i=0;i<count;++i){auto s=readComplete();if(s&&accept(*s)){logState(label,s);return s;}if(i+1<count)Sleep(100);}
 auto s=readComplete();logState(label,s);return {};
}
// Public SDK WCG setter: this is explicitly not a Kodi source function.
bool setWcgOnce(const CompleteState& origin,bool want,bool entry) {
 auto cur=readComplete();
 logState(entry?"before host WCG disable":"before host WCG restore",cur);
 if(!cur)return false;
 const bool correctMode=entry?normalSDR(*cur):((origin.hdrUser?normalHDR(*cur):normalSDR(*cur))&&sameExceptWCG(*cur,origin));
 const bool stable=entry?(rgb8(*cur)&&cur->osEncoding==DISPLAYCONFIG_COLOR_ENCODING_RGB&&cur->osBpc==8&&!cur->vrrPossible&&!cur->vrrActive):true;
 const auto action=decideWcg(sameTargetTiming(*cur,origin)&&stable,correctMode,cur->wcgSupported,cur->policyLimited,cur->wcgUser,want);
 if(action==WcgAction::refuse)fixedhost::note("WCG host transition REFUSED: wrong mode/target, policy or unsupported");
 if(action==WcgAction::noChange)fixedhost::note("WCG already requested state; no setter");
 return applyWcgDecision(action,
   [&]{return markOnce(entry?L"wcg-entry-disable-attempted.marker":L"wcg-exit-restore-attempted.marker");},
   [&](bool desired){
    // Re-read state immediately before setter; refuse stale identity or mode.
    auto fresh=readComplete();if(!fresh||!sameComplete(*cur,*fresh))return false;
    DISPLAYCONFIG_PATH_INFO path{};DISPLAYCONFIG_MODE_INFO m{};if(!fixedhost::ownedPath(path,m))return false;
    DISPLAYCONFIG_SET_WCG_STATE set{};
    set.header={DISPLAYCONFIG_DEVICE_INFO_SET_WCG_STATE,sizeof(set),path.targetInfo.adapterId,path.targetInfo.id};
    set.enableWcg=desired;
    const LONG rc=DisplayConfigSetDeviceInfo(&set.header);
    fixedhost::note(std::format("HOST WCG SET (not Kodi) stage={} desired={} rc={} no_retry=1",entry?"entry":"restore",desired,rc));
    return rc==ERROR_SUCCESS;
   },
   [&]{return bool(waitState(entry?"host WCG disable verified":"host WCG restore verified",[&](const CompleteState&s){
    return entry?readyCarrier(s,origin):sameComplete(s,origin);},30));});
}
bool toggleExact(bool turnOn,const CompleteState& origin){
 auto current=readComplete();if(!current||!sameTargetTiming(*current,origin))return false;
 if(turnOn? !normalSDR(*current):!normalHDR(*current))return false;
 if(!markOnce(turnOn?L"hdr-restore-attempted.marker":L"hdr-disable-attempted.marker"))return false;
 fixedhost::note(std::format("Original CWIN32Util::ToggleWindowsHDR requested ON={}; no separate WCG setter",turnOn));
 auto rc=CWIN32Util::ToggleWindowsHDR();
 fixedhost::note(std::format("original ToggleWindowsHDR rc={} expected_on={}",int(rc),turnOn));
 return rc==(turnOn?HDR_STATUS::HDR_ON:HDR_STATUS::HDR_OFF);
}
bool restoreOriginalHDR(const CompleteState& origin,bool independent){
 auto cur=readComplete();logState(independent?"independent pre-rollback":"owner pre-HDR restore",cur);
 if(!cur||!sameTargetTiming(*cur,origin))return false;
 if(sameComplete(*cur,origin))return true;
 if(!normalSDR(*cur)&&!normalHDR(*cur)){fixedhost::note("rollback REFUSED: unknown/stale Dolby mode; no unsafe cross-owner setter");return false;}
 // If playback owner died before invoking original RestoreSwitchedColour, restore only its
 // exact durable original color via original Kodi RestoreColour. Never retry an attempted SET.
 if(independent&&!sameColor(cur->nv.color,origin.nv.color)){
   auto saved=LoadSavedColour();
   if(saved&&sameColor(*saved,origin.nv.color)&&markOnce(L"color-restore-attempted.marker")){
     if(NvAPI_Initialize()!=NVAPI_OK)return false;
     RestoreColour(origin.nv.id,*saved);NvAPI_Unload();
     cur=readComplete();logState("independent color restore readback",cur);
     if(!cur||!sameTargetTiming(*cur,origin)||(!normalSDR(*cur)&&!normalHDR(*cur)))return false;
   }
 }
 if(origin.hdrUser&&normalSDR(*cur)){
   // Restore HDR using the original Windows desktop Toggle + saved DEVMODE path,
   // after Kodi left Dolby and reverted the trial. Do not independently toggle WCG.
   if(!toggleExact(true,origin))return false;
 }
 auto stable=waitState("original HDR/color/timing restored before host WCG correction",[&](const CompleteState& s){return sameExceptWCG(s,origin);},30);
 if(!stable)return false;
 if(stable->wcgUser!=origin.wcgUser&&!setWcgOnce(origin,origin.wcgUser,false))return false;
 auto after=waitState("restore final full original readback",[&](const CompleteState& s){return sameComplete(s,origin);},30);
 return bool(after);
}

int preflightExact(){
 if(!windows24h2OrNewer()||!fixedhost::bind()){std::puts("REFUSED: Windows 24H2+, one exact build-pinned 4K HDMI path required");return 64;}
 auto before=readComplete();logState("requested exact build-pinned baseline",before);
 auto d=drsProbe(true);bool pending=std::filesystem::exists(journalPath())||std::filesystem::exists(ownerPath())||std::filesystem::exists(baselinePath())||std::filesystem::exists(hdrStartPath())||std::filesystem::exists(fixedhost::localColorPath());
 bool ready=before&&testOrigin(*before)&&eligibleDrs(d,true)&&!pending;
 std::printf("wcg-enhanced_preflight=%s temp_DRS=%d journal_pending=%d setter_calls=0 physical_attempts=0\n",ready?"READY_WITH_EXPLICIT_APPROVAL":"REFUSED",eligibleDrs(d,true),pending);
 return ready?0:66;
}


int realOwner(HANDLE stop,HANDLE parent,const Lease& lease){
 auto alive=[&](){return WaitForSingleObject(parent,0)==WAIT_TIMEOUT;};
 if(!fixedhost::openEvidence(L"owner")||!fixedhost::note("WCG owner created, no mutation yet")||!alive()||GetTickCount64()>=lease.deadline||!fixedhost::bind())return 64;
 auto before=readComplete();
 if(!before||!testOrigin(*before)||before->nv.id!=lease.id||!matchSavedHDR(*before)||!matchSaved(before->nv)||std::filesystem::exists(fixedhost::localColorPath()))return 65;
 logState("owner original exact build-pinned state",before);
 DX::DeviceResources res;
 if(!res.OpenDevice())return 66;
 auto packed=syntheticCarrier(res);if(packed.size()!=16)return 67;
 if(!makeNativeWindow())return 68;
 fixedhost::playing=true;
 for(unsigned i=0;i<60&&!windowGate()&&GetTickCount64()<lease.deadline;i++){pump();Sleep(50);}
 auto active=[&](){return alive()&&windowGate()&&GetTickCount64()<lease.deadline&&WaitForSingleObject(stop,0)==WAIT_TIMEOUT&&fixedhost::playing;};
 if(!active()){DestroyWindow(fixedhost::window);fixedhost::window=nullptr;return 69;}
 auto fresh=readComplete();if(!alive()||!fresh||!sameComplete(*before,*fresh)||!eligibleDrs(drsProbe(true),lease.drsTemp)||!saveOwner(lease)){DestroyWindow(fixedhost::window);fixedhost::window=nullptr;return 70;}
 int result=71;bool entered=false,attempted=false;unsigned presented=0;uint64_t firstVisible=0,lastVisible=0;
 {
   DX::CDolbyVisionOutput exact;fixedhost::controller=&exact;fixedhost::dv_setting=true;fixedhost::adjust_refresh=true;fixedhost::adjust_hdr=bool(before->hdrUser);
   if(!fixedhost::note("original Kodi SetWindow and initial HDR swapchain"))return 76;
   exact.SetWindow(fixedhost::window);
   auto d=drsProbe(true);bool drsSafe=lease.drsTemp?(d.ourExact||(d.valid&&d.appAbsent&&d.nameAbsent)):eligibleDrs(d,false);
   if(drsSafe&&active())res.RecreateSwapChain();
   bool carrierReady=false;
   if(res.GetSwapChain()&&res.GetBackBuffer().Get()&&exact.CanEnable(fixedhost::width,fixedhost::height,fixedhost::fps)&&active()){
     if(before->hdrUser&&res.GetBackBuffer().GetFormat()==DXGI_FORMAT_R10G10B10A2_UNORM){
       fixedhost::note("original early PrepareColour: save original 422 Limited12 and select RGB Full8");
       exact.PrepareColour(fixedhost::fps);
       auto colorSwitched=waitState("after original PrepareColour",[&](const CompleteState&s){return sameTargetTiming(s,*before)&&rgb8(s)&&normalHDR(s);});
       auto savedColour=LoadSavedColour();
       if(colorSwitched&&savedColour&&sameColor(*savedColour,before->nv.color)&&active()&&toggleExact(false,*before)){
         res.DestroySwapChain();
         auto pre=waitState("original HDR OFF before host WCG handling",[&](const CompleteState&s){return normalSDR(s)&&rgb8(s)&&sameTargetTiming(s,*before);},30);
         carrierReady=pre&&active()&&setWcgOnce(*before,false,true)&&bool(waitState("entry actual SDR RGB8 WCG OFF",[&](const CompleteState&s){return readyCarrier(s,*before);},30));
         if(carrierReady&&active())res.RecreateSwapChain();
       }
     }else if(!before->hdrUser){
       exact.PrepareColour(fixedhost::fps);
       carrierReady=active()&&setWcgOnce(*before,false,true)&&bool(waitState("entry actual SDR RGB8 WCG OFF",[&](const CompleteState&s){return readyCarrier(s,*before);},30));
     }
     if(carrierReady&&active()&&res.GetSwapChain()&&res.GetBackBuffer().Get()&&res.GetBackBuffer().GetFormat()==DXGI_FORMAT_B8G8R8A8_UNORM){
       exact.SetCandidate(true,fixedhost::fps,fixedhost::width,fixedhost::height);attempted=true;
       for(unsigned i=0;i<fixedhost::frameLimit;i++){
         pump();auto ts=GetTickCount64();if(!active()||(firstVisible&&ts-firstVisible>=8000)||fixedhost::paused)break;
         exact.SetFrame(packed[i&15].Get(),{});auto hr=res.PresentHost(exact);if(hr!=S_OK||!exact.IsActive())break;
         entered=true;++presented;lastVisible=GetTickCount64();if(!firstVisible)firstVisible=lastVisible;
       }
     }else fixedhost::note("carrier admission refused; no DV attempt");
   }
   fixedhost::playing=false;exact.SetCandidate(false);
   // This durable marker prevents independent rollback from replaying an attempted original color restoration.
   if(LoadSavedColour())markOnce(L"color-restore-attempted.marker");
   if(attempted&&res.GetSwapChain())exact.Present(res);
   exact.Reset(); // actual original EndDriverDolbyVision (mode4 pair), Revert, RestoreSwitchedColour.
   auto afterDV=readComplete();logState("after original Kodi Reset before original HDR restore",afterDV);
   bool restored=restoreOriginalHDR(*before,false);
   // Original DeviceResources swaps/recreates on actual Windows HDR transition, then owned window goes away.
   if(restored){res.DestroySwapChain();res.RecreateSwapChain();}
   auto final=readComplete();restored=restored&&final&&sameComplete(*final,*before);
   if(restored)restored=cleanupDrs(lease.drsTemp);else if(lease.drsTemp)fixedhost::note("DRS cleanup deferred: full original HDR42212 baseline not proved");
   fixedhost::note(std::format("exact entry_reported={} native_presents={} visible_submission_ms={} original_hdr_full_equal={} physical_picture_confirmed=0",entered,presented,firstVisible?lastVisible-firstVisible:0,restored));
   if(restored&&entered&&presented)result=0;else if(!restored)result=72;
   fixedhost::controller=nullptr;fixedhost::dv_setting=false;
 }
 res.DestroySwapChain();DestroyWindow(fixedhost::window);fixedhost::window=nullptr;
 return result;
}

int realSupervisor(bool permitTemp){
 // Future physical use only after independent review and an enabled build.
 if(!fixedhost::openEvidence(L"supervisor")||!fixedhost::note("WCG supervisor before read-only baseline")||!windows24h2OrNewer()||!fixedhost::bind()||std::filesystem::exists(journalPath())||std::filesystem::exists(ownerPath())||std::filesystem::exists(baselinePath())||std::filesystem::exists(hdrStartPath())||std::filesystem::exists(fixedhost::localColorPath()))return 64;
 auto before=readComplete();if(!before||!testOrigin(*before)){std::puts("requires exact build-pinned clean SDR29.970 or HDR42212 origin");return 65;} logState("supervisor original build-pinned state",before);
 const auto initialDrs=drsProbe(true);const bool temporary=permitTemp&&eligibleDrs(initialDrs,true);
 if(!temporary||!eligibleDrs(initialDrs,temporary)){std::puts("REFUSED: unknown, existing conflicting, or unauthorized DRS profile state");return 66;}
 SetLastError(ERROR_SUCCESS); H mutex(CreateMutexW(nullptr,TRUE,L"Local\\KodiExactSingleOwner"));
 if(!mutex.h||GetLastError()==ERROR_ALREADY_EXISTS)return 66;
 if(MessageBoxW(nullptr,temporary?L"One build-pinned baseline -> original Kodi DV 8s -> exact original display restore. Original Kodi color/HDR plus explicit host WCG handling only as needed and temporary Kodi.exe DRS profile. Internal mode7/mode4; HDMI can lose signal or require reboot. Continue exactly once?":L"One experimental Kodi TV-led trial. Internal NVIDIA mode7/mode4, HDMI may lose signal; reboot may be required. Continue exactly once for approximately 8 seconds?",L"Kodi exact one-shot",MB_ICONWARNING|MB_YESNO|MB_DEFBUTTON2)!=IDYES)return 64;
 auto again=readComplete();if(!again||!sameComplete(*before,*again)||!eligibleDrs(drsProbe(true),temporary))return 67;
 Lease a{GetCurrentProcessId(),before->nv.id,GetTickCount64()+30000,randomToken(),temporary};
 if(a.token.empty()||!saveHdrStart(*before)||!saveBaseline(before->nv)||!saveLease(a))return 68;
 if(!SetEnvironmentVariableW(L"KODI_EXACT_SAMPLE_TOKEN",a.token.c_str()))return 69;
 SECURITY_ATTRIBUTES sa{sizeof sa,nullptr,TRUE};H stop(CreateEventW(&sa,TRUE,FALSE,nullptr)),parent;
 if(!stop.h||!DuplicateHandle(GetCurrentProcess(),GetCurrentProcess(),GetCurrentProcess(),&parent.h,SYNCHRONIZE|PROCESS_QUERY_LIMITED_INFORMATION,TRUE,0))return 70;
 std::array<HANDLE,2> handles{stop.h,parent.h};
 SIZE_T bytes{};InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
 auto list=reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(HeapAlloc(GetProcessHeap(),0,bytes));if(!list)return 71;
 if(!InitializeProcThreadAttributeList(list,1,0,&bytes)){HeapFree(GetProcessHeap(),0,list);return 71;}
 if(!UpdateProcThreadAttribute(list,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,handles.data(),sizeof handles,nullptr,nullptr)){DeleteProcThreadAttributeList(list);HeapFree(GetProcessHeap(),0,list);return 71;}
 auto exe=executable(); auto cmd=L"\""+exe.wstring()+L"\" --one-shot-owner "+std::to_wstring(reinterpret_cast<uintptr_t>(stop.h))+L" "+std::to_wstring(reinterpret_cast<uintptr_t>(parent.h));
 STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof si;si.lpAttributeList=list;PROCESS_INFORMATION pi{};
 BOOL launched=CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT|CREATE_NO_WINDOW,nullptr,nullptr,&si.StartupInfo,&pi);
 DeleteProcThreadAttributeList(list);HeapFree(GetProcessHeap(),0,list);
 if(!launched)return 72;
 H proc(pi.hProcess),th(pi.hThread);DWORD wait=WaitForSingleObject(proc.h,DWORD(std::max<int64_t>(0,int64_t(a.deadline)-int64_t(GetTickCount64()))));
 if(wait!=WAIT_OBJECT_0){
   SetEvent(stop.h);wait=WaitForSingleObject(proc.h,12000);
   if(wait!=WAIT_OBJECT_0){acknowledgeOwnerExit(L"owner timed out: original cleanup may still be running; no unsafe cross-owner setter");return 73;}
 }
 DWORD rc=0;if(!GetExitCodeProcess(proc.h,&rc))return 74;
 auto after=readComplete();logState("independent post-owner HDR state",after);bool equal=after&&sameComplete(*before,*after);
 if(!equal&&std::filesystem::exists(ownerPath()))equal=restoreOriginalHDR(*before,true);
 if(equal)equal=cleanupDrs(a.drsTemp);else if(a.drsTemp)fixedhost::note("independent DRS cleanup pending: exact original display baseline unknown");
 fixedhost::note(std::format("independent_process owner_rc={} exact_snapshot={} physical_picture_confirmed=0 pending_journal_retained=true",rc,equal));
 // Never remove the durable journal or claim physical recovery without actual user visual confirmation.
 return rc==0&&equal?0:75;
}

int runMockHelper(const std::wstring& dir,bool partner) {
 // CPU-only test: any accepted path must be in a unique local mock lease directory.
 auto here=executable().parent_path();std::filesystem::path p(dir);
 if(p.parent_path()!=here||!p.filename().wstring().starts_with(L"mock-lease-")||!std::filesystem::is_directory(p))return 64;
 fixedhost::dataPath=p;
 auto a=getLease(false);if(!a||getLease(true)||!authorizedCleanupHelper(*a,partner))return 65;
 if(partner)return 0;
 auto exe=executable();auto cmd=L"\""+exe.wstring()+L"\" --mock-helper-check \""+p.wstring()+L"\" partner";
 STARTUPINFOW si{};si.cb=sizeof si;PROCESS_INFORMATION pi{};
 if(!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi))return 66;
 H proc(pi.hProcess),th(pi.hThread);DWORD result=1;
 return WaitForSingleObject(proc.h,3000)==WAIT_OBJECT_0&&GetExitCodeProcess(proc.h,&result)&&result==0?0:67;
}
int mockLease(){
 auto root=executable().parent_path();fixedhost::dataPath=root/(L"mock-lease-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
 if(!std::filesystem::create_directory(fixedhost::dataPath))return 1;
 // All authority and display data below are synthetic. No physical GET or SET.
 Lease a{MAXDWORD,7,GetTickCount64()+1000,randomToken()};
 if(a.token.empty()||!SetEnvironmentVariableW(L"KODI_EXACT_SAMPLE_TOKEN",a.token.c_str()))return 2;
 fixedhost::luid={42,0};fixedhost::target=17;
 Baseline b{};b.id=7;b.timing.pclk=29670;b.hdr.hdrMode=NV_HDR_MODE_OFF;
 if(!saveBaseline(b)||saveBaseline(b)||!saveLease(a)||saveLease(a)||!matchSaved(b))return 3;
 auto changed=b;changed.timing.pclk++;
 if(matchSaved(changed)||getLease(true)||!getLease(false)||authorizedCleanupHelper(a,false))return 4;
 if(!saveOwner(a)||saveOwner(a))return 5;
 auto exe=executable();auto cmd=L"\""+exe.wstring()+L"\" --mock-helper-check \""+fixedhost::dataPath.wstring()+L"\" first";
 STARTUPINFOW si{};si.cb=sizeof si;PROCESS_INFORMATION pi{};
 if(!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&si,&pi))return 6;
 H proc(pi.hProcess),th(pi.hThread);DWORD result=1;
 if(WaitForSingleObject(proc.h,5000)!=WAIT_OBJECT_0||!GetExitCodeProcess(proc.h,&result)||result!=0)return 7;
 std::puts("PASS durable lease/baseline replay and overwrite refused; simulated supervisor death; same-executable owner/first-helper/partner authorization; physical dispatch=0");
 return 0;
}

bool validateHelperArguments(int argc,wchar_t** argv,const Lease& l){
 if(argc<3||argc>4)return false;
 if(argc==4&&wcscmp(argv[3],L"partner"))return false;
 wchar_t* end{};auto id=wcstoul(argv[2],&end,10);return end&&!*end&&id==l.id;
}
}
int wmain(int argc,wchar_t** argv){
 fixedhost::dataPath=executable().parent_path();
 if(argc==1){std::puts("Kodi exact sample default DISARMED; only --self-check is available in this build.");return 0;}
 if(argc==2&&!wcscmp(argv[1],L"--preflight"))return preflightExact();
 if(argc==2&&!wcscmp(argv[1],L"--self-check")){
  DX::CDolbyVisionOutput exact;
  // No SetWindow, no DeviceResources OpenDevice, no display or driver accessed.
  if(exact.IsActive()||exact.IsCandidate()||exact.IsAllowedBySettings()||exact.IsGuiVisible()||exact.IsWholeCanvasActive()||fixedhost::playing||exact.SelectedMode(1920,1080,60).width)return 1;
  exact.Reset();
  fixture::CBlobBuilder b;b.AddResidual();tvled::carrier::Preparer p;auto bytes=b.Build();if(p.prepare({bytes,3840,2160,7,6,0},false))return 2;
  for(unsigned i=0;i<fixedhost::frameLimit;++i){b.color.source_max_pq=3600+(i&15);bytes=b.Build();auto f=p.prepare({bytes,3840,2160,7,6,i/fixedhost::fps},true);if(!f||!f->tables.residual||f->metadata_id!=(i&15))return 3;}
  CompleteState ms{};ms.hdrUser=0;ms.acMode=DISPLAYCONFIG_ADVANCED_COLOR_MODE_WCG;ms.nv.hdr.hdrMode=NV_HDR_MODE_OFF;ms.outputMode=NV_DISPLAY_OUTPUT_MODE_SDR; if(!normalSDR(ms)||normalHDR(ms))return 4; ms.nv.hdr.hdrMode=NV_HDR_MODE_DOLBY_VISION;if(normalSDR(ms))return 5; CompleteState wc{};wc.acMode=DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;wc.hdrUser=1;wc.wcgUser=0;wc.osEncoding=DISPLAYCONFIG_COLOR_ENCODING_YCBCR422;wc.osBpc=12;wc.outputMode=NV_DISPLAY_OUTPUT_MODE_HDR10;wc.nv.hdr.hdrMode=NV_HDR_MODE_UHDA;wc.nv.hdr.hdrColorFormat=NV_COLOR_FORMAT_YUV422;wc.nv.hdr.hdrDynamicRange=NV_DYNAMIC_RANGE_CEA;wc.nv.hdr.hdrBpc=NV_BPC_12;wc.nv.color.data.colorFormat=NV_COLOR_FORMAT_YUV422;wc.nv.color.data.dynamicRange=NV_DYNAMIC_RANGE_CEA;wc.nv.color.data.bpc=NV_BPC_12;wc.nv.color.data.colorimetry=NV_COLOR_COLORIMETRY_BT2020YCC;wc.nv.color.data.colorSelectionPolicy=NV_COLOR_SELECTION_POLICY_USER;if(!hdr42212Exact(wc))return 6;wc.wcgUser=1;if(!hdr42212Exact(wc))return 7; if constexpr(KODI_TEST_HDR_WCG_EXPECT==0&&!KODI_TEST_RATE_2997){wc.wcgSupported=1;if(testOrigin(wc))return 10;wc.wcgUser=0;if(!testOrigin(wc))return 11;}
  if(FormatFor(3840,2160,30.)||!FormatFor(3840,2160,30000./1001))return 8;
  using A=WcgAction;
  if(decideWcg(true,true,true,false,false,false)!=A::noChange||
     decideWcg(true,true,true,false,true,false)!=A::setOff||
     decideWcg(true,true,true,false,false,true)!=A::setOn||
     decideWcg(true,true,false,false,true,false)!=A::refuse||
     decideWcg(true,true,true,true,true,false)!=A::refuse||
     decideWcg(false,true,true,false,true,false)!=A::refuse||
     decideWcg(true,false,true,false,true,false)!=A::refuse||!testWcgFaults())return 9;
  std::puts("PASS unchanged controller constructed/reset unbound; HDR/WCG exact gate, duplicate/no-retry, failed SET/readback, stale-DV and original timing table gates; build-pinned 8-second frame limit using 16 synthetic FEL carriers; metadata IDs incl repeated rollover; missing EL refused; host defaults disarmed; no window/display access");return 0;
 }
if(argc==2&&!wcscmp(argv[1],L"--mock-lease-check"))return mockLease();
 if(argc==4&&!wcscmp(argv[1],L"--mock-helper-check"))return runMockHelper(argv[2],!wcscmp(argv[3],L"partner"));
#if KODI_EXACT_SAMPLE_LIVE
 if(argc==2&&!wcscmp(argv[1],L"--one-shot"))return realSupervisor(false);
 if(argc==2&&!wcscmp(argv[1],L"--one-shot-profile"))return realSupervisor(true);
 if(argc==4&&!wcscmp(argv[1],L"--one-shot-owner")){
   auto a=getLease();if(!a||GetTickCount64()>=a->deadline)return 64;
   HANDLE stop=reinterpret_cast<HANDLE>(_wcstoui64(argv[2],nullptr,10)),parent=reinterpret_cast<HANDLE>(_wcstoui64(argv[3],nullptr,10));
   DWORD fl{};if(!GetHandleInformation(stop,&fl)||!GetHandleInformation(parent,&fl)||WaitForSingleObject(parent,0)!=WAIT_TIMEOUT||GetProcessId(parent)!=a->supervisor)return 64;
   return realOwner(stop,parent,*a);
 }
 if(argc>=2&&!wcscmp(argv[1],L"--dv-exit-helper")){
   auto a=getLease(false);if(!a||!validateHelperArguments(argc,argv,*a)||!authorizedCleanupHelper(*a,argc==4))return 64;
   // Exact original dispatch (WinMain.cpp 165): do not reimplement its mode-4 helper.
   if(!fixedhost::openEvidence(L"helper")||!fixedhost::note("authorized exact original helper; mode4 internal test only"))return 64;
   auto code=DX::CDolbyVisionOutput::RunExitHelper();fixedhost::note(std::format("original_helper_result={}",code?*code:64));return code?*code:64;
 }
#endif
 std::puts("physical/helper dispatch DISABLED in this build; no driver or display mutation");return 64;
}
