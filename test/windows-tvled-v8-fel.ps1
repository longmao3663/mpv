# SPDX-License-Identifier: GPL-2.0-or-later
# Independent synthetic FEL numeric regression. Never creates a HWND, swapchain,
# display mode, guard lease or live HDMI output. Supply a matching SDK yourself.
[CmdletBinding()]
param(
    [string]$Gcc = 'gcc.exe',
    [Parameter(Mandatory)][string[]]$IncludeDirs,
    [Parameter(Mandatory)][string[]]$Libraries,
    [Parameter(Mandatory)][string[]]$RuntimeDirs,
    [Parameter(Mandatory)][string]$MainFixture,
    [Parameter(Mandatory)][string]$AltFixture,
    [Parameter(Mandatory)][string]$OutputDir
)
$ErrorActionPreference = 'Stop'
$cc = (Get-Command $Gcc -CommandType Application).Source
$inc = @($IncludeDirs | ForEach-Object { (Resolve-Path -LiteralPath $_).Path })
$libs = @($Libraries | ForEach-Object { (Resolve-Path -LiteralPath $_).Path })
$runtime = @($RuntimeDirs | ForEach-Object { (Resolve-Path -LiteralPath $_).Path })
$main = (Resolve-Path -LiteralPath $MainFixture).Path
$alt = (Resolve-Path -LiteralPath $AltFixture).Path
if (Test-Path -LiteralPath $OutputDir) { throw 'Use a fresh output directory' }
if ($env:TVLED_LAB_WARP) { throw 'Hardware GPU required; unset TVLED_LAB_WARP' }
$out = (New-Item -ItemType Directory -Path $OutputDir).FullName
$exe = Join-Path $out windows-tvled-v8-fel-oracle.exe
$savePath = $env:PATH
try {
    $env:PATH = (Split-Path -Parent $cc) + ';' + $savePath
    $argsCC = @('-std=gnu17','-O2','-DTVLED_V8_FEL_ORACLE=1') +
        @($inc | ForEach-Object { '-I' + $_ }) +
        @("$PSScriptRoot/windows-tvled-fel.c") + $libs +
        @('-ld3d11','-ld3dcompiler','-ldxgi','-ldxguid','-lole32','-luuid','-o',$exe)
    & $cc @argsCC
    if ($LASTEXITCODE -ne 0) { throw "C compiler: $LASTEXITCODE" }
    # Pin the intended library search order. The freshly created executable
    # directory contains no pre-existing DLLs to shadow the caller's SDK.
    $env:PATH = ($runtime -join ';') + ';' + (Split-Path -Parent $cc) + ';' + $savePath
    $shader = (Resolve-Path -LiteralPath "$PSScriptRoot/../video/out/d3d11/tvled_carrier.hlsl").Path
    $cases = @(
        @{name='left';opt='';phase='LEFT'},
        @{name='topleft';opt='--synthetic-top-left';phase='TOP_LEFT'},
        @{name='hardware-copy';opt='--hardware-copy';phase='LEFT'},
        @{name='swap';opt='--fault-chroma-swap'},
        @{name='phase';opt='--fault-chroma-phase'}
    )
    foreach ($case in $cases) {
        $run = @($shader,$main,$alt)
        if ($case.opt) { $run += $case.opt }
        $save = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try { $lines = @(& $exe @run 2>&1 | ForEach-Object { $_.ToString() }); $rc = $LASTEXITCODE }
        finally { $ErrorActionPreference = $save }
        $lines | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $out "$($case.name).log")
        $stats = @($lines | Where-Object { $_ -like 'V8_P5 *' })
        if ($case.phase) {
            $expect = 'phase=' + $case.phase + ' samples=512 max=0/0/0 sum=0/0/0 differing=0/0/0 '
            if ($rc -ne 0 -or $stats.Count -ne 5 -or
                @($stats | Where-Object { -not $_.Contains($expect) }).Count -ne 0 -or
                -not ($lines -like 'PASS: *41472000 pixels, 30720 metadata copies; offline, no display')) {
                throw "Positive control failed: $($case.name)"
            }
            if ($case.name -eq 'hardware-copy') {
                $bl = @($lines | Where-Object { $_ -match '^P5_DUAL_HW .*size=3840x2160 device=d3d11va frames=d3d11 texture=P010 download=p010le$' })
                $el = @($lines | Where-Object { $_ -match '^P5_DUAL_HW .*size=1920x1080 device=d3d11va frames=d3d11 texture=P010 download=p010le$' })
                if ($bl.Count -lt 5 -or $el.Count -lt 5) { throw 'Missing native BL/EL hardware decode evidence' }
            }
        } else {
            if ($rc -ne 1 -or $stats.Count -ne 1 -or $stats[0] -notmatch 'differing=0/(\d+)/(\d+)' -or
                ([int]$Matches[1] + [int]$Matches[2]) -eq 0) {
                throw "Expected chroma-only rejection not observed: $($case.name)"
            }
        }
        Write-Output "$($case.name): expected rc=$rc; $($stats[0])"
    }
}
finally { $env:PATH = $savePath }

# The expected last negative case exits 1; all checks above passed.
exit 0
