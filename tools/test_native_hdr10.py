"""Run the GBM HDMI carrier shader and check its actual output words."""
import re
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class NativeHDR10(unittest.TestCase):
    def test_auto_and_explicit_formats(self):
        tree = ET.parse(ROOT / "system/settings/settings.xml")
        item = tree.find(".//setting[@id='dvbridge.hdr10nativeformat']")
        self.assertEqual(item.findtext("default"), "0")
        self.assertEqual([(o.text, o.get("label")) for o in item.findall("constraints/options/option")],
                         [("0", "16316"), ("1", "41207"), ("3", "41203"), ("2", "41204")])

    def test_reference_pq_intermediate_precision(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        assignment = re.search(r"params\.min_fbo_precision\s*=[^;]+;", source)
        self.assertIsNotNone(assignment)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "precision"
            program = r"""
#include <cassert>
#include <initializer_list>
enum Transfer { PL_COLOR_TRC_PQ, PL_COLOR_TRC_SRGB };
int main()
{
  for (bool m_exact : {false, true})
    for (bool carrier : {false, true})
      for (auto transfer : {PL_COLOR_TRC_PQ, PL_COLOR_TRC_SRGB})
      {
        struct { struct { Transfer transfer; } color; } image{{transfer}};
        struct { int min_fbo_precision; } params{};
        """ + assignment.group() + r"""
        const bool referencePQ = m_exact && !carrier && transfer == PL_COLOR_TRC_PQ;
        assert(params.min_fbo_precision == (referencePQ ? 32 : 16));
      }
}
"""
            subprocess.run(["c++", "-std=c++17", "-x", "c++", "-", "-o", str(binary)],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)


    def test_packed_codes(self):
        source = (ROOT / "xbmc/windowing/gbm/PascalHDR10Scanout.cpp").read_text()
        bindings = re.search(r"struct FramebufferBindings\n\{.*?^};", source, re.S | re.M)
        self.assertIsNotNone(bindings, "GLES blit must restore the framebuffer bindings")
        packing = [re.search(r"^(?:bool|GLuint) " + re.escape(name) + r"\(.*?^}", source,
                             re.S | re.M).group() for name in
                   ("CreatePack422Program", "CPascalHDR10Scanout::Pack422",
                    "CPascalHDR10Scanout::Probe422")]
        program = r'''
#define HAS_GLES
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <array>
#include <iterator>
constexpr int LOGERROR = 1;
struct CLog { template<class... Args> static void Log(Args...) {} };
#include <cassert>

struct CPascalHDR10Scanout
{
  struct Buffer
  {
    GLuint framebuffer;
  };
  std::array<Buffer, 2> m_buffers;
  GLuint m_source;
  int m_width{2}, m_height{2};
  unsigned m_packedBits{12};
  GLuint m_packProgram{}, m_packVao{}, m_texture{};
  bool Pack422(GLuint target) const;
  bool Probe422() const;
};

METHOD

int main()
{
  const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  assert(eglInitialize(display, nullptr, nullptr));
  assert(eglBindAPI(EGL_OPENGL_ES_API));
  const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                              EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_NONE};
  EGLConfig config;
  EGLint count;
  assert(eglChooseConfig(display, attributes, &config, 1, &count) && count);
  const EGLint contextAttributes[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  const auto context = eglCreateContext(display, config, EGL_NO_CONTEXT, contextAttributes);
  const EGLint pbufferAttributes[] = {EGL_WIDTH, 2, EGL_HEIGHT, 2, EGL_NONE};
  const auto surface = eglCreatePbufferSurface(display, config, pbufferAttributes);
  assert(eglMakeCurrent(display, surface, surface, context));

  GLuint fb[3], textures[3];
  glGenFramebuffers(3, fb);
  glGenTextures(3, textures);
  for (int i = 0; i < 3; ++i)
  {
    glBindTexture(GL_TEXTURE_2D, textures[i]);
    glTexStorage2D(GL_TEXTURE_2D, 1, i ? GL_RGBA8 : 0x805B, 2, 2);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[i], 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  }
  CPascalHDR10Scanout packed{{{{fb[1]}, {fb[2]}}}, fb[0]};
  for (unsigned bits : {12u, 10u})
  {
    glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
    packed.m_packedBits = bits;
    packed.m_packProgram = CreatePack422Program(bits);
    glGenVertexArrays(1, &packed.m_packVao);
    packed.m_texture = textures[0];
    glEnable(GL_DITHER);
    glEnable(GL_SCISSOR_TEST);
    assert(packed.m_packProgram && packed.Probe422());
    assert(glIsEnabled(GL_DITHER) && glIsEnabled(GL_SCISSOR_TEST));
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DITHER);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
    for (int code : {256, 257, 259, 260, 261, 263, 1259, 3759, 3760})
    {
      const float grey = (code - 256) / 3504.0f;
      const GLfloat pixel[]{grey, grey, grey, 1};
      glClearBufferfv(GL_COLOR, 0, pixel);
      assert(packed.Pack422(fb[1]));
      glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[1]);
      GLubyte bytes[8]{};
      glReadPixels(0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
      for (int i : {0, 4})
      {
        assert((bytes[i+1]*16 + (bytes[i+2]&15)) == (bits == 10 ? (code + 2) / 4 * 4 : code));
        assert((bytes[i]*16 + (bytes[i+2]>>4)) == 2048);
      }
    }
    glEnable(GL_SCISSOR_TEST);
    for (int row = 0; row < 2; ++row)
    {
      const GLfloat pixel[]{float(row), 0, float(!row), 1};
      glScissor(0, row, 2, 1);
      glClearBufferfv(GL_COLOR, 0, pixel);
    }
    assert(packed.Pack422(fb[2]));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[2]);
    GLubyte bytes[16]{};
    glReadPixels(0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
    auto chroma = [&](int i) {return int(bytes[i])*16 + (bytes[i+2]>>4);};
    auto luma = [&](int i) {return int(bytes[i+1])*16 + (bytes[i+2]&15);};
    const int red = bits == 10 ? 1176 : 1177;
    assert(luma(0) == red && luma(4) == red && chroma(0) == 1548 && chroma(4) == 3840);
    assert(luma(8) == 464 && luma(12) == 464 && chroma(8) == 3840 && chroma(12) == 1904);
    assert(glGetError() == GL_NO_ERROR);
    glDeleteProgram(packed.m_packProgram);
    glDeleteVertexArrays(1, &packed.m_packVao);
  }
  eglTerminate(display);
}
'''.replace("METHOD", "\n".join((bindings.group(), *packing)))
        with tempfile.TemporaryDirectory() as tmp:
            code = Path(tmp) / "pack.cpp"
            binary = Path(tmp) / "pack"
            code.write_text(program)
            subprocess.run(["c++", "-std=c++17", str(code), "-o", str(binary),
                            "-lEGL", "-lGLESv2"], check=True)
            subprocess.run(["env", "EGL_PLATFORM=surfaceless", "LIBGL_ALWAYS_SOFTWARE=1",
                            str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
