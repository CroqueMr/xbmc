/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/VideoRenderers/VideoShaders/ConversionMatrix.h"
#include "cores/VideoPlayer/VideoRenderers/NativeSpatialSource.h"
#include "utils/MathUtils.h"

#include <iomanip>
#include <iostream>

#include <gtest/gtest.h>

// clang-format off

namespace
{

constexpr bool DEBUG_PRINT{false};

void DebugPrint(const Matrix3& matrix)
{
  if (!DEBUG_PRINT)
    return;

  std::cout << std::fixed;

  std::cout << "===== Matrix Start =====" << std::endl;

  for (unsigned int i = 0; i < 3; i++)
  {
    std::cout << std::setprecision(10)
              << "{" << matrix[i][0] << ", "
              <<        matrix[i][1] << ", "
              <<        matrix[i][2] << "}," << std::endl;
  }

  std::cout << "===== Matrix End =====" << std::endl;
}

void DebugPrint(const Matrix4& matrix)
{
  if (!DEBUG_PRINT)
    return;

  std::cout << std::fixed;

  std::cout << "===== Matrix Start =====" << std::endl;

  for (unsigned int i = 0; i < 4; i++)
  {
    std::cout << std::setprecision(10)
              << "{" << matrix[i][0] << ", "
              <<        matrix[i][1] << ", "
              <<        matrix[i][2] << ", "
              <<        matrix[i][3] << "}," << std::endl;
  }

  std::cout << "===== Matrix End =====" << std::endl;
}

template<uint8_t Order>
bool CompareMatrices(CMatrix<Order>& matrixA, CMatrix<Order>& matrixB, float threshold)
{
  bool result = true;
  for (unsigned int i = 0; i < Order; i++)
  {
    for (unsigned int j = 0; j < Order; j++)
    {
      result &= MathUtils::FloatEquals(matrixA[i][j], matrixB[i][j], threshold);
    }
  }
  return result;
}

std::array<std::array<float, 4>, 4> bt709_8bit =
{{
  {1.1643834114, 1.1643834114, 1.1643834114, 0.0000000000},
  {0.0000000000, -0.2132485956, 2.1124014854, 0.0000000000},
  {1.7927408218, -0.5329092145, 0.0000000000, 0.0000000000},
  {-0.9729449749, 0.3014826477, -1.1334021091, 1.0000000000}
}};

Matrix4 bt709Mat_8bit(bt709_8bit);

std::array<std::array<float, 4>, 4> bt709_10bit =
{{
  {1.1678080559, 1.1678080559, 1.1678080559, 0.0000000000},
  {0.0000000000, -0.2138758004, 2.1186144352, 0.0000000000},
  {1.7980136871, -0.5344766378, 0.0000000000, 0.0000000000},
  {-0.9729449749, 0.3014826477, -1.1334021091, 1.0000000000},
}};

Matrix4 bt709Mat_10bit(bt709_10bit);

std::array<std::array<float, 4>, 4> bt709_10bit_texture =
{{
  {74.8116378784, 74.8116378784, 74.8116378784, 0.0000000000},
  {0.0000000000, -13.7012224197, 135.7218017578, 0.0000000000},
  {115.1836090088, -34.2394218445, 0.0000000000, 0.0000000000},
  {-0.9729449749, 0.3014826477, -1.1334021091, 1.0000000000},
}};

Matrix4 bt709Mat_10bit_texture(bt709_10bit_texture);

std::array<std::array<float, 3>, 3> bt601_to_bt709 =
{{
  {1.0440435410, -0.0000000230, 0.0000000056},
  {-0.0440433398, 0.9999997616, 0.0117934495},
  {-0.0000000298, -0.0000000075, 0.9882065654},
}};

Matrix3 bt601_to_bt709_Mat(bt601_to_bt709);

std::array<std::array<float, 3>, 3> bt2020_to_bt709 =
{{
  {1.6604905128, -0.1245504916, -0.0181507617},
  {-0.5876411796, 1.1328998804, -0.1005788445},
  {-0.0728498399, -0.0083493963, 1.1187294722},
}};

Matrix3 bt2020_to_bt709_Mat(bt2020_to_bt709);

} // namespace

TEST(TestConvertMatrix, ResolveSourceMatrix)
{
  using KODI::VIDEO::UPSCALER::ResolveSourceMatrix;

  EXPECT_EQ(AVCOL_SPC_BT470BG, ResolveSourceMatrix(AVCOL_SPC_UNSPECIFIED, 768, 576));
  EXPECT_EQ(AVCOL_SPC_BT470BG, ResolveSourceMatrix(AVCOL_SPC_UNSPECIFIED, 1024, 599));
  EXPECT_EQ(AVCOL_SPC_BT709, ResolveSourceMatrix(AVCOL_SPC_UNSPECIFIED, 1025, 576));
  EXPECT_EQ(AVCOL_SPC_BT709, ResolveSourceMatrix(AVCOL_SPC_UNSPECIFIED, 720, 600));
  EXPECT_EQ(AVCOL_SPC_BT709, ResolveSourceMatrix(AVCOL_SPC_UNSPECIFIED, 1280, 720));

  EXPECT_EQ(AVCOL_SPC_BT709, ResolveSourceMatrix(AVCOL_SPC_BT709, 768, 576));
  EXPECT_EQ(AVCOL_SPC_BT470BG, ResolveSourceMatrix(AVCOL_SPC_BT470BG, 1280, 720));
  EXPECT_EQ(AVCOL_SPC_SMPTE170M, ResolveSourceMatrix(AVCOL_SPC_SMPTE170M, 1920, 1080));
  EXPECT_EQ(AVCOL_SPC_BT2020_NCL, ResolveSourceMatrix(AVCOL_SPC_BT2020_NCL, 3840, 2160));
}

TEST(TestConvertMatrix, YUV2RGB)
{
  CConvertMatrix convMat;
  convMat.SetSourceColorSpace(AVCOL_SPC_BT709)
         .SetSourceLimitedRange(true);

  convMat.SetDestinationBlack(0.0f)
         .SetDestinationContrast(1.0f)
         .SetDestinationLimitedRange(false);

  Matrix4 yuvMat;

  convMat.SetSourceBitDepth(8)
         .SetSourceTextureBitDepth(8);
  yuvMat = convMat.GetYuvMat();
  DebugPrint(yuvMat);

  EXPECT_TRUE(CompareMatrices(bt709Mat_8bit, yuvMat, 0.0001f));

  convMat.SetSourceBitDepth(10)
         .SetSourceTextureBitDepth(8);
  yuvMat = convMat.GetYuvMat();
  DebugPrint(yuvMat);

  EXPECT_TRUE(CompareMatrices(bt709Mat_10bit, yuvMat, 0.0001f));

  convMat.SetSourceBitDepth(10)
         .SetSourceTextureBitDepth(10);
  yuvMat = convMat.GetYuvMat();
  DebugPrint(yuvMat);

  EXPECT_TRUE(CompareMatrices(bt709Mat_10bit_texture, yuvMat, 0.0001f));
}

TEST(TestConvertMatrix, CenteredLimitedYuv)
{
  for (auto space : {AVCOL_SPC_BT709, AVCOL_SPC_BT2020_NCL})
  {
    CConvertMatrix conv;
    conv.SetSourceColorSpace(space).SetSourceLimitedRange(true);
    for (int bits : {8, 10, 12})
    {
      const int step = 1 << (bits - 8);
      for (int texture : {bits, 16})
      {
        if (bits == 8 && texture == 16)
          continue;

        conv.SetSourceBitDepth(bits).SetSourceTextureBitDepth(texture);
        float center = 0.0f;
        const auto mat = conv.GetCenteredYuvMat(center);
        const auto affine = conv.GetYuvMat();
        const float unit = static_cast<float>(1 << (texture - bits)) /
                           (texture == 8 ? 255.0f : 65535.0f);
        EXPECT_FLOAT_EQ(center, 128 * step * unit);

        for (int y = 16 * step; y <= 235 * step; ++y)
        {
          const float expected = static_cast<float>(y - 16 * step) / (219 * step);
          const float luma = y * unit;
          const float gray = mat[0][0] * luma + mat[3][0];
          EXPECT_NEAR(gray, expected, 0.000002f);
          for (int c = 0; c < 3; ++c)
          {
            EXPECT_EQ(mat[0][c] * luma + mat[3][c], gray);
            EXPECT_NEAR(affine[0][c] * luma + (affine[1][c] + affine[2][c]) * center +
                            affine[3][c],
                        expected, 0.000002f);
          }
        }

        for (int c = 0; c < 3; ++c)
        {
          const float cb = 80 * step * unit;
          const float cr = 180 * step * unit;
          const float original = cb * affine[1][c] + cr * affine[2][c] + affine[3][c];
          EXPECT_NEAR((cb - center) * mat[1][c] + (cr - center) * mat[2][c] + mat[3][c],
                      original, 0.000002f);
        }
      }
    }
    conv.SetSourceLimitedRange(false);
    float center = 1.0f;
    const auto full = conv.GetCenteredYuvMat(center);
    EXPECT_FLOAT_EQ(center, 0.0f);
    const auto normal = conv.GetYuvMat();
    for (int i = 0; i < 4; ++i)
      for (int j = 0; j < 4; ++j)
        EXPECT_EQ(full[i][j], normal[i][j]);
  }
}

TEST(TestConvertMatrix, LimitedOutputPreservesSignalCodes)
{
  CConvertMatrix conv;
  conv.SetSourceColorSpace(AVCOL_SPC_BT709).SetSourceLimitedRange(true);
  for (const int source : {8, 10, 12})
  {
    SCOPED_TRACE(source);
    conv.SetSourceBitDepth(source).SetSourceTextureBitDepth(source == 8 ? 8 : 16);
    for (const int bits : {8, 10, 12, 8})
    {
      if (bits < source)
        continue;
      SCOPED_TRACE(bits);
      conv.SetDestinationLimitedRange(true, bits);
      float center{};
      const auto mat = conv.GetCenteredYuvMat(center);
      for (int code = 0; code < (1 << source); ++code)
      {
        const float y = source == 8 ? code / 255.0f : (code << (16 - source)) / 65535.0f;
        for (int c = 0; c < 3; ++c)
        {
          const float out = mat[0][c] * y + mat[3][c];
          EXPECT_EQ(std::lround(out * ((1 << bits) - 1)), code << (bits - source));
        }
      }
    }
  }
}

TEST(TestConvertMatrix, ColorSpaceConversion)
{
  CConvertMatrix convMat;
  Matrix3 primMat;

  convMat.SetSourceColorPrimaries(AVCOL_PRI_BT470BG)
         .SetDestinationColorPrimaries(AVCOL_PRI_BT709);
  primMat = convMat.GetPrimMat();
  DebugPrint(primMat);

  EXPECT_TRUE(CompareMatrices(bt601_to_bt709_Mat, primMat, 0.0001f));

  convMat.SetSourceColorPrimaries(AVCOL_PRI_BT2020)
         .SetDestinationColorPrimaries(AVCOL_PRI_BT709);
  primMat = convMat.GetPrimMat();
  DebugPrint(primMat);

  EXPECT_TRUE(CompareMatrices(bt2020_to_bt709_Mat, primMat, 0.0001f));
}

// clang-format on
