/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "system_gl.h"

extern "C"
{
#include <libplacebo/renderer.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI::VIDEO::UPSCALER
{
struct UpscalerRepeat
{
  bool Keep(uint64_t image, float fps, float refresh)
  {
    if (image == picture)
      repeated = true;
    else
    {
      if (repeated)
        unrepeated = 0;
      else if (unrepeated < FORGET_AFTER)
        ++unrepeated;
      repeated = false;
      picture = image;
    }
    // Predict frequent re-presentation, then learn from actual buffer reuse if
    // the stream advertises a different cadence. One picture shown once is no
    // change of cadence: after a missed refresh, scaling the next one twice
    // would overload the GPU and miss another.
    return repeated || unrepeated < FORGET_AFTER || (fps > 0 && refresh >= 1.5f * fps);
  }

  static constexpr unsigned int FORGET_AFTER{8};
  uint64_t picture{};
  bool repeated{};
  // Pictures in a row that were presented only once
  unsigned int unrepeated{FORGET_AFTER};
};

class ShaderUpscalerRedraw
{
public:
  ~ShaderUpscalerRedraw()
  {
    if (m_fbo)
      glDeleteFramebuffers(1, &m_fbo);
    if (m_color)
      glDeleteRenderbuffers(1, &m_color);
  }

  template<typename Draw>
  bool Render(uint64_t picture, float fps, float refresh, const pl_rect2df& source,
              const pl_frame& output, GLuint framebuffer, Draw draw, uint64_t gradeRevision = 0)
  {
    if (!m_repeat.Keep(picture, fps, refresh) || m_failed)
      return draw();

    const auto& crop = output.crop;
    const auto& target = output.planes[0].texture->params;
    const GLenum format = StorageFormat(target.format);
    if (!format)
      return draw();
    const Key key{picture, gradeRevision, format, target.w, target.h, output.color.primaries,
                  output.color.transfer, output.repr.levels,
                  {source.x0, source.y0, source.x1, source.y1, crop.x0, crop.y0, crop.x1, crop.y1}};

    const auto rect = Rectangle(crop, target.w, target.h);
    if (rect[0] >= rect[2] || rect[1] >= rect[3])
      return draw();
    if (m_key == key && Blit(framebuffer, rect, format, false))
      return true;

    m_key.reset();
    const bool rendered = draw();
    if (rendered && !m_failed && Blit(framebuffer, rect, format, true))
      m_key = key;
    return rendered;
  }

private:
  struct Key
  {
    uint64_t picture, gradeRevision;
    GLenum format;
    int width, height;
    pl_color_primaries primaries;
    pl_color_transfer transfer;
    pl_color_levels levels;
    std::array<float, 8> rects;

    bool operator==(const Key&) const = default;
  };

  static GLenum StorageFormat(pl_fmt format)
  {
    const auto* bits = format->component_depth;
    if (format->num_components < 3 || bits[0] != bits[1] || bits[0] != bits[2])
      return 0;
    const int alpha = format->num_components == 4 ? bits[3] : 0;
    if (format->type == PL_FMT_UNORM && bits[0] == 8 && (alpha == 0 || alpha == 8))
      return GL_RGBA8;
    if (format->type == PL_FMT_UNORM && bits[0] == 10 && (alpha == 0 || alpha == 2))
      return GL_RGB10_A2;
    if (format->type == PL_FMT_FLOAT && bits[0] == 16 && (alpha == 0 || alpha == 16))
      return GL_RGBA16F;
    return 0;
  }

  static std::array<GLint, 4> Rectangle(const pl_rect2df& crop, int width, int height)
  {
    const auto pixel = [](float edge, int extent) {
      return static_cast<GLint>(std::round(std::clamp(edge, 0.0f, float(extent))));
    };
    // libplacebo clips and rounds the video crop in display coordinates.
    return {pixel(crop.x0, width), height - pixel(crop.y1, height),
            pixel(crop.x1, width), height - pixel(crop.y0, height)};
  }

  bool Blit(GLuint framebuffer, const std::array<GLint, 4>& rect, GLenum format, bool store)
  {
    GLint read, draw, samples;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    glGetIntegerv(GL_SAMPLES, &samples);
    GLint encoding{};
#if defined(HAS_GL)
    const GLenum attachment = framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK_LEFT;
#else
    const GLenum attachment = framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK;
#endif
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, attachment,
                                          GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
    const GLsizei width = rect[2] - rect[0], height = rect[3] - rect[1];
    const bool clean = glGetError() == GL_NO_ERROR;
    const bool compatible = clean && samples == 0 && encoding == GL_LINEAR;
    bool ok = compatible && (!store || Allocate(width, height, format));
    if (ok)
    {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, store ? framebuffer : m_fbo);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, store ? m_fbo : framebuffer);
      const std::array<GLint, 4> local{0, 0, width, height};
      const auto& src = store ? rect : local;
      const auto& dst = store ? local : rect;
      glBlitFramebuffer(src[0], src[1], src[2], src[3], dst[0], dst[1], dst[2], dst[3],
                        GL_COLOR_BUFFER_BIT, GL_NEAREST);
      ok = glGetError() == GL_NO_ERROR;
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    m_failed = compatible && !ok;
    return ok;
  }

  bool Allocate(GLsizei width, GLsizei height, GLenum format)
  {
    if (m_fbo && m_width == width && m_height == height && m_format == format)
      return true;

    if (!m_fbo)
      glGenFramebuffers(1, &m_fbo);
    if (!m_color)
      glGenRenderbuffers(1, &m_color);
    if (!m_fbo || !m_color)
      return false;

    GLint previous;
    glGetIntegerv(GL_RENDERBUFFER_BINDING, &previous);
    glBindRenderbuffer(GL_RENDERBUFFER, m_color);
    glRenderbufferStorage(GL_RENDERBUFFER, format, width, height);
    glBindRenderbuffer(GL_RENDERBUFFER, previous);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_fbo);
    glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, m_color);
    if (glGetError() != GL_NO_ERROR ||
        glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
      return false;

    m_width = width;
    m_height = height;
    m_format = format;
    return true;
  }

  UpscalerRepeat m_repeat;
  std::optional<Key> m_key;
  GLuint m_fbo{}, m_color{};
  GLsizei m_width{}, m_height{};
  GLenum m_format{};
  bool m_failed{};
};
} // namespace KODI::VIDEO::UPSCALER
