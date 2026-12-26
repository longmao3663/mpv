# Windows dual-layer GPU source transfer regression

Use mpv's native D3D11VA decoder preference for both BL and EL. The actual
frame-level decoder receipts remain separate from renderer receipts. The
mapper checks the source device, format, array slice and extent before
sampling. If a native texture is padded or lacks a suitable shader view,
the full-raster DV path uses a same-device GPU copy of the visible picture
instead of a CPU download. CB1's synchronous source admission takes/releases
both required texture leases; all existing signal/metadata/Present checks
remain in force.

The atomic `video-frame-info` node has two additional properties,
`dolby-vision-bl-transfer` and `dolby-vision-el-transfer`:

* gpu-direct: sampled original D3D11 texture.
* gpu-copy: same-device GPU storage copy.
* cpu-copyback-upload: original hardware frame downloaded then uploaded.
* software-upload: uploaded software frame.
* unknown or absent: no matching renderer-source evidence.

The receipt is matched to the exact original current VO frame identity
and does not establish physical display presentation. Decoder provenance
does not imply the source transfer or FEL reconstruction status.

## Genuine render API exercise (offscreen)

Use a Windows C toolchain, candidate libmpv import library and the exact
matching DLL/runtime paths. The QA program links the public render API and
creates a local D3D11 render target without creating any HWND, swapchain,
Present, HDMI, HDR or TV-led mode. Compile against the same candidate
headers/import library, e.g. (MinGW-w64, output directory already exists):

```
gcc -std=gnu17 -O2 -Iinclude test/windows-dv-native-gpu.c <candidate-build>/libmpv.dll.a -ld3d11 -ldxgi -o <qa-output>/windows-dv-native-gpu.exe
```

Make the candidate runtime DLLs first on PATH and avoid older DLLs beside
the QA executable. Supply a lawful synthetic single-track P7 FEL HEVC clip
with valid RPU and at least five seconds. Run each mode against the same
clip and matching DLLs:

```
windows-dv-native-gpu.exe software <synthetic-p7.mp4> <software.log>
windows-dv-native-gpu.exe copyback <synthetic-p7.mp4> <copyback.log>
windows-dv-native-gpu.exe stage <synthetic-p7.mp4> <stage.log>
windows-dv-native-gpu.exe native <synthetic-p7.mp4> <native.log>
```

The program seeks 1,4,2,3 seconds, reads an atomic frame-information node,
checks both actual decoder and transfer receipts, and records only FNV-1a
hashes of an actual rendered 384x216 output target. The test allows native
GPU-copy fallback when direct SRV sampling is incompatible, but never CPU
copyback in stage/native mode. Optional `--short` uses 0,.5,1,.25 seconds
on a short clip. A final test-only output texture readback is not an input
decoder download. With equal synthetic input, equivalent hashes or a
separate numerical tolerance analysis are required before claiming picture
equivalence. This test does not establish CB1 Reference SDR/HDR10 performance,
on-wire Dolby Vision, actual movie playback, or monitor compatibility.

No fixture, runtime DLL, package, measured machine logs or private SDK
artifacts are provided by this source-only change.
