// SPDX-License-Identifier: GPL-2.0-or-later
// Real, deliberately narrow host for the unchanged aced1f30 Kodi body.
// The host is not a replacement for full Kodi and is not ABI compatible.
// Only fixed single-display 3840x2160 modes; compile-time rate, no GUI.
#pragma once
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <nvapi.h>
#include <NvApiDriverSettings.h>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <functional>
#include <memory>
#include <cstdint>
#include <initializer_list>
#include <filesystem>
#include <format>
#include <cstdio>
#include <atomic>
#include "DolbyVisionOutput.h"
#include "DvRpuTransport.h"
using Microsoft::WRL::ComPtr;
#ifndef KODI_TEST_RATE_2997
#define KODI_TEST_RATE_2997 0
#endif
namespace fixedhost {
  constexpr unsigned rateNum=KODI_TEST_RATE_2997?30000:24000,rateDen=1001;
  constexpr double fps=double(rateNum)/rateDen;
  constexpr unsigned frameLimit=KODI_TEST_RATE_2997?240:191;
  constexpr unsigned width=3840,height=2160;
  inline HWND window{};
  inline std::wstring gdi;
  inline LUID luid{};
  inline UINT target{};
  inline bool bound=false;
  inline bool dv_setting=false, adjust_refresh=false, adjust_hdr=false;
  inline std::atomic_bool playing{},paused{};
  inline double hz{};
  inline DX::CDolbyVisionOutput* controller{};
  inline std::filesystem::path dataPath;
  inline HANDLE evidence=INVALID_HANDLE_VALUE;
  inline bool openEvidence(const wchar_t* role){if(dataPath.empty())return false;auto path=dataPath/(std::wstring(L"exact-")+role+L"-"+std::to_wstring(GetCurrentProcessId())+L".log"); evidence=CreateFileW(path.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);return evidence!=INVALID_HANDLE_VALUE;}
  inline bool note(const std::string& s){std::printf("%s\n",s.c_str());std::fflush(stdout);if(evidence==INVALID_HANDLE_VALUE)return false;auto line=s+"\r\n";DWORD n{};return WriteFile(evidence,line.data(),DWORD(line.size()),&n,nullptr)&&n==line.size()&&FlushFileBuffers(evidence);}
  inline bool queryPath(DISPLAYCONFIG_PATH_INFO& p,DISPLAYCONFIG_MODE_INFO& m,std::wstring& name) {
    DISPLAYCONFIG_PATH_INFO paths[2]{};DISPLAYCONFIG_MODE_INFO modes[8]{};
    UINT32 np=2,nm=8;
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&np,paths,&nm,modes,nullptr)!=ERROR_SUCCESS||np!=1)return false;
    p=paths[0];
    if(p.targetInfo.outputTechnology!=DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI||!p.targetInfo.targetAvailable||
       p.targetInfo.modeInfoIdx>=nm||modes[p.targetInfo.modeInfoIdx].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)return false;
    m=modes[p.targetInfo.modeInfoIdx];DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
    src.header={DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,sizeof(src),p.sourceInfo.adapterId,p.sourceInfo.id};
    if(DisplayConfigGetDeviceInfo(&src.header)!=ERROR_SUCCESS)return false;
    name=src.viewGdiDeviceName;return !name.empty();
  }
  inline bool ownedPath(DISPLAYCONFIG_PATH_INFO& p,DISPLAYCONFIG_MODE_INFO& m) {
    std::wstring n;if(!bound||!queryPath(p,m,n))return false;
    return !_wcsicmp(n.c_str(),gdi.c_str())&&p.targetInfo.id==target&&p.targetInfo.adapterId.LowPart==luid.LowPart&&p.targetInfo.adapterId.HighPart==luid.HighPart;
  }
  inline double rate(const DISPLAYCONFIG_PATH_INFO& p) {
    return p.targetInfo.refreshRate.Denominator?double(p.targetInfo.refreshRate.Numerator)/p.targetInfo.refreshRate.Denominator:0.;
  }
  inline bool currentFixedMode() {
    DISPLAYCONFIG_PATH_INFO p{};DISPLAYCONFIG_MODE_INFO m{};
    return ownedPath(p,m)&&m.targetMode.targetVideoSignalInfo.activeSize.cx==width&&m.targetMode.targetVideoSignalInfo.activeSize.cy==height&&std::abs(rate(p)-fixedhost::fps)<0.01;
  }
  inline bool bind() {
    DISPLAYCONFIG_PATH_INFO p{};DISPLAYCONFIG_MODE_INFO m{};std::wstring name;
    if(!queryPath(p,m,name))return false;
    luid=p.targetInfo.adapterId;target=p.targetInfo.id;gdi=name;hz=rate(p);bound=true;return currentFixedMode();
  }
  inline std::filesystem::path localColorPath() {return dataPath/L"dolbyvision-colour.bin";}
}
constexpr int LOGWARNING=2,LOGERROR=3,LOGINFO=1,LOGDEBUG=0;
constexpr int ADJUST_REFRESHRATE_OFF=0; // host-local setting enum; not Kodi ABI
constexpr int TMSG_MEDIA_UNPAUSE=1,TMSG_MEDIA_PAUSE_IF_PLAYING=2; // host-local message IDs
namespace StringUtils {template<class...T> std::string Format(const char* fmt,T&&... args){return std::vformat(fmt,std::make_format_args(args...));}}
class CLog {public:template<class... T> static void Log(int l,const char* fmt,T&&...args){
 try {auto msg=StringUtils::Format(fmt,std::forward<T>(args)...);fixedhost::note(std::to_string(l)+" "+msg);}catch(...){std::puts("log formatting failed");}
}};
namespace KODI::PLATFORM::WINDOWS {inline std::string FromW(const std::wstring& w) {
 if(w.empty())return {};
 int n=WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),nullptr,0,nullptr,nullptr);if(n<=0)return {};
 std::string s(n,'\0');WideCharToMultiByte(CP_UTF8,0,w.data(),int(w.size()),s.data(),n,nullptr,nullptr);return s;
}}
// Native host specific type. Actual status is measured, not simulated. Values are local only.
enum class HDR_STATUS { HDR_UNSUPPORTED,HDR_OFF,HDR_ON };
class CWIN32Util {public:static HDR_STATUS GetWindowsHDRStatus(){
  DISPLAYCONFIG_PATH_INFO p{};DISPLAYCONFIG_MODE_INFO m{};
  if(!fixedhost::ownedPath(p,m))return HDR_STATUS::HDR_UNSUPPORTED;
  DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 v{};
  v.header={DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2,sizeof(v),p.targetInfo.adapterId,p.targetInfo.id};
  if(DisplayConfigGetDeviceInfo(&v.header)!=ERROR_SUCCESS||!v.highDynamicRangeSupported)return HDR_STATUS::HDR_UNSUPPORTED;
  return v.activeColorMode==DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR?HDR_STATUS::HDR_ON:HDR_STATUS::HDR_OFF;
}};
using ssize_t=SSIZE_T;
namespace XFILE {class CFile {
 HANDLE f{INVALID_HANDLE_VALUE};
 static bool pathOk(const char* p){return p&&std::strcmp(p,"special://temp/dolbyvision-colour.bin")==0&&!fixedhost::dataPath.empty();}
public:
 CFile()=default;CFile(const CFile&)=delete;~CFile(){if(f!=INVALID_HANDLE_VALUE)CloseHandle(f);}
 bool OpenForWrite(const char* p,bool overwrite){if(!pathOk(p))return false;f=CreateFileW(fixedhost::localColorPath().c_str(),GENERIC_WRITE,0,nullptr,overwrite?CREATE_ALWAYS:CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);return f!=INVALID_HANDLE_VALUE;}
 bool Open(const char* p){if(!pathOk(p))return false;f=CreateFileW(fixedhost::localColorPath().c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);return f!=INVALID_HANDLE_VALUE;}
 ssize_t Write(const void* data,size_t count){if(f==INVALID_HANDLE_VALUE||count>MAXDWORD)return -1;DWORD n{};return WriteFile(f,data,DWORD(count),&n,nullptr)&&FlushFileBuffers(f)?ssize_t(n):-1;}
 ssize_t Read(void* data,size_t count){if(f==INVALID_HANDLE_VALUE||count>MAXDWORD)return -1;DWORD n{};return ReadFile(f,data,DWORD(count),&n,nullptr)?ssize_t(n):-1;}
 static bool Delete(const char* p){return pathOk(p)&&DeleteFileW(fixedhost::localColorPath().c_str());}
};}
class CSettings {public:
 static constexpr const char* SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE="videoplayer.adjustrefreshrate";
 static constexpr const char* SETTING_VIDEOPLAYER_DOLBYVISIONOUTPUT="videoplayer.dolbyvisionoutput";
 int GetInt(const char* key){return !std::strcmp(key,SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE)&&fixedhost::adjust_refresh?1:ADJUST_REFRESHRATE_OFF;}
 bool GetBool(const char* key){return !std::strcmp(key,SETTING_VIDEOPLAYER_DOLBYVISIONOUTPUT)&&fixedhost::dv_setting;}
};
class SettingsComponent {CSettings s;public:CSettings* GetSettings(){return &s;}};
class WinSystem {public:bool IsHDRDisplaySettingEnabled(){return fixedhost::adjust_hdr;}HWND GetHwnd(){return fixedhost::window;}void SetCurrentRefreshRate(float f){fixedhost::hz=f;}};
class CD3DTexture {
 ComPtr<ID3D11Texture2D> t;ComPtr<ID3D11RenderTargetView> v;
public:
 bool acquire(ID3D11Device* d,ID3D11Texture2D* s){release();if(!d||!s)return false;if(FAILED(d->CreateRenderTargetView(s,nullptr,&v)))return false;t=s;return true;}
 void release(){v.Reset();t.Reset();}
 ID3D11Texture2D* Get(){return t.Get();}
 ID3D11RenderTargetView* GetRenderTarget(){return v.Get();}
 D3D11_TEXTURE2D_DESC desc(){D3D11_TEXTURE2D_DESC d{};if(t)t->GetDesc(&d);return d;}
 DXGI_FORMAT GetFormat(){return desc().Format;} unsigned GetWidth(){return desc().Width;} unsigned GetHeight(){return desc().Height;}
};
namespace DX {
 inline WinSystem* Windowing(){static WinSystem w;return &w;}
 class DeviceResources {
   ComPtr<IDXGIAdapter1> adapter;ComPtr<IDXGIFactory2> factory;ComPtr<IDXGISwapChain1> swap;
   ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> ctx;CD3DTexture back;
 public:
   IDXGISwapChain1* GetSwapChain(){return swap.Get();}
   CD3DTexture& GetBackBuffer(){return back;}
   ID3D11DeviceContext* GetImmediateContext(){return ctx.Get();}
   ID3D11DeviceContext* GetD3DContext(){return ctx.Get();} // no GUI/deferred work in this host
   ID3D11Device* GetD3DDevice(){return device.Get();}
   bool OpenDevice(){
     if(!fixedhost::bound||FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))return false;
     for(UINT i=0;;i++){ComPtr<IDXGIAdapter1> a;if(factory->EnumAdapters1(i,&a)!=S_OK)break;DXGI_ADAPTER_DESC1 ds{};
       if(SUCCEEDED(a->GetDesc1(&ds))&&ds.VendorId==0x10de&&!(ds.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)&&ds.AdapterLuid.LowPart==fixedhost::luid.LowPart&&ds.AdapterLuid.HighPart==fixedhost::luid.HighPart){adapter=a;break;}}
     if(!adapter)return false;const D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
     if(FAILED(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,&level,1,D3D11_SDK_VERSION,&device,nullptr,&ctx)))return false;
     ComPtr<IDXGIDevice1> dx;return SUCCEEDED(device.As(&dx))&&SUCCEEDED(dx->SetMaximumFrameLatency(1));
   }
   void ReleaseBackBuffer(){if(ctx){ID3D11RenderTargetView* nullViews[4]{};ctx->OMSetRenderTargets(4,nullViews,nullptr);ctx->Flush();}back.release();}
   void CreateBackBuffer(){if(!swap||!device)return;ComPtr<ID3D11Texture2D> t;if(SUCCEEDED(swap->GetBuffer(0,IID_PPV_ARGS(&t))))back.acquire(device.Get(),t.Get());}
   void DestroySwapChain(){ReleaseBackBuffer();if(swap){BOOL full=FALSE;if(SUCCEEDED(swap->GetFullscreenState(&full,nullptr))&&full)swap->SetFullscreenState(FALSE,nullptr);swap.Reset();}}
   void RecreateSwapChain(){
     DestroySwapChain();
     if(!device||!factory||!fixedhost::window||!fixedhost::currentFixedMode())return;
     // Exact desktop-carrier values from DeviceResources.cpp 665-694 for
     // the selected borderless, mono, fixed SDR desktop. No extra DXGI transforms.
     DXGI_SWAP_CHAIN_DESC1 d{};d.Width=fixedhost::width;d.Height=fixedhost::height;d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
     d.Stereo=FALSE;d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=6;
     d.Scaling=fixedhost::controller&&fixedhost::controller->UsesCarrierSwapChain()?DXGI_SCALING_NONE:DXGI_SCALING_STRETCH;
     d.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;d.Flags=0;d.AlphaMode=DXGI_ALPHA_MODE_IGNORE;d.SampleDesc.Count=1;
     DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs{};fs.ScanlineOrdering=DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;fs.Windowed=TRUE;
     if(FAILED(factory->CreateSwapChainForHwnd(device.Get(),fixedhost::window,&d,&fs,nullptr,&swap)))return;
     if(FAILED(factory->MakeWindowAssociation(fixedhost::window,DXGI_MWA_NO_ALT_ENTER))){swap.Reset();return;}
     CreateBackBuffer();
   }
   HRESULT PresentHost(DX::CDolbyVisionOutput& c){
     if(!swap||!back.Get())return E_FAIL;
     if(!c.Present(*this)||!c.IsActive())return DXGI_STATUS_OCCLUDED;
     if(!swap||!back.Get())return E_FAIL;
     DXGI_PRESENT_PARAMETERS p{};return swap->Present1(1,0,&p);
   }
   ~DeviceResources(){DestroySwapChain();}
 };
}
// Fixed sample selection is measured against current actual mode; never guess alternative mode.
struct RESOLUTION_INFO {int iScreenWidth{},iScreenHeight{};float fRefreshRate{};};
class CDisplaySettings {public:static CDisplaySettings& GetInstance(){static CDisplaySettings x;return x;}
 RESOLUTION_INFO GetResolutionInfo(int token){if(token!=1||!fixedhost::currentFixedMode())return {};return {int(fixedhost::width),int(fixedhost::height),float(fixedhost::hz)};}
};
class CResolutionUtils {public:static int ChooseBestResolution(float fps,int w,int h,bool){return w==fixedhost::width&&h==fixedhost::height&&std::abs(fps-fixedhost::fps)<0.01&&fixedhost::currentFixedMode()?1:0;}};
class CApplicationPlayer {public:bool IsPlaying(){return fixedhost::playing;}bool IsPaused(){return fixedhost::paused;}
 bool HasVisibleOverlay(){return false;}bool GetSubtitleVisible(){return false;} // there are no such producers in this sample
};
class AppComponents {public:template<class T> std::shared_ptr<T> GetComponent(){static auto p=std::make_shared<T>();return p;}};
class Messenger {public:void PostMsg(int msg){if(msg==TMSG_MEDIA_UNPAUSE)fixedhost::paused=false;else if(msg==TMSG_MEDIA_PAUSE_IF_PLAYING&&fixedhost::playing)fixedhost::paused=true;}};
class GUIWindowManager {public:bool HasVisibleControls(){return false;}}; // no GUI tree exists in this synthetic host
class GUIComponent {GUIWindowManager w;public:GUIWindowManager& GetWindowManager(){return w;}};
class CServiceBroker {public:
 static SettingsComponent* GetSettingsComponent(){static SettingsComponent c;return &c;}
 static WinSystem* GetWinSystem(){return DX::Windowing();}
 static Messenger* GetAppMessenger(){static Messenger m;return &m;}
 static AppComponents& GetAppComponents(){static AppComponents a;return a;}
 static GUIComponent* GetGUI(){static GUIComponent g;return &g;}
};
