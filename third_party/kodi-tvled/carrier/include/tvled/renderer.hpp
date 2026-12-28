// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "tvled/prepared.hpp"
#include "DvGpuCarrier.h"
namespace tvled::carrier {
// Single render thread. Backend and all textures must share a D3D11 device.
// Writes a pixel texture only: NO swap chain, NVAPI, window or Present.
// Caller associates same-picture BL/EL/RPU and supplies SRV-capable P010.
// Prepared must come unmodified from Preparer, for this very picture.
class OffscreenRenderer {
  DVTUNNEL::CDvGpuCarrier gpu;
  Microsoft::WRL::ComPtr<ID3D11Device> device;
public:
  bool initialize(ID3D11Device* d, HRESULT& hr, std::string& message) {
    device.Reset();
    if(!gpu.Initialize(d,hr,message)) return false;
    device=d;
    return true;
  }
  bool composer_available() const {return gpu.ComposerAvailable();}
  bool render(const Prepared& s, const DVTUNNEL::DvPicture& bl,
              const DVTUNNEL::DvPicture* matched_el, bool chroma_top_left,
              ID3D11Texture2D* bgra_target);
};
}
