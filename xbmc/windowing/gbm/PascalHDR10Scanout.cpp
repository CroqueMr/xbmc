/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *
 *  The reversed GLES blit and framebuffer readback are adapted from
 *  LibreELEC Hades v1.0 (hadesdevls, Kodi patch 9719).
 */

#include "PascalHDR10Scanout.h"

#include "drm/DRMAtomic.h"
#include "utils/EGLImage.h"
#include "utils/log.h"

#include "system_gl.h"
#include <gbm.h>
#include <unistd.h>

using namespace KODI::WINDOWING::GBM;

namespace
{
struct FramebufferBindings
{
  FramebufferBindings()
  {
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  }

  ~FramebufferBindings()
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  }

  GLint read{};
  GLint draw{};
};

// HDMI 4:2:2 transmits two 12-bit samples per pixel clock. Convert the final
// full-range PQ composition once, before the byte-addressable carrier.
GLuint CreatePack422Program(unsigned bits, HDR10Packing packing = HDR10Packing::Y422)
{
#ifdef HAS_GLES
  constexpr auto version = "#version 300 es\nprecision highp float;\nprecision highp int;\n";
#else
  constexpr auto version = "#version 330 core\n";
#endif
  constexpr auto vertex = R"glsl(
    void main() {
      vec2 uv = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
      gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0);
    }
  )glsl";
  // HDMI carries one 12-bit luma and one 12-bit chroma sample per 24-bit
  // pixel. Filter chroma at even sites before packing, never the carrier.
  constexpr auto fragment = R"glsl(
    uniform highp sampler2D pq;
    out vec4 carrier;
#if defined(EXPAND_422) || defined(NATIVE_444)
    vec4 store444(uvec3 code) {
#ifdef AB48
      // An opaque UNORM16 plane drives the HDMI lanes Cr, Y, Cb directly.
      // Replicate the top nibble so both normalized and high-bit reads agree.
      return vec4(vec3((code.bgr << 4u) | (code.bgr >> 8u)) / 65535.0, 1.0);
#else
      return vec4(vec3(code << 4u), 0.0) / 65535.0;
#endif
    }
#endif
    void main() {
      ivec2 p = ivec2(gl_FragCoord.xy);
      // A GBM scanout reads row zero first. Match the EGL window surface.
      p.y = textureSize(pq, 0).y - 1 - p.y;
#ifdef EXPAND_422
      // Repeat the chroma pair while preserving both 12-bit luma codes.
      ivec2 even = ivec2(p.x & ~1, p.y);
      uvec3 a = uvec3(texelFetch(pq, even, 0).rgb * 255.0 + .5);
      uvec3 b = uvec3(texelFetch(pq, even + ivec2(1, 0), 0).rgb * 255.0 + .5);
      uvec3 pixel = (p.x & 1) == 0 ? a : b;
      uvec3 code = (uvec3(a.r, pixel.g, b.r) << 4u) |
                   uvec3(a.b >> 4u, pixel.b & 15u, b.b >> 4u);
      carrier = store444(code);
#elif defined(NATIVE_444)
      vec3 rgb = texelFetch(pq, p, 0).rgb;
      float y = dot(rgb, vec3(.2627, .6780, .0593));
      vec2 c = clamp((rgb.br - y) / vec2(1.8814, 1.4746), -.5, .5);
      vec3 code = vec3(2048.0, 256.0, 2048.0) +
                  vec3(3584.0, 3504.0, 3584.0) * vec3(c.x, clamp(y, 0.0, 1.0), c.y);
      carrier = store444(uvec3(floor(code + .5)));
#else
      bool odd = (p.x & 1) != 0;
      p.x &= ~1;
      vec3 l = texelFetch(pq, ivec2(max(0, p.x - 1), p.y), 0).rgb;
      vec3 a = texelFetch(pq, p, 0).rgb;
      vec3 b = texelFetch(pq, p + ivec2(1, 0), 0).rgb;
      const vec3 k = vec3(.2627, .6780, .0593);
      vec3 rgb = (l + 2.0 * a + b) * .25;
      float y = dot(odd ? b : a, k);
      float c = (odd ? rgb.r - dot(rgb, k) : rgb.b - dot(rgb, k)) / (odd ? 1.4746 : 1.8814);
      // Quantize once at the requested precision and left-align in HDMI's 12-bit slots.
      uint Y = uint(0.5 + (256.0 + 3504.0 * clamp(y, 0.0, 1.0)) / quantum) * uint(quantum);
      uint C = uint(0.5 + (2048.0 + 3584.0 * clamp(c, -.5, .5)) / quantum) * uint(quantum);
      carrier = vec4(vec3(C >> 4u, Y >> 4u, ((C & 15u) << 4u) | (Y & 15u)), 255.0) / 255.0;
#endif
    }
  )glsl";
  const auto program = glCreateProgram();
  const auto attach = [&](GLenum type, const char* text) {
    const auto shader = glCreateShader(type);
    const GLchar* src[]{version,
        packing == HDR10Packing::Expand422AB48 ? "#define AB48\n#define EXPAND_422\n" :
        packing == HDR10Packing::Y444AB48 ? "#define AB48\n#define NATIVE_444\n" :
        packing == HDR10Packing::Expand422 ? "#define EXPAND_422\n" :
        packing == HDR10Packing::Y444 ? "#define NATIVE_444\n" : bits == 10 ? "const float quantum = 4.0;\n"
                                          : "const float quantum = 1.0;\n", text};
    glShaderSource(shader, 3, src, nullptr);
    glCompileShader(shader);
    glAttachShader(program, shader);
    glDeleteShader(shader);
  };
  attach(GL_VERTEX_SHADER, vertex);
  attach(GL_FRAGMENT_SHADER, fragment);
  glLinkProgram(program);
  GLint linked{};
  glGetProgramiv(program, GL_LINK_STATUS, &linked);
  if (linked)
    return program;
  GLchar error[512]{};
  glGetProgramInfoLog(program, sizeof(error), nullptr, error);
  CLog::Log(LOGERROR, "HDR10: HDMI packing shader failed: {}", error);
  glDeleteProgram(program);
  return 0;
}

bool FlipHDR10Frame(GLuint source, GLuint target, int width, int height)
{
  const FramebufferBindings bindings;
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, source);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
  glBlitFramebuffer(0, 0, width, height, 0, height, width, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  const bool copied = glGetError() == GL_NO_ERROR;
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return copied;
}

bool Attach(GLuint& framebuffer, GLuint texture)
{
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}
}

std::unique_ptr<CPascalHDR10Scanout> CPascalHDR10Scanout::Create(
    gbm_device* device, CDRMAtomic& drm, int width, int height, bool selectedPascal)
{
  auto* plane = drm.GetGuiPlane() ? drm.GetGuiPlane() : drm.GetVideoPlane();
  if (!plane || !device || width < 2 || height < 2)
    return {};

  // Preserve XR30 on existing R580 routes. Pascal can expose only XB30;
  // use opaque carriers so the tested and presented framebuffers agree.
  for (const auto format : {DRM_FORMAT_XRGB2101010, DRM_FORMAT_XBGR2101010})
  {
    if ((format == DRM_FORMAT_XBGR2101010 && !selectedPascal) ||
        !plane->SupportsFormat(format))
      continue;

    auto scanout = std::make_unique<CPascalHDR10Scanout>();
    scanout->m_width = width;
    scanout->m_height = height;
    if (scanout->Init(device, drm, *plane, format, selectedPascal))
      return scanout;
  }
  return {};
}

std::unique_ptr<CPascalHDR10Scanout> CPascalHDR10Scanout::CreatePacked422(
    gbm_device* device, CDRMAtomic& drm, int width, int height, unsigned bits,
    HDR10Packing packing)
{
  auto* plane = drm.GetGuiPlane() ? drm.GetGuiPlane() : drm.GetVideoPlane();
  const bool wide = packing != HDR10Packing::Y422;
  const bool ab48 = packing == HDR10Packing::Y444AB48 || packing == HDR10Packing::Expand422AB48;
  const uint32_t scanout = ab48 ? DRM_FORMAT_ABGR16161616 :
                           wide ? DRM_FORMAT_XVYU12_16161616 : DRM_FORMAT_XRGB8888;
  if (!device || !plane || (wide && bits != 12) || !plane->SupportsFormat(scanout) ||
      width < 2 || width % 2 || height < 2 || (bits != 10 && bits != 12))
    return {};

  auto output = std::make_unique<CPascalHDR10Scanout>();
  output->m_width = width;
  output->m_height = height;
  output->m_packedBits = bits;
  output->m_packing = packing;
  output->m_packProgram = CreatePack422Program(bits, packing);
  glGenVertexArrays(1, &output->m_packVao);
  if (!output->m_packProgram || !output->m_packVao ||
      !output->Init(device, drm, *plane,
                    wide ? DRM_FORMAT_ABGR16161616 : DRM_FORMAT_XRGB8888, true))
  {
    CLog::Log(LOGERROR, "HDR10 Native: 12-bit carrier probe failed, GL error {:#x}", glGetError());
    return {};
  }
  return output;
}

bool CPascalHDR10Scanout::Pack422(unsigned int target) const
{
  const FramebufferBindings bindings;
  GLint program{}, texture{}, unit{}, sampler{}, viewport[4], vao{};
  GLboolean mask[4];
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
  glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
  constexpr GLenum caps[]{GL_DITHER, GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_CULL_FACE,
                          GL_STENCIL_TEST
#ifndef HAS_GLES
                          , GL_FRAMEBUFFER_SRGB
#endif
  };
  GLboolean enabled[std::size(caps)];
  for (size_t i = 0; i < std::size(caps); ++i)
  {
    enabled[i] = glIsEnabled(caps[i]);
    glDisable(caps[i]);
  }
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
  glViewport(0, 0, m_width, m_height);
  glBindSampler(0, 0);
  glBindTexture(GL_TEXTURE_2D, m_texture);
  glUseProgram(m_packProgram);
  glBindVertexArray(m_packVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindVertexArray(vao);
  glUseProgram(program);
  glBindTexture(GL_TEXTURE_2D, texture);
  glBindSampler(0, sampler);
  glActiveTexture(unit);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  for (size_t i = 0; i < std::size(caps); ++i)
    if (enabled[i])
      glEnable(caps[i]);
  return glGetError() == GL_NO_ERROR;
}

bool CPascalHDR10Scanout::Probe422() const
{
  const FramebufferBindings bindings;
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  GLint pack{};
  GLboolean mask[4];
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &pack);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glBindFramebuffer(GL_FRAMEBUFFER, m_source);
  // A non-zero low nibble detects dithering and accidental eight-bit quantization.
  constexpr float grey = 1003.f / 3504;
  const int expected = m_packedBits == 10 ? 1260 : 1259;
  const GLfloat pixel[]{grey, grey, grey, 1};
  const GLfloat packed[]{128.f / 255, 78.f / 255, 11.f / 255, 1};
  const bool expand = m_packing == HDR10Packing::Expand422 || m_packing == HDR10Packing::Expand422AB48;
  const bool ab48 = m_packing == HDR10Packing::Y444AB48 || m_packing == HDR10Packing::Expand422AB48;
  glClearBufferfv(GL_COLOR, 0, expand ? packed : pixel);
  bool ok = true;
  for (const auto& buffer : m_buffers)
  {
    ok &= Pack422(buffer.framebuffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, buffer.framebuffer);
    if (m_packing != HDR10Packing::Y422)
    {
      GLushort words[8]{};
      glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_SHORT, words);
      for (int i : {0, 4})
      {
        const auto word = [ab48](int code) { return (code << 4) | (ab48 ? code >> 8 : 0); };
        ok &= words[i] == word(2048) && words[i+1] == word(expected) && words[i+2] == word(2048) &&
              (!ab48 || words[i+3] == 65535);
      }
      continue;
    }
    GLubyte bytes[8]{};
    glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
    if (bytes[0] != 128 || bytes[1] != (expected >> 4) || bytes[2] != (expected & 15))
      CLog::Log(LOGERROR, "HDR10 Native: carrier bytes {} {} {}, expected 128 78 {}",
                bytes[0], bytes[1], bytes[2], expected & 15);
    for (int i : {0, 4})
      ok &= bytes[i] == 128 && bytes[i+1] == (expected >> 4) && bytes[i+2] == (expected & 15);
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, pack);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  if (!ok)
    CLog::Log(LOGERROR, "HDR10 Native: packed {}-bit readback did not match", m_packedBits);
  return ok && glGetError() == GL_NO_ERROR;
}

CPascalHDR10Scanout::~CPascalHDR10Scanout()
{
  if (m_packVao)
    glDeleteVertexArrays(1, &m_packVao);
  if (m_packProgram)
    glDeleteProgram(m_packProgram);
  for (const auto& buffer : m_buffers)
  {
    glDeleteFramebuffers(1, &buffer.framebuffer);
    glDeleteTextures(1, &buffer.texture);
  }
  glDeleteFramebuffers(1, &m_source);
  glDeleteTextures(1, &m_texture);
}

bool CPascalHDR10Scanout::Init(gbm_device* device,
                              CDRMAtomic& drm,
                              CDRMPlane& plane,
                              uint32_t format,
                              bool checkUpload)
{
  const FramebufferBindings bindings;

  // CEGLImage owns the import until the texture has taken its reference.
  CEGLImage image(eglGetCurrentDisplay());
  GLint previousTexture{};
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
  const auto create = [&] {
    glGenTextures(1, &m_texture);
    glBindTexture(GL_TEXTURE_2D, m_texture);
    constexpr GLenum rgba16 = 0x805B; // GL_RGBA16 / GL_EXT_texture_norm16
    const bool xv36 = m_packing == HDR10Packing::Y444 || m_packing == HDR10Packing::Expand422;
    const bool expand = m_packing == HDR10Packing::Expand422 || m_packing == HDR10Packing::Expand422AB48;
    const auto source = expand ? GL_RGBA8 :
                        m_packProgram ? rgba16 : GL_RGB10_A2;
    glTexStorage2D(GL_TEXTURE_2D, 1, source, m_width, m_height);
    if (!Attach(m_source, m_texture))
    {
      CLog::Log(LOGERROR, "HDR10: cannot attach high precision source");
      return false;
    }

    for (auto& buffer : m_buffers)
    {
      // Only XV36 reinterprets the UNORM16 storage as a different DRM format.
      const auto scanout = xv36 ? DRM_FORMAT_XVYU12_16161616 : format;
      auto& modifiers = plane.GetModifiersForFormat(scanout);
      constexpr uint32_t usage = GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING;
      // A compressed modifier can introduce a second plane which the EGL import cannot use.
      const bool linear = xv36 || (m_packProgram && m_packing == HDR10Packing::Y422);
      auto* bo = modifiers.empty() || linear ? nullptr : gbm_bo_create_with_modifiers2(
          device, m_width, m_height, format, modifiers.data(), modifiers.size(), usage);
      if (!bo)
        bo = gbm_bo_create(device, m_width, m_height, format, usage | (linear ? GBM_BO_USE_LINEAR : 0));
      if (bo && !xv36 && format == DRM_FORMAT_ABGR16161616 && gbm_bo_get_plane_count(bo) != 1)
      {
        gbm_bo_destroy(bo);
        bo = gbm_bo_create(device, m_width, m_height, format, usage | GBM_BO_USE_LINEAR);
      }
      if (!bo)
        return false;
      buffer.bo = {bo, gbm_bo_destroy};
      const auto modifier = gbm_bo_get_modifier(bo);
      if ((xv36 && modifier != DRM_FORMAT_MOD_LINEAR) ||
          !plane.SupportsFormatAndModifier(scanout, modifier) || gbm_bo_get_plane_count(bo) != 1)
        return false;
      const int fd = gbm_bo_get_fd(bo);
      if (fd < 0)
        return false;
      CEGLImage::EglAttrs attrs{};
      attrs.width = m_width;
      attrs.height = m_height;
      attrs.format = format;
      attrs.planes[0] = {fd, static_cast<int>(gbm_bo_get_offset(bo, 0)),
                        static_cast<int>(gbm_bo_get_stride(bo)), modifier};
      const bool imported = image.CreateImage(attrs);
      close(fd);
      if (!imported)
        return false;

      glGenTextures(1, &buffer.texture);
      glBindTexture(GL_TEXTURE_2D, buffer.texture);
      image.UploadImage(GL_TEXTURE_2D);
      const bool uploaded = !checkUpload || glGetError() == GL_NO_ERROR;
      image.DestroyImage();
      if (!uploaded || !Attach(buffer.framebuffer, buffer.texture) || !drm.TestFramebuffer(bo, xv36))
      {
        CLog::Log(LOGERROR, "HDR10: framebuffer validation failed, uploaded={} modifier={:#x}", uploaded, modifier);
        return false;
      }
    }
    return m_packProgram ? Probe422() : Probe(format == DRM_FORMAT_XBGR2101010);
  };
  const bool ready = create();
  glBindTexture(GL_TEXTURE_2D, previousTexture);
  return ready;
}

bool CPascalHDR10Scanout::Probe(bool copyForReadback) const
{
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  GLint box[4], packBuffer{};
  GLboolean mask[4];
  glGetIntegerv(GL_SCISSOR_BOX, box);
  glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &packBuffer);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  glBindFramebuffer(GL_FRAMEBUFFER, m_source);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  const GLfloat black[]{0, 0, 0, 1};
  const GLfloat sample[]{65.f / 1023, 513.f / 1023, 937.f / 1023, 1};
  glDisable(GL_SCISSOR_TEST);
  glClearBufferfv(GL_COLOR, 0, black);
  glEnable(GL_SCISSOR_TEST);
  glScissor(0, 0, 1, 1);
  glClearBufferfv(GL_COLOR, 0, sample);
  glDisable(GL_SCISSOR_TEST);

  // Fill both carriers before using the source framebuffer to read them back.
  bool valid = true;
  for (const auto& buffer : m_buffers)
    valid &= FlipHDR10Frame(m_source, buffer.framebuffer, m_width, m_height);

  for (const auto& buffer : m_buffers)
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, buffer.framebuffer);
    if (copyForReadback)
    {
      // NVIDIA exposes RGB readback on opaque XB30. Copy the two samples into
      // RGB10_A2, which supports the packed RGBA read without reducing precision.
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_source);
      glBlitFramebuffer(0, 0, 1, 1, 0, 0, 1, 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      glBlitFramebuffer(0, m_height - 1, 1, m_height, 0, m_height - 1, 1, m_height,
                        GL_COLOR_BUFFER_BIT, GL_NEAREST);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, m_source);
    }
    GLuint top{}, bottom{};
    glReadPixels(0, m_height - 1, 1, 1, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, &top);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, &bottom);
    valid &= glGetError() == GL_NO_ERROR &&
        (top & 0x3fffffff) == (65u | (513u << 10) | (937u << 20)) &&
        (bottom & 0x3fffffff) == 0;
  }
  glBindBuffer(GL_PIXEL_PACK_BUFFER, packBuffer);
  glScissor(box[0], box[1], box[2], box[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  return valid;
}

std::shared_ptr<gbm_bo> CPascalHDR10Scanout::Blit()
{
  auto& buffer = m_buffers[m_next];
  if (m_packProgram ? !Pack422(buffer.framebuffer)
                    : !FlipHDR10Frame(m_source, buffer.framebuffer, m_width, m_height))
    return {};
  glFinish();
  return buffer.bo;
}
