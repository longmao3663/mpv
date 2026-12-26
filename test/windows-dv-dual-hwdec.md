# Windows dual-layer decode verification

Production hardware preference uses mpv's existing hwdec option. The
dependent EL decoder now follows the same changes as BL and is reset before
a common precise seek. New frame-information properties report each actual
decoder from the original AVFrame/hardware frames context, not the chosen
preference:

* `video-frame-info/dolby-vision-bl-decoder`, `...-el-decoder`: software,
  d3d11va, d3d11va-copy, hardware-other, or unknown.
* `video-frame-info/dolby-vision-bl-decoder-surface`, `...-el-decoder-surface`:
  FFmpeg pixel-format name captured before conversion, e.g. p010le.
* The EL properties are omitted when the frame has no paired EL.

Build mpv using the usual Meson Windows instructions and its matching
FFmpeg/SDK. Supply a synthetic single-track dual-layer Dolby Vision P7 FEL
10/10-bit HEVC clip with original valid RPU, at least four seconds, covering
timestamps 1, 2 and 3 seconds. No movie clips, proprietary binary SDKs or
test assets are bundled. This check uses Windows named-pipe IPC and the
production mpv executable without any window. Run:

```powershell
python test/windows-dv-dual-hwdec.py --mpv <path-to-mpv.exe> --fixture <synthetic-p7-fel.mp4> --output <fresh-log-directory>
```

The test validates actual software/dual D3D11VA copyback receipts, exact
BL/EL AU/PTS identity, seek, live hardware preference changes, disabled
HEVC hardware decode fallback, and EL-off. This is not a rendering,
picture-quality, TV-led, physical HDR or real-movie test. If required
hardware or valid media is absent, the test fails rather than inventing
a receipt.
