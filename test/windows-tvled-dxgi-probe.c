/* SPDX-License-Identifier: GPL-2.0-or-later
 * Read-only display coordinate diagnostics. PMv2 affects only this process's
 * DPI interpretation, not user settings. No window/swapchain/device or SET.
 */
#define COBJMACROS
#include <windows.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "windows-tvled-dpi.h"
int main(int argc,char **argv){
    if(argc!=2||(strcmp(argv[1],"--default")&&strcmp(argv[1],"--pmv2")))return 2;
    if(!strcmp(argv[1],"--pmv2")&&!tvled_init_pmv2()){
        fprintf(stderr,"process PMv2 failed: %lu\n",GetLastError());return 4;}
    printf("DPI_PMv2=%d\n",tvled_is_pmv2());
    UINT pn=0,mn=0;
    LONG rc=GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,&pn,&mn);
    if(rc!=ERROR_SUCCESS||pn>128||mn>512||!pn||!mn)return 5;
    DISPLAYCONFIG_PATH_INFO *paths=calloc(pn,sizeof(*paths));DISPLAYCONFIG_MODE_INFO *modes=calloc(mn,sizeof(*modes));
    if(!paths||!modes)return 6;
    if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS,&pn,paths,&mn,modes,NULL)!=ERROR_SUCCESS)return 7;
    printf("active_paths=%u modes=%u\n",pn,mn);
    for(UINT i=0;i<pn;i++){
        DISPLAYCONFIG_PATH_INFO *p=&paths[i];
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sn={.header={.size=sizeof(sn),.type=DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
            .adapterId=p->sourceInfo.adapterId,.id=p->sourceInfo.id}};
        if(DisplayConfigGetDeviceInfo(&sn.header)!=ERROR_SUCCESS)return 8;
        UINT a=p->sourceInfo.modeInfoIdx,b=p->targetInfo.modeInfoIdx;
        if(a>=mn||b>=mn||modes[a].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE||
              modes[b].infoType!=DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)return 9;
        DISPLAYCONFIG_SOURCE_MODE *s=&modes[a].sourceMode;
        DISPLAYCONFIG_VIDEO_SIGNAL_INFO *v=&modes[b].targetMode.targetVideoSignalInfo;
        DEVMODEW dm={.dmSize=sizeof(dm)};
        if(!EnumDisplaySettingsExW(sn.viewGdiDeviceName,ENUM_CURRENT_SETTINGS,&dm,0))return 10;
        printf("path LUID=%08lX:%08lX source=%u target=%u GDI=%ls source_px=%ux%u target_signal_px=%ux%u EnumDisplaySettingsEx_px=%lux%lu hz=%u/%u\n",
            (unsigned long)(DWORD)p->sourceInfo.adapterId.HighPart,(unsigned long)p->sourceInfo.adapterId.LowPart,
            p->sourceInfo.id,p->targetInfo.id,sn.viewGdiDeviceName,s->width,s->height,v->activeSize.cx,v->activeSize.cy,
            (unsigned long)dm.dmPelsWidth,(unsigned long)dm.dmPelsHeight,
            p->targetInfo.refreshRate.Numerator,p->targetInfo.refreshRate.Denominator);
    }
    IDXGIFactory1 *f=NULL;HRESULT hr=CreateDXGIFactory1(&IID_IDXGIFactory1,(void**)&f);
    if(FAILED(hr))return 11;
    IDXGIAdapter1 *a=NULL;unsigned matched=0;
    for(UINT i=0;IDXGIFactory1_EnumAdapters1(f,i,&a)==S_OK;i++){
        DXGI_ADAPTER_DESC1 ad={0};if(FAILED(IDXGIAdapter1_GetDesc1(a,&ad)))return 12;
        IDXGIOutput *o=NULL;
        for(UINT j=0;IDXGIAdapter1_EnumOutputs(a,j,&o)==S_OK;j++){
            DXGI_OUTPUT_DESC od={0};if(FAILED(IDXGIOutput_GetDesc(o,&od)))return 13;
            DEVMODEW dm={.dmSize=sizeof(dm)};
            BOOL got=EnumDisplaySettingsExW(od.DeviceName,ENUM_CURRENT_SETTINGS,&dm,0);
            long w=od.DesktopCoordinates.right-od.DesktopCoordinates.left;
            long h=od.DesktopCoordinates.bottom-od.DesktopCoordinates.top;
            printf("DXGI LUID=%08lX:%08lX vendor=%04x GDI=%ls attached=%d desktop=(%ld,%ld)-(%ld,%ld) px=%ldx%ld EnumDisplaySettingsEx=%lux%lu\n",
                 (unsigned long)(DWORD)ad.AdapterLuid.HighPart,(unsigned long)ad.AdapterLuid.LowPart,ad.VendorId,
                 od.DeviceName,od.AttachedToDesktop,od.DesktopCoordinates.left,od.DesktopCoordinates.top,
                 od.DesktopCoordinates.right,od.DesktopCoordinates.bottom,w,h,(unsigned long)dm.dmPelsWidth,(unsigned long)dm.dmPelsHeight);
            if(od.AttachedToDesktop&&ad.VendorId==0x10de&&got&&w==(long)dm.dmPelsWidth&&h==(long)dm.dmPelsHeight)matched++;
            IDXGIOutput_Release(o);
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);free(modes);free(paths);
    printf("NVIDIA_output_physical_match=%u\n",matched);
    return 0;
}
