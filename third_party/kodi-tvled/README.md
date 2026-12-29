# Kodi TV-led minimal source vendor

This build-only source subset is vendored inside mpv, not a separately checked-out or built Kodi project.
Original upstream revision: dane-9/xbmc-windows-dv, aced1f308b000d6d614442b103107ee533aa7fad (dolby-vision-test, dv-test-build-4).
The reviewed integration reference was f7ea38387c3958a4a9938b163d6b3074ba0ade60.
Original upstream bodies, headers and shaders are byte-identical. See VENDOR-MANIFEST.json for each path, original Git blob and SHA-256. SOURCE.lock describes the original 63-file reference, of which this is deliberately a subset.
Only the source closure needed by YU's Windows P1 real owner, CB1/Kodi carrier, and retained synthetic-pattern host is included. The host adapters and carrier wrappers are GPL-2.0-or-later per the original NOTICE. See COPYING and upstream/LICENSES; preserve the original file notices.
No original Kodi application/demux/decoder tree, QA evidence, device recordings, media, credentials, SDK binaries or built artifacts are included. NVAPI/FFmpeg are external build dependencies.
Do not edit upstream files in place; review a new upstream snapshot and regenerate the source manifest explicitly. Generated TUs, compiled shaders, objects and diagnostics remain in the project build/QA output, not this vendor directory.

The shader include closure was expanded after an independent FXC source build exposed a missing dovi_el_horizontal.hlsl dependency. That file is taken directly from the original upstream revision above (blob 963a66e6d8908b039dd849fae486159417701b8c), rather than the narrower reviewed reference. Its path, origin revision and original file digest are recorded in the manifest.
