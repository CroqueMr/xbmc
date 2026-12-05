/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <libplacebo/cb1_processing.h>

namespace CB1::ToneCurves
{
inline float ResolveExpansionSource(float metadataPeak)
{
  return std::isfinite(metadataPeak) && metadataPeak > 0 && metadataPeak <= 10000 ?
      metadataPeak : 1000;
}

struct PeakExpansion
{
  float source{}, target{}, start{};

  pl_cb1_hdr_mapping Mapping() const { return {source, target, start, {}, PL_CB1_BASE_HDR}; }
  bool Active() const { return pl_cb1_hdr_mapping_active(Mapping()); }
  float Sample(float nits) const { return pl_cb1_hdr_mapping_sample(Mapping(), nits); }
};

struct HdrPeakCompressor
{
  pl_cb1_compressor controls{};
  float target{};

  pl_cb1_hdr_mapping Mapping() const { return {0, target, 0, controls, PL_CB1_BASE_HDR}; }
  bool Active() const { return pl_cb1_hdr_mapping_active(Mapping()); }
  float Sample(float nits) const { return pl_cb1_hdr_mapping_sample(Mapping(), nits); }
};

struct NativeBaseMapping
{
  PeakExpansion expansion{};
  HdrPeakCompressor compressor{};

  bool Active() const { return expansion.Active() || compressor.Active(); }
  float Target() const { return expansion.Active() ? expansion.target : compressor.target; }
  float Sample(float nits) const
  {
    return expansion.Active() ? expansion.Sample(nits) : compressor.Sample(nits);
  }
};
}
