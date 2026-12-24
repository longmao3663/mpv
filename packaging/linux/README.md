# Build and package MPV HDR210 on Linux

The Linux x86-64 desktop build uses mpv `gpu-next`, Vulkan, and the
HDR210 Vulkan SDK. The desktop package uses the ModernZ theme, Chinese
menus, and HDR210 presets from the project's Windows distribution.
It starts an idle player window when no file is passed.

## Build mpv and install it into a staging directory

Clone `mpv-src`, `hdr210-gpu`, and `mpv-winbuild` into sibling directories.
Build and install the Linux SDK as described in the
[hdr210-gpu build guide](https://github.com/longmao3663/hdr210-gpu/blob/br_dev_perf/README.md).
Use the same shared Vulkan-enabled libplacebo SDK for both builds.

The mpv build needs Meson 1.3 or newer, Ninja, Python 3, pkg-config,
a C compiler, and the development libraries required by
[`meson.build`](../../meson.build). The Ubuntu 24.04 validation build
used FFmpeg 6.1, Vulkan-enabled libplacebo 7.415.0, LuaJIT, X11 and
XPresent headers, Wayland 1.23.1, and wayland-protocols 1.45. Native
Wayland requires a Wayland client library, cursor library, and scanner at
version 1.23 or newer, plus wayland-protocols 1.38 or newer. On Ubuntu
24.04, use a separate Wayland prefix if the available system development
files are version 1.22. Put its `bin` on `PATH` and its pkg-config files
on `PKG_CONFIG_PATH` along with the libplacebo and protocol pkg-config files.

From the `mpv-src` root, with those development dependencies available:

```sh
sdk="$(realpath ../hdr210-gpu/sdk-linux)"
stage="$PWD/../out/mpv-hdr210-linux-x86_64"
triplet=x86_64-linux-gnu

meson subprojects download cinema-civetweb
meson setup build-linux --prefix="$stage" --libdir="lib/$triplet" \
  -Dhdr210=enabled -Dhdr210-sdk="$sdk" -Dvulkan=enabled \
  -Dwayland=enabled -Dx11=enabled -Dlibmpv=false -Dtests=true \
  -Dmanpage-build=disabled
meson compile -C build-linux
meson test -C build-linux --print-errorlogs
meson install -C build-linux
```

Expose the matching libmadvr, libplacebo, and other custom shared
libraries through the loader when running build-tree tests. The
staged executable uses its package-relative library directory.

## Assemble the desktop archive

The HDR210 Linux install places `libmadvr.so` and the linked, versioned
`libplacebo.so` in the configured library directory. The executable uses an
origin-relative `DT_RPATH` for that directory. `DT_RPATH` is intentional here
because the dynamic loader applies it while resolving indirect dependencies,
including `libdvdnav`'s `libdvdread` dependency.
The staging helper copies the versioned DVD navigation, DVD read, LuaJIT,
and XPresent libraries and their copyright notices from unpacked dependency
roots. Stage any other custom libraries under `lib/$triplet`, including
the Wayland client, cursor, and EGL libraries if using a separate Wayland
prefix. Include the applicable notices for the bundled libraries.

```sh
# Run when the build uses the corresponding bundled dependency roots.
packaging/linux/stage-hdr210-runtime-libs.sh \
  "$stage" /path/to/build-dependency-root /path/to/xpresent-runtime-root "$triplet"

cp packaging/linux/hdr210-runtime-dependencies-debian.txt "$stage/"
env -i PATH=/usr/bin:/bin ldd -v "$stage/bin/mpv"
env -i PATH=/usr/bin:/bin "$stage/bin/mpv" --no-config --version
tar -C "$(dirname "$stage")" -czf ../out/mpv-hdr210-runtime.tar.gz "$(basename "$stage")"

python3 -B packaging/linux/package-hdr210-portable.py \
  --runtime-archive ../out/mpv-hdr210-runtime.tar.gz \
  --reference ../mpv-winbuild/hdr210/reference \
  --mpv-source "$PWD" --hdr210-source player/hdr210_remote \
  --output-dir ../out/mpv-hdr210-linux-x86_64-desktop \
  --package-name mpv-hdr210-linux-x86_64-desktop

cd ../out
sha256sum -c mpv-hdr210-linux-x86_64-desktop.tar.gz.sha256
```

The desktop packager requires Python 3.12 or newer and a runtime archive
with one top-level directory. It copies the reference's assets, applies
Linux input and file-chooser adjustments, and emits the archive and two
levels of checksums. The output directory must be new.

On Ubuntu 24.04, see the
[desktop runtime package list](hdr210-runtime-dependencies-debian.txt)
and the [X11 runtime baseline](hdr210-runtime-dependencies-ubuntu-24.04.txt).
Recheck the dependency closure for a different build or target distribution.

The package supplies `libmadvr.so` under the HDR210 SDK's LGPL terms and
installs the SDK's `LICENSE.LGPL` when available. `libplacebo` is LGPL-2.1-or-
later. Include the matching upstream copyright/license notice for the exact
libplacebo build in the final package. `libdvdnav` and `libdvdread` are GPL-
licensed, while LuaJIT and XPresent carry their own upstream copyright notices.
The target system supplies the Vulkan loader, ICD, GPU and VAAPI drivers,
and the Wayland compositor or X11 server.

## Run and verify

Extract the archive and start `./run-mpv.sh` from its top-level directory.
Use the right-click **打开 → 文件…** menu or Ctrl+O to select media.
Install Zenity, KDialog, or Yad on the host for the chooser. The launcher
also accepts a media path directly. Use `--gpu-context=waylandvk` or
`--gpu-context=x11vk` to explicitly choose a Vulkan window system.

For 3840×2160 HDR10 playback with HDR210 native 4K work enabled, pass
`--script-opts-append=hdr210-native-4k-output=yes` to deliver 3840×2160
directly to gpu-next when the saved filter output is the default 1589×894.
gpu-next still scales to the display or window as needed. A different
saved size takes precedence. To deliberately use 1589×894, omit the option
or pass `--script-opts-append=hdr210-native-4k-output=no`. The option does
not edit the saved profile.

With an SDK that supports the experiment, set
`MPV_HDR210_VK_NATIVE_CHROMA_RG16=1` when starting mpv to use a two-channel
16-bit UNORM intermediate for unscaled Vulkan chroma reconstruction.
The SDK uses RGBA16_UNORM by default, including for Dolby Vision, and
falls back to RGBA16_UNORM if the device cannot create the RG16 target.

Validate SDR, HDR10, and Dolby Vision Profile 5 through the default
configuration, and check seek and playlist operations. Verify physical
HDR separately with an HDR-capable display and compositor.

## Performance experiments

For a supported VAAPI P010 device, the Vulkan filter can import DMA-BUF
frames directly. This path is opt-in and falls back to download and upload
when import is unavailable. For example, add `--hwdec=vaapi` and
`vaapi-map=yes` to an explicitly configured `madvr-hdr210` filter. Set
`MPV_HDR210_INPUT_TIMING=1` to inspect the selected input path and timing.
See the HDR210 SDK README on the matching branch for build-time P3/P4 and
runtime P6/P8 options, their restrictions and GPU compatibility notes.

On the Intel N100 test system, 4K HDR10 Mode 1 processing and 4K RGBA64
filter output to a 960x540 Wayland window improved from 6.96 fps with
`vaapi-copy` to 10.44 fps with direct VAAPI import in three interleaved
48-frame tests. A separate P3+P4 baseline measured 11.025 fps and P6
measured 11.277 fps on the same system. Results depend on the workload,
driver and display configuration. These short application-submission tests
do not establish sustained 4K24 or physical HDR display output.
