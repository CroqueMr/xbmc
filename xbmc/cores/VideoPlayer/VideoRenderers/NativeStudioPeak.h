/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "NativePeakLookahead.h"
#include "VideoShaders/NativeCurveDomain.h"
#include "rendering/capture/CaptureReadback.h"
#include "rendering/capture/StudioVideoAnalyzer.h"

#include <libplacebo/cb1_processing.h>
#include <libplacebo/colorspace.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace CB1::ToneCurves
{
using NativePeakHistogram = std::array<uint32_t, PL_CB1_DYNAMIC_WORDS>;

struct NativePeakSignal
{
  Shaders::GLES::NativeCurveDomain domain;
  bool wide;
  float black;
  float span;
  float masteringNits{};
};

// Decode actual sampled RGB into the native curve's display-referred nits.
inline float DecodeNativeStudioPeak(const KODI::RENDERING::CAPTURE::ReadbackBuffer& pixels,
                                    const NativePeakSignal& signal, pl_cb1_scene_peak* scene = nullptr, float adaptationSpeed = 1.0f,
                                    KODI::RENDERING::CAPTURE::AnalyzerImage* analyzer = nullptr,
                                    NativePeakHistogram* histogram = nullptr)
{
  using Shaders::GLES::NativeCurveDomain;
  using namespace KODI::RENDERING::CAPTURE;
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
  if (white <= black)
    return -1.0f;
  std::vector<float> linear(maxCode + 1);
  const bool hlg = signal.domain == NativeCurveDomain::Hlg2020;
  std::vector<unsigned> pq(analyzer && !hlg ? maxCode + 1 : 0);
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
    if (!pq.empty())
      pq[i] = signal.domain == NativeCurveDomain::Pq2020 ?
          static_cast<unsigned>(std::lround(code * 1023.0f)) : EncodeStudioPq(linear[i] * 100.0f);
  }
  const float kr = signal.wide ? 0.2627f : 0.2126f;
  const float kb = signal.wide ? 0.0593f : 0.0722f;
  const float kg = 1.0f - kr - kb;
  if (analyzer)
  {
    analyzer->width = pixels.width;
    analyzer->height = pixels.height;
    analyzer->luminance.resize(pixels.width * pixels.height);
    analyzer->pqRgb.resize(pixels.width * pixels.height);
    const auto primaries = signal.wide ? PL_COLOR_PRIM_BT_2020 : PL_COLOR_PRIM_BT_709;
    const auto matrix = pl_get_rgb2xyz_matrix(pl_raw_primaries_get(primaries));
    for (unsigned row = 0; row < 3; ++row)
      std::copy_n(matrix.m[row], 3, analyzer->rgbToXyz.begin() + row * 3);
  }
  float peak = 0.0f;
  NativePeakHistogram bins{};
  uint64_t pqSum = 0;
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
      const float luma = kr * linear[r] + kg * linear[g] + kb * linear[b];
      peak = std::max(peak, luma);
      if (scene || analyzer || histogram)
      {
        const float nits = signal.domain == NativeCurveDomain::Pq2020 ? luma * 10000.0f :
            signal.domain == NativeCurveDomain::Hlg2020 ? 1000.0f * std::pow(luma, 1.2f) :
            luma * 100.0f;
        if (analyzer)
        {
          const size_t index = size_t(pixels.height - y - 1) * pixels.width + x;
          analyzer->luminance[index] = nits;
          if (hlg)
          {
            const float units = luma > 0.0f ? nits / luma : 0.0f;
            analyzer->pqRgb[index] = PackStudioRgb(EncodeStudioPq(linear[r] * units),
                EncodeStudioPq(linear[g] * units), EncodeStudioPq(linear[b] * units));
          }
          else
            analyzer->pqRgb[index] = PackStudioRgb(pq[r], pq[g], pq[b]);
        }
        if (!scene && !histogram)
          continue;
        const float sample = std::clamp(nits, 0.0f, 10000.0f);
        pqSum += std::lround(pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, sample) * 65535.0f);
        bins[PL_CB1_DYNAMIC_MAX] = std::max(bins[PL_CB1_DYNAMIC_MAX],
            static_cast<uint32_t>(std::lround(sample * 65536.0f)));
        if (nits > .001f)
          ++bins[1 + static_cast<unsigned>(std::clamp(std::floor(8 * std::log2(nits)) +
              80.0f, 0.0f, float(PL_CB1_DYNAMIC_BINS - 2)))];
        else
          ++bins[0];
      }
    }
  }
  bins[PL_CB1_DYNAMIC_SUM] = static_cast<uint32_t>(pqSum);
  bins[PL_CB1_DYNAMIC_CARRY] = static_cast<uint32_t>(pqSum >> 32);
  if (histogram)
    *histogram = bins;
  if (scene)
    return pl_cb1_update_scene_stats(scene, bins.data(), adaptationSpeed);
  if (signal.domain == NativeCurveDomain::Pq2020)
    return peak * 10000.0f;
  if (signal.domain == NativeCurveDomain::Hlg2020)
    return 1000.0f * std::pow(peak, 1.2f);
  return peak * 100.0f;
}

class NativeVideoAnalyzer
{
public:
  ~NativeVideoAnalyzer();
  void Reset();
  void Queue(const KODI::RENDERING::CAPTURE::AnalyzerKey& key,
             KODI::RENDERING::CAPTURE::AnalyzerPoint point,
             const int (&region)[4], const NativePeakSignal& signal, bool passthrough);
  void Presented(const KODI::RENDERING::CAPTURE::AnalyzerKey& key, uint64_t picture,
                 bool accepted);

private:
  void Collect();

  GLuint m_texture{}, m_fbo{}, m_buffer{};
  GLsync m_pending{};
  GLint m_depth{};
  KODI::RENDERING::CAPTURE::AnalyzerKey m_key;
  KODI::RENDERING::CAPTURE::AnalyzerPoint m_point;
  NativePeakSignal m_signal{};
  bool m_identical{}, m_confirmed{};
};
// Only constructed when the diagnostic frame trace is requested.
class NativeDtmGpuTrace
{
public:
  NativeDtmGpuTrace();
  ~NativeDtmGpuTrace();
  bool Begin(uint64_t generation, uint64_t serial);
  void End();

private:
  struct Query
  {
    GLuint id{};
    uint64_t generation{}, serial{};
    bool pending{}, valid{};
  };

  std::array<Query, 4> m_queries{};
  unsigned m_next{};
  PFNGLBEGINQUERYEXTPROC m_begin{};
  PFNGLENDQUERYEXTPROC m_end{};
  PFNGLGETQUERYOBJECTUI64VEXTPROC m_read{};
};

// Sampling and rendering have different cadences. Advance the display curve
// on picture time even when the peak detector still has the previous reading.
class NativeAdaptiveTransition
{
public:
  void Advance(const pl_cb1_hdr_mapping& mapping, double seconds)
  {
    if (pl_cb1_adaptive_advance(&m_curve, mapping, seconds))
      ++m_revision;
  }
  const pl_cb1_adaptive_curve* Curve() const { return m_curve.moving ? &m_curve : nullptr; }
  uint64_t Revision() const { return m_curve.moving ? m_revision : 0; }
  void Reset() { m_curve = {}; }

private:
  pl_cb1_adaptive_curve m_curve{};
  uint64_t m_revision{};
};

class NativeDynamicPeak
{
public:
  ~NativeDynamicPeak();
  void Reset();
  float Begin(uint64_t generation, uint64_t revision, PeakFrame frame,
              float adaptationSpeed, bool lookahead);
  bool HasSample(PeakFrame frame) const;
  bool UsesLookahead() const { return m_lookahead; }
  bool WantsSample() const { return m_sample && !m_fence && !m_unavailable; }
  bool WantsLookaheadSample() const
  {
    return WantsSample() && (m_exactFrame || !m_causalSample);
  }
  bool WantsCausalSample() const
  {
    return m_causalSample && WantsSample() &&
           UseCausalPeakSample(m_lookahead, m_exactFrame, m_current.serial, m_lastExactSerial);
  }
  bool Unavailable() const { return m_unavailable; }
  NativeAdaptiveTransition& Adaptive() { return m_adaptive; }
  float AverageNits() const { return m_presentedScene.average_nits; }
  void Queue(unsigned width, unsigned height, int bits, const NativePeakSignal& signal,
             PeakFrame frame);

private:
  struct Measurement
  {
    PeakFrame frame;
    NativePeakHistogram histogram;
  };

  void Collect(float adaptationSpeed);
  void PresentLookahead(float adaptationSpeed);

  std::deque<Measurement> m_ready;
  PeakFrame m_current{}, m_pending{};
  NativeAdaptiveTransition m_adaptive;
  pl_cb1_scene_peak m_presentedScene{};
  unsigned m_exactSamples{}, m_frames{};
  bool m_lookahead{}, m_pendingFuture{}, m_causalSample{}, m_exactFrame{};
  GLuint m_buffer{};
  GLsync m_fence{};
  unsigned m_width{}, m_height{}, m_cadence{};
  uint64_t m_generation{}, m_revision{}, m_sceneSerial{}, m_measuredSerial{}, m_lastExactSerial{};
  NativePeakSignal m_signal{};
  AVPixelFormat m_format{AV_PIX_FMT_NONE};
  pl_cb1_scene_peak m_scene{};
  bool m_sample{}, m_unavailable{};
};

// Region is in framebuffer coordinates. The optional replay projects the exact
// visible video rect into a bounded private target, with no profile or GUI.
float ReadNativeStudioPeak(const int (&region)[4], const NativePeakSignal& signal,
                           const std::function<bool(const float*)>& replay = {},
                           NativeDynamicPeak* dynamic = nullptr, bool studio = true,
                           PeakFrame frame = {});
} // namespace CB1::ToneCurves
