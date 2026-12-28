# SPDX-License-Identifier: GPL-2.0-or-later
# Offline only. No controller/owner/guard/NVAPI linked. Reuse only carrier's pure GPU/metadata .obj.
$ErrorActionPreference='Stop'
$r=(Resolve-Path "$PSScriptRoot/../..").Path
$q=(Resolve-Path "$r/qa/v9-core15").Path
$k=(Resolve-Path "$PSScriptRoot/../third_party/kodi-tvled").Path
python -B "$r/mpv-winbuild/hdr210/dv-qa/v9-freeze-reference.py" $k
if($LASTEXITCODE){throw "Vendored Kodi source pin"}
$pf=${env:ProgramFiles(x86)};$iw="$pf/Microsoft Visual Studio/Installer/vswhere.exe"
$i=& $iw -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$pin=Get-Content -Raw "$r/mpv-winbuild/hdr210/dv-qa/tvled-v9/stream15-build-lock.json"|ConvertFrom-Json
$vc="$i/VC/Tools/MSVC/$($pin.toolchain.msvc)";$kit="$pf/Windows Kits/10";$v=$pin.toolchain.windowsSdk
$save=$env:Path,$env:LIB,$env:INCLUDE,$env:TEMP,$env:TMP
try {
$env:Path="$vc/bin/Hostx64/x64;$env:Path";$env:LIB="$vc/lib/x64;$kit/Lib/$v/um/x64;$kit/Lib/$v/ucrt/x64"
$env:INCLUDE="$vc/include;$kit/Include/$v/um;$kit/Include/$v/shared;$kit/Include/$v/ucrt;$kit/Include/$v/winrt"
$env:TEMP=$q;$env:TMP=$q;Push-Location $q
try{
$opts=@('/nologo','/utf-8','/O2','/Gy','/MD','/D_WIN32_WINNT=0x0A00',"/I$r/CB1/src","/I$q","/I$PSScriptRoot",
"/I$k/carrier/include","/I$k/upstream/xbmc/cores/VideoPlayer/VideoRenderers/windows/dolby","/I$k/upstream/xbmc/rendering/dx")
& cl @opts /std:c11 /c "/Fop1-video-session.obj" "$PSScriptRoot/windows-tvled-p1-video-session.c"
if($LASTEXITCODE){throw 'P1 C ABI compile'}
& cl @opts /std:c++20 /EHsc /DNOMINMAX /c "/Fop1-video-qa.obj" "$PSScriptRoot/windows-tvled-p1-video-qa.cpp"
if($LASTEXITCODE){throw 'P1 offscreen compile'}
& link.exe /nologo /OPT:REF /out:p1-video-offscreen.exe p1-video-session.obj p1-video-qa.obj DvGpuCarrier.obj DvRpuTransport.obj DvMappingTables.obj prepared.obj renderer.obj carrier.obj packet.obj avformat-63.lib avcodec-63.lib avutil-61.lib d3d11.lib dxgi.lib
if($LASTEXITCODE){throw 'P1 offscreen link'}
} finally { Pop-Location }
} finally {$env:Path,$env:LIB,$env:INCLUDE,$env:TEMP,$env:TMP=$save}
