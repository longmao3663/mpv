// SPDX-License-Identifier: GPL-2.0-or-later
#include "tvled/renderer.hpp"
namespace tvled::carrier {
bool OffscreenRenderer::render(const Prepared& s,
    const DVTUNNEL::DvPicture& bl,const DVTUNNEL::DvPicture* el,bool top,ID3D11Texture2D* target) {
  using namespace DVTUNNEL;
  if (s.width!=bl.width || s.height!=bl.height || !target || !bl.texture || bl.width<2 || bl.height<2 ||
      ((bl.width|bl.height)&1u) || s.packets.empty() || s.packets.size()>MAX_PACKETS ||
      std::uint64_t{bl.width}*bl.height<s.packets.size()*3072u) return false;
  D3D11_TEXTURE2D_DESC td{}; target->GetDesc(&td);
  if(td.Width!=bl.width || td.Height!=bl.height || td.Format!=DXGI_FORMAT_B8G8R8A8_UNORM ||
     td.ArraySize!=1 || td.MipLevels!=1 || td.SampleDesc.Count!=1 || !(td.BindFlags&D3D11_BIND_RENDER_TARGET)) return false;
  Microsoft::WRL::ComPtr<ID3D11Device> dev;
  target->GetDevice(dev.GetAddressOf());
  if(!device || dev.Get()!=device.Get()) return false;
  auto valid=[&](const DvPicture& p) {
    if(!p.texture || p.width<2 || p.height<2 || ((p.width|p.height)&1u)) return false;
    D3D11_TEXTURE2D_DESC d{}; p.texture->GetDesc(&d);
    Microsoft::WRL::ComPtr<ID3D11Device> other;
    p.texture->GetDevice(other.GetAddressOf());
    return other.Get()==dev.Get() && d.Format==DXGI_FORMAT_P010 && d.SampleDesc.Count==1 &&
      d.Width>=p.width && d.Height>=p.height && d.ArraySize>p.slice && d.MipLevels==1 &&
      (d.BindFlags&D3D11_BIND_SHADER_RESOURCE)!=0;
  };
  if(!valid(bl) || (s.tables.residual &&
      (!el || !valid(*el) || el->width!=bl.width/2 || el->height!=bl.height/2))) return false;
  DvCarrierParams p{{0,0,bl.width,bl.height}, &s.packets, {}, top};
  if(s.lut) return !s.tables.residual && gpu.PackReshape(bl,0,0,*s.lut,p,target);
  return gpu.ComposerAvailable() && gpu.PackCompose(bl,s.tables.residual?el:nullptr,s.tables,p,target);
}
}
