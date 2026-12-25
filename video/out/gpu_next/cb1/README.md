# CB1 adapter: opt-in native VO candidate, default OFF and runtime qualification pending

Based on mpv P1/P2 commit 7222d0e. The CB1 SDK owns the host contract dv_host.c and dv_host.h from longmao3663/CB1 44d3efa2195fcb278bcc2808db5dabc16e96a0c3 (fork of CroqueMr/libreelec-CB1) (adapters/mpv/). This adapter links that original single implementation. New adapter files are GPL-2.0-or-later.

## Build gate

-Dcb1-adapter=disabled is the default. Explicit enabled requires GPL Linux,
one matched FFmpeg/libplacebo CB1 installation, and a dvbridge-core pkg-config
entry. Upstream CB1 CMake builds libdvbridge_core.a (PIC) but does not install a
.pc. SDK packager must install the actual archive and its public header closure
from exact matched CB1 revision and supply equivalent pkg-config fields:

    prefix=<isolated SDK prefix>
    libdir=<isolated SDK prefix>/lib
    includedir=<isolated SDK prefix>/include/dvbridge
    Name: dvbridge-core
    Description: matched CB1 native rendering core
    Version: 2.4
    Requires: libplacebo libavcodec libavutil glesv2 egl libdrm libva
    Libs: -L$libdir -ldvbridge_core -ldl -lpthread -lm
    Cflags: -I$includedir

Use pkg-config variable syntax for libdir/includedir references. Do not use the
stock LP .420/FFmpeg stock 9.1 library with CB1 headers. The real CB1 constructor, six LP ABI query symbols and both FFmpeg ABI markers
must link and match at configuration time. With HDR210 enabled, require its
SDK receipt of the exact consumer LP struct layout. Startup refuses the whole
modified-stack player on ABI mismatch, even if CB1 rendering is off. The adapter verifies six runtime LP ABI
values and the FFmpeg runtime marker via dladdr of av_dovi_alloc and RTLD_NOLOAD
lookup for both av_dovi_alloc (avutil) and avcodec_version (avcodec), so stock same-SONAME producers/getters are rejected.
The option gates an explicit --cb1-reference=off|sdr|hdr10 native VO route, default off. A successful compile alone does not qualify native playback.

## Actual output paths

* HDR10 output: original validated DV picture ->
  dvbridge_render_hdr10_policy_rgb (HDR10 Expert / Reference, explicit display
  peak/panel/gamut) -> dvbridge_render_hdr10_policy_resolve (quantization only).
* SDR output: original validated DV -> dvbridge_render_sdr_policy_rgb ->
  dvbridge_render_sdr_policy_resolve. Stage one strictly requires BT.709,
  gamma 2.2 with explicit peak and black. No HDR/DV signalling in SDR.
* No Linux TV-led mode. dvbridge_render_master_reference* produces packed DV
  transport, using GL state and packing contracts. Do not substitute it for
  ordinary HDR10/SDR or call the HDR10/SDR path bit-exact packed Master.
* Initial bridge only admits current same GLES context with real matched ABI. If requested before creation, use CB1 explicit opt-in pl_opengl_create_with_gles_compute on a GLES 3.1+ context. The default mpv constructor remains unchanged.
  CB1 contains direct GL/GLES texture/retirement operations; a pl_gpu constructor
  alone cannot authorize the Vulkan path. No separate context/texture import.
* Real aligned FFmpeg AVDOVIMetadata side data required. P5/MEL do not require an
  FEL residual; MEL is recognized by the validated identity-NLQ predicate, independent of
  the residual-enabled header; actual FEL requires verified association and
  a successful fel_reconstructed receipt. MEL must not reconstruct residual. CB1 validates metadata and implements the actual
  mapping; no copied/simulated algorithm.

## Implemented experimental render/submit seam (runtime qualification pending)

1. Keep source mapping and GL resource ownership in video/out/gpu_next/video.c
   map_frame/unmap_frame. Read the selected single pl_frame and its user_data
   mp_image. Obtain original AV_FRAME_DATA_DOVI_METADATA from mp_image.ff_side_data
   from exact BL or associated EL as appropriate; do not pass mapped
   pl_dovi_metadata. Caller retains the original decoder/texture/import leases.
   This first adapter rejects acquire/release-managed textures; hardware import
   requires a separate lease qualification. No interpolation, rotation, crop,
   mismatched aspect, arbitrary scaling, overlays/subtitles, ICC/LUT.
2. At mppl_video_render_frame, after single-frame selection, target acceptance,
   and confirmation no HDR210-managed, compared or already mapped picture:
   execute the explicitly selected CB1 route INSTEAD OF pl_render_image_mix.
   The queue can return multiple mapped neighbors even with no interpolation,
   particularly after a paused seek. Require exactly one mapping whose
   original VO frame ID, decoder PTS and split AU identity match the current
   frame. Never use queue ordering or interpolation weights. Reject absent or
   ambiguous matches or actually interpolated output.
   Pass actual original source encoding, association, accepted colour transfer,
   bit depth/range and explicit display profile. On unsupported target/source
   reject CB1, do not report success. TV-led must not be a Linux choice.
3. On MP_CB1_PREPARED, consume the exact already-written matching RGB texture.
   The CB1 core resolves to a persistent real texture (not the synthetic GL
   framebuffer format), which is copied by nearest, equal-layout framebuffer
   blit to the actual swapchain target. No native tone
   mapping, peak detection, ICC, interpolation or quantization afterward.
   mp_cb1_prepared_signal returns candidate container colour/HDR fields, not
   actual HDMI feedback. The real backend must negotiate PQ/BT.2020 and >=10bit
   before HDR resolve and program the correct signal, clearing it when switching
   back to SDR. An ordinary submission never implies a VSIF or TV-led.
4. Bind the immutable host ticket, exact resolved texture and policy identity
   to this frame. The matching framebuffer copy must succeed before submitting. vo_gpu_next.c flip_page checks pl_swapchain_submit_frame; use the
   accepted exact target/ticket when calling mp_cb1_presented, not the latest
   frame. This is host submission feedback, not proof of physical display.
   Retain display target through actual swapchain completion. Paused redraw must
   not advance picture state. Cancel/reset on real seek, stream/mode change or
   policy revision.
5. This adapter uses pl_gpu_finish after CB1 render/resolve as a conservative
   initial ingress retirement barrier. Caller retains the real GL source and
   target through that completion. On rejected render after successful drain,
   mark the explicit CB1 route unavailable; do not silently substitute native
   rendering or map the CB1 result again. GPU loss means quarantine imports/target; no replay
   with failed GPU until graphics teardown/recreation. Destroy only on the
   original context, after GPU/display retirement. GPU-sync/lease optimization
   and explicit post-mapping subtitle/UI composition are later stages.

## Experimental invocation and evidence

Build with the matched SDK and enable -Dcb1-adapter=enabled. Native GLES VO is
required at startup, so a later live toggle may require player restart.
For synthetic 384x256 test content with no subtitle or UI:

    mpv --no-config --vo=gpu-next --gpu-api=opengl --gpu-context=x11egl --opengl-es=yes --cb1-reference=sdr --cb1-peak=80 --cb1-assume-gamma22=yes --no-osc --osd-level=0 --sid=no --interpolation=no --geometry=384x256 --video-unscaled=yes test-dv.mp4

The explicit assume-gamma22 option admits an uncalibrated SDR surface whose
OS color-space label is sRGB under a user-selected power-2.2 assumption; without
this option actual Gamma22 negotiation is required. It is not an sRGB
piecewise converter or measured physical EOTF. This Linux GL backend has no
HDR recreation/metadata contract in the current mpv wrapper, so HDR10 is
expected to reject unless existing actual display and negotiated swapchain
both carry an exactly matching PQ/BT.2020 HDR receipt (>=10 bits). No GUI blend
or fake color-space hint after rendering.

Original CB1 host admission/epoch/commit tests pass. Adapter source plus actual
GPU-next render, GL context and native submit source files were syntax-checked
against installed 7.420 CB1 and FFmpeg 9.1 CB1 headers including both FFmpeg ABI
markers. Matched SDK full link and 44/44 mpv tests passed. Real isolated X11/GLES SDR
submission receipts support single-layer P5/P8.1/P8.4, identity-NLQ MEL, and a
synthetic UHD 3840x2160 BL plus 1920x1080 EL FEL fixture. Logs include layer kind,
association status, actual reconstruction result and dimensions after successful
submission/commit. A same-size 384x256 nonstandard FEL fixture rejects in
RGB reconstruction; the CB1 shape constraints were not relaxed. These are
host submission receipts, not bit-exact physical measurements. FEL fidelity,
HDR output and sustained performance remain separate acceptance checks.

## Exact window screenshots

In explicitly active CB1 mode, only the color-tagged PNG window screenshot
of a successful current submission is admitted. Read the persisted resolved
texture framebuffer, not a second renderer pass or a source screenshot.
GLES reads 8-bit RGB surface codes as RGBA/UNSIGNED_BYTE (unused alpha is
discarded); orientation follows the committed target. PNG reports BT.709
chromaticities and power-2.2 gamma for this SDR case. The PQ10 branch requires
a true packed 10-bit implementation-supported RGBA readback, high-depth PNG,
and expands each 10-bit code injectively to 16 bits. HDR physical output and
this PQ readback branch require an actual negotiated HDR target; neither is
qualified on the current SDR display. Reject unsupported/limited range,
missing cache, changed or pending output, raw/non-window/untagged/lossy
screenshots and software fallback. With CB1 off the original screenshot
behavior is unchanged.

Isolated X11/GLES real IPC screenshot tests: P8.1/P8.4 and UHD MEL/FEL
produced nonconstant RGB PNGs; repeated screenshots during pause were
byte-identical and source-video screenshot requests explicitly failed.
The supplied P5 public test RPU has a degenerate black reshaping curve:
black is expected for that fixture and is not evidence of display failure.

Paused exact seek regression on synthetic UHD MEL and FEL: initial epoch 1
and seek to 0.083333 s produced a unique match among two mapped neighbors,
then epoch 2 submission with unchanged correct MEL/FEL reconstruction
classification. New-epoch nonconstant screenshots differ from pre-seek
screenshots; repeated paused captures of each epoch remain byte-identical.

Windows source-reference HDR10: cb1-reference=hdr10 requires a real HDR-active D3D11 display, rgb10_a2 and the actual RGB_FULL_G2084_NONE_P2020 swapchain. The resolved mastering metadata must be accepted through DXGI and Present return S_OK before a receipt is issued. This is not TV-led, LLDV, Expert, a display peak measurement, or evidence of a TV OSD. The immutable option-info/cb1-d3d11-hdr10-contract/default-value is 1 on these builds; the public libmpv API version does not change.

Windows D3D11 Reference fits the entire decoded picture into the physical mpv video rectangle (letterbox/pillarbox, respecting source and monitor pixel aspect); source cropping, rotation and forced stretching remain unsupported. Encoded screen bars are independent of source metadata. `--cb1-active-area=l5|off` (default l5) affects authored per-frame L5 blanking only, never the BL/EL sampling grid. Query `option-info/cb1-d3d11-active-area-contract/default-value` (1). Successful presentation logs report source L5 margins in L,R,T,B order, whether they actually blanked pixels, a top-left half-open video rectangle and physical surface size. No receipt proves physical panel luminance or a TV-led Dolby link.
