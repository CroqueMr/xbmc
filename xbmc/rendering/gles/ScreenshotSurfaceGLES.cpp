/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ScreenshotSurfaceGLES.h"

#include "rendering/capture/CaptureReadback.h"
#include "utils/Screenshot.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "windowing/gbm/DVBridgeCapture.h"
#endif

#include <memory>

#include "system_gl.h"

void CScreenshotSurfaceGLES::Register()
{
  CScreenShot::Register(CScreenshotSurfaceGLES::CreateSurface);
}

std::unique_ptr<IScreenshotSurface> CScreenshotSurfaceGLES::CreateSurface()
{
  return std::make_unique<CScreenshotSurfaceGLES>();
}

bool CScreenshotSurfaceGLES::Read(const ScreenshotContext& ctx)
{
  using namespace KODI::RENDERING::CAPTURE;

  // get current viewport: x, y, width, height
  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);

  bool logicalPQ = false;
  ReadbackBuffer buffer;
#ifdef HAVE_DVBRIDGE
  logicalPQ = KODI::WINDOWING::GBM::HasDVBridgeScreenshot(ctx.winSystem);
  if (logicalPQ)
  {
    if (!(ctx.maxWidth && ctx.maxHeight
              ? KODI::WINDOWING::GBM::ReadScaledDVBridgeScreenshot(ctx.winSystem, buffer,
                                                                  ctx.maxWidth, ctx.maxHeight)
              : KODI::WINDOWING::GBM::ReadDVBridgeScreenshot(ctx.winSystem, buffer, false, ctx.deferred)))
      return false;
  }
#endif

  // window rows are bottom-up: flip to top-down. The shared readback negotiates
  // the deep type and delivers 8-bit when the driver offers nothing deeper.
  const bool read = logicalPQ ||
      (ctx.maxWidth && ctx.maxHeight
           ? ReadScaledFramebufferRegion(viewport[0], viewport[1], viewport[2], viewport[3],
                                         ctx.maxWidth, ctx.maxHeight,
                                         ctx.winSystem.GetOutputBitDepth(), true, buffer)
           : ReadFramebufferRegion(viewport[0], viewport[1], viewport[2], viewport[3],
                                   ctx.winSystem.GetOutputBitDepth(), true, buffer));
  if (!read)
    return false;

  m_width = static_cast<int>(buffer.width);
  m_height = static_cast<int>(buffer.height);
  m_stride = buffer.stride;
  m_format = buffer.format;
  m_colorEncodingVerified = buffer.colorEncodingVerified;
  m_screenshotPeakNits = buffer.screenshotPeakNits;
  m_buffer = reinterpret_cast<unsigned char*>(buffer.pixels.release());
  return m_buffer != nullptr;
}
