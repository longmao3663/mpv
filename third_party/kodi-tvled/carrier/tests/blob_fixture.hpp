// Copyright (C) 2026 Team Kodi; GPL-2.0-or-later.
// CBlobBuilder from pinned TestDolbyVisionTunnel.cpp lines 36-130.
#pragma once
#include "tvled/prepared.hpp"
#include <cstring>
#include <functional>
extern "C" {
#include <libavutil/dovi_meta.h>
}
namespace fixture {
using namespace DVTUNNEL;
// Synthetic AVDOVIMetadata blobs laid out like FFmpeg's: root, header, mapping, colour and the
// extension blocks. The defaults are a single-layer stream with an identity mapping.
class CBlobBuilder
{
public:
  CBlobBuilder()
  {
    header.coef_log2_denom = 23;
    header.bl_bit_depth = 10;
    header.el_bit_depth = 10;
    header.vdr_bit_depth = 12;
    header.disable_residual_flag = 1;
    for (AVDOVIReshapingCurve& curve : mapping.curves)
    {
      curve.num_pivots = 2;
      curve.pivots[1] = 1023;
      curve.mapping_idc[0] = AV_DOVI_MAPPING_POLYNOMIAL;
      curve.poly_order[0] = 1;
      curve.poly_coef[0][1] = std::int64_t{1} << header.coef_log2_denom;
    }
    mapping.nlq_method_idc = AV_DOVI_NLQ_LINEAR_DZ;

    // BT.2020 YCbCr to RGB and RGB to LMS, exact in the fixed-point formats
    const int ycc[9] = {9574, 0, 13802, 9574, -1540, -5348, 9574, 17610, 0};
    const int lms[9] = {7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962};
    for (int i = 0; i < 9; ++i)
    {
      color.ycc_to_rgb_matrix[i] = {ycc[i], 8192};
      color.rgb_to_lms_matrix[i] = {lms[i], 16384};
    }
    color.ycc_to_rgb_offset[0] = {0, 1};
    color.ycc_to_rgb_offset[1] = {1, 2};
    color.ycc_to_rgb_offset[2] = {1, 2};
    color.scene_refresh_flag = 1;
    color.signal_eotf = 65535;
    color.signal_bit_depth = 12;
    color.signal_full_range_flag = 1;
    color.source_min_pq = 62;
    color.source_max_pq = 3696;
    color.source_diagonal = 42;
  }

  std::vector<std::uint8_t> Build(const std::function<void(AVDOVIMetadata&)>& edit = {}) const
  {
    std::vector<std::uint8_t> blob(sizeof(AVDOVIMetadata));
    AVDOVIMetadata root{};
    root.header_offset = Append(blob, header);
    root.mapping_offset = Append(blob, mapping);
    root.color_offset = Append(blob, color);
    root.ext_block_size = sizeof(AVDOVIDmData);
    root.num_ext_blocks = static_cast<int>(blocks.size());
    root.ext_block_offset = (blob.size() + 7) & ~std::size_t{7};
    blob.resize(root.ext_block_offset);
    for (const AVDOVIDmData& block : blocks)
      blob.insert(blob.end(), reinterpret_cast<const std::uint8_t*>(&block),
                  reinterpret_cast<const std::uint8_t*>(&block) + sizeof(block));
    if (edit)
      edit(root);
    std::memcpy(blob.data(), &root, sizeof(root));
    return blob;
  }

  DvVerdict Classify(int profile, int compatibilityId) const
  {
    const std::vector<std::uint8_t> blob = Build();
    return ClassifyMetadata(blob.data(), blob.size(), profile, compatibilityId);
  }

  // A Profile 7 FEL mapping: a residual with linear dead-zone quantization.
  void AddResidual()
  {
    header.disable_residual_flag = 0;
    for (AVDOVINLQParams& nlq : mapping.nlq)
    {
      nlq.nlq_offset = 512;
      nlq.linear_deadzone_slope = 2048;
      nlq.vdr_in_max = 1 << 20;
    }
  }

  AVDOVIRpuDataHeader header{};
  AVDOVIDataMapping mapping{};
  AVDOVIColorMetadata color{};
  std::vector<AVDOVIDmData> blocks;

private:
  template<typename T>
  static std::size_t Append(std::vector<std::uint8_t>& blob, const T& value)
  {
    const std::size_t offset = (blob.size() + 7) & ~std::size_t{7};
    blob.resize(offset + sizeof(T));
    std::memcpy(blob.data() + offset, &value, sizeof(T));
    return offset;
  }
};
}
