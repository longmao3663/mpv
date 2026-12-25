# Windows D3D11 experimental Dolby Vision transport lab

These developer-only tools do not enable HDMI Dolby Vision or modify any display settings. NVIDIA NVAPI mode 7 is documented as experimental, not a production interface.

- TOOLS/windows-tvled-preflight.py performs read-only NVIDIA capability and current-state queries. EDID/capability flags are not output verification.
- test/windows-tvled-sequence.c decodes a supplied synthetic single-layer DV fixture, reconstructs source-domain frames via matching CB1 and FFmpeg/libplacebo .420, prepares metadata and exercises seek/epoch refresh.
- test/windows-tvled-warp.cpp validates the 12-bit source-word / RGB8 metadata carrier shader by complete offscreen readback.
- test/windows-tvled-swap.cpp exercises an unattached composition swapchain and stale/failed Present ticket handling. No physical presentation is claimed.
- test/windows-tvled-negatives.py tests invalid/corrupted records and unsupported capability cases.

Use only synthetic or authorized media. Build against matching CB1/FFmpeg/libplacebo ABI. Successful offscreen carrier validation is not television admission and does not establish HDR or DV HDMI signalling.
