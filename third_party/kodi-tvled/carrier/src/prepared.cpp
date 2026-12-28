// SPDX-License-Identifier: GPL-2.0-or-later
// Full-canvas, GUI-free adapter to the original Kodi functions; see README for differences.
#include "tvled/prepared.hpp"
#include <cmath>
namespace tvled::carrier {
std::optional<Prepared> Preparer::prepare(FrameMeta m,bool el) {
  using namespace DVTUNNEL;
  if (!std::isfinite(m.pts_seconds) || m.width<2 || m.height<2 || ((m.width|m.height)&1u) ||
      m.width>16384 || m.height>16384 || !IsSupportedProfile(m.profile,m.compatibility)) return {};
  const auto* p=m.parsed.data(); const auto n=m.parsed.size();
  auto map=ReadSingleLayerMapping(p,n);
  bool reshape=map.has_value();
  if (!reshape) map=ReadComposerMapping(p,n);
  if(!map || (map->residual && (!el || m.profile!=7))) return {};
  Prepared out; out.width=m.width; out.height=m.height;
  if(!BuildTables(*map,out.tables)) return {};
  if(reshape && !BuildReshapeLut(out.tables,out.lut.emplace())) return {};
  auto dm=SerializeDisplayMetadata(p,n);
  DvPlacement rect{m.width,m.height,m.width,m.height,{0,0,m.width,m.height}};
  if (!dm || !SetLevel5ActiveArea(dm->bytes,&rect)) return {};
  auto next=scene; // do not commit on validation / packetization failure
  if(next.Update(m.pts_seconds)) SetSceneRefresh(dm->bytes);
  unsigned new_id=id;
  if(!previous.empty() && previous!=dm->bytes) new_id=(id+1)&15;
  auto packets=Packetize(dm->bytes,new_id);
  if(!packets || std::size_t{m.width}*m.height<packets->size()*3072u) return {};
  scene=next; id=new_id; previous=std::move(dm->bytes);
  out.metadata_id=new_id; out.packets=std::move(*packets);
  return out;
}
}
