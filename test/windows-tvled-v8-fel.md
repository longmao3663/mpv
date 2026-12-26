# V8 independent, source-only FEL numeric validation

This is a **strictly offscreen**, synthetic-input QA program. It is not a
TV-led HDMI sender, display-switching test, guard or application release.
No hardware/driver display mode setter, window, swapchain, or live
presentation is introduced by this source change. Existing experimental
production/physical sender code is unchanged.

The executable built from `test/windows-tvled-fel.c` with
`TVLED_V8_FEL_ORACLE=1` compares an independent scalar integer
reconstruction from the paired decoded BL and EL and current parsed RPU
against actual D3D11 12-bit source-domain Y/Cb/Cr. It compares 512
deterministic locations including borders on each of five frames and
requires zero LSB error. It also inverses the actual RGB8 packed texture
on every pixel and checks the metadata packet CRC and redundant parity
bits. This is an internal carrier consistency check, not actual HDMI
wire or television feedback. The independent arithmetic follows CB1's
published scalar reference equations, not a Dolby-certified external
reference decoder.

The default fixture phase is LEFT. The TOP_LEFT QA variant re-tags
synthetic frames only for a controlled phase test. Two negative tests
intentionally swap Cb/Cr or use the wrong reference phase and must fail.
The hardware-copy variant demands independently decoded 4K BL and 1080p
EL via real D3D11VA P010 hardware surfaces, then explicitly downloads
P010 to test numeric equivalence. That variant is not a zero-copy
performance run or product playback test.

## Reproducibility

Provide the matching FFmpeg headers/import libraries with the dovi_split
bitstream filter and the matching libplacebo CB1 Master reference API and
D3D11 support, CB1 headers/static library, and their runtime DLLs.
The script does not download, bundle, replace, or guess versions of a
private SDK. Use a supported Windows MinGW-w64 compiler.

Supply two lawful synthetic single-track dual-layer P7 FEL clips, each
containing original valid RPU and 3840x2160 10-bit BL plus 1920x1080 10-bit EL.
The clips must have the same first-frame BL and RPU and different EL,
with sufficient frames for replay/seek. No film samples or binaries are
part of this source-only test. Explicitly identify intended include and
library paths from the same dependency builds, and put matching runtime
DLL directories first. Use a new output directory.

```powershell
./test/windows-tvled-v8-fel.ps1 -Gcc gcc.exe `
  -IncludeDirs @('<FFmpeg-include>','<libplacebo-include>','<generated-libplacebo-include>','<CB1-source-include>') `
  -Libraries @('<CB1-static-library>','<libplacebo-import-library>','<avformat-import>','<avcodec-import>','<avutil-import>') `
  -RuntimeDirs @('<matching-runtime-bin>') `
  -MainFixture '<synthetic-fel.mp4>' -AltFixture '<same-bl-and-rpu-different-el.mp4>' `
  -OutputDir '<fresh-offscreen-qa-directory>'
```

Each positive case requires 41,472,000 pixels and 30,720 metadata
redundancy comparisons across five frames. Logs contain hashes and
numerical evidence only, not decoded video frames. The script fails
on missing actual hardware, mismatched arithmetic or unobserved negative
controls. Do not claim separate-track original discs, real TV-led,
physical HDR, display restoration, continuous playback or 4K frame rate
from these offline tests.
