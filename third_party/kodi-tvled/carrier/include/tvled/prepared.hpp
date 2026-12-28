// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "DvMappingTables.h"
#include "DvRpuTransport.h"
#include <optional>
#include <span>
namespace tvled::carrier {
// Source-accurate subset: no scaling, full-frame, no GUI, no CMv4.0 upgrade,
// correct full-resolution canvas. State belongs to a SINGLE playback epoch.
struct FrameMeta { std::span<const std::uint8_t> parsed; unsigned width,height;
                   int profile,compatibility; double pts_seconds; };
struct Prepared {
  unsigned width=0,height=0;
  DVTUNNEL::DvTables tables{};
  std::optional<DVTUNNEL::DvReshapeLut> lut;
  std::vector<DVTUNNEL::DvPacket> packets;
  unsigned metadata_id=0;
};
class Preparer {
  DVTUNNEL::CDvSceneTracker scene;
  std::vector<std::uint8_t> previous;
  unsigned id=0;
public:
  // Reuse the same object across frames; reset() when opening a different file.
  // Input: FFmpeg AVDOVIMetadata side data using the *build's* libavutil ABI.
  // This stricter helper rejects missing required FEL rather than silently drop residual.
  // Pure CPU, call once per accepted input (caller retains any result for retry).
  std::optional<Prepared> prepare(FrameMeta m, bool have_matched_el);
  void reset() { *this=Preparer{}; }
};
}
