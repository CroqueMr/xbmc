// SPDX-License-Identifier: GPL-2.0-or-later
#include "GuiOutputPicture.h"

#include "system_gl.h"
#include "utils/log.h"
#include "DVBridgeShaders.h"

extern "C"
{
#include <dvbridge_core.h>
#include <dvbridge_gl_pack.h>
#include <dvbridge_render.h>
#include <libplacebo/opengl.h>
#include <EGL/egl.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/mem.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

using namespace KODI::WINDOWING::GBM;

namespace
{
constexpr char VERTEX[] = R"(
void main()
{
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

constexpr char FRAGMENT[] = R"(
uniform sampler2D gui;
uniform vec2 inputRange;
uniform vec2 outputRange;
uniform float white;
uniform bool flip;
uniform float linearScale;
out vec4 color;

float linearize(float value)
{
  return value <= 0.04045 ? value / 12.92 : pow((value + 0.055) / 1.055, 2.4);
}

vec3 pq(vec3 light)
{
  vec3 p = pow(max(light, vec3(0.0)), vec3(2610.0 / 16384.0));
  return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * p) /
             (1.0 + 2392.0 / 128.0 * p), vec3(2523.0 / 32.0));
}

void main()
{
  ivec2 pixel = ivec2(gl_FragCoord.xy);
  if (flip)
    pixel.y = textureSize(gui, 0).y - pixel.y - 1;
  vec3 encoded = clamp((texelFetch(gui, pixel, 0).rgb - inputRange.y) /
                       inputRange.x, 0.0, 1.0);
  vec3 linear = vec3(linearize(encoded.r), linearize(encoded.g), linearize(encoded.b));
  const mat3 toBT2020 = mat3(
    0.627404, 0.069097, 0.016391,
    0.329283, 0.919540, 0.088013,
    0.043313, 0.011362, 0.895596);
  vec3 wide = clamp(toBT2020 * linear, 0.0, 1.0);
  color = vec4(linearScale > 0.0 ? wide * linearScale :
               pq(wide * white) * outputRange.x + outputRange.y, 1.0);
}
)";

unsigned PQCode(double nits)
{
  const double p = std::pow(nits / 10000.0, 2610.0 / 16384);
  return std::lround(4095 * std::pow((3424.0 / 4096 + 2413.0 / 128 * p) /
                                    (1 + 2392.0 / 128 * p), 2523.0 / 32));
}

bool GuiDolbyPackets(int width, int height, unsigned white, std::array<uint32_t, 640>& words,
                     unsigned& count)
{
  size_t size{};
  auto* metadata = av_dovi_metadata_alloc(&size);
  if (!metadata)
    return false;
  av_dovi_get_header(metadata)->disable_residual_flag = 1;
  av_dovi_get_header(metadata)->vdr_bit_depth = 12;
  auto* color = av_dovi_get_color(metadata);
  color->signal_eotf = 65535;
  color->signal_bit_depth = 12;
  color->signal_full_range_flag = 1;
  color->source_max_pq = PQCode(white);
  metadata->num_ext_blocks = 2;
  auto* l1 = av_dovi_get_ext(metadata, 0);
  l1->level = 1;
  l1->l1.min_pq = 0;
  l1->l1.max_pq = PQCode(white);
  l1->l1.avg_pq = PQCode(white * 0.18);
  av_dovi_get_ext(metadata, 1)->level = 5; // Full raster, including every GUI control.
  auto* ctx = dvbridge_create();
  const struct dvbridge_geometry geometry{width, height, 0, 0, width, height, width, height, {}, {}, false, false, false, {}};
  auto* candidate = ctx ? dvbridge_prepare_output(ctx, metadata, size, 0, geometry, false, false) : nullptr;
  unsigned packetCount{};
  const auto* packets = candidate ? dvbridge_packets(candidate, &packetCount) : nullptr;
  const bool valid = packets && packetCount > 0 && packetCount <= words.size() / 128;
  if (valid)
  {
    std::copy_n(packets, packetCount * 128, words.begin());
    count = packetCount;
  }
  if (candidate)
    dvbridge_candidate_destroy(candidate);
  if (ctx)
    dvbridge_destroy(ctx);
  av_free(metadata);
  return valid;
}

GLuint Compile(GLenum type, const std::string& header, const char* body)
{
  const auto shader = glCreateShader(type);
  if (!shader)
    return 0;
  const char* source[]{header.c_str(), body};
  glShaderSource(shader, 2, source, nullptr);
  glCompileShader(shader);
  GLint compiled{};
  glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
  if (compiled)
    return shader;
  char log[1024]{};
  glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
  CLog::Log(LOGERROR, "CB1 GUI output shader: {}", log);
  glDeleteShader(shader);
  return 0;
}
} // namespace

struct CGuiOutputPicture::PlayerLed
{
  pl_opengl gl{};
  dvbridge_renderer* renderer{};
  pl_tex carrier{};

  bool Initialize()
  {
    pl_opengl_params params{};
    params.get_proc_addr = eglGetProcAddress;
    params.egl_display = eglGetCurrentDisplay();
    params.egl_context = eglGetCurrentContext();
    gl = pl_opengl_create(nullptr, &params);
    if (!gl)
      return false;
    renderer = dvbridge_renderer_create(gl->gpu);
    return renderer != nullptr;
  }

  ~PlayerLed()
  {
    if (carrier)
      pl_tex_destroy(gl->gpu, &carrier);
    if (renderer)
      dvbridge_renderer_destroy(renderer);
    if (gl)
      pl_opengl_destroy(&gl);
  }
};

CGuiOutputPicture::CGuiOutputPicture() = default;

CGuiOutputPicture::~CGuiOutputPicture()
{
  Reset();
}

bool CGuiOutputPicture::Prepare(bool gles)
{
  if (m_program)
    return true;
  const std::string header = gles ? "#version 300 es\nprecision highp float;\nprecision highp int;\n" :
                                   "#version 150\n";
  const auto vs = Compile(GL_VERTEX_SHADER, header, VERTEX);
  const auto fs = Compile(GL_FRAGMENT_SHADER, header, FRAGMENT);
  if (vs && fs)
  {
    m_program = glCreateProgram();
    glAttachShader(m_program, vs);
    glAttachShader(m_program, fs);
    glLinkProgram(m_program);
  }
  if (vs)
    glDeleteShader(vs);
  if (fs)
    glDeleteShader(fs);
  if (!m_program)
    return false;
  GLint linked{};
  glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
  if (linked)
  {
    m_inputRange = glGetUniformLocation(m_program, "inputRange");
    m_outputRange = glGetUniformLocation(m_program, "outputRange");
    m_white = glGetUniformLocation(m_program, "white");
    m_flip = glGetUniformLocation(m_program, "flip");
    m_linearScale = glGetUniformLocation(m_program, "linearScale");
    glGenVertexArrays(1, &m_vao);
    glGenTextures(1, &m_input);
    if (m_vao && m_input)
      return true;
  }
  Reset();
  return false;
}

bool CGuiOutputPicture::Render(int width, int height, unsigned whiteNits, bool limited,
                               bool floating, unsigned framebuffer, bool flip, float linearScale)
{
  if (!m_program || width <= 0 || height <= 0 || glGetError() != GL_NO_ERROR)
    return false;
  GLint program{}, vao{}, input{}, sampler{}, active{}, draw{}, read{}, viewport[4]{};
  GLboolean mask[4]{};
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  glActiveTexture(GL_TEXTURE0);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &input);
  glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
  glBindSampler(0, 0);
  glBindTexture(GL_TEXTURE_2D, m_input);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  if (m_width != width || m_height != height || m_floatInput != floating)
  {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // GLES requires matching component types for copies from a floating-point window.
    glTexImage2D(GL_TEXTURE_2D, 0, floating ? GL_RGBA16F : GL_RGBA8, width, height, 0,
                 GL_RGBA, floating ? GL_HALF_FLOAT : GL_UNSIGNED_BYTE, nullptr);
    m_floatInput = floating;
    m_width = width;
    m_height = height;
  }
  glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, width, height);
  constexpr std::array<GLenum, 6> caps{GL_BLEND, GL_SCISSOR_TEST, GL_DEPTH_TEST, GL_STENCIL_TEST,
                                      GL_DITHER, GL_CULL_FACE};
  std::array<GLboolean, caps.size()> enabled{};
  for (size_t i = 0; i < caps.size(); ++i)
  {
    enabled[i] = glIsEnabled(caps[i]);
    glDisable(caps[i]);
  }
  bool okay = glGetError() == GL_NO_ERROR;
  if (okay)
  {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    glViewport(0, 0, width, height);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(m_program);
    glBindVertexArray(m_vao);
    glUniform2f(m_inputRange, limited ? 219.0f / 255.0f : 1.0f, limited ? 16.0f / 255.0f : 0.0f);
    glUniform2f(m_outputRange, limited && !framebuffer ? 876.0f / 1023.0f : 1.0f,
                              limited && !framebuffer ? 64.0f / 1023.0f : 0.0f);
    glUniform1f(m_white, whiteNits / 10000.0f);
    glUniform1i(m_flip, flip);
    glUniform1f(m_linearScale, linearScale);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    okay = glGetError() == GL_NO_ERROR;
  }
  for (size_t i = 0; i < caps.size(); ++i)
    if (enabled[i])
      glEnable(caps[i]);
  glUseProgram(program);
  glBindVertexArray(vao);
  glBindTexture(GL_TEXTURE_2D, input);
  glBindSampler(0, sampler);
  glActiveTexture(active);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  if (!okay)
    m_width = m_height = 0;
  return okay;
}

bool CGuiOutputPicture::PrepareIntermediate(int width, int height, bool float32)
{
  const unsigned format = float32 ? GL_RGBA32F : GL_RGBA16F;
  if (m_pqFB && m_pqWidth == width && m_pqHeight == height && m_pqFormat == format)
    return true;
  GLint draw{}, binding{};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_TEXTURE_BINDING_2D, &binding);
  if (!m_pqTexture)
    glGenTextures(1, &m_pqTexture);
  if (!m_pqFB)
    glGenFramebuffers(1, &m_pqFB);
  glBindTexture(GL_TEXTURE_2D, m_pqTexture);
  glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, GL_RGBA,
               float32 ? GL_FLOAT : GL_HALF_FLOAT, nullptr);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_pqFB);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_pqTexture, 0);
  const bool ready = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
      glGetError() == GL_NO_ERROR;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindTexture(GL_TEXTURE_2D, binding);
  m_pqWidth = ready ? width : 0;
  m_pqHeight = ready ? height : 0;
  m_pqFormat = ready ? format : 0;
  return ready;
}

bool CGuiOutputPicture::RenderTVLed(int width, int height, unsigned whiteNits, bool limited)
{
  if (m_packetWhite != whiteNits || m_pqWidth != width || m_pqHeight != height)
  {
    if (!GuiDolbyPackets(width, height, whiteNits, m_packets, m_packetCount))
      return false;
    m_packetWhite = whiteNits;
  }
  if (!m_packer)
    m_packer = dvbridge_gl_packer_create(DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT);
  return m_packer && PrepareIntermediate(width, height) &&
      Render(width, height, whiteNits, limited, false, m_pqFB, true) &&
      // The OpenGL backbuffer origin is bottom left; metadata starts at display top left.
      dvbridge_gl_pack(m_packer, m_pqTexture, 0, width, height, m_packets.data(), m_packetCount, true);
}

bool CGuiOutputPicture::RenderPlayerLed(int width, int height, unsigned whiteNits, bool limited,
                                       double peakNits, unsigned scanoutBits, unsigned transportBits)
{
  if (peakNits < 50 || peakNits > 10000 || !PrepareIntermediate(width, height, true))
    return false;
  if (!m_playerLed)
  {
    auto output = std::make_unique<PlayerLed>();
    if (!output->Initialize())
      return false;
    m_playerLed = std::move(output);
  }
  // The idle menu starts in BT.709 and stays display-referred. The common
  // player-led packer consumes linear BT.2020 relative to the sink peak.
  dvbridge_policy policy{};
  policy.mode = DVBRIDGE_MODE_PLAYER_LED;
  policy.tv = {peakNits, DVBRIDGE_PANEL_UNSET, DVBRIDGE_GAMUT_BT2020};
  const float scale = static_cast<float>(std::min<double>(whiteNits, peakNits) / peakNits);
  if (!Render(width, height, whiteNits, limited, false, m_pqFB, false, scale))
    return false;

  const auto gpu = m_playerLed->gl->gpu;
  pl_opengl_wrap_params input{};
  input.texture = m_pqTexture;
  input.iformat = GL_RGBA32F;
  input.width = width;
  input.height = height;
  auto source = pl_opengl_wrap(gpu, &input);
  if (!source)
    return false;

  GLint draw{}, read{};
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  bool accepted = false;
  if (scanoutBits > 8)
  {
    pl_opengl_wrap_params scanout{};
    scanout.width = width;
    scanout.height = height;
    auto target = pl_opengl_wrap(gpu, &scanout);
    accepted = target && dvbridge_resolve_player_led_rgb10(m_playerLed->renderer, &policy,
                                                           source, target, false);
    pl_tex_destroy(gpu, &target);
  }
  else
  {
    pl_tex_params params{};
    params.w = width;
    params.h = height;
    params.format = pl_find_named_fmt(gpu, "rgba8");
    params.renderable = true;
    params.blit_src = true;
    if (params.format && pl_tex_recreate(gpu, &m_playerLed->carrier, &params) &&
        dvbridge_pack_player_led_422(m_playerLed->renderer, &policy, source,
                                   m_playerLed->carrier, transportBits, false))
    {
      unsigned fbo{};
      pl_opengl_unwrap(gpu, m_playerLed->carrier, nullptr, nullptr, &fbo);
      if (fbo)
      {
        const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
        const bool dither = glIsEnabled(GL_DITHER);
#if defined(HAS_GL)
        const bool srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
        glDisable(GL_FRAMEBUFFER_SRGB);
#endif
        glDisable(GL_SCISSOR_TEST);
        glDisable(GL_DITHER);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        accepted = glGetError() == GL_NO_ERROR;
        if (scissor)
          glEnable(GL_SCISSOR_TEST);
        if (dither)
          glEnable(GL_DITHER);
#if defined(HAS_GL)
        if (srgb)
          glEnable(GL_FRAMEBUFFER_SRGB);
#endif
      }
    }
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  pl_tex_destroy(gpu, &source);
  return accepted;
}

void CGuiOutputPicture::ReleasePlayerLed()
{
  m_playerLed.reset();
  if (m_pqFormat != GL_RGBA32F)
    return;
  glDeleteFramebuffers(1, &m_pqFB);
  glDeleteTextures(1, &m_pqTexture);
  m_pqFB = m_pqTexture = m_pqFormat = 0;
  m_pqWidth = m_pqHeight = 0;
}

bool CGuiOutputPicture::RestoreSDR(int width, int height)
{
  const bool haveSDR = m_input && m_width == width && m_height == height;
  GLint draw{}, read{};
  GLfloat clear[4]{};
  GLboolean mask[4]{};
  if (!haveSDR)
  {
    glGetFloatv(GL_COLOR_CLEAR_VALUE, clear);
    glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  }
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
  glDisable(GL_SCISSOR_TEST);
  if (haveSDR)
  {
    if (!m_sdrFB)
      glGenFramebuffers(1, &m_sdrFB);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_sdrFB);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_input, 0);
    glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  }
  else
  {
    // When the source was invalidated, a clean black picture can retire the transport.
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glColorMask(mask[0], mask[1], mask[2], mask[3]);
  }
  const bool ready = glGetError() == GL_NO_ERROR;
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  return ready;
}

void CGuiOutputPicture::Reset()
{
  ReleasePlayerLed();
  if (m_packer)
    dvbridge_gl_packer_destroy(m_packer);
  m_packer = nullptr;
  if (m_pqTexture)
    glDeleteTextures(1, &m_pqTexture);
  if (m_pqFB)
    glDeleteFramebuffers(1, &m_pqFB);
  if (m_sdrFB)
    glDeleteFramebuffers(1, &m_sdrFB);
  m_pqTexture = m_pqFB = m_sdrFB = 0;
  m_packetCount = m_packetWhite = 0;
  m_pqWidth = m_pqHeight = 0;
  if (m_input)
    glDeleteTextures(1, &m_input);
  if (m_vao)
    glDeleteVertexArrays(1, &m_vao);
  if (m_program)
    glDeleteProgram(m_program);
  m_input = m_vao = m_program = 0;
  m_width = m_height = 0;
}
