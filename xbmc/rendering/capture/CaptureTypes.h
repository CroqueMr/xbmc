/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/iimage.h"
#include "rendering/capture/CapturePixels.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>

extern "C"
{
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
}

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

inline constexpr unsigned StudioCaptureWidth = 960;
inline constexpr unsigned StudioCaptureHeight = 540;

//! \brief What a capture request wants copied out.
//!
//! Captures are served by taps: points in the render loop where a finished
//! frame is copied out before it is overwritten. There are two, and they see
//! different pixels because they run at different moments:
//! - the video-only tap (CRenderManager::ServiceVideoCaptures) runs right after
//!   the video is presented, before any GUI, OSD or subtitle is drawn;
//! - the composite tap (ServiceCaptureTaps in Application.cpp) runs after
//!   compositing, before the swap.
//! VIDEO is served by the first, COMPOSITE by the second, and BOTH by each in
//! turn in one frame, yielding a video-only and a composite capture told apart
//! by CaptureResult::content.
enum class CaptureContent
{
  COMPOSITE,
  VIDEO,
  BOTH,
};

enum class CaptureCadence
{
  ONESHOT,
  CONTINUOUS,
};

enum class CaptureFormat
{
  BGRA8, //!< 8-bit BGRA, requantized from the output depth during the copy
  NATIVE, //!< the output surface's coding at its native depth
};

struct CaptureSpec
{
  CaptureContent content{CaptureContent::COMPOSITE};
  CaptureCadence cadence{CaptureCadence::ONESHOT};
  //! 0x0 requests the native output size; nonzero requests a scaled capture
  unsigned int width{0};
  unsigned int height{0};
  CaptureFormat format{CaptureFormat::BGRA8};
  //! Studio is strictly background priority; ordinary screenshots win.
  bool studio{false};
  bool studioPeak{false};
  // File captures can reconstruct a native DV carrier on their callback worker.
  bool deferReferenceCarrier{false};

  bool IsCompositeScreenshot() const
  {
    return deferReferenceCarrier && !studio && content == CaptureContent::COMPOSITE &&
           cadence == CaptureCadence::ONESHOT && format == CaptureFormat::NATIVE && !width && !height;
  }
};

struct StudioFrameIdentity
{
  uint64_t generation{}, stream{}, picture{}, selectionRevision{}, profileId{}, profileRevision{};
  bool Valid() const { return generation && stream && picture && selectionRevision; }
  bool operator==(const StudioFrameIdentity&) const = default;
};

// A capture may repaint the same scanout picture without a fresh DTM sample.
struct StudioPresentedDynamicPeak
{
  void Remember(const StudioFrameIdentity& id, const std::array<float, 3>& measurement)
  {
    if (identity != id || measurement[0] != 0 || measurement[1] <= 0)
    {
      identity = id;
      peak = measurement;
    }
  }

  std::array<float, 3> Resolve(const StudioFrameIdentity& id,
                               const std::array<float, 3>& measurement) const
  {
    return id.Valid() && id == identity && measurement[0] == 0 &&
                   peak[0] > 0 && measurement[1] == peak[1]
               ? peak
               : measurement;
  }

private:
  StudioFrameIdentity identity{};
  std::array<float, 3> peak{};
};

// Captures can deliver an owned raw DV carrier to their consumer without
// doing the CPU color conversion on the presentation thread.
struct StudioReferenceCarrier
{
  struct SDRTarget
  {
    unsigned bits;
    bool limited;
    double gamma;
    bool wide;
    float gamut[3][3]{};
  };
  std::optional<SDRTarget> sdr;
  std::array<float, 12> decode{};
  std::array<float, 9> linear{};
  bool pending{false};
  // Optional video-only crop, in memory row order after carrier reconstruction.
  unsigned cropX{}, cropY{}, cropWidth{}, cropHeight{};
};

struct CaptureResult
{
  //! the captured bytes; read on the consumer thread via CScopedCapturePixels
  std::shared_ptr<ICapturePixels> pixels;
  unsigned int width{0};
  unsigned int height{0};
  //! signed ffmpeg linesize; negative when the delivered bytes are bottom-up
  int stride{0};
  //! source coding of the bytes, handed straight to swscale by the consumer
  AVPixelFormat format{AV_PIX_FMT_NONE};
  ImageColorMetadata color;
  bool colorEncodingVerified{true};
  //! which tap produced this result; stamped at delivery so a BOTH consumer
  //! knows whether it holds the video-only or the composite capture
  CaptureContent content{CaptureContent::COMPOSITE};
  //! HDR mastering/light metadata of the captured content, carried verbatim so
  //! an SDR tonemap has the same source peak the thumbnail extractor uses
  bool hasDisplayMetadata{false};
  AVMasteringDisplayMetadata displayMetadata{};
  bool hasLightMetadata{false};
  AVContentLightMetadata lightMetadata{};
  StudioFrameIdentity identity;
  float frameSourcePeakNits{-1.0f}; // Before the native circuit mapping, negative if unavailable.
  float frameInputPeakNits{-1.0f}; // Same picture, post-circuit input, negative if unavailable.
  float frameOutputPeakNits{-1.0f}; // Sampled film luminance after display processing, before overlays.
  std::array<float, 3> dynamicPeak{}; // Applied scene peak, fallback mastering peak and scene mean.
  StudioReferenceCarrier referenceCarrier;
  bool studioSrgb{false};
  // Nominal peak of the captured PQ picture, not necessarily its source master.
  float screenshotPeakNits{0};
};

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
