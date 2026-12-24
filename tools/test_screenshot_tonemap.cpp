/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "rendering/capture/CaptureConvert.h"
#include "rendering/capture/CaptureTypes.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>

using namespace KODI::RENDERING::CAPTURE;

static uint16_t PQ(double nits)
{
  const auto p = std::pow(nits / 10000, 2610.0 / 16384);
  return std::lround(65535 * std::pow((3424.0 / 4096 + 2413.0 / 128 * p) /
      (1 + 2392.0 / 128 * p), 2523.0 / 32));
}

static double CanaryHable(double nits)
{
  const auto x = nits / 50;
  return (x * (.15 * x + .1 * .5) + .2 * .02) /
      (x * (.15 * x + .5) + .2 * .3) - .02 / .3;
}

static double SRGBLinear(double code)
{
  return code <= .04045 ? code / 12.92 : std::pow((code + .055) / 1.055, 2.4);
}

int main()
{
  // Exactly the same PQ codes (both neutral and colored) feed the new mapping
  // and the independent CoreELEC Hable reference. Use bottom-up input.
  constexpr double nits[] = {0, .1, 1, 5, 10, 25, 50, 75, 100, 203, 400, 600, 1000, 4000, 10000};
  constexpr unsigned width = std::size(nits);
  constexpr unsigned height = 2;
  auto bytes = std::make_unique<uint8_t[]>(width * height * 8);
  auto* rows = reinterpret_cast<uint16_t*>(bytes.get());
  for (unsigned i = 0; i < width; ++i)
  {
    for (unsigned c = 0; c < 3; ++c)
    {
      rows[4 * (width + i) + c] = PQ(nits[i]);
      rows[4 * i + c] = PQ(nits[i] * (c == 0 ? 1 : c == 1 ? .5 : .25));
    }
    rows[4 * (width + i) + 3] = rows[4 * i + 3] = 65535;
  }

  CaptureResult input{};
  input.width = width;
  input.height = height;
  input.stride = -static_cast<int>(width * 8);
  input.format = AV_PIX_FMT_RGBA64LE;
  input.color = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_RANGE_JPEG};
  input.pixels = std::make_shared<CHeapCapturePixels>(std::move(bytes));

  for (float peak : {400.0f, 1000.0f, 4000.0f})
  {
    input.screenshotPeakNits = peak;
    CaptureResult output;
    assert(CaptureScreenshotToSDR(input, output));
    assert(output.width == width && output.height == height && output.stride == int(width * 8));
    assert(output.format == AV_PIX_FMT_RGBA64LE && output.color.primaries == AVCOL_PRI_BT709 &&
           output.color.transfer == AVCOL_TRC_IEC61966_2_1 && output.color.range == AVCOL_RANGE_JPEG);
    const CScopedCapturePixels view(*output.pixels);
    const auto* rgb = reinterpret_cast<const uint16_t*>(view.data());
    std::cout << "PQ peak " << peak << " nits, neutral SDR (8-bit equivalent):";
    for (unsigned i = 0; i < width; ++i)
    {
      const auto expected = std::clamp(CanaryHable(nits[i]) / CanaryHable(peak), 0.0, 1.0);
      assert(std::abs(SRGBLinear(rgb[4 * i] / 65535.0) - expected) < .001);
      assert(rgb[4 * i] == rgb[4 * i + 1] && rgb[4 * i] == rgb[4 * i + 2]);
      assert(!i || rgb[4 * i] >= rgb[4 * (i - 1)]);
      assert(rgb[4 * i + 3] == 65535);
      std::cout << ' ' << rgb[4 * i] * 255.0 / 65535;
    }
    std::cout << '\n';

    // In-gamut saturated color after the BT.2020 -> BT.709 matrix: compare
    // the linear RGB channel ratios before and after the common Hable gain.
    const auto* color = rgb + 4 * (width + 8); // source 100 / 50 / 25 nits
    const double r = (1.660491 * 100 - .587641 * 50 - .072850 * 25);
    const double g = (-.124550 * 100 + 1.132900 * 50 - .008350 * 25);
    const double b = (-.018151 * 100 - .100579 * 50 + 1.118730 * 25);
    const double red = SRGBLinear(color[0] / 65535.0);
    assert(std::abs(SRGBLinear(color[1] / 65535.0) / red - g / r) < .001);
    assert(std::abs(SRGBLinear(color[2] / 65535.0) / red - b / r) < .001);
  }

  // The actual mapped picture's peak takes precedence over stale mastering
  // metadata. A missing peak can still use the title's content light metadata.
  input.screenshotPeakNits = 0;
  input.hasLightMetadata = true;
  input.lightMetadata.MaxCLL = 400;
  CaptureResult fromMetadata, fromOutput;
  assert(CaptureScreenshotToSDR(input, fromMetadata));
  input.screenshotPeakNits = 400;
  input.lightMetadata.MaxCLL = 4000;
  assert(CaptureScreenshotToSDR(input, fromOutput));
  const CScopedCapturePixels a(*fromMetadata.pixels), b(*fromOutput.pixels);
  assert(!std::memcmp(a.data(), b.data(), width * height * 8));
  // The same PQ midtone through a native packed 10-bit scanout.
  const unsigned code = std::lround(PQ(100) * 1023.0 / 65535);
  auto packed = std::make_unique<uint8_t[]>(8);
  const uint32_t word = code | (code << 10) | (code << 20);
  std::memcpy(packed.get(), &word, 4);
  std::memcpy(packed.get() + 4, &word, 4);
  CaptureResult packedInput;
  packedInput.width = 2;
  packedInput.height = 1;
  packedInput.stride = 8;
  packedInput.format = AV_PIX_FMT_X2BGR10LE;
  packedInput.color = input.color;
  packedInput.screenshotPeakNits = 1000;
  packedInput.pixels = std::make_shared<CHeapCapturePixels>(std::move(packed));
  CaptureResult packedOutput;
  assert(CaptureScreenshotToSDR(packedInput, packedOutput));
  const CScopedCapturePixels packedView(*packedOutput.pixels);
  const auto* packedRGB = reinterpret_cast<const uint16_t*>(packedView.data());
  assert(std::abs(SRGBLinear(packedRGB[0] / 65535.0) -
                  CanaryHable(100) / CanaryHable(1000)) < .005);
  assert(std::abs(int(packedRGB[0]) - int(packedRGB[1])) < 256);
  assert(std::abs(int(packedRGB[0]) - int(packedRGB[2])) < 256);

  input.colorEncodingVerified = false;
  assert(!CaptureScreenshotToSDR(input, fromOutput));
}
