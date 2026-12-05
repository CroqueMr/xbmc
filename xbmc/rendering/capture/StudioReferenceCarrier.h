/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CaptureTypes.h"
#include "cores/VideoPlayer/VideoRenderers/DVBridgeScreenshot.h"

namespace KODI::RENDERING::CAPTURE
{
// Operate exclusively on owned CPU pixels and copied matrices. No renderer,
// GL context or metadata object is retained across presentation.
inline bool DecodeStudioReferenceCarrier(CaptureResult& result)
{
  if (!result.referenceCarrier.pending)
    return result.colorEncodingVerified;
  if (!result.pixels || !result.width || !result.height ||
      result.width > StudioCaptureWidth || result.height > StudioCaptureHeight ||
      (result.width & 1) ||
      result.format != AV_PIX_FMT_RGBA || result.stride != -static_cast<int>(result.width * 4))
    return false;

  const auto raw = result.pixels;
  CScopedCapturePixels source(*raw);
  auto rgb = std::make_unique<uint8_t[]>(static_cast<size_t>(result.width) * result.height * 8);
  if (!DVBRIDGE::DecodeReferenceScreenshot(source.data(), result.width, result.height,
          result.referenceCarrier.decode.data(), result.referenceCarrier.linear.data(),
          reinterpret_cast<uint16_t*>(rgb.get())))
    return false;
  result.pixels = std::make_shared<CHeapCapturePixels>(std::move(rgb));
  result.stride = -static_cast<int>(result.width * 8);
  result.format = AV_PIX_FMT_RGBA64LE;
  result.colorEncodingVerified = true;
  result.referenceCarrier = {};
  return true;
}
} // namespace KODI::RENDERING::CAPTURE
