/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "VideoShaders/NativeCurveDomain.h"
#include "rendering/capture/CaptureReadback.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace CB1::ToneCurves
{
struct NativePeakSignal
{
  Shaders::GLES::NativeCurveDomain domain;
  bool wide;
  float black;
  float span;
};

// Decode actual sampled RGB into the native curve's display-referred nits.
inline float DecodeNativeStudioPeak(const KODI::RENDERING::CAPTURE::ReadbackBuffer& pixels,
                                    const NativePeakSignal& signal)
{
  using Shaders::GLES::NativeCurveDomain;
  if (!pixels.pixels || !pixels.width || !pixels.height || signal.span <= 0 ||
      signal.domain == NativeCurveDomain::None)
    return -1.0f;

  unsigned maxCode = 0, bytes = 4;
  switch (pixels.format)
  {
    case AV_PIX_FMT_RGBA: maxCode = 255; break;
    case AV_PIX_FMT_X2BGR10LE: maxCode = 1023; break;
    case AV_PIX_FMT_RGBA64LE: maxCode = 65535; bytes = 8; break;
    default: return -1.0f;
  }
  if (pixels.stride < 0 || static_cast<unsigned>(pixels.stride) < pixels.width * bytes)
    return -1.0f;
  const float black = std::round(signal.black * maxCode);
  const float white = std::round((signal.black + signal.span) * maxCode);
  std::vector<float> linear(maxCode + 1);
  for (unsigned i = 0; i <= maxCode; ++i)
  {
    const float code = std::clamp((i - black) / (white - black), 0.0f, 1.0f);
    if (signal.domain == NativeCurveDomain::Pq2020)
    {
      const float p = std::pow(code, 1.0f / 78.84375f);
      linear[i] = std::pow(std::max(p - 0.8359375f, 0.0f) /
                           (18.8515625f - 18.6875f * p), 1.0f / 0.1593017578125f);
    }
    else if (signal.domain == NativeCurveDomain::Hlg2020)
    {
      linear[i] = code <= 0.5f ? code * code / 3.0f :
          (std::exp((code - 0.55991073f) / 0.17883277f) + 0.28466892f) / 12.0f;
    }
    else
      linear[i] = std::pow(code, 2.4f);
  }
  const float kr = signal.wide ? 0.2627f : 0.2126f;
  const float kb = signal.wide ? 0.0593f : 0.0722f;
  const float kg = 1.0f - kr - kb;
  float peak = 0.0f;
  for (unsigned y = 0; y < pixels.height; ++y)
  {
    const auto* row = pixels.pixels.get() + size_t(y) * pixels.stride;
    for (unsigned x = 0; x < pixels.width; ++x)
    {
      unsigned r, g, b;
      const auto* p = row + size_t(x) * bytes;
      if (maxCode == 1023)
      {
        r = (p[0] | p[1] << 8) & 1023;
        g = ((p[1] | p[2] << 8) >> 2) & 1023;
        b = ((p[2] | p[3] << 8) >> 4) & 1023;
      }
      else if (maxCode == 65535)
      {
        r = p[0] | p[1] << 8;
        g = p[2] | p[3] << 8;
        b = p[4] | p[5] << 8;
      }
      else
      {
        r = p[0];
        g = p[1];
        b = p[2];
      }
      peak = std::max(peak, kr * linear[r] + kg * linear[g] + kb * linear[b]);
    }
  }
  if (signal.domain == NativeCurveDomain::Pq2020)
    return peak * 10000.0f;
  if (signal.domain == NativeCurveDomain::Hlg2020)
    return 1000.0f * std::pow(peak, 1.2f);
  return peak * 100.0f;
}

// Region is in framebuffer coordinates. The optional replay projects the exact
// visible video rect into a bounded private target, with no profile or GUI.
float ReadNativeStudioPeak(const int (&region)[4], const NativePeakSignal& signal,
                           const std::function<bool(const float*)>& replay = {});
} // namespace CB1::ToneCurves
