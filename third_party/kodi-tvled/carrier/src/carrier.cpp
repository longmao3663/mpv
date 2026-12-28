// Copyright (C) 2026 Team Kodi; GPL-2.0-or-later.
// CPU translation of system/shaders/dovi_pack.hlsl at aced1f308b0 (lines 26-90).
#include "tvled/carrier.hpp"
#include <algorithm>
#include <array>
#include <bit>
namespace tvled::carrier {
Error pack(const Frame420& f, std::span<const Packet> packets, std::span<std::uint32_t> dst) {
  // D3D11 FL11 texture2D limit also keeps shader indexing within 32 bits.
  if (f.width<2 || f.height<2 || (f.width|f.height)&1u || f.width>16384 || f.height>16384)
    return Error::dimensions;
  const std::size_t n=std::size_t{f.width}*f.height;
  if (f.y.size()!=n || f.cb.size()!=n/4 || f.cr.size()!=n/4) return Error::planes;
  const auto m=f.picture;
  if (((m.left|m.top|m.right|m.bottom)&1u) || m.left>=m.right || m.top>=m.bottom ||
      m.right>f.width || m.bottom>f.height) return Error::mask;
  if (f.chroma!=Siting::left && f.chroma!=Siting::top_left) return Error::siting;
  if (packets.empty() || packets.size()>5) return Error::packets;
  const auto bits=packets.size()*3072;
  if (n<bits) return Error::capacity; // stricter than upstream; never truncate metadata.
  if (dst.size()!=n) return Error::output;
  auto valid=[](auto plane){return std::all_of(plane.begin(),plane.end(),[](auto v){return v<=4095;});};
  if (!valid(f.y)||!valid(f.cb)||!valid(f.cr)) return Error::sample_value;
  constexpr std::array<int,6> left_even{2,-12,65,222,-25,4}, left_odd{4,-25,222,65,-12,2};
  constexpr std::array<int,8> top_odd{22,94,-524,2456,2456,-524,94,22};
  for (unsigned y=0;y<f.height;++y) for(unsigned x=0;x<f.width;++x) {
    const auto p=std::size_t{y}*f.width+x;
    unsigned l=0,c=2048;
    if(x>=m.left && x<m.right && y>=m.top && y<m.bottom) {
      l=f.y[p];
      auto tap=[&](int off)->int {
        const auto r=std::clamp(static_cast<int>(y/2)+off,static_cast<int>(m.top/2),static_cast<int>(m.bottom/2)-1);
        return ((x&1u)?f.cr:f.cb)[std::size_t(r)*(f.width/2)+x/2];
      };
      auto filter=[&](const auto& k, int base, int round, int shift) {
        int sum=round; for(std::size_t i=0;i<k.size();++i) sum+=k[i]*tap(base+static_cast<int>(i));
        return std::clamp(sum>>shift,0,4095); // signed arithmetic shift guaranteed by C++20
      };
      if(f.chroma==Siting::top_left) c=(y&1u)?filter(top_odd,-3,2048,12):tap(0);
      else c=(y&1u)?filter(left_odd,-2,128,8):filter(left_even,-3,128,8);
    }
    if(p<bits) {
      const auto b=p%1024;
      const unsigned bit=(packets[p/3072][b/8]>>(7-(b%8)))&1u;
      c&=~1u; c|=bit^((std::popcount(l)+std::popcount(c))&1u);
    }
    dst[p]=0xff000000u|((c>>4)<<16)|((l>>4)<<8)|((c&15u)<<4)|(l&15u);
  }
  return Error::ok;
}
}
