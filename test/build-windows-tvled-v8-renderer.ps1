# SPDX-License-Identifier: GPL-2.0-or-later
<#
Independent Windows V8 renderer QA target; not built into the normal player.
Uses the existing P5 SDK layout, including the experimental libplacebo
import library, not a similarly named stock libplacebo. No display probe
or GPU code runs at build time. The only runnable test below is the
separately compiled contract-only CPU executable. The guarded executable
is NEVER run by this script. No one-shot grant, guard seal or production
configuration is created. Output stays in the existing workspace/qa.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$WorkspaceRoot,
    [string]$Gcc='gcc.exe',
    [switch]$BuildExperimental,[switch]$P1Master,
    [switch]$RunContracts,
    [ValidatePattern('^[A-Za-z0-9-]{1,48}$')][string]$OutputTag
)
Set-StrictMode -Version Latest
$ErrorActionPreference='Stop'
$r=(Resolve-Path -LiteralPath $WorkspaceRoot).Path
$q=(Resolve-Path -LiteralPath (Join-Path $r 'qa')).Path
$cc=(Get-Command $Gcc -CommandType Application).Source
$ccDir=Split-Path -Parent $cc
$sh=[ordered]@{
    'qa/libplacebo-tvled-candidate.dll.a'='C7241CCB5F8B0CB7545AA0C11810605E3C52B95EC6348B958CF403991E9DB60B'
    'qa/libplacebo-tvled-candidate.dll'='DD7CD006306109D4DAFBA467A5722BE5AB86B436E5D0F1E30C502317CD3CBA81'
    'qa/wide-l5/prefix/lib/libdvbridge_sdr_d3d11.a'='39FDC11274AE5548DF28B55F10E1354AC013C0F5BDC243A90336C313CF5D241C'
    'deps/ucrt64/bin/avcodec-63.dll'='D548EDB8C42C4405AC8404D4F1541F972913F0C231A7248384F40D0EB17A2247'
    'deps/ucrt64/bin/avformat-63.dll'='B0AF77453762620121F185F1889B09C272B5BD1B2FE61C1A350DC51CB213E007'
    'deps/ucrt64/bin/avutil-61.dll'='3977DF081F478203BBB0628B5FD9AA03A3EDA4F236FCC3F4555FDDD3791CEA48'
    'deps/ucrt64/lib/libavcodec.dll.a'='40671075B50568892F786704DF1196F4341E768C185F909DD35C1E9FAA7D84D2'
    'deps/ucrt64/lib/libavformat.dll.a'='9BACB004C24C7F02294EC0C0E25C97708C554E83CB931BDEA0B994FEB544DACA'
    'deps/ucrt64/lib/libavutil.dll.a'='FF97249A0911551493F28DF3441B613AADA671F8169C36F49F2DC06CD33BF219'
    'libplacebo/src/include/libplacebo/d3d11.h'='79034D31BC0243875922605D14409C65C2ED786AA3C749237D4C5CFD6F1E2AE1'
    'libplacebo/src/include/libplacebo/utils/libav.h'='721F548184546F7AF408DA62C6729694CC1C9EE1C8A9AF6490BE29836C0AB941'
    'build/libplacebo-msys/src/include/libplacebo/config.h'='DB173CE5E56DB756CEC273BC837B629F55E24ADF6EDD61A8C8CE893C02DA642B'
    'CB1/src/cb1_master_reference.h'='8D75AC2DC694A172058D801A7D21AFD32BEC324969DC33ED79AFE0FF8C87737B'
    'CB1/src/dvbridge_core.h'='6AC5181006FAACFBE291F660B8530E4697F58AD267980E43FACB7C8A38849605'
    'CB1/src/dvbridge_metadata.h'='C5EA1BAABB5ADFF815565036A58D47D06BAE6E06B62243763DAE60AF8646AC80'
    'deps/ucrt64/include/libavcodec/avcodec.h'='93A51AA71ED3207E32DE7017B1984F7C0EE979051B8396F2697FE6DD241A7040'
    'deps/ucrt64/include/libavformat/avformat.h'='74F47869161321A8664995E6A07191AB3A48BF8EDD451A708F2994E43507E97B'
    'deps/ucrt64/include/libavutil/frame.h'='B2760B3C05FB1BE5AA65A4356DA740094C4C5314EEF0BBC8B53C4A0FBC2DBFD7'
}
foreach($f in $sh.Keys){
    if((Get-FileHash -LiteralPath (Join-Path $r $f)).Hash -ne $sh[$f]){throw "SDK mismatch: $f"}
}
# Pin the actual dependency loader directory, not just the import libraries.
# Sort canonical names and hash FileName + SHA256 lines (LF, no final LF).
$runtime=Join-Path $q 'win-dv-sony-hdr-sdk/bin'
if(!(Test-Path -LiteralPath $runtime -PathType Container)){throw 'Pinned runtime unavailable'}
$dlls=@(Get-ChildItem -LiteralPath $runtime -File -Filter '*.dll')
# Use the same exact per-file pins used by the guard and package.
# Sort-Object is culture-sensitive and PS5.1 and pwsh produced different
# aggregate orderings for an identical set of files.
$pinfile=Join-Path $r 'mpv-winbuild/hdr210/dv-qa/tvled-sdk-pin.inc'
$runtimeHash=(Get-FileHash -LiteralPath $pinfile).Hash
if($runtimeHash -ne '3ACA7BFAC9E147925577D6C2B3019BE9E61387034EB63A31E875934BB84B01EB'){throw 'Exact runtime pin file differs'}
$pins=[regex]::Matches([IO.File]::ReadAllText($pinfile),'\{L"([^"\\]+\.dll)","([A-Fa-f0-9]{64})"\}')
if($pins.Count -ne 140 -or $dlls.Count -ne 140){throw 'Runtime pin set count differs'}
$seen=@{}
foreach($m in $pins){
    $n=$m.Groups[1].Value
    if($seen.ContainsKey($n)){throw "Duplicate runtime pin: $n"}
    $seen[$n]=$true
    if((Get-FileHash -LiteralPath (Join-Path $runtime $n)).Hash -ne $m.Groups[2].Value){throw "Runtime DLL mismatch: $n"}
}
foreach($d in $dlls){if(!$seen.ContainsKey($d.Name)){throw "Unpinned runtime DLL: $($d.Name)"}}
foreach($dll in $dlls){
    if(Test-Path -LiteralPath (Join-Path $q $dll.Name)){throw "Application-dir loader shadow: $($dll.Name)"}
}
$qaDlls=@(Get-ChildItem -LiteralPath $q -File -Filter '*.dll')
if($qaDlls.Count -ne 1 -or $qaDlls[0].Name -ne 'libplacebo-tvled-candidate.dll'){throw 'Unexpected local renderer DLL set'}
if((Get-FileHash -LiteralPath $cc).Hash -ne 'F6FF9378C1EDB591131304518EAC6456708D28720284105930D0D687136BCDD3'){throw 'Pinned GCC differs'}
Write-Output "runtime sealed dlls=$($dlls.Count) SHA256=$runtimeHash"
$ffLib="$r/deps/ucrt64/lib"
$includes=@("$r/CB1/src","$r/libplacebo/src/include","$r/build/libplacebo-msys/src/include","$r/deps/lp-msys/include","$r/deps/ucrt64/include")
$archives=@("$q/wide-l5/prefix/lib/libdvbridge_sdr_d3d11.a","$q/libplacebo-tvled-candidate.dll.a","$ffLib/libavformat.dll.a","$ffLib/libavcodec.dll.a","$ffLib/libavutil.dll.a")
foreach($p in ($includes+$archives)) { if(!(Test-Path -LiteralPath $p)){throw "SDK input missing: $p"} }
$src=(Resolve-Path -LiteralPath "$PSScriptRoot/windows-tvled-v8-renderer.c").Path
$srcSha=(Get-FileHash -LiteralPath $src).Hash
$savePath=$env:PATH;$saveTemp=$env:TEMP;$saveTmp=$env:TMP
function Build-Target([string]$Label,[string[]]$Flags) {
    $suffix=if($OutputTag){"-$OutputTag"}else{""}
    $dest=Join-Path $q "windows-tvled-v8-$Label$suffix.exe"
    if(Test-Path -LiteralPath $dest){throw "Refusing to overwrite existing build: $dest ; supply -OutputTag"}
    $argv=@('-std=gnu17','-O2','-Werror=implicit-function-declaration','-DTVLED_V8_SHELL_EXPERIMENT=0')+$Flags+@($includes|ForEach-Object {'-I'+$_})+@($src)+$archives+@('-ld3d11','-ld3dcompiler','-ldxgi','-ldxguid','-ldwmapi','-lshell32','-lole32','-luuid','-luser32','-Wl,--no-insert-timestamp','-o',$dest)
    & $cc @argv
    if($LASTEXITCODE -ne 0){ throw "GCC $Label failed: $LASTEXITCODE" }
    Write-Output "$Label $dest SHA256=$((Get-FileHash -LiteralPath $dest).Hash)"
}
try {
    $env:TEMP=$q;$env:TMP=$q;$env:PATH="$ccDir;$savePath"
    $triple=& $cc -dumpmachine
    if($LASTEXITCODE -ne 0 -or $triple -ne 'x86_64-w64-mingw32'){throw "Expected x64 Windows GCC, got $triple"}
    Write-Output "GCC=$cc version=$(& $cc -dumpfullversion) triple=$triple source SHA256=$srcSha"
    if($P1Master){
        $dir=(New-Item -Force -ItemType Directory "$q/v9-core15/master").FullName
        $shader=[IO.File]::ReadAllBytes("$PSScriptRoot/../video/out/d3d11/tvled_carrier.hlsl")
        [IO.File]::WriteAllText("$dir/p1-carrier-source.inc",'static const unsigned char source[]={'+($shader -join ',')+'};')
        # Same frozen shaders as Kodi's DvGpuCarrier::DrawFullscreen. Embed at
        # build time so no external shader can be swapped into the signed DLL.
        $kodiShaders="$r/../kodi-tvled/Kodi-TVled-YU-reference-source/kodi-tvled-0.1/upstream/system/shaders"
        $shaderHashes=[ordered]@{
            dovi_fullscreen_vs='9CCB15C58B16F000920060EE097633C8394B8C2CE4BDDBCCA506BBEF1125B3CC'
            dovi_copy_ps='2343FFFA0EC0F08FB0487962A6C7372DE83E6EC96DB48D1E00D7BF6DB48F7055'
        }
        $embedded=foreach ($name in $shaderHashes.Keys) {
            $file="$kodiShaders/$name.hlsl"
            if((Get-FileHash -LiteralPath $file).Hash -ne $shaderHashes[$name]){throw "Kodi shader mismatch $name"}
            'static const unsigned char '+$name+'[]={'+([IO.File]::ReadAllBytes($file) -join ',')+'};'
        }
        Set-Content -LiteralPath "$dir/p1-kodi-shaders.inc" -Value $embedded -Encoding ascii
        $argsMaster=@('-std=gnu17','-O3','-shared','-Werror=implicit-function-declaration',"-I$dir")+
            @($includes|ForEach-Object {'-I'+$_})+@("$PSScriptRoot/windows-tvled-p1-master.c")+$archives+
            @('-ld3d11','-ld3dcompiler','-ldxgi','-ldxguid','-Wl,--no-insert-timestamp','-o',"$dir/p1-master.dll")
        & $cc @argsMaster
        if($LASTEXITCODE){throw 'CB1 Master engine compile failed'}
        $dllHash=(Get-FileHash "$dir/p1-master.dll").Hash.ToLowerInvariant()
        $pinned="$dir/p1-master-$dllHash.dll"
        if(!(Test-Path -LiteralPath $pinned)){[IO.File]::Copy("$dir/p1-master.dll",$pinned)}
        if((Get-FileHash $pinned).Hash -ne $dllHash){throw 'Master DLL collision'}
        $pins=foreach($file in "$q/libplacebo-tvled-candidate.dll",$pinned){
            '{LR"('+ $file.Replace('/','\') +')",'+(Get-Item $file).Length+',"'+(Get-FileHash $file).Hash.ToLowerInvariant()+'"},'
        }
        Set-Content "$dir/p1-master-pins.inc" $pins -Encoding ascii
        if($RunContracts){
            $testArgs=$argsMaster | Where-Object {$_ -ne '-shared'} | ForEach-Object {
                $_.Replace('windows-tvled-p1-master.c','windows-tvled-p1-master-test.c').Replace('p1-master.dll','p1-master-test.exe')
            }
            & $cc @testArgs
            if($LASTEXITCODE){throw 'Master QA compile failed'}
            $env:PATH="$runtime;$q;$env:SystemRoot\System32;$env:SystemRoot"
            foreach($fixture in 'cb1-p7fel','cb1-p7fel-alt'){
                & "$dir/p1-master-test.exe" "$q/fixtures/$fixture.mp4"
                if($LASTEXITCODE){throw "Master QA failed for $fixture ($LASTEXITCODE)"}
            }
        }
        return
    }
    Build-Target 'contract' @('-DTVLED_V8_CONTRACT_ONLY=1','-DTVLED_V8_GUARDED_RENDERER=0')
    Build-Target 'disarmed' @('-DTVLED_V8_GUARDED_RENDERER=0')
    if($BuildExperimental){Build-Target 'renderer' @('-DTVLED_V8_GUARDED_RENDERER=1','-municode')}
    if($RunContracts){
        # Prevent application-dir DLL shadowing of versioned FFmpeg libs.
        foreach($dll in 'avcodec-63.dll','avformat-63.dll','avutil-61.dll'){
            $s=Join-Path $q $dll
            if(Test-Path -LiteralPath $s){throw "Unexpected loader shadow: $s"}
        }
        # The exact SDK runtime manifest and app-directory shadow check above
        # apply equally to compile-only and this CPU-only test.
        $env:PATH="$runtime;$env:SystemRoot\System32;$env:SystemRoot"
        $suffix=if($OutputTag){"-$OutputTag"}else{""}
        & (Join-Path $q "windows-tvled-v8-contract$suffix.exe")
        if($LASTEXITCODE -ne 0){throw "CPU contract test failed: $LASTEXITCODE"}
    }
} finally { $env:PATH=$savePath;$env:TEMP=$saveTemp;$env:TMP=$saveTmp }
