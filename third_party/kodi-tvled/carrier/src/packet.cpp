// Copyright (C) 2026 Team Kodi; GPL-2.0-or-later.
// PacketCount, Packetize and Crc32Mpeg2 below are verbatim from DvRpuTransport.cpp
// lines 483-545, aced1f308b000d6d614442b103107ee533aa7fad. Local namespace and span adapter.
#include "tvled/carrier.hpp"
#include <algorithm>
namespace tvled::carrier::wire {
using DvPacket=Packet;
constexpr std::size_t MAX_METADATA_BYTES=512;
std::uint32_t Crc32Mpeg2(const std::uint8_t*,std::size_t);
std::size_t PacketCount(std::size_t metadataBytes)
{
  if (metadataBytes <= 119)
    return 1;
  return 1 + (metadataBytes - 119 + 120) / 121;
}

std::optional<std::vector<DvPacket>> Packetize(const std::vector<std::uint8_t>& metadata,
                                               unsigned metadataId)
{
  if (metadata.empty() || metadata.size() > MAX_METADATA_BYTES || metadataId > 15)
    return {};

  const std::size_t n = PacketCount(metadata.size());
  std::vector<DvPacket> packets(n);
  std::size_t pos = 0;
  for (std::size_t k = 0; k < n; ++k)
  {
    DvPacket& p = packets[k];
    p.fill(0);
    if (n == 1)
      p[0] = 0x00;
    else if (k == 0)
      p[0] = 0x40;
    else if (k == n - 1)
      p[0] = 0xC0;
    else
      p[0] = 0x80;
    p[1] = static_cast<std::uint8_t>((metadataId << 4) | metadataId);

    std::size_t start = 3;
    if (k == 0)
    {
      p[3] = static_cast<std::uint8_t>(metadata.size() >> 8);
      p[4] = static_cast<std::uint8_t>(metadata.size());
      start = 5;
    }
    const std::size_t take = std::min(metadata.size() - pos, std::size_t{124} - start);
    std::copy_n(metadata.begin() + pos, take, p.begin() + start);
    pos += take;

    const std::uint32_t crc = Crc32Mpeg2(p.data(), 124);
    p[124] = static_cast<std::uint8_t>(crc >> 24);
    p[125] = static_cast<std::uint8_t>(crc >> 16);
    p[126] = static_cast<std::uint8_t>(crc >> 8);
    p[127] = static_cast<std::uint8_t>(crc);
  }
  if (pos != metadata.size())
    return {};
  return packets;
}

std::uint32_t Crc32Mpeg2(const std::uint8_t* data, std::size_t size)
{
  std::uint32_t crc = 0xFFFFFFFF;
  for (std::size_t i = 0; i < size; ++i)
  {
    crc ^= static_cast<std::uint32_t>(data[i]) << 24;
    for (int bit = 0; bit < 8; ++bit)
      crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04C11DB7u : crc << 1;
  }
  return crc;
}
}
namespace tvled::carrier {
std::optional<Packets> packetize(std::span<const std::uint8_t> dm, unsigned id) {
  if (dm.empty() || dm.size()>512 || id>15) return {};
  return wire::Packetize({dm.begin(),dm.end()},id);
}
}
