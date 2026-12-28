// SPDX-License-Identifier: GPL-2.0-or-later
// Windows port of longmao3663/CB1 src/cb1_transport_glsl.h at 80a5b366.
// ETSI GS CCM 001, 6.4. Never use this texture as an ordinary RGB picture.
// Input: final validated two 12-bit carrier words per pixel (Y,Cb / Y,Cr).
// This kernel does NOT reconstruct DV/FEL, convert plain HDR10, or enable HDMI.
// Host must reject odd widths, count outside [1,5], or insufficient raster.
// No overlays, sRGB conversions, blend, spatial filtering or dither after pack.
Texture2D<uint2> codes : register(t0);
Texture2D<float4> source_domain : register(t1);
#ifdef KODI_PACKED_UINT
RWTexture2D<uint> packedBytes : register(u0);
#else
RWTexture2D<unorm float4> rgb8 : register(u0);
#endif
cbuffer Frame : register(b0) {
    uint width; uint height; uint count; uint reserved;
    // Same order as dvbridge_packets(): one byte per uint32 (not 4 per word).
    uint4 packet_bytes[160];
};
void pack(uint2 xy, uint2 v) {
    uint r = xy.y * width + xy.x;
    uint packet = r / 3072u;
    if (packet < count) {
        uint bit = r % 1024u;
        uint a = packet * 128u + bit / 8u;
        uint data = (packet_bytes[a / 4u][a % 4u] >> (7u - bit % 8u)) & 1u;
        uint parity = countbits((v.y >> 1u) ^ v.x) & 1u;
        v.y = (v.y & 4094u) | (data ^ parity);
    }
    uint3 rgb = uint3(v.y >> 4u, v.x >> 4u, ((v.y & 15u) << 4u) | (v.x & 15u));
#ifdef KODI_PACKED_UINT
    // Kodi dovi_copy_ps reads 0xAARRGGBB from the R32_UINT view.
    packedBytes[xy] = 0xff000000u | (rgb.r << 16) | (rgb.g << 8) | rgb.b;
#else
    rgb8[xy] = float4(rgb, 255u) / 255.0f;
#endif
}

[numthreads(16,16,1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x < width && id.y < height) pack(id.xy, codes[id.xy]);
}
// Second entry: exact CB1 source-domain reconstruction output (no display map).
[numthreads(16,16,1)]
void pack_reconstructed(uint3 id : SV_DispatchThreadID) {
    if (id.x >= width || id.y >= height) return;
    float3 a = source_domain[id.xy].rgb;
    float3 b = source_domain[uint2(id.x ^ 1u, id.y)].rgb;
    uint k = (id.x & 1u) ? 2u : 1u;
    precise float y = a.x * 4095.0f + 0.5f;
    precise float c = (a[k] + b[k]) * 2047.5f + 0.5f;
    pack(id.xy, uint2(floor(y),floor(c)));
}
