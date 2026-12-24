/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "rendering/capture/StudioReferenceCarrier.h"

#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>

using namespace KODI::RENDERING::CAPTURE;

static CaptureResult MakeCarrier(unsigned width, unsigned height)
{
  const uint8_t pair[] = {128, 32, 0, 255, 128, 192, 0, 255};
  auto bytes = std::make_unique<uint8_t[]>(size_t(width) * height * 4);
  for (size_t i = 0; i < size_t(width) * height * 4; i += sizeof(pair))
    std::memcpy(bytes.get() + i, pair, sizeof(pair));
  CaptureResult result;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(bytes));
  result.width = width;
  result.height = height;
  result.stride = -static_cast<int>(width * 4);
  result.format = AV_PIX_FMT_RGBA;
  result.colorEncodingVerified = false;
  result.referenceCarrier.decode = {1, 0, 0, 0, 1, 1, 0, -.5f, 1, 0, 1, -.5f};
  result.referenceCarrier.linear = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  result.referenceCarrier.pending = true;
  return result;
}

int main()
{
  auto full = MakeCarrier(3840, 2160);
  assert(!DecodeStudioReferenceCarrier(full));
  assert(full.referenceCarrier.pending);
  const auto start = std::chrono::steady_clock::now();
  assert(DecodeReferenceCarrier(full));
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start);
  std::cout << "Full 3840x2160 carrier reconstructed on consumer: " << ms.count() << " ms\n";
  assert(full.width == 3840 && full.height == 2160 && full.stride == -30720);
  assert(full.format == AV_PIX_FMT_RGBA64LE && full.colorEncodingVerified);
  assert(!full.referenceCarrier.pending);
  const CScopedCapturePixels whole(*full.pixels);
  const auto* rgb = reinterpret_cast<const uint16_t*>(whole.data());
  for (size_t i = 0; i < size_t(full.width) * full.height; ++i)
    assert(rgb[i * 4] == ((i & 1) ? 49151 : 8192) && rgb[i * 4 + 3] == 65535);

  auto cropped = MakeCarrier(8, 4);
  cropped.referenceCarrier.cropX = 1;
  cropped.referenceCarrier.cropY = 1;
  cropped.referenceCarrier.cropWidth = 3;
  cropped.referenceCarrier.cropHeight = 2;
  assert(DecodeReferenceCarrier(cropped));
  assert(cropped.width == 3 && cropped.height == 2 && cropped.stride == -64);
  const CScopedCapturePixels crop(*cropped.pixels);
  const auto* region = reinterpret_cast<const uint16_t*>(crop.data());
  assert(region[0] == 49151 && region[4] == 8192 && region[8] == 49151);
  assert(region[32] == 49151);

  auto invalid = MakeCarrier(8, 4);
  invalid.referenceCarrier.cropX = 7;
  invalid.referenceCarrier.cropWidth = 2;
  invalid.referenceCarrier.cropHeight = 2;
  assert(!DecodeReferenceCarrier(invalid));
  assert(!invalid.colorEncodingVerified);

  auto preview = MakeCarrier(960, 540);
  assert(DecodeStudioReferenceCarrier(preview));
  assert(preview.width == 960 && preview.height == 540);
}
