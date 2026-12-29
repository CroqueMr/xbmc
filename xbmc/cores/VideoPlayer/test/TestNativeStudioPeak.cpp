/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/NativeStudioPeak.h"

#include <gtest/gtest.h>

using namespace CB1::ToneCurves;
using Shaders::GLES::NativeCurveDomain;
using KODI::RENDERING::CAPTURE::ReadbackBuffer;

namespace
{
uint32_t RGB10(unsigned r, unsigned g, unsigned b)
{
  return r | (g << 10) | (b << 20) | (3u << 30);
}

float Peak(std::initializer_list<uint32_t> words, const NativePeakSignal& signal)
{
  ReadbackBuffer buffer;
  buffer.width = words.size();
  buffer.height = 1;
  buffer.stride = buffer.width * sizeof(uint32_t);
  buffer.format = AV_PIX_FMT_X2BGR10LE;
  buffer.pixels = std::make_unique<uint8_t[]>(buffer.stride);
  std::memcpy(buffer.pixels.get(), words.begin(), buffer.stride);
  return DecodeNativeStudioPeak(buffer, signal);
}
} // namespace

TEST(TestNativeStudioPeak, SDRLimitedReferenceBlackAndWhite)
{
  const NativePeakSignal signal{NativeCurveDomain::Sdr709, false, 64.0f / 1023, 876.0f / 1023};
  EXPECT_FLOAT_EQ(Peak({RGB10(64, 64, 64)}, signal), 0);
  EXPECT_NEAR(Peak({RGB10(512, 512, 512), RGB10(940, 940, 940)}, signal), 100, 0.001f);
}

TEST(TestNativeStudioPeak, DynamicStatsPreserveWhiteAndIncludeBlackInMean)
{
  ReadbackBuffer buffer;
  buffer.width = 64;
  buffer.height = 1;
  buffer.stride = buffer.width * sizeof(uint32_t);
  buffer.format = AV_PIX_FMT_X2BGR10LE;
  buffer.pixels = std::make_unique<uint8_t[]>(buffer.stride);
  for (unsigned i = 0; i < buffer.width; ++i)
  {
    const unsigned code = i < 32 ? 64 : 940;
    const uint32_t word = RGB10(code, code, code);
    std::memcpy(buffer.pixels.get() + i * sizeof(word), &word, sizeof(word));
  }
  NativePeakHistogram sample{};
  const NativePeakSignal signal{NativeCurveDomain::Sdr709, false, 64.0f / 1023, 876.0f / 1023};
  pl_cb1_scene_peak immediate{}, queued{};
  DecodeNativeStudioPeak(buffer, signal, &immediate, 1.0f, nullptr, &sample);
  pl_cb1_update_scene_stats(&queued, sample.data(), 1.0f);
  EXPECT_NEAR(immediate.mapped_nits, 100.0f, 0.001f);
  EXPECT_NEAR(immediate.average_pq, pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, 100) / 2, 0.00002f);
  EXPECT_FLOAT_EQ(immediate.average_pq, queued.average_pq);
  EXPECT_FLOAT_EQ(immediate.mapped_nits, queued.mapped_nits);
}

TEST(TestNativeStudioPeak, PQDecodesPictureAndNotMaxComponent)
{
  const NativePeakSignal signal{NativeCurveDomain::Pq2020, true, 0, 1};
  EXPECT_NEAR(Peak({RGB10(769, 769, 769)}, signal), 1000, 15);
  EXPECT_NEAR(Peak({RGB10(1023, 0, 0)}, signal), 2627, 0.01f);
  EXPECT_NEAR(Peak({RGB10(0, 0, 1023)}, signal), 593, 0.01f);
}

TEST(TestNativeStudioPeak, HLGReferenceDisplayOOTF)
{
  const NativePeakSignal signal{NativeCurveDomain::Hlg2020, true, 0, 1};
  EXPECT_FLOAT_EQ(Peak({RGB10(0, 0, 0)}, signal), 0);
  EXPECT_NEAR(Peak({RGB10(512, 512, 512)}, signal), 50.7, 1);
  EXPECT_NEAR(Peak({RGB10(1023, 0, 0)}, signal), 1000 * std::pow(0.2627f, 1.2f), 0.01f);
}

TEST(TestNativeStudioPeak, ActualSDRGamutDeterminesLuminance)
{
  EXPECT_NEAR(Peak({RGB10(1023, 0, 0)}, {NativeCurveDomain::Sdr709, false, 0, 1}), 21.26, 0.01f);
  EXPECT_NEAR(Peak({RGB10(1023, 0, 0)}, {NativeCurveDomain::Sdr709, true, 0, 1}), 26.27, 0.01f);
}

TEST(TestNativeStudioPeak, MissingPixelsAreNotBlack)
{
  EXPECT_LT(DecodeNativeStudioPeak({}, {NativeCurveDomain::Pq2020, true, 0, 1}), 0);
}

TEST(TestNativeStudioPeak, AdaptiveAdvancesBetweenSamplesAndFreezesOnRedraw)
{
  NativeAdaptiveTransition transition;
  pl_cb1_hdr_mapping base{};
  base.mode = PL_CB1_BASE_DYNAMIC_ADAPTIVE_HDR;
  base.target_peak = 2000;
  base.dynamic.fallback_peak = 1000;
  base.dynamic.strength = 1;
  transition.Advance(base, 0);
  EXPECT_EQ(transition.Curve(), nullptr);
  base.source_peak = 1000;
  transition.Advance(base, 1.0 / 24);
  ASSERT_NE(transition.Curve(), nullptr);
  const auto first = pl_cb1_adaptive_sample(transition.Curve(), 500);
  const auto revision = transition.Revision();
  transition.Advance(base, 1.0 / 24);
  EXPECT_EQ(transition.Revision(), revision);
  EXPECT_FLOAT_EQ(pl_cb1_adaptive_sample(transition.Curve(), 500), first);
  transition.Advance(base, 2.0 / 24);
  EXPECT_NE(transition.Revision(), revision);
  EXPECT_GT(pl_cb1_adaptive_sample(transition.Curve(), 500), first);
  transition.Reset();
  transition.Advance(base, 10);
  EXPECT_EQ(transition.Revision(), 0u);
  EXPECT_EQ(transition.Curve(), nullptr);
}
