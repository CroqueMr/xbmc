/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "CaptureReadback.h"

#include "utils/log.h"

#include <cstddef>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#if defined(HAS_GL) || defined(HAS_GLES)
#include "system_gl.h"
#endif

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{

#if defined(HAS_GL) || HAS_GLES == 3

void CReadbackTransfer::Reset()
{
  if (m_fence)
    glDeleteSync(static_cast<GLsync>(m_fence));
  if (m_buffer)
    glDeleteBuffers(1, &m_buffer);
  m_fence = nullptr;
  m_buffer = 0;
  m_bytes = 0;
  m_copied = 0;
  m_staging.reset();
}

bool CReadbackTransfer::Start(int x, int y, unsigned width, unsigned height, unsigned type,
                              size_t bytes)
{
  if (Active() || !bytes)
    return false;
  GLint previous = 0;
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
  glGenBuffers(1, &m_buffer);
  if (!m_buffer)
    return false;
  GLint alignment{}, rowLength{}, skipRows{}, skipPixels{};
  glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
  glGetIntegerv(GL_PACK_ROW_LENGTH, &rowLength);
  glGetIntegerv(GL_PACK_SKIP_ROWS, &skipRows);
  glGetIntegerv(GL_PACK_SKIP_PIXELS, &skipPixels);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  glPixelStorei(GL_PACK_SKIP_ROWS, 0);
  glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
  glBufferData(GL_PIXEL_PACK_BUFFER, bytes, nullptr, GL_STREAM_READ);
  if (glGetError() == GL_NO_ERROR)
  {
    glReadPixels(x, y, width, height, GL_RGBA, type, nullptr);
    if (glGetError() == GL_NO_ERROR)
      m_fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
  glPixelStorei(GL_PACK_ALIGNMENT, alignment);
  glPixelStorei(GL_PACK_ROW_LENGTH, rowLength);
  glPixelStorei(GL_PACK_SKIP_ROWS, skipRows);
  glPixelStorei(GL_PACK_SKIP_PIXELS, skipPixels);
  if (glGetError() != GL_NO_ERROR || !m_fence)
  {
    Reset();
    return false;
  }
  m_bytes = bytes;
  return true;
}

CReadbackTransfer::Status CReadbackTransfer::Poll(std::unique_ptr<uint8_t[]>& pixels)
{
  if (!m_fence || m_copied >= m_bytes)
    return Status::FAILED;
  const auto status = glClientWaitSync(static_cast<GLsync>(m_fence), 0, 0);
  if (status == GL_TIMEOUT_EXPIRED)
    return Status::PENDING;
  if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
    return Status::FAILED;
  // Even after the fence signals, faulting in a whole UHD buffer in one
  // presentation can miss a vblank. Publish only after the last slice.
  constexpr size_t slice = 8 * 1024 * 1024;
  const size_t count = std::min(slice, m_bytes - m_copied);
  if (!m_staging)
    m_staging = std::make_unique_for_overwrite<uint8_t[]>(m_bytes);
  GLint previous = 0;
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &previous);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, m_buffer);
  const auto* data = glMapBufferRange(GL_PIXEL_PACK_BUFFER, m_copied, count, GL_MAP_READ_BIT);
  bool valid = false;
  if (data)
  {
    std::memcpy(m_staging.get() + m_copied, data, count);
    valid = glUnmapBuffer(GL_PIXEL_PACK_BUFFER) == GL_TRUE;
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, previous);
  if (glGetError() != GL_NO_ERROR || !valid)
    return Status::FAILED;
  m_copied += count;
  if (m_copied < m_bytes)
    return Status::PENDING;
  pixels = std::move(m_staging);
  return Status::COMPLETE;
}

bool ReadFramebufferRegion(int x,
                           int y,
                           unsigned int width,
                           unsigned int height,
                           int bitDepth,
                           bool flipY,
                           ReadbackBuffer& out)
{
  if (width == 0 || height == 0)
    return false;

  while (glGetError() != GL_NO_ERROR)
    ;

  GLenum glFormat = GL_RGBA;
  GLenum glType = GL_UNSIGNED_BYTE;
  AVPixelFormat avFormat = AV_PIX_FMT_RGBA;
  unsigned int rowBytes = width * 4;

  if (bitDepth <= 8)
  {
#ifdef HAS_GL
    glFormat = GL_BGRA; // desktop GL reads BGRA directly
    avFormat = AV_PIX_FMT_BGRA;
#endif
  }
  else
  {
#ifdef HAS_GL
    // desktop GL normalizes any framebuffer depth to 16-bit per channel on read
    glType = GL_UNSIGNED_SHORT;
    avFormat = AV_PIX_FMT_RGBA64LE;
    rowBytes = width * 8;
#else
    // GLES guarantees only RGBA/UNSIGNED_BYTE; negotiate the deep readback type
    GLint readFormat = GL_RGBA;
    GLint readType = GL_UNSIGNED_BYTE;
    glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_FORMAT, &readFormat);
    glGetIntegerv(GL_IMPLEMENTATION_COLOR_READ_TYPE, &readType);
    if (readFormat == GL_RGBA && readType == GL_UNSIGNED_INT_2_10_10_10_REV)
    {
      glType = GL_UNSIGNED_INT_2_10_10_10_REV;
      avFormat = AV_PIX_FMT_X2BGR10LE; // R in the low field, as GL_RGBA/2_10_10_10_REV
    }
    else if (readFormat == GL_RGBA && readType == GL_UNSIGNED_SHORT)
    {
      glType = GL_UNSIGNED_SHORT;
      avFormat = AV_PIX_FMT_RGBA64LE;
      rowBytes = width * 8;
    }
    else if (readFormat == GL_RGBA && (readType == GL_FLOAT || readType == GL_HALF_FLOAT))
    {
      glType = GL_FLOAT;
      avFormat = AV_PIX_FMT_RGBA64LE;
      rowBytes = width * 8;
    }
    // else: no deep readback offered; fall through to the 8-bit RGBA defaults
#endif
  }

  const size_t bytes = static_cast<size_t>(rowBytes) * height;
  if (out.transfer && glType != GL_FLOAT)
  {
    if (!out.transfer->Start(x, y, width, height, glType, bytes))
      return false;
    out.pixels.reset();
    out.width = width;
    out.height = height;
    out.stride = flipY ? -static_cast<int>(rowBytes) : static_cast<int>(rowBytes);
    out.format = glType == GL_UNSIGNED_BYTE ? AV_PIX_FMT_RGBA : avFormat;
    return true;
  }
  out.pixels.reset(new uint8_t[bytes]);
  const size_t samples = static_cast<size_t>(width) * height * 4;
  std::unique_ptr<float[]> floats;
  if (glType == GL_FLOAT)
    floats = std::make_unique<float[]>(samples);
  glReadPixels(x, y, static_cast<GLsizei>(width), static_cast<GLsizei>(height), glFormat, glType,
               floats ? static_cast<void*>(floats.get()) : out.pixels.get());
  if (glGetError() != GL_NO_ERROR)
  {
    CLog::LogF(LOGWARNING, "capture readback: glReadPixels failed");
    return false;
  }
  if (floats)
  {
    auto* values = reinterpret_cast<uint16_t*>(out.pixels.get());
    for (size_t i = 0; i < samples; ++i)
      values[i] = std::isfinite(floats[i]) ? static_cast<uint16_t>(
          std::lround(std::clamp(floats[i], 0.0f, 1.0f) * 65535.0f)) : 0;
  }

  out.width = width;
  out.height = height;
  out.stride = flipY ? -static_cast<int>(rowBytes) : static_cast<int>(rowBytes);
  out.format = avFormat;
  return true;
}

#elif HAS_GLES == 2

bool ReadFramebufferRegion(int x,
                           int y,
                           unsigned int width,
                           unsigned int height,
                           int /*bitDepth*/,
                           bool flipY,
                           ReadbackBuffer& out)
{
  // GLES2 guarantees no deep readback: always 8-bit RGBA, tonemap by tags
  if (width == 0 || height == 0)
    return false;

  const unsigned int rowBytes = width * 4;
  out.pixels.reset(new uint8_t[static_cast<size_t>(rowBytes) * height]);

  while (glGetError() != GL_NO_ERROR)
    ;
  glReadPixels(x, y, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA,
               GL_UNSIGNED_BYTE, out.pixels.get());
  if (glGetError() != GL_NO_ERROR)
  {
    CLog::LogF(LOGWARNING, "capture readback: glReadPixels failed");
    return false;
  }

  out.width = width;
  out.height = height;
  out.stride = flipY ? -static_cast<int>(rowBytes) : static_cast<int>(rowBytes);
  out.format = AV_PIX_FMT_RGBA;
  return true;
}

#else

bool ReadFramebufferRegion(int, int, unsigned int, unsigned int, int, bool, ReadbackBuffer&)
{
  // no GL context (e.g. Direct3D): callers read through their own API
  return false;
}

#endif

bool ReadScaledFramebufferRegion(int x, int y, unsigned int width, unsigned int height,
                                 unsigned int maxWidth, unsigned int maxHeight,
                                 int bitDepth, bool flipY, ReadbackBuffer& out, bool carrierPairs)
{
  // The carrier fallback interleaves its pairs on the CPU immediately below.
  if (!width || !height || !maxWidth || !maxHeight || (carrierPairs && out.transfer))
    return false;

  const double scale = std::min({1.0, double(maxWidth) / width, double(maxHeight) / height});
  unsigned int w = std::max(1u, static_cast<unsigned int>(width * scale));
  if (carrierPairs)
  {
    if ((x & 1) || (width & 1) || w < 2 || bitDepth != 8)
      return false;
    w &= ~1u;
  }
  const unsigned int h = std::max(1u, static_cast<unsigned int>(height * scale));
  if (w == width && h == height)
    return ReadFramebufferRegion(x, y, w, h, bitDepth, flipY, out);

#if defined(HAS_GL) || HAS_GLES == 3
  while (glGetError() != GL_NO_ERROR)
    ;
  GLint major = 0;
  glGetIntegerv(GL_MAJOR_VERSION, &major);
  if (glGetError() != GL_NO_ERROR || major < 3)
    return false;

  GLint read = 0, draw = 0, texture = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
  if (scissor)
    glDisable(GL_SCISSOR_TEST);

#ifdef HAS_GL
  const GLenum internalFormat = bitDepth > 8 ? GL_RGBA16 : GL_RGBA8;
  const GLenum type = bitDepth > 8 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
#else
  const GLenum internalFormat = bitDepth > 8 ? GL_RGB10_A2 : GL_RGBA8;
  const GLenum type = bitDepth > 8 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE;
#endif
  GLuint target = 0, framebuffer = 0;
  glGenTextures(1, &target);
  glBindTexture(GL_TEXTURE_2D, target);
  glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, w, h, 0, GL_RGBA, type, nullptr);
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
  bool ok = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
            glGetError() == GL_NO_ERROR;
  if (ok)
  {
    const bool splitRows = carrierPairs && width % (2 * w) == 0;
    const unsigned int pairs = w / 2;
    if (splitRows)
    {
      // An even integer reduction puts each pair's center on an even texel.
      // A width-1 span offsets the two nearest samples inside their texels.
      for (int side = 0; side < 2; ++side)
        glBlitFramebuffer(x + 1 + side, y, x + width + side, y + height,
                          side * pairs, 0, (side + 1) * pairs, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }
    else if (carrierPairs)
    {
      for (unsigned int col = 0; col < w; col += 2)
      {
        const int pair = x + int(uint64_t(col + 1) * width / (2 * w)) * 2;
        glBlitFramebuffer(pair, y, pair + 2, y + height, col, 0, col + 2, h,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
      }
    }
    else
      glBlitFramebuffer(x, y, x + width, y + height, 0, 0, w, h,
                        GL_COLOR_BUFFER_BIT, GL_LINEAR);

    ok = glGetError() == GL_NO_ERROR;
    if (ok)
    {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
      ok = ReadFramebufferRegion(0, 0, w, h, bitDepth, flipY, out);
      if (ok && splitRows)
      {
        std::vector<uint8_t> row(size_t(w) * 4);
        for (unsigned int i = 0; i < h; ++i)
        {
          auto* dest = out.pixels.get() + size_t(i) * row.size();
          std::memcpy(row.data(), dest, row.size());
          for (unsigned int pair = 0; pair < pairs; ++pair)
          {
            std::memcpy(dest + 8 * pair, row.data() + 4 * pair, 4);
            std::memcpy(dest + 8 * pair + 4, row.data() + 4 * (pairs + pair), 4);
          }
        }
      }
    }
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindTexture(GL_TEXTURE_2D, texture);
  glDeleteFramebuffers(1, &framebuffer);
  glDeleteTextures(1, &target);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return ok;
#else
  return false;
#endif
}

} // namespace CAPTURE
} // namespace RENDERING
} // namespace KODI
