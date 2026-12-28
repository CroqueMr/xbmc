/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CaptureTypes.h"
#include "cores/VideoPlayer/VideoRenderers/DVBridgeScreenshot.h"

#include <future>
#include <limits>

namespace KODI::RENDERING::CAPTURE
{
inline bool DecodeSDRTarget(CaptureResult& result)
{
  const auto& target = *result.referenceCarrier.sdr;
  DVBRIDGE::SDRScreenshotFormat format;
  switch (result.format)
  {
    case AV_PIX_FMT_RGBA: format = DVBRIDGE::SDRScreenshotFormat::RGBA8; break;
    case AV_PIX_FMT_BGRA: format = DVBRIDGE::SDRScreenshotFormat::BGRA8; break;
    case AV_PIX_FMT_RGBA64LE: format = DVBRIDGE::SDRScreenshotFormat::RGBA16; break;
    case AV_PIX_FMT_X2BGR10LE: format = DVBRIDGE::SDRScreenshotFormat::RGB10; break;
    default: return false;
  }
  const int bytes = result.format == AV_PIX_FMT_RGBA64LE ? 8 : 4;
  if (result.stride != -static_cast<int>(result.width * bytes) || result.referenceCarrier.cropWidth)
    return false;
  const auto raw = result.pixels;
  CScopedCapturePixels source(*raw);
  auto rgb = std::make_unique_for_overwrite<uint8_t[]>(size_t(result.width) * result.height * 8);
  if (!DVBRIDGE::DecodeRGBScreenshot(source.data(), result.width, result.height, format,
        target.bits, target.limited, target.gamma, reinterpret_cast<uint16_t*>(rgb.get()),
        target.wide ? target.gamut : nullptr))
    return false;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(rgb));
  result.stride = -static_cast<int>(result.width * 8);
  result.format = AV_PIX_FMT_RGBA64LE;
  result.colorEncodingVerified = true;
  result.referenceCarrier = {};
  return true;
}

// Operate exclusively on owned CPU pixels and copied matrices. No renderer,
// GL context or metadata object is retained across presentation.
inline bool DecodeReferenceCarrier(CaptureResult& result)
{
  if (!result.referenceCarrier.pending)
    return result.colorEncodingVerified;
  if (!result.pixels || !result.width || !result.height ||
      result.width > std::numeric_limits<int>::max() / 8 ||
      result.height > std::numeric_limits<size_t>::max() / (size_t(result.width) * 8))
    return false;
  if (result.referenceCarrier.sdr)
    return DecodeSDRTarget(result);
  if ((result.width & 1) ||
      result.format != AV_PIX_FMT_RGBA || result.stride != -static_cast<int>(result.width * 4))
    return false;

  const auto raw = result.pixels;
  CScopedCapturePixels source(*raw);
  if (!source.data())
    return false;
  const auto& crop = result.referenceCarrier;
  if (crop.cropWidth && (!crop.cropHeight || crop.cropX >= result.width ||
      crop.cropY >= result.height || crop.cropWidth > result.width - crop.cropX ||
      crop.cropHeight > result.height - crop.cropY))
    return false;
  auto rgb = std::make_unique<uint8_t[]>(static_cast<size_t>(result.width) * result.height * 8);
  const auto* carrier = source.data();
  auto* pixels = reinterpret_cast<uint16_t*>(rgb.get());
  const unsigned rows = result.height / 2;
  const size_t split = static_cast<size_t>(result.width) * rows * 4;
  const auto decode = [&](const uint8_t* input, unsigned height, uint16_t* output) {
    return DVBRIDGE::DecodeReferenceScreenshot(input, result.width, height,
        result.referenceCarrier.decode.data(), result.referenceCarrier.linear.data(), output);
  };
  std::future<bool> lower;
  if (rows)
  {
    try
    {
      lower = std::async(std::launch::async, [&] {
        return decode(carrier + split, result.height - rows, pixels + split);
      });
    }
    catch (const std::system_error&)
    {
      // Keep the preview available if the second worker cannot start.
    }
  }
  if (!decode(carrier, lower.valid() ? rows : result.height, pixels))
    return false;
  if (lower.valid() && !lower.get())
    return false;
  result.stride = -static_cast<int>(result.width * 8);
  const size_t offset = (size_t(crop.cropY) * result.width + crop.cropX) * 8;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(rgb), offset);
  if (crop.cropWidth)
  {
    result.width = crop.cropWidth;
    result.height = crop.cropHeight;
  }
  result.format = AV_PIX_FMT_RGBA64LE;
  result.colorEncodingVerified = true;
  result.referenceCarrier = {};
  return true;
}
inline bool DecodeStudioReferenceCarrier(CaptureResult& result)
{
  return result.width <= StudioCaptureWidth && result.height <= StudioCaptureHeight &&
         DecodeReferenceCarrier(result);
}
} // namespace KODI::RENDERING::CAPTURE
