# 4K P7 FEL offscreen validation

## Route
Single demux PTS ledger -> separate BL+RPU and EL decode -> exact same-PTS pairing -> CB1 Master source-domain reconstructed texture and matching metadata packets -> same-device HLSL RGB8 carrier -> offscreen readback.

## Verified
- On NVIDIA D3D11, five synthetic UHD P7 FEL frames and seek/redecode: 41,472,000 pixels and 30,720 embedded metadata bit copies matched.
- A same-BL/PTS/RPU alternate EL sample changed reconstructed source codes.
- Exact unsigned/signed wide products and Q20 were verified using 266,240 edge/random vectors with a D3D11 compatibility fix in the companion libplacebo branch.
- Prior P8.1 and Reference HDR10/SDR offscreen regressions passed. The diagnostic pipeline is not a realtime performance benchmark.

## Not verified
Physical HDMI signalling, Sony/other TV DV display mode, true changing source RPU across scenes, all profiles and containers, production VO/UI and independent display-state rollback. The synthetic changed-L1 check is not authored changing source RPU. The API mode is experimental, not production-supported.

Use legal synthetic fixtures, the matching .420 ABI and CB1 code, and validate on an isolated test system. Do not set global display mode based on an offscreen pass alone.
