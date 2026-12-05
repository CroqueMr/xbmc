/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "NativeStudioPeak.h"

#include "rendering/MatrixGL.h"

#include <GLES3/gl3.h>

namespace CB1::ToneCurves
{
float ReadNativeStudioPeak(const int (&region)[4], const NativePeakSignal& signal,
                           const std::function<bool(const float*)>& replay)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (region[2] <= 0 || region[3] <= 0)
    return -1.0f;
  GLint read{}, draw{}, bits{}, packBuffer{}, unpackBuffer{}, pack[4]{};
  const GLenum packNames[] = {GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_ROWS,
                              GL_PACK_SKIP_PIXELS};
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_RED_BITS, &bits);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpackBuffer);
  for (unsigned i = 0; i < 4; ++i)
    glGetIntegerv(packNames[i], &pack[i]);
  if (bits < 8 || glGetError() != GL_NO_ERROR)
    return -1.0f;
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
  for (unsigned i = 0; i < 4; ++i)
    glPixelStorei(packNames[i], i == 0 ? 4 : 0);

  ReadbackBuffer pixels;
  bool ok = false;
  if (!replay)
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, draw);
    ok = ReadScaledFramebufferRegion(region[0], region[1], region[2], region[3],
                                     640, 360, bits, false, pixels);
  }
  else
  {
    GLint viewport[4]{}, active{}, texture{}, program{};
    GLboolean writeMask[4]{};
    const GLenum caps[] = {GL_SCISSOR_TEST, GL_BLEND, GL_DEPTH_TEST, GL_CULL_FACE, GL_STENCIL_TEST};
    GLboolean enabled[5]{};
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
    glGetIntegerv(GL_CURRENT_PROGRAM, &program);
    glGetBooleanv(GL_COLOR_WRITEMASK, writeMask);
    for (unsigned i = 0; i < 5; ++i)
    {
      enabled[i] = glIsEnabled(caps[i]);
      glDisable(caps[i]);
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);

    const double scale = std::min({1.0, 640.0 / region[2], 360.0 / region[3]});
    const int width = std::max(1, static_cast<int>(region[2] * scale));
    const int height = std::max(1, static_cast<int>(region[3] * scale));
    GLuint framebuffer{}, target{};
    glGenTextures(1, &target);
    glBindTexture(GL_TEXTURE_2D, target);
    glTexImage2D(GL_TEXTURE_2D, 0, bits > 8 ? GL_RGB10_A2 : GL_RGBA8, width, height,
                 0, GL_RGBA, bits > 8 ? GL_UNSIGNED_INT_2_10_10_10_REV : GL_UNSIGNED_BYTE,
                 nullptr);
    glBindTexture(GL_TEXTURE_2D, texture);
    glGenFramebuffers(1, &framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
    if (framebuffer && target && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
        glGetError() == GL_NO_ERROR)
    {
      // Transform clip coordinates into the exact visible video rect before
      // scaling; nearest/linear native sampling needs no mipmapped filter.
      const float sx = float(viewport[2]) / region[2];
      const float sy = float(viewport[3]) / region[3];
      const float tx = (2.0f * (viewport[0] - region[0]) + viewport[2]) / region[2] - 1.0f;
      const float ty = (2.0f * (viewport[1] - region[1]) + viewport[3]) / region[3] - 1.0f;
      const float* original = glMatrixProject.Get();
      float projection[16];
      std::copy_n(original, 16, projection);
      for (unsigned i = 0; i < 16; i += 4)
      {
        projection[i] = sx * original[i] + tx * original[i + 3];
        projection[i + 1] = sy * original[i + 1] + ty * original[i + 3];
      }
      glViewport(0, 0, width, height);
      const GLfloat clear[4]{};
      glClearBufferfv(GL_COLOR, 0, clear);
      ok = replay(projection) && glGetError() == GL_NO_ERROR &&
           ReadFramebufferRegion(0, 0, width, height, std::min(bits, 10), false, pixels);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glDeleteFramebuffers(1, &framebuffer);
    glDeleteTextures(1, &target);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glColorMask(writeMask[0], writeMask[1], writeMask[2], writeMask[3]);
    for (unsigned i = 0; i < 5; ++i)
      if (enabled[i])
        glEnable(caps[i]);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texture);
    glActiveTexture(active);
    glUseProgram(program);
  }

  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  for (unsigned i = 0; i < 4; ++i)
    glPixelStorei(packNames[i], pack[i]);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, packBuffer);
  glBindBuffer(GL_PIXEL_UNPACK_BUFFER, unpackBuffer);
  const bool clean = glGetError() == GL_NO_ERROR;
  return ok && clean ? DecodeNativeStudioPeak(pixels, signal) : -1.0f;
}
} // namespace CB1::ToneCurves
