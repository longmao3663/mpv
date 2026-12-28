// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace tvled::carrier {
using Packet = std::array<std::uint8_t,128>;
using Packets = std::vector<Packet>;
// Input is a serialized Dolby display-management block, NOT an RPU NAL or an
// AVDOVIMetadata blob. Metadata ID belongs to the playback epoch (see README).
std::optional<Packets> packetize(std::span<const std::uint8_t> serialized_dm, unsigned metadata_id);

struct Rect { unsigned left,top,right,bottom; }; // half-open, even coordinates
enum class Siting { left, top_left };
// Contiguous post-compose/post-scale 12-bit code planes in uint16_t, not P010.
// All spans are borrowed for this call only. No stride/padding.
struct Frame420 {
  unsigned width,height;
  std::span<const std::uint16_t> y,cb,cr;
  Rect picture;
  Siting chroma;
};
enum class Error { ok, dimensions, planes, sample_value, mask, siting, packets, capacity, output };
// Renderer-independent reference for dovi_pack.hlsl. Writes native uint32_t
// values 0xFFRRGGBB, NOT host RGBA byte order; BGRA bytes on little-endian PCs.
// dst must have exactly width*height elements and must not overlap inputs.
// Checked before writing. No decoding, display switch, present or callbacks.
Error pack(const Frame420&, std::span<const Packet>, std::span<std::uint32_t> dst);
} 
