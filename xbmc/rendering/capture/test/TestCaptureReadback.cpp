/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/DVBridgeScreenshot.h"
#include "rendering/capture/CaptureConvert.h"
#include "rendering/capture/CapturePixels.h"
#include "rendering/capture/CaptureTypes.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

extern "C"
{
#include <libavutil/pixfmt.h>
}

#include <gtest/gtest.h>

using namespace KODI::RENDERING::CAPTURE;

namespace
{
uint32_t Pack1010102(uint32_t r, uint32_t g, uint32_t b, uint32_t a)
{
  return (r & 0x3FF) | ((g & 0x3FF) << 10) | ((b & 0x3FF) << 20) | ((a & 0x3) << 30);
}

CaptureResult MakePacked(const std::vector<uint32_t>& pixels,
                         unsigned int width,
                         unsigned int height)
{
  auto buffer = std::make_unique<uint8_t[]>(pixels.size() * 4);
  std::memcpy(buffer.get(), pixels.data(), pixels.size() * 4);

  CaptureResult result;
  result.width = width;
  result.height = height;
  result.stride = static_cast<int>(width * 4);
  result.format = AV_PIX_FMT_X2BGR10LE;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(buffer));
  result.color.primaries = AVCOL_PRI_BT709;
  result.color.transfer = AVCOL_TRC_BT709;
  result.color.range = AVCOL_RANGE_JPEG;
  return result;
}
} // namespace

TEST(TestCaptureReadback, PackedX2BGR10ChannelOrder)
{
  // GL_RGBA/UNSIGNED_INT_2_10_10_10_REV is tagged AV_PIX_FMT_X2BGR10LE, R in the
  // low field. A red then a blue pixel prove swscale reads the channels in that
  // order (a wrong tag would swap R and B on the BGRA8 output).
  const std::vector<uint32_t> src = {Pack1010102(1023, 0, 0, 3), Pack1010102(0, 0, 1023, 3)};
  CaptureResult result = MakePacked(src, 2, 1);

  std::vector<uint8_t> buffer(2 * 4, 0x55);
  ASSERT_TRUE(CaptureCopyBGRA8(result, 2, 1, buffer.data()));

  // pixel 0 is red: BGRA byte order puts near-zero in B/G and near-full in R
  EXPECT_LT(buffer[0], 4); // B
  EXPECT_LT(buffer[1], 4); // G
  EXPECT_GT(buffer[2], 250); // R

  // pixel 1 is blue: full in B, near-zero in G/R
  EXPECT_GT(buffer[4], 250); // B
  EXPECT_LT(buffer[5], 4); // G
  EXPECT_LT(buffer[6], 4); // R
}

TEST(TestCaptureReadback, MasterCarrierUsesTwelveBitSignalUnits)
{
  // Shared neutral chroma at code 2048, with luma at codes 512 and 3072.
  const uint8_t carrier[] = {128, 32, 0, 255, 128, 192, 0, 255};
  const float decode[] = {1, 0, 0, 0, 1, 1, 0, -0.5f, 1, 0, 1, -0.5f};
  const float linear[] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  uint16_t rgb[8]{};

  ASSERT_TRUE(DVBRIDGE::DecodeReferenceScreenshot(carrier, 2, 1, decode, linear, rgb));
  for (unsigned int channel = 0; channel < 3; ++channel)
  {
    EXPECT_EQ(rgb[channel], 8192);
    EXPECT_EQ(rgb[4 + channel], 49151);
  }
  EXPECT_EQ(rgb[3], 65535);
  EXPECT_EQ(rgb[7], 65535);
}


TEST(TestCaptureReadback, GeneratedYCbCrCarrierUsesItsDeclaredMatrices)
{
  // Two actual pairs from a resolved generated DV frame with distinct
  // BT.2020 PQ colors. The serialized candidate declares ordinary limited
  // YCbCr, not IPT, independently of the generated RPU scene statistics.
  const uint8_t carrier[] = {145, 119, 255, 255, 112, 119, 239, 255,
                            96, 129, 23, 255, 144, 129, 71, 255};
  const int nonlinear[] = {9574, 0, 13802, 9574, -1540, -5348, 9574, 17610, 0};
  const int rgbToLms[] = {7222, 8771, 390, 2654, 12430, 1300, 0, 422, 15962};
  const float offset[] = {1.0f / 16, 0.5f, 0.5f};
  const float lmsToBt2020[] = {3.06441879f, -2.16597676f, 0.10155818f,
                              -0.65612108f, 1.78554118f, -0.12943749f,
                              0.01736321f, -0.04725154f, 1.03004253f};
  float decode[12]{}, linear[9]{};
  for (unsigned row = 0; row < 3; ++row)
  {
    for (unsigned col = 0; col < 3; ++col)
    {
      decode[4 * row + col] = nonlinear[3 * row + col] / 8192.0f;
      decode[4 * row + 3] -= decode[4 * row + col] * offset[col];
      for (unsigned k = 0; k < 3; ++k)
        linear[3 * row + col] += lmsToBt2020[3 * row + k] * rgbToLms[3 * k + col] / 16384.0f;
    }
  }
  uint16_t rgb[16]{};
  ASSERT_TRUE(DVBRIDGE::DecodeReferenceScreenshot(carrier, 2, 2, decode, linear, rgb));
  const float expected[][3] = {{0.375f, 0.5f, 0.625f}, {0.625f, 0.5f, 0.25f}};
  for (unsigned pixel = 0; pixel < 4; ++pixel)
  {
    for (unsigned channel = 0; channel < 3; ++channel)
      EXPECT_NEAR(rgb[4 * pixel + channel] / 65535.0f, expected[pixel / 2][channel], 0.003f);
    EXPECT_EQ(rgb[4 * pixel + 3], 65535);
  }
}
