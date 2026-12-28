/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

// Owned by the presentation thread. Only the completed CPU copy leaves GL.
class CReadbackTransfer
{
public:
  CReadbackTransfer() = default;
  CReadbackTransfer(const CReadbackTransfer&) = delete;
  CReadbackTransfer& operator=(const CReadbackTransfer&) = delete;
  enum class Status { PENDING, COMPLETE, FAILED };
  bool Start(int x, int y, unsigned width, unsigned height, unsigned type, size_t bytes);
  Status Poll(std::unique_ptr<uint8_t[]>& pixels);
  bool Active() const { return m_fence != nullptr; }
  void Reset();

private:
  unsigned m_buffer{};
  void* m_fence{};
  size_t m_bytes{};
  size_t m_copied{};
  std::unique_ptr<uint8_t[]> m_staging;
};

//! Raw pixels read back from the GPU, tagged with their coding. No swap, flip,
//! expand, or alpha fixup happens here; the consumer's swscale does it in one pass.
struct ReadbackBuffer
{
  std::unique_ptr<uint8_t[]> pixels;
  unsigned int width{0};
  unsigned int height{0};
  //! signed linesize; negative when the rows are bottom-up
  int stride{0};
  AVPixelFormat format{AV_PIX_FMT_NONE};
  bool colorEncodingVerified{true};
  bool studioSrgb{false};
  float screenshotPeakNits{0};
  // For final targets only. When active, Poll supplies the pixels after presentation.
  CReadbackTransfer* transfer{nullptr};
};

//! Read a width x height region of the bound read framebuffer at (x, y) in GL
//! (bottom-left origin) coordinates. The bytes land verbatim in out.pixels;
//! out.format names their coding and out.stride is signed (negative when flipY,
//! i.e. bottom-up window rows). bitDepth selects an 8-bit or deep readback; on
//! GLES the deep type is negotiated and falls back to 8-bit when none is offered.
//! Returns false on GL error, leaving out untouched. The single GPU readback
//! shared by the screenshot surfaces and the capture blit.
bool ReadFramebufferRegion(int x,
                           int y,
                           unsigned int width,
                           unsigned int height,
                           int bitDepth,
                           bool flipY,
                           ReadbackBuffer& out);

//! Read a bounded, aspect-preserving copy of the bound framebuffer. Never
//! fall back to a full-resolution readback when GPU scaling is unavailable.
//! carrierPairs preserves both words of each sampled TV-led pixel pair.
bool ReadScaledFramebufferRegion(int x, int y, unsigned int width, unsigned int height,
                                 unsigned int maxWidth, unsigned int maxHeight,
                                 int bitDepth, bool flipY, ReadbackBuffer& out,
                                 bool carrierPairs = false);

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
