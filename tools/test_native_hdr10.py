"""Run the GBM HDMI carrier shader and check its actual output words."""
import re
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class NativeHDR10(unittest.TestCase):
    def test_empty_background_view_keeps_composite_geometry(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/BaseRenderer.cpp").read_text()
        start = source.index("{", source.index("void CBaseRenderer::ManageRenderArea()")) + 1
        end = source.index("if (newRect.Width()", start)
        program = r"""
#include "guilib/WindowedVideoComposite.h"
#include <cassert>
struct Environment
{
  struct Resolution { struct { int left, top, right, bottom; } Overscan; };
  CWindowedVideoComposite video;
  CRect view;
  bool fullscreen{}, calibrating{}, gui{}, plane{};
  Environment& GetGfxContext() { return *this; }
  Environment& GetWindowManager() { return *this; }
  auto& GetWindowedVideoComposite() { return video; }
  Resolution GetResInfo() const { return {{8, 4, 1912, 1076}}; }
  CRect GetViewWindow() const { return view; }
  bool IsFullScreenVideo() const { return fullscreen; }
  bool IsCalibrating() const { return calibrating; }
} env;
struct CServiceBroker
{
  static auto GetGUI() { return &env; }
  static auto GetWinSystem() { return &env; }
};
bool IsGuiLayer() { return env.gui; }
bool VideoBypassesFramebuffer() { return env.plane; }
CRect resolve()
{
""" + source[start:end] + r"""
  return newRect;
}
int main()
{
  const CRect preview(20, 40, 260, 200);
  env.video.BeginFrame(true);
  env.view = preview;
  assert(resolve() == preview);
  env.view = {};
  for (auto flag : {&env.fullscreen, &env.calibrating, &env.gui, &env.plane})
  {
    *flag = true;
    assert(resolve().IsEmpty());
    *flag = false;
  }
  env.video.BeginControl(preview, preview, 1, 255);
  assert(resolve().IsEmpty());
  assert(env.video.Queue(preview));
  env.video.EndControl();
  assert(resolve().IsEmpty());
  env.video.BeginFrame(true);
#ifdef HAVE_DVBRIDGE
  assert(resolve() == CRect(8, 4, 1912, 1076));
#else
  assert(resolve().IsEmpty());
#endif
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "view"
            for flags in ([], ["-DHAVE_DVBRIDGE"]):
                subprocess.run(["g++", "-std=c++20", *flags, "-I", str(ROOT / "xbmc"),
                                "-x", "c++", "-", "-o", str(binary)], input=program,
                               text=True, check=True)
                subprocess.run([binary], check=True)

    def test_reference_peak_matches_display_target(self):
        source = (ROOT / "xbmc/dialogs/DVPlaybackModes.cpp").read_text()
        start = source.index("    unsigned peak{};", source.index("bool SaveDisplayTarget("))
        end = source.index("    auto target = stored;", start)
        program = r"""
#include "utils/DVBridgeLldv.h"
#include <cassert>
#include <charconv>
#include <string>
struct CVariant { template<class T> CVariant(T) {} };
struct CGUIDialogOK { static void ShowAndGetInput(CVariant, CVariant) {} };
struct Strings { std::string Get(int) const { return {}; } } strings;
bool accepts(const std::string& input)
{
  do
  {
""" + source[start:end] + r"""
    return true;
  } while (false);
  return false;
}
int main()
{
  for (int nits = 0; nits <= 10001; ++nits)
  {
    DVBRIDGE::DisplayTarget target{double(nits), 0.01, 2};
    assert(accepts(std::to_string(nits)) == target.Valid());
  }
  for (const auto* invalid : {"", "-100", "800x", "429496729600"})
    assert(!accepts(invalid));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "peak"
            subprocess.run(["g++", "-std=c++20", "-I", str(ROOT / "xbmc"), "-x", "c++",
                            "-", "-o", str(binary)], input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_native_curve_and_linked_shader_keys(self):
        renderer = ROOT / "xbmc/cores/VideoPlayer/VideoRenderers"
        header = (renderer / "LinuxRendererGLES.h").read_text()
        source = (renderer / "LinuxRendererGLES.cpp").read_text()
        keys = header[header.index("  using NativeCurveKey"):header.index("  uint64_t m_scaledCurveRevision")]
        reset = source[source.index("  m_nativeCurveKey = m_acceptedNativeCurveKey ="):
                       source.index("  m_scaledCurveRevision = m_scaledRedrawRevision =")]
        prepare = source[source.index("  const NativeCurveKey key{circuit,"):]
        select = source[source.index("bool CLinuxRendererGLES::SelectNativeCurveShader"):]
        program = r"""
#include <cassert>
#include <cstdint>
#include <tuple>
namespace CB1::ToneCurves { enum class CurveCircuit { HDR }; }
int main()
{
  using CB1::ToneCurves::CurveCircuit;
  const auto circuit = CurveCircuit::HDR;
  struct Profile { uint64_t profile_id, profile_revision, revision; } profile{1,2,3};
  auto* resolved = &profile;
  struct Peak {
    uint64_t revision;
    Peak& Adaptive() { return *this; }
    uint64_t Revision() const { return revision; }
  } peak{4};
  auto* m_nativeDynamicPeak = &peak;
  uint64_t peakKey = 5;
  struct Draw {
    CurveCircuit circuit;
    uint64_t curveId, profileRevision, configRevision, resourceRevision;
  } draw{circuit,1,2,3,6};
""" + keys + """
  auto curve = [&] {
""" + prepare[:prepare.index(";") + 1] + """
    return key;
  };
  auto shader = [&] {
""" + select[select.index("  const Native"):select.index("  const unsigned program")] + """
    return key;
  };
  m_nativeCurveKey = curve();
  m_linkedNativeCurveKey = shader();
  ++peak.revision;
  assert(curve() != m_nativeCurveKey && shader() == m_linkedNativeCurveKey);
  m_nativeCurveKey = curve();
  ++draw.resourceRevision;
  assert(curve() == m_nativeCurveKey && shader() != m_linkedNativeCurveKey);
  m_linkedNativeCurveKey = shader();
""" + reset + """
  assert(curve() != m_nativeCurveKey && shader() != m_linkedNativeCurveKey);
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "native-keys"
            subprocess.run(["g++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_gui_composite_shader_pairs(self):
        shaders = ROOT / "system/shaders"
        with tempfile.TemporaryDirectory() as tmp:
            for path, version in (("GL/1.5/gl", ""), ("GLES/2.0/gles", "100"),
                                  ("GLES/2.0/gles", "300 es")):
                for limited in (False, True):
                    with self.subTest(path=path, version=version, limited=limited):
                        pair = []
                        for stage in ("vert", "frag"):
                            code = (shaders / f"{path}_gui_composite.{stage}").read_text()
                            if version:
                                code = f"#version {version}\n" + code
                            dst = Path(tmp) / f"gui.{stage}"
                            dst.write_text(code)
                            pair.append(dst)
                        defines = ["-DKODI_LIMITED_RANGE=1"] if limited else []
                        subprocess.run(["glslangValidator", "-l", *defines, *pair], check=True)

    def test_native_overlay_premultiplication(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        start = source.index("m_nativeOverlay.input_pq = inputPQ;")
        flags = source[start:source.index("std::copy(", start)]
        program = r'''
#include <cassert>
int main()
{
  struct {
    bool input_pq, optimized;
#if DVBRIDGE_NATIVE_OVERLAY_API >= 2
    bool sdr_premultiplied;
#endif
  } m_nativeOverlay{};
  for (int i = 0; i < 8; ++i) {
    const bool m_playerLed = i & 1, inputPQ = i & 2, optimized = i & 4;
    @FLAGS@
    assert(m_nativeOverlay.input_pq == inputPQ);
    assert(m_nativeOverlay.optimized == optimized);
#if DVBRIDGE_NATIVE_OVERLAY_API >= 2
    assert(m_nativeOverlay.sdr_premultiplied == ((i & 3) == 1));
#endif
  }
}
'''.replace("@FLAGS@", flags)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "native-overlay"
            for api in (1, 2):
                subprocess.run(["g++", "-std=c++20", f"-DDVBRIDGE_NATIVE_OVERLAY_API={api}",
                                "-x", "c++", "-", "-o", binary], input=program, text=True, check=True)
                subprocess.run([binary], check=True)

    def test_pq_palette_and_menu_clip(self):
        util = ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/OverlayRendererUtil.cpp"
        upload = re.search(r"^bool UploadPQPalette\(.*?^}", util.read_text(), re.S | re.M)
        self.assertIsNotNone(upload)
        program = r'''
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <memory>
#include <vector>

// Use a solid draw to check the scissor independently of the compositing shader.
#define glDrawElements(...) glClear(GL_COLOR_BUFFER_BIT)
#include "windowing/gbm/MenuSubtitle.h"
#undef glDrawElements

constexpr int PIXEL_ASHIFT = 24, PIXEL_RSHIFT = 16, PIXEL_GSHIFT = 8, PIXEL_BSHIFT = 0;
struct CDVDOverlayImage
{
  int width{16}, height{16}, linesize{17};
  uint8_t pixels[16 * 17]{};
};
@UPLOAD@

int main()
{
  EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  assert(eglInitialize(display, nullptr, nullptr));
  EGLConfig config;
  EGLint count;
  const EGLint attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE,
                         EGL_PBUFFER_BIT, EGL_NONE};
  assert(eglChooseConfig(display, attr, &config, 1, &count) && count);
  const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
  EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
  assert(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context));

  CDVDOverlayImage image;
  GLuint texture, fb;
  glGenTextures(1, &texture);
  glBindTexture(GL_TEXTURE_2D, texture);
  assert(!UploadPQPalette(image, {0, 0xffffffffu}));
  std::vector<uint32_t> palette;
  for (unsigned a = 0; a < 256; ++a)
  {
    palette.push_back((a << 24) | 0x949494);
    image.pixels[a / 16 * image.linesize + a % 16] = a;
  }
  assert(UploadPQPalette(image, palette));
  glGenFramebuffers(1, &fb);
  glBindFramebuffer(GL_FRAMEBUFFER, fb);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  float rgba[256][4]{};
  glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, rgba);
  for (int a = 0; a < 256; ++a)
  {
    assert(std::abs(rgba[a][3] - a / 255.f) < 0.00025f);
    for (int c = 0; c < 3; ++c)
    {
      assert(std::abs(rgba[a][c] - rgba[a][3] * (148.f / 255)) < 0.00025f);
      if (a)
        assert(rgba[a][c] > rgba[a - 1][c]);
    }
  }

  for (bool direct : {false, true})
  {
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(3, 0, 10, 16);
    glClearColor(1, 1, 1, 1);
    KODI::WINDOWING::GBM::DrawMenuSubtitle({1, 2, 5, 4}, 16, 16, direct, nullptr);
    GLint box[4];
    glGetIntegerv(GL_SCISSOR_BOX, box);
    assert(glIsEnabled(GL_SCISSOR_TEST) && box[0] == 3 && box[1] == 0 && box[2] == 10 && box[3] == 16);
    glReadPixels(0, 0, 16, 16, GL_RGBA, GL_FLOAT, rgba);
    for (int i = 0; i < 256; ++i)
    {
      const int x = i % 16, y = direct ? 15 - i / 16 : i / 16;
      assert(rgba[i][3] == (x >= 3 && x < 6 && y >= 1 && y < 5));
    }
  }
  assert(glGetError() == GL_NO_ERROR);
  eglTerminate(display);
}
'''.replace("@UPLOAD@", upload.group())
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "disc"
            subprocess.run(["c++", "-std=c++20", "-I", ROOT / "xbmc", "-x", "c++", "-",
                            "-o", binary, "-lEGL", "-lGLESv2"], input=program, text=True, check=True)
            subprocess.run(["env", "EGL_PLATFORM=surfaceless", "LIBGL_ALWAYS_SOFTWARE=1",
                            binary], check=True)

    def test_player_led_output_grid_and_converted_fit(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        start = source.index("policy.expert_output_bits=")
        grid = source[start:source.index(";", source.index("policy.expert_output_limited=", start)) + 1]
        start = source.index("m_playerLedPicture =", source.index("if (dvbridge_render_player_led_source_curve("))
        fit = source[start:source.index(";", start) + 1]
        program = r'''
#include <cassert>
struct Policy { unsigned expert_output_bits; bool expert_output_limited; };
int main()
{
  int m_renderer = 1, m_playerLedSource = 2, m_playerLedFitted = 0, geometry = 4;
  const int* curve = &geometry;
  int m_playerLedPicture = 0;
  Policy policy{};
  auto dvbridge_fit_player_led_frame = [&](int renderer, int src, int* fitted, int rect,
                                          const void* metadata, unsigned bytes,
                                          const Policy* p, const int* config) {
    assert(renderer == 1 && src == 2 && fitted == &m_playerLedFitted && rect == geometry);
    assert(!metadata && !bytes && p == &policy && config == curve);
    return 17;
  };
  @FIT@
  assert(m_playerLedPicture == 17);
  for (int i = 0; i < 8; ++i) {
    const bool m_hdr10Packed = i & 1, m_hdr10Limited = i & 2;
    const unsigned m_hdr10PackedBits = (i & 4) ? 10 : 12;
    const unsigned m_outputBits = m_hdr10Packed ? 8 : 10;
    @GRID@
    assert(policy.expert_output_bits == (m_hdr10Packed ? m_hdr10PackedBits : 10));
    assert(policy.expert_output_limited == (m_hdr10Packed || m_hdr10Limited));
  }
}
'''.replace("@GRID@", grid).replace("@FIT@", fit)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "player-led-output"
            subprocess.run(["g++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_missing_l5_probe_is_local_to_dolby_vision_player_led(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        prepare = source.index("CDVBridgeGLES::FrameStatus CDVBridgeGLES::PrepareFrame(")
        start = source.index("  if (metadata.Data() && !geometry.ignore_l5", prepare)
        end = source.index("  if (dtm && geometry.ignore_l5", start)
        program = r'''
#include <cassert>
enum { DVBRIDGE_MODE_PLAYER_LED, DVBRIDGE_MODE_HDR10_EXPERT, TV_LED, SDR };
int main()
{
  for (int mode = 0; mode <= SDR; ++mode)
    for (int flags = 0; flags < 4; ++flags)
    {
      struct { int mode; } policy{mode};
      struct { bool ignore_l5; int bars; } geometry{bool(flags & 1), 0};
      struct { int frame; } bl{};
      struct Metadata {
        bool dv;
        const void* Data() const { return dv ? this : nullptr; }
        int Size() const { return dv ? 1 : 0; }
      } metadata{bool(flags & 2)};
      int m_renderer = 7, m_pendingIdentity = 42;
      auto dvbridge_lldv_picture_area = [&](int renderer, int* id, int* frame, const void* data,
                                            int size, auto* area) {
        assert(renderer == 7 && id == &m_pendingIdentity && frame == &bl.frame);
        assert(data == &metadata && size == 1 && area == &geometry);
        area->bars = 276;
      };
      @PROBE@
      assert(geometry.bars == (mode <= DVBRIDGE_MODE_HDR10_EXPERT && flags == 2 ? 276 : 0));
    }
}
'''.replace("@PROBE@", source[start:end])
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "player-led-matte"
            subprocess.run(["g++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_player_led_zoom_preserves_native_filter_and_crop(self):
        renderer = ROOT / "xbmc/cores/VideoPlayer/VideoRenderers"
        source = (renderer / "DVBridgeGLES.cpp").read_text()
        start = source.index("  bool Fit(const pl_frame& image,")
        # Stop at the allocation of the separate Kodi filter pass.
        fit = source[start:source.index("    State state;", start)]
        settings = (renderer / "UpscalerSettings.h").read_text()
        start = settings.index("constexpr bool Enlarges(")
        enlarges = settings[start:settings.index("\n}", start) + 2]
        program = r'''
#include <cassert>
namespace KODI::VIDEO::UPSCALER { @ENLARGES@ }
enum dvbridge_spatial_domain { DVBRIDGE_SPATIAL_COLOR, DVBRIDGE_SPATIAL_DOVI_CARRIER,
                               DVBRIDGE_SPATIAL_DISPLAY_LINEAR };
enum { VS_SCALINGMETHOD_AUTO, VS_SCALINGMETHOD_LINEAR, VS_SCALINGMETHOD_LANCZOS3 };
constexpr int PL_FMT_CAP_LINEAR = 4, GL_NO_ERROR = 0;
int glGetError() { return GL_NO_ERROR; }
struct Format { int caps; };
struct Texture { struct { const Format* format; } params; };
struct pl_frame {
  int num_planes = 1, rotation = 0;
  struct { const Texture* texture; bool flipped; } planes[1]{};
  struct { float x0, y0, x1, y1; } crop{};
};
struct Filter {
  int m_method = VS_SCALINGMETHOD_LINEAR, m_upscaler = -1;
  @FIT@
    return false;
  }
};
int main()
{
  Format fmt{PL_FMT_CAP_LINEAR};
  Texture src{{&fmt}}, dst{{&fmt}};
  pl_frame image, target, fitted;
  image.planes[0].texture = &src;
  image.crop = {480.25f, 270.5f, 3360.25f, 1890.5f};
  target.planes[0].texture = &dst;
  target.crop = {0, 0, 3840, 2160};
  Filter filter;
  auto reuse = [&]{ return filter.Fit(image, target, fitted, DVBRIDGE_SPATIAL_DISPLAY_LINEAR); };
  assert(reuse() && filter.m_upscaler == VS_SCALINGMETHOD_LINEAR);
  assert(fitted.planes[0].texture == &src && fitted.crop.x0 == 480.25f &&
         fitted.crop.y0 == 270.5f && fitted.crop.x1 == 3360.25f && fitted.crop.y1 == 1890.5f);
  filter.m_upscaler = -1;
  target.crop = {0, 0, 1920, 1080};
  assert(reuse() && filter.m_upscaler == -1);
  assert(!filter.Fit(image, target, fitted, DVBRIDGE_SPATIAL_COLOR));
  assert(!filter.Fit(image, target, fitted, DVBRIDGE_SPATIAL_DOVI_CARRIER));
  filter.m_method = VS_SCALINGMETHOD_LANCZOS3;
  assert(!reuse());
  filter.m_method = VS_SCALINGMETHOD_LINEAR;
  image.planes[0].flipped = true;
  assert(!reuse());
  image.planes[0].flipped = false;
  fmt.caps = 0;
  assert(!reuse());
}
'''.replace("@FIT@", fit).replace("@ENLARGES@", enlarges)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "player-led-zoom"
            subprocess.run(["c++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_lookahead_reopens_after_the_last_picture_of_a_segment(self):
        renderer = ROOT / "xbmc/cores/VideoPlayer/VideoRenderers"
        header = (renderer / "HDR10AISource.h").read_text()
        source = (renderer / "HDR10AISource.cpp").read_text()
        current = header[header.index("  bool Current("):header.index("  bool OwnsPrediction(")]
        end = source[source.index("void HDR10AISource::End()"):source.index("HDR10AISource::Decision HDR10AISource::Prediction(")]
        program = r'''
#include <cassert>
namespace DVBRIDGE {
struct SourceBinding { unsigned picture; };
struct OutputPreferences {
  unsigned revision = 1;
  bool SameValues(const OutputPreferences&) const { return true; }
};
}
void cb1_hdr10_ai_end(int* count) { ++*count; }
struct HDR10AISource {
  DVBRIDGE::OutputPreferences m_preferences;
  unsigned m_lastSubmitted = 240;
  bool m_ended = false;
  int ends = 0;
  int* m_context = &ends;
  bool Active() const { return true; }
  bool Matches(DVBRIDGE::SourceBinding) const { return true; }
  void End();
  @CURRENT@
};
@END@
int main()
{
  HDR10AISource source;
  assert(source.Current({241}, {}));
  source.End();
  source.End();
  assert(source.ends == 1);
  assert(source.Current({217}, {}));
  assert(source.Current({240}, {}));
  assert(!source.Current({241}, {}));
  assert(!source.Current({240}, {2}));
}
'''.replace("@CURRENT@", current).replace("@END@", end)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "lookahead-segment"
            subprocess.run(["c++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_shader_upscaler_preserves_limited_rgb(self):
        for backend in ("GL", "GLES"):
            with self.subTest(backend=backend):
                renderer = ROOT / "xbmc/cores/VideoPlayer/VideoRenderers"
                source = (renderer / f"LinuxRenderer{backend}.cpp").read_text()
                start = source.index(f"bool CLinuxRenderer{backend}::RenderShaderUpscaler(")
                start = source.index("const auto draw =", start)
                end = source.index("const auto errors = pl_renderer_get_errors", start)
                draw = source[start:end]
                self.assertIn("pl_render_image_rgb_headroom(scaler.renderer,", draw)
                if backend == "GLES":
                    self.assertIn("pl_render_image_cb1_curve(scaler.renderer,", draw)

    def test_lookahead_retry_after_display_resume(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoPlayerVideo.cpp").read_text()
        loop = source.index("while (!m_bStop)", source.index("void CVideoPlayerVideo::Process()"))
        start = source.index("#ifdef CB1_HAS_HDR10_AI", loop)
        selection = source[start:source.index("std::shared_ptr<CDVDMsg> pMsg", start)]
        program = r'''
#include <cassert>
#include <chrono>
#include <utility>
using namespace std::chrono_literals;

struct IDVDStreamPlayer { enum State { SYNC_STARTING, SYNC_WAITSYNC, SYNC_INSYNC }; };
enum class DrainState { Idle, Draining };
enum { DVD_PLAYSPEED_PAUSE, OUTPUT_NORMAL, OUTPUT_AGAIN };

int main()
{
  auto m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  struct { bool videoBuffer = true; } m_picture;
  struct { bool enabled = true; bool HDR10AILookahead() const { return enabled; } } m_renderManager;
  int m_outputSate = OUTPUT_AGAIN;
  bool m_paused = true;
  bool ready = false;
  auto TryStartHDR10AI = [&] {
    if (ready && m_syncState == IDVDStreamPlayer::SYNC_STARTING)
      m_syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
  };
  // GetMessage clears the priority flag when it delivers a display pause or resume.
  auto next = [&] {
    bool onlyPrioMsgs = false, m_stalled = false;
    const bool pollAfterPreroll = false;
    const auto drain = DrainState::Idle;
    const int m_speed = 1000;
    const double frametime = 40000;
    @SELECTION@
    return std::pair{iPriority, timeout};
  };
  const auto ordinary = std::pair{0, 400ms};
  const auto wait = std::pair{1, 400ms};
  assert(next() == wait);
  m_paused = false;
  assert((next() == std::pair{1, 1ms}));
  ready = true;
  assert(next() == wait);
  m_syncState = IDVDStreamPlayer::SYNC_INSYNC;
  assert((next() == std::pair{1, 1ms}));
  m_outputSate = OUTPUT_NORMAL;
  assert(next() == ordinary);
  m_outputSate = OUTPUT_AGAIN;
  ready = false;
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_picture.videoBuffer = false; // A flush released the pending picture.
  assert(next() == ordinary);
  m_picture.videoBuffer = true;
  m_outputSate = OUTPUT_NORMAL;
  assert(next() == ordinary);
  m_outputSate = OUTPUT_AGAIN;
  m_renderManager.enabled = false;
  assert(next() == ordinary);
}
'''.replace("@SELECTION@", selection)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "lookahead"
            subprocess.run(["c++", "-std=c++20", "-DCB1_HAS_HDR10_AI", "-x", "c++", "-", "-o", binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], cwd=tmp, check=True)

    def test_auto_and_explicit_formats(self):
        tree = ET.parse(ROOT / "system/settings/settings.xml")
        item = tree.find(".//setting[@id='dvbridge.hdr10nativeformat']")
        self.assertEqual(item.findtext("default"), "0")
        self.assertEqual([(o.text, o.get("label")) for o in item.findall("constraints/options/option")],
                         [("0", "16316"), ("1", "41207"), ("4", "41208"), ("3", "41203"), ("2", "41204")])

        reference = tree.find(".//setting[@id='dvbridge.hdr10reference42212']")
        self.assertEqual(reference.findtext("default"), "0")
        self.assertEqual([(o.text, o.get("label")) for o in reference.findall("constraints/options/option")],
                         [("0", "16316"), ("3", "41203"), ("1", "43851"), ("2", "41208")])

    def test_explicit_422_does_not_change_auto_or_other_transfers(self):
        gbm = ROOT / "xbmc/windowing/gbm"
        egl = (gbm / "WinSystemGbmEGLContext.cpp").read_text()
        connector = (gbm / "drm/DRMConnector.cpp").read_text()

        def body(source, method):
            start = source.index("{", source.index("::" + method + "("))
            return source[start:source.index("\n}", start) + 2]

        program = r"""
#include "xbmc/windowing/gbm/OutputSignal.h"
using KODI::WINDOWING::GBM::ManualHDR10Formats;
#include <cassert>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
namespace KODI::UTILS { enum class Colorimetry { BT2020_YCC }; }
enum { SETTING_WINSYSTEM_IS_HDR_DISPLAY, AVCOL_TRC_SMPTE2084, DRM_FORMAT_XRGB8888,
       DRM_FORMAT_ABGR16161616, DRM_FORMAT_XVYU12_16161616 };
enum class StreamHdrType { HDR_TYPE_HDR10, HLG, HDR10PLUS };
enum class HDR10Packing { Y422, Y444, Expand422, Y444AB48, Expand422AB48 };
struct VideoPicture {
  StreamHdrType hdrType=StreamHdrType::HDR_TYPE_HDR10;
  struct { int profile{}; } doviSourceInfo;
  int color_transfer=AVCOL_TRC_SMPTE2084;
};
#define HAVE_DVBRIDGE
enum { LOGWARNING, TMSG_MEDIA_STOP };
struct CLog { static void Log(int,const char*){} };
struct CGUIDialogKaiToast {
  enum { Warning };
  static void QueueNotification(int,int,int){}
};
struct CServiceBroker {
  static inline int stopped{};
  static CServiceBroker& GetResourcesComponent(){return *GetSettingsComponent();}
  static CServiceBroker* GetAppMessenger(){return GetSettingsComponent();}
  auto& GetLocalizeStrings(){return *this;}
  int Get(int id)const{return id;}
  void PostMsg(int msg){assert(msg==TMSG_MEDIA_STOP);++stopped;}
  static inline unsigned selection{};
  static CServiceBroker* GetSettingsComponent(){static CServiceBroker s;return &s;}
  CServiceBroker* GetSettings(){return this;}
  bool GetBool(int) const {return true;}
  unsigned GetInt(const char*) const {return selection;}
};
struct Window {
  enum class NativeLink {Off,Auto,Unavailable,Y444,Y444_12,Y422_10,Y422,Packed422,Packed422_10};
  const Window* m_DRM=this;
  bool manual=true, packed=false, sink=true, rgb10=true, rgb16=true, hdmi=true;
  bool mode=true, anyMode=true, metadata=true;
  bool IsHDRDisplay()const{return true;}
  bool SupportsDVOutputMode(bool current=true)const{return current?mode:anyMode;}
  int limit=12, m_hdr10Reference42212Rejected=0;
  bool NativeVideoRoute()const{return true;}
  bool IsConnected()const{return true;}
  std::string_view GetType()const{return hdmi?"HDMI-A":"DP";}
  auto GetConnector()const{return this;}
  auto GetDisplayInfo()const{return this;}
  auto GetVideoPlane()const{return this;}
  auto GetGuiPlane()const{return this;}
  const Window& GetDisplayHDRCapabilities()const{return *this;}
  bool SupportsHDR10()const{return true;}
  bool SupportsYCbCr444()const{return true;}
  bool SupportsYCbCr422()const{return sink;}
  bool SupportsHDMI10Bit(bool)const{return true;}
  bool SupportsHDMI44412Bit()const{return true;}
  bool SupportsColorimetry(KODI::UTILS::Colorimetry)const{return true;}
  bool SupportsFormat(int)const{return true;}
  bool HasLldvRgb16Scanout()const{return rgb16;}
  bool HasLldvRgb10Scanout()const{return rgb10;}
  int SDRBT2020OutputKey()const{return 7;}
  int GetEffectiveMaxBpc(int)const{return limit;}
  std::optional<bool> IsPropertyImmutable(const char*)const{return false;}
  std::optional<std::pair<unsigned,unsigned>> GetRangePropertyLimits(const char*)const
  {return std::pair{8u,static_cast<unsigned>(limit)};}
  unsigned GetPropertyId(std::string_view key)const{
    if(key=="HDR_OUTPUT_METADATA") return metadata;
    return key=="CB1_HDR10_422" ? manual : !manual;
  }
  bool SupportsProperty(std::string_view key)const{return GetPropertyId(key);}
  unsigned GetPropertyEnumValue(std::string_view key,std::string_view name)const{
    if(key=="Colorspace" || key=="color format") return 1;
    if(!GetPropertyId(key)) return 0;
    if(packed) return name=="YCbCr 4:2:2 12 bits packed"?2:0;
    if(name=="YCbCr 4:2:2 10 bits") return 4;
    if(name=="YCbCr 4:2:2 12 bits") return 2;
    return 0;
  }
  const char* HDR10Property(uint64_t guard=0) const @HDR10Property@
  unsigned HDR10Y422ScanoutDepth() const @HDR10Y422ScanoutDepth@
  HDR10Packing HDR10Y444Packing(bool expand) const @HDR10Y444Packing@
  bool SupportsNativeHDR10Format(unsigned selection) const @SupportsNativeHDR10Format@
  unsigned HDR10Reference42210Depth() const @HDR10Reference42210Depth@
  unsigned HDR10Reference42212Depth() const @HDR10Reference42212Depth@
  bool RejectHDR10Reference42212(bool requested, bool y44412) @RejectHDR10Reference42212@
  ManualHDR10Formats ReadManualHDR10Formats() @ReadManualHDR10Formats@
  NativeLink NativeHDR10Link(const VideoPicture* picture) const @NativeHDR10Link@
};
int main(){
  using Link=Window::NativeLink;
  Window w;
  VideoPicture p;
  auto link=[&](unsigned selection){
    CServiceBroker::selection=selection;
    return w.NativeHDR10Link(&p);
  };
  assert(link(0)==Link::Off && link(1)==Link::Unavailable && link(4)==Link::Unavailable);
  assert(link(3)==Link::Y422_10 && link(2)==Link::Y422);
  assert(w.HDR10Reference42210Depth()==10 && w.HDR10Reference42212Depth()==16);
  auto admitted=[&](bool ten, bool twelve, bool change=false) {
    return w.ReadManualHDR10Formats().Accepts(ten,twelve,change);
  };
  assert(admitted(true,false) && admitted(false,true) && !admitted(false,false));
  w.mode=false; assert(!admitted(true,false) && admitted(true,false,true));
  w.anyMode=false; assert(!admitted(false,true,true)); w.mode=w.anyMode=true;
  w.metadata=false; assert(!admitted(true,false)); w.metadata=true;
  assert(!w.RejectHDR10Reference42212(true,false));
  assert(CServiceBroker::stopped==1 && !w.m_hdr10Reference42212Rejected);
  w.m_hdr10Reference42212Rejected=7;
  assert(!admitted(true,false) && !admitted(false,true));
  w.m_hdr10Reference42212Rejected=0;
  w.rgb16=false; assert(link(2)==Link::Unavailable && link(3)==Link::Y422_10);
  assert(!admitted(false,true) && admitted(true,false));
  w.rgb10=false; assert(link(3)==Link::Unavailable);
  w.rgb10=w.rgb16=true;
  w.limit=10; assert(link(2)==Link::Unavailable && !w.HDR10Reference42212Depth());
  w.limit=12;
  w.sink=false; assert(link(2)==Link::Unavailable && link(3)==Link::Unavailable);
  w.sink=true;w.hdmi=false;assert(link(2)==Link::Unavailable && link(3)==Link::Unavailable);
  w.hdmi=true;
  p.doviSourceInfo.profile=7; assert(link(3)==Link::Off);
  p.doviSourceInfo.profile=0;
  for(auto type : {StreamHdrType::HLG,StreamHdrType::HDR10PLUS}){
    p.hdrType=type;assert(link(3)==Link::Off);
  }
  p.hdrType=StreamHdrType::HDR_TYPE_HDR10;
  w.manual=false;assert(link(0)==Link::Auto && link(3)==Link::Y422_10 && link(2)==Link::Y422);
  assert(!admitted(true,false) && !admitted(false,true));
  w.packed=true;w.limit=8;w.rgb10=w.rgb16=false;
  assert(link(0)==Link::Auto && link(3)==Link::Packed422_10 && link(2)==Link::Packed422);
  assert(w.HDR10Reference42210Depth()==8 && w.HDR10Reference42212Depth()==8);
  assert(w.RejectHDR10Reference42212(true,false));
  assert(CServiceBroker::stopped==1 && w.m_hdr10Reference42212Rejected==7);
}
"""
        for name in re.findall(r"@(\w+)@", program):
            program = program.replace(f"@{name}@", body(connector if name == "HDR10Property" else egl, name))
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "routes"
            subprocess.run(["c++", "-I", str(ROOT), "-std=c++20", "-Wall", "-Wextra", "-Werror", "-x", "c++",
                            "-", "-o", exe], input=program, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_reference_42210_uses_the_native_route_and_respects_rejection(self):
        egl = (ROOT / 'xbmc/windowing/gbm/WinSystemGbmEGLContext.cpp').read_text()
        start = egl.index('unsigned CWinSystemGbmEGLContext::HDR10Reference42210Depth() const')
        method = egl[start:egl.index('\n}', start) + 2]
        program = r'''
#include <cassert>
struct CWinSystemGbmEGLContext {
  bool supported;
  unsigned packedDepth;
  int m_hdr10Reference42212Rejected{};
  int SDRBT2020OutputKey() const { return 7; }
  bool SupportsNativeHDR10Format(unsigned selection) const { assert(selection==3); return supported; }
  unsigned HDR10Y422ScanoutDepth() const { return packedDepth; }
  unsigned HDR10Reference42210Depth() const;
};
@METHOD@
int main() {
  CWinSystemGbmEGLContext w{true,16};
  assert(w.HDR10Reference42210Depth()==10);
  w.packedDepth=0;
  assert(w.HDR10Reference42210Depth()==10);
  w.packedDepth=8;
  assert(w.HDR10Reference42210Depth()==8);
  w.m_hdr10Reference42212Rejected=7;
  assert(w.HDR10Reference42210Depth()==0);
  w.m_hdr10Reference42212Rejected=0;
  w.supported=false;
  assert(w.HDR10Reference42210Depth()==0);
}
'''.replace('@METHOD@', method)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'reference'
            subprocess.run(['c++', '-std=c++20', '-x', 'c++', '-', '-o', binary],
                           input=program, text=True, check=True)
            subprocess.run([binary], cwd=tmp, check=True)

    def test_used_l1_tracks_the_accepted_scene_without_changing_the_file(self):
        renderer = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        start = renderer.index("      if (m_effectiveMode == DVBRIDGE_MODE_HDR10_EXPERT && snapshot.creative.analysis_valid")
        receipt = renderer[start:renderer.index("\n    }", start)]
        program = r'''
#include "cores/VideoProcessingInfo.h"
#include <cassert>
constexpr int DVBRIDGE_MODE_HDR10_EXPERT = 3;
struct Receipt {
  struct { uint16_t analysis[3]; bool analysis_valid; unsigned applied_levels; } creative;
};
static void publish(VideoProcessingInfo& info, const Receipt& snapshot, int m_effectiveMode)
{
  auto& output = info.output;
  output = {};
  RECEIPT
}
int main()
{
  VideoProcessingInfo info;
  info.pq = {0, 4094, 2048};
  assert(info.AppliedScenePQ()[1] == 2048);
  Receipt accepted{{{0, 4094, 50}, true, 1u << 3}};
  publish(info, accepted, DVBRIDGE_MODE_HDR10_EXPERT);
  assert(info.AppliedScenePQ()[0] == 4094 && info.AppliedScenePQ()[1] == 50 && info.pq[2] == 2048);
  publish(info, accepted, 2);
  assert(!info.output.hdr10ScenePQ);
  accepted.creative.analysis_valid = false;
  publish(info, accepted, DVBRIDGE_MODE_HDR10_EXPERT);
  assert(!info.output.hdr10ScenePQ);
  accepted = {{{0, 0, 0}, true, 1u << 3}};
  publish(info, accepted, DVBRIDGE_MODE_HDR10_EXPERT);
  assert(info.output.hdr10ScenePQ && info.AppliedScenePQ()[0] == 0);
  accepted.creative.applied_levels = 0;
  publish(info, accepted, DVBRIDGE_MODE_HDR10_EXPERT);
  info.pq = {0, 3559, 2191};
  assert(info.AppliedScenePQ()[0] == 3559 && info.AppliedScenePQ()[1] == 2191);
  info.pq = {0, 2081, 1229};
  assert(info.AppliedScenePQ()[0] == 2081 && info.AppliedScenePQ()[1] == 1229);
  info.output.lldv.emplace().scenePQ = {3100, 1450};
  assert(info.AppliedScenePQ()[0] == 3100 && info.pq[1] == 2081);
}
'''
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "scene"
            subprocess.run(["g++", "-std=c++20", "-O3", "-flto", "-I", ROOT / "xbmc",
                            "-x", "c++", "-", "-o", binary],
                           input=program.replace("RECEIPT", receipt), text=True, check=True)
            subprocess.run([binary], check=True)

    def test_player_led_cpu_matrix_uses_effective_primaries(self):
        renderer = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        start = renderer.index("    const auto primaries = cb1_display_primaries(&slot.policy);")
        selection = renderer[start:renderer.index("    const cb1_lldv_cpu_frame input{", start)]
        matrix = renderer.index("slot.carrier->stride,", start) + len("slot.carrier->stride,")
        argument = renderer[matrix:renderer.index(",\n", matrix)].strip()
        program = r'''
extern "C" {
#include <libplacebo/colorspace.h>
}
#include <cassert>
constexpr int DVBRIDGE_GAMUT_BT2020 = 0;
struct Policy
{
  pl_raw_primaries display;
  int lldv_edid_version;
  struct { int gamut; } tv;
};
struct Slot { Policy policy; };
static auto cb1_display_primaries(const Policy* policy) { return policy->display; }

static bool bypassesMatrix(const Slot& slot)
{
  SELECTION
  const float* toBt2020 = ARGUMENT;
  return toBt2020 == nullptr;
}

int main()
{
  Slot slot{{*pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020), 0, {DVBRIDGE_GAMUT_BT2020}}};
  assert(bypassesMatrix(slot));
  slot.policy.lldv_edid_version = 2;
  assert(bypassesMatrix(slot));
  slot.policy.display.red.x = 0.7079f;
  assert(!bypassesMatrix(slot));
  slot.policy.display = *pl_raw_primaries_get(PL_COLOR_PRIM_DISPLAY_P3);
  assert(!bypassesMatrix(slot));
}
'''
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "player-led-matrix"
            subprocess.run(["g++", "-std=c++20", "-O2", "-x", "c++", "-", "-lplacebo", "-o", binary],
                           input=program.replace("SELECTION", selection).replace("ARGUMENT", argument),
                           text=True, check=True)
            subprocess.run([binary], check=True)

    def test_native_hdr_uses_the_decoded_transfer(self):
        codec = (ROOT / "xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp").read_text()
        helpers = codec[codec.index("bool CanUseDecodedHDR("):codec.index("char presentableDVPacket;")]
        start = codec.index("#elif defined(HAVE_DVBRIDGE)", codec.index("  pVideoPicture->hdrType = m_hints.hdrType;"))
        body = codec[codec.index("\n", start):codec.index("#endif", start)]
        program = r"""
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include <cassert>
#include <libavutil/dovi_meta.h>
#include <libavutil/frame.h>

using Type = StreamHdrType;
using Trc = AVColorTransferCharacteristic;
struct CDVDStreamInfo
{
  Type hdrType = Type::HDR_TYPE_NONE;
  Trc colorTransferCharacteristic = AVCOL_TRC_UNSPECIFIED;
  bool masteringMetadata{}, preferHybridHDR10Plus{};
  AVDOVIDecoderConfigurationRecord dovi{};
};

HDR_HELPERS
int main()
{
  constexpr Trc hlg = AVCOL_TRC_ARIB_STD_B67, pq = AVCOL_TRC_SMPTE2084;
  CDVDStreamInfo hints;
  auto check = [&](Trc trc, Type expected, Trc context = AVCOL_TRC_UNSPECIFIED)
  {
    const auto& m_hints = hints;
    AVFrame frame{};
    frame.color_trc = trc;
    frame.color_primaries = AVCOL_PRI_BT2020;
    const auto* m_pFrame = &frame;
    struct
    {
      Type hdrType;
      Trc color_transfer;
      AVColorPrimaries color_primaries{}, m_originalColorPrimaries{};
    } picture{hints.hdrType, context};
    auto* pVideoPicture = &picture;
    NATIVE_TRANSFER
    assert(picture.hdrType == expected);
    if (expected == Type::HDR_TYPE_HLG)
    {
      assert(picture.color_transfer == hlg);
      if (trc == hlg)
      {
        assert(picture.color_primaries == AVCOL_PRI_BT2020);
        assert(picture.m_originalColorPrimaries == AVCOL_PRI_BT2020);
      }
    }
    return picture.color_transfer;
  };
  assert(check(pq, Type::HDR_TYPE_HDR10) == pq);
  check(hlg, Type::HDR_TYPE_HLG, AVCOL_TRC_BT2020_10);
  check(AVCOL_TRC_UNSPECIFIED, Type::HDR_TYPE_HLG, hlg);
  check(AVCOL_TRC_BT2020_10, Type::HDR_TYPE_NONE);
  assert(check(AVCOL_TRC_BT709, Type::HDR_TYPE_NONE, pq) == AVCOL_TRC_BT709);
  assert(check(AVCOL_TRC_BT709, Type::HDR_TYPE_NONE, AVCOL_TRC_BT2020_10) == AVCOL_TRC_BT2020_10);
  check(AVCOL_TRC_UNSPECIFIED, Type::HDR_TYPE_NONE);
  hints.dovi.dv_profile = 8;
  check(pq, Type::HDR_TYPE_NONE);
  hints.dovi = {};
  hints.dovi.rpu_present_flag = true;
  check(hlg, Type::HDR_TYPE_NONE);
  hints.dovi = {};
  hints.preferHybridHDR10Plus = true;
  check(pq, Type::HDR_TYPE_NONE);
  hints.preferHybridHDR10Plus = false;
  hints.hdrType = Type::HDR_TYPE_HDR10;
  hints.masteringMetadata = true;
  hints.colorTransferCharacteristic = AVCOL_TRC_BT2020_10;
  check(hlg, Type::HDR_TYPE_HLG);
  hints.colorTransferCharacteristic = pq;
  assert(check(hlg, Type::HDR_TYPE_HDR10, pq) == pq);
  hints.hdrType = Type::HDR_TYPE_HDR10PLUS;
  check(pq, Type::HDR_TYPE_HDR10PLUS);
  hints.hdrType = Type::HDR_TYPE_DOLBYVISION;
  check(hlg, Type::HDR_TYPE_DOLBYVISION);
}
"""
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "native-transfer"
            subprocess.run(["g++", "-std=c++20", "-I", ROOT / "xbmc", "-x", "c++", "-", "-o", binary],
                           input=program.replace("HDR_HELPERS", helpers).replace("NATIVE_TRANSFER", body),
                           text=True, check=True)
            subprocess.run([binary], check=True)

    def test_vaapi_delivers_ready_pictures_from_extended_pools(self):
        codecs = ROOT / "xbmc/cores/VideoPlayer/DVDCodecs/Video"
        vaapi = (codecs / "VAAPI.cpp").read_text()
        start = vaapi.index("  const auto needsInput", vaapi.index("CDecoder::Decode("))
        end = vaapi.index("  while (true)", start)
        native = re.search(r"Native = (\d+)", (codecs / "HDR10AIBuffers.h").read_text())[1]
        program = r"""
#include <cassert>
namespace DVBRIDGE { struct HDR10AIBuffers { static constexpr unsigned Native = NATIVE; }; }

int main()
{
  bool drain = false;
  unsigned decoded = 0, processed = 0, render = 1;
  unsigned m_hdr10AIBuffers = DVBRIDGE::HDR10AIBuffers::Native;
  NEEDS_INPUT
  assert(needsInput());
  m_hdr10AIBuffers = 63;
#ifdef CB1_HAS_HDR10_AI
  assert(!needsInput());
  render = 63;
  assert(!needsInput());
#else
  assert(needsInput());
#endif
  render = 0;
  assert(needsInput());
  decoded = 2;
  assert(!needsInput());
  decoded = 1;
  processed = 3;
  assert(!needsInput());
  processed = 2;
  assert(needsInput());
  drain = true;
  assert(!needsInput());
}
"""
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "vaapi-input"
            for flags in ([], ["-DCB1_HAS_HDR10_AI"]):
                subprocess.run(["g++", "-std=c++20", *flags, "-x", "c++", "-", "-o", binary],
                               input=program.replace("NATIVE", native).replace("NEEDS_INPUT", vaapi[start:end]),
                               text=True, check=True)
                subprocess.run([binary], check=True)

    def test_hdr_gui_retires_limited_sdr_in_the_same_request(self):
        source = (ROOT / "xbmc/windowing/gbm/WinSystemGbm.cpp").read_text()
        start = source.index("{", source.index("::StageGuiHDR10("))
        body = source[start:source.index("\n}", start) + 2]
        program = r"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
constexpr auto SDR_HDMI_FORMAT = "CB1_SDR_HDMI_FORMAT";
struct CDRMPropertyBlob
{
  CDRMPropertyBlob() = default;
  CDRMPropertyBlob(int, void*, unsigned) {}
  bool IsValid() const { return true; }
  int Get() const { return 12; }
};
struct NativeCurveHDR
{
  struct {
    struct {
      int eotf, max_display_mastering_luminance, max_cll, max_fall;
      struct Point { int x,y; } display_primaries[3], white_point;
    } hdmi_metadata_type1;
  } wire;
  CDRMPropertyBlob blob;
};
struct CDRMAtomic
{
  unsigned guard{};
  bool fail{}, clear{}, pq{}, modeset{};
  CDRMAtomic* GetConnector() {return this;}
  bool SupportsProperty(const char*) const {return true;}
  int GetFileDescriptor() const {return 1;}
  std::optional<unsigned> GetPropertyValue(const char*) const {return guard;}
  std::optional<unsigned> GetPropertyEnumValue(const char*,const char*) const {return 5;}
  bool AddProperty(CDRMAtomic*,std::string_view name,unsigned value)
  {
    if (name != SDR_HDMI_FORMAT) return true;
    clear = value == 0;
    return !fail;
  }
  bool StageFrameHDRMetadata(unsigned value) {pq = value == 12; return true;}
  void AllowModeset() {modeset = true;}
};
int main()
{
  for (auto guard : {0, 7, 8})
  for (bool refuse : {false,true})
  {
    auto m_DRM = std::make_shared<CDRMAtomic>();
    m_DRM->guard = guard;
    m_DRM->fail = refuse;
    auto IsYuvRequested = [] {return false;};
    auto stage = [&](bool hdr, unsigned whiteNits, NativeCurveHDR& packet)
        -> std::optional<uint64_t> BODY;
    NativeCurveHDR packet{};
    const bool success = !guard || !refuse;
    assert(stage(true, 203, packet).has_value() == success);
    assert(m_DRM->clear == (guard != 0));
    assert(m_DRM->pq == success && m_DRM->modeset == success);
  }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "gui-range"
            subprocess.run(["g++", "-std=c++20", "-x", "c++", "-", "-o", binary],
                           input=program.replace("BODY", body), text=True, check=True)
            subprocess.run([binary], check=True)

    def test_auto_retries_the_same_pq_frame_on_supported_hdmi_connectors(self):
        gbm = ROOT / "xbmc/windowing/gbm"

        def method(path, signature):
            text = (gbm / path).read_text()
            start = text.index("{", text.index(signature))
            return text[start:text.index("\n}", start) + 2]

        stage = method("WinSystemGbmEGLContext.cpp", "::StageNativeHDR10(")
        test = method("drm/DRMAtomic.cpp", "::TestAtomicFrame(")
        program = r"""
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>
namespace KODI::UTILS { enum class Eotf { PQ, SDR }; }
constexpr int DRM_MODE_ATOMIC_TEST_ONLY=8, LOGWARNING=1;
struct CLog { template<class... T> static void Log(T...) {} };
struct Request
{
  bool hdr10plusRequired{}, sdrRestore{}, allowNativeHDR10Fallback{};
  int guard=-1, error=-EINVAL;
  bool rejectBoth{};
  std::vector<int> attempts;
  Request* Get(){return this;}
};
int drmModeAtomicCommit(int, Request* r, int flags, void*)
{
  assert(flags==(DRM_MODE_ATOMIC_TEST_ONLY|4));
  r->attempts.push_back(r->guard);
  if (!r->guard && !r->rejectBoth) return 0;
  if (r->error==-1) errno=EINVAL;
  return r->error;
}
struct CDRMAtomic
{
  int m_fd=0;
  Request req, *m_req=&req;
  enum class Guard {Boolean, Enum, Unknown, WrongOff, WrongAuto, WrongRange};
  Guard guard=Guard::Boolean;
  bool intel=true, connected=true, inventory=true, tmds=false, manual=false;
  unsigned GetPropertyId(std::string_view key) const {
    return key=="CB1_HDR10_422" ? manual : !manual;
  }
  const char* HDR10Property(uint64_t guard=0) const @GUARD_NAME@
  std::string_view type="HDMI-A";
  CDRMAtomic* m_connector=this;
  auto* GetConnector(){return m_connector;}
  bool IsI915()const{return intel;}
  bool HasPropertyInventory()const{return inventory;}
  bool IsConnected()const{return connected;}
  auto GetType()const{return type;}
  std::optional<uint64_t> ReadPropertyValue(std::string_view name)const{
    assert(name=="CB1_NATIVE_TMDS" && type=="DP");
    return tmds ? 1 : 0;
  }
  std::optional<std::pair<uint64_t,uint64_t>> GetRangePropertyLimits(std::string_view name)const{
    assert(name=="DVBRIDGE_HDR10_DEEP_COLOR");
    if (guard==Guard::WrongRange) return std::pair{0u,2u};
    if (guard!=Guard::Boolean) return {};
    return std::pair{0u,1u};
  }
  std::optional<uint64_t> GetPropertyEnumValue(std::string_view name,std::string_view label)const{
    if (name!="DVBRIDGE_HDR10_DEEP_COLOR") return 1;
    if (guard==Guard::Boolean || guard==Guard::Unknown || guard==Guard::WrongRange) return {};
    if (label=="Off") return guard==Guard::WrongOff ? 2 : 0;
    if (label=="Auto deep color") return guard==Guard::WrongAuto ? 3 : 1;
    return {};
  }
  void SetColorRangeTransition(){}
  bool nativeCTA{};
  void RequireNativeHDR10CTAMode(){nativeCTA=true;}
  void AllowNativeHDR10Fallback(){req.allowNativeHDR10Fallback=true;}
  bool AddProperty(CDRMAtomic*,std::string_view name,int value){
    if (name=="DVBRIDGE_HDR10_DEEP_COLOR" || name=="CB1_HDR10_422") {
      if (!GetPropertyId(name)) return false;
      req.guard=value;
    }
    return true;
  }
  bool RemoveRejectedHDR10Plus(int&){return false;}
  int TestAtomicFrame(int& flags,bool frameMetadata) @ATOMIC@
};
struct Window
{
  enum class NativeLink {Off,Auto,Y444,Y444_12,Y422_10,Y422,Packed422,Packed422_10};
  NativeLink m_nativeLink=NativeLink::Auto;
  bool m_nativeLinkRefused=false, m_nativeLinkPending=true;
  std::shared_ptr<CDRMAtomic> m_DRM=std::make_shared<CDRMAtomic>();
  KODI::UTILS::Eotf eotf=KODI::UTILS::Eotf::PQ;
  auto GetEotf()const{return eotf;}
  bool RequeueOutputProperties(){return true;}
  bool NativeHDR10Yuv()const{return m_nativeLink>=NativeLink::Y444;}
  bool NativePacked422()const{
    return m_nativeLink==NativeLink::Packed422 || m_nativeLink==NativeLink::Packed422_10;
  }
  int DefaultMaxBpc(){return 12;}
  struct {
    bool CaptureColorPreferences(CDRMAtomic&,int){return true;}
    bool Before(const char*){return false;}
    bool Stage(CDRMAtomic&,bool,std::optional<int>,std::optional<int>){return true;}
  } m_nativeHDMIState;
  bool StageNativeHDR10(bool force) STAGE
};
int main(){
  using Link=Window::NativeLink;
  using Guard=CDRMAtomic::Guard;
  for(auto link : {Link::Auto,Link::Y444,Link::Y444_12,Link::Y422,Link::Y422_10}){
    Window w;
    w.m_nativeLink=link;
    auto& drm=*w.m_DRM;
    drm.manual=true;
    const bool y422=link==Link::Y422 || link==Link::Y422_10;
    assert(w.StageNativeHDR10(false)==y422);
    assert(drm.nativeCTA==y422 && !drm.req.allowNativeHDR10Fallback);
    if (!y422) continue;
    assert(drm.req.guard==(link==Link::Y422_10 ? 4 : 2));
    int flags=4;
    assert(drm.TestAtomicFrame(flags,false)==-EINVAL && drm.req.attempts.size()==1);
    assert(drm.AddProperty(&drm,drm.HDR10Property(),0) && drm.req.guard==0);
  }
  for(bool intel : {false,true})
  for(auto guard : {Guard::Boolean,Guard::Enum})
  for(auto link : {Link::Auto,Link::Y444,Link::Y444_12,Link::Y422,Link::Y422_10,
                   Link::Packed422,Link::Packed422_10}){
    Window w;
    w.m_nativeLink=link;
    w.m_DRM->intel=intel;
    w.m_DRM->guard=guard;
    assert(w.StageNativeHDR10(false));
    const auto& drm=*w.m_DRM;
    const bool y422 = link==Link::Y422 || link==Link::Y422_10 || w.NativePacked422();
    assert(drm.nativeCTA==y422);
    assert(drm.req.allowNativeHDR10Fallback==(link==Link::Auto));
    const auto requested=drm.req.guard;
    int flags=4;
    const int result=w.m_DRM->TestAtomicFrame(flags,false);
    if(link==Link::Auto)
      assert(result==0 && (drm.req.attempts==std::vector<int>{1,0}));
    else
      assert(result==-EINVAL && (drm.req.attempts==std::vector<int>{requested}));
    if(y422) {
      assert(drm.req.guard==(link==Link::Y422_10?4:2));
    }
  }
  for(bool handoff : {false,true}){
    for(auto guard : {Guard::Boolean, Guard::Enum})
    for(int scenario=0;scenario<22;++scenario){
      Window w;
      w.m_nativeLinkPending=!handoff;
      auto& drm=*w.m_DRM;
      drm.guard=guard;
      auto& r=drm.req;
      switch(scenario){
        case 1: r.error=-1;break;
        case 2: r.error=0;break;
        case 3: r.rejectBoth=true;break;
        case 4: drm.intel=false;break;
        case 5: drm.guard=Guard::Unknown;break;
        case 6: drm.type="DP";break;
        case 7: r.error=-EBUSY;break;
        case 8: r.error=-EIO;break;
        case 9: w.m_nativeLink=Link::Y444;break;
        case 10: w.eotf=KODI::UTILS::Eotf::SDR;break;
        case 11: drm.connected=false;break;
        case 12: r.sdrRestore=true;break;
        case 13: break; // HDR10+ frame metadata
        case 14: errno=EINVAL;r.error=-ENOMEM;break;
        case 15: r.hdr10plusRequired=true;break;
        case 16: drm.inventory=false;break;
        case 17: drm.guard=Guard::WrongOff;break;
        case 18: drm.guard=Guard::WrongAuto;break;
        case 19: drm.guard=Guard::WrongRange;break;
        case 20: drm.type="DP";drm.tmds=true;drm.intel=false;break;
        case 21: drm.type="eDP";break;
      }
      if(scenario==10){assert(!w.StageNativeHDR10(handoff));continue;}
      assert(w.StageNativeHDR10(handoff));
      int flags=4;
      int result=drm.TestAtomicFrame(flags,scenario==13);
      const bool retry=scenario<2 || scenario==3 || scenario==4 || scenario==20;
      assert((result==0)==(scenario==2 || (retry && !r.rejectBoth)));
      if(retry) assert((r.attempts==std::vector<int>{1,0}));
      else assert((r.attempts==std::vector<int>{scenario==9?3:1}));
    }
  }
}
""".replace("STAGE", stage).replace("@ATOMIC@", test).replace(
            "@GUARD_NAME@", method("drm/DRMConnector.cpp", "::HDR10Property("))
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "native-auto"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-x", "c++",
                            "-", "-o", binary], input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_native_422_only_uses_an_advertised_sync_twin(self):
        source = (ROOT / "xbmc/windowing/gbm/drm/DRMUtils.cpp").read_text()
        same = re.search(r"^bool SameTimingExceptSync\(.*?^}", source, re.S | re.M).group()
        pick = re.search(r"^const drmModeModeInfo\* CDRMUtils::GetDVTransportMode\(.*?^}",
                         source, re.S | re.M).group()
        program = r"""
#include <cassert>
#include <cstdint>
#include <string_view>
enum { DRM_MODE_FLAG_PHSYNC=1, DRM_MODE_FLAG_NHSYNC=2,
       DRM_MODE_FLAG_PVSYNC=4, DRM_MODE_FLAG_NVSYNC=8 };
struct drmModeModeInfo {
  int clock=148500, hdisplay=1920, hsync_start=2008, hsync_end=2052, htotal=2200, hskew=0;
  int vdisplay=1080, vsync_start=1084, vsync_end=1089, vtotal=1125, vscan=0;
  uint32_t flags=5;
};
struct Connector {
  drmModeModeInfo other;
  std::string_view type="HDMI-A";
  int tmds=0;
  auto GetType() const { return type; }
  bool SupportsProperty(const char*) const { return true; }
  int ReadPropertyValue(const char*) const { return tmds; }
  int GetModesCount() const { return 1; }
  const auto* GetModeForIndex(int) const { return &other; }
};
struct CDRMUtils {
  const drmModeModeInfo* m_mode;
  const Connector* m_connector;
  const drmModeModeInfo* GetDVTransportMode() const;
};
bool IsCTATiming(const drmModeModeInfo& m) { return m.flags == 5; }
SAME
PICK
int main() {
  Connector c;
  drmModeModeInfo selected;
  CDRMUtils screen{&selected, &c};
  assert(screen.GetDVTransportMode() == &selected);
  selected.flags = 10;
  assert(screen.GetDVTransportMode() == &c.other && selected.flags == 10);
  for(auto member : {&drmModeModeInfo::clock, &drmModeModeInfo::vtotal,
                     &drmModeModeInfo::hsync_start, &drmModeModeInfo::vscan}) {
    ++(selected.*member);
    assert(screen.GetDVTransportMode() == &selected);
    --(selected.*member);
  }
  selected.flags |= 16;
  assert(screen.GetDVTransportMode() == &selected);
  selected.flags = 10;
  c.type = "DP";
  assert(screen.GetDVTransportMode() == &selected);
  c.tmds = 1;
  assert(screen.GetDVTransportMode() == &c.other);
  c.other.flags = 6;
  assert(screen.GetDVTransportMode() == &selected);
}
""".replace("SAME", same).replace("PICK", pick)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "native-cta"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-x", "c++",
                            "-", "-o", binary], input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_native_retry_needs_a_draw_and_owns_failure(self):
        gbm = ROOT / "xbmc/windowing/gbm"
        flip = (gbm / "WinSystemGbm.cpp").read_text()
        egl = (gbm / "WinSystemGbmEGLContext.cpp").read_text()
        guard = re.search(r"^bool CWinSystemGbm::FlipPage\(.*?^\{\n(.*?)^  if \(m_videoLayerBridge",
                          flip, re.S | re.M)
        fallback = re.search(r"^void CWinSystemGbmEGLContext::CheckFloatOutput\([^)]*\)\n(\{.*?^})",
                             egl, re.S | re.M)
        self.assertIsNotNone(guard)
        self.assertIsNotNone(fallback)
        program = r"""
#define HAVE_DVBRIDGE
#include <cassert>
#include <memory>
#include <utility>
struct Window
{
  bool m_waitForNativeHDR10Frame{true}, m_videoFrameRendered{};
  bool m_nativeLinkPending{true}, m_floatOutputBlocked{};
  std::unique_ptr<int> m_floatOutputPicture = std::make_unique<int>();
  bool HasFloatOutput() const { return true; }
  int changes{}, requeues{};
  bool SetVideoOutput(int*) { ++changes; return true; }
  void RequeueOutputProperties() { ++requeues; }
  bool admit(bool rendered)
  {
    GUARD
    return true;
  }
  void check(bool accepted) FALLBACK
};
int main()
{
  Window w;
  assert(!w.admit(true)); // GUI-only update
  w.m_videoFrameRendered = true;
  assert(!w.admit(false));
  assert(!w.admit(true)); // Previous draw expired
  w.m_videoFrameRendered = true;
  assert(w.admit(true));
  assert(!w.admit(true));
  w.check(false);
  assert(!w.m_floatOutputBlocked && !w.changes && !w.requeues);
  w.m_nativeLinkPending = w.m_waitForNativeHDR10Frame = false;
  assert(w.admit(true));
  w.check(true);
  assert(!w.changes && !w.requeues);
  w.check(false);
  assert(w.m_floatOutputBlocked && w.changes == 1 && w.requeues == 1);
}
""".replace("GUARD", guard.group(1)).replace("FALLBACK", fallback.group(1))
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "native-retry"
            subprocess.run(["c++", "-std=c++17", "-x", "c++", "-", "-o", str(binary)],
                           input=program, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_reference_intermediate_precision(self):
        source = (ROOT / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
        assignment = re.search(r"params\.min_fbo_precision\s*=[^;]+;", source)
        self.assertIsNotNone(assignment)
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "precision"
            program = r"""
#include <cassert>
#include <initializer_list>
enum Transfer { PL_COLOR_TRC_PQ, PL_COLOR_TRC_SRGB, PL_COLOR_TRC_LINEAR };
enum Domain { DVBRIDGE_SPATIAL_COLOR, DVBRIDGE_SPATIAL_DOVI_CARRIER,
              DVBRIDGE_SPATIAL_DISPLAY_LINEAR };
int main()
{
  for (bool m_exact : {false, true})
    for (auto domain : {DVBRIDGE_SPATIAL_COLOR, DVBRIDGE_SPATIAL_DOVI_CARRIER,
                        DVBRIDGE_SPATIAL_DISPLAY_LINEAR})
      for (auto transfer : {PL_COLOR_TRC_PQ, PL_COLOR_TRC_SRGB, PL_COLOR_TRC_LINEAR})
      {
        const bool carrier = domain == DVBRIDGE_SPATIAL_DOVI_CARRIER;
        struct { struct { Transfer transfer; } color; } image{{transfer}};
        struct { int min_fbo_precision; } params{};
        """ + assignment.group() + r"""
        const bool exact = domain == DVBRIDGE_SPATIAL_DISPLAY_LINEAR ||
                           (domain == DVBRIDGE_SPATIAL_COLOR && transfer == PL_COLOR_TRC_PQ);
        assert(params.min_fbo_precision == (m_exact && exact ? 32 : 16));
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
        header = (ROOT / "xbmc/windowing/gbm/PascalHDR10Scanout.h").read_text()
        layout = re.search(r"enum class HDR10Packing[^;]*;", header).group()
        program = r'''
#define HAS_GLES
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <array>
#include <iterator>
constexpr int LOGERROR = 1;
struct CLog { template<class... Args> static void Log(Args...) {} };
#include <cassert>

LAYOUT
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
  HDR10Packing m_packing{HDR10Packing::Y422};
  GLuint m_packProgram{}, m_packVao{}, m_texture{}, m_directProgram{};
  bool Pack422(GLuint target, const float* matrix = nullptr, float center = 0, GLuint probe = 0) const;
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
  glDisable(GL_DITHER);
  glDisable(GL_SCISSOR_TEST);
  // Check pair layout, vertical orientation, odd/even luma and the 1:2:1
  // chroma filter at the left edge and across a pair boundary.
  GLint minor{};
  glGetIntegerv(GL_MINOR_VERSION, &minor);
  if (minor >= 2)
  {
    constexpr GLushort y[]{0, 64, 33600, 65472, 9408, 11840, 0, 51392};
    constexpr GLushort uv[]{6144, 27904, 48640, 57344};
    constexpr GLfloat matrix[]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    GLuint tex[4], target[2];
    glGenTextures(4, tex);
    glGenFramebuffers(2, target);
    auto plane = [](GLuint id, GLenum fmt, int width, int height) {
      glBindTexture(GL_TEXTURE_2D, id);
      glTexStorage2D(GL_TEXTURE_2D, 1, fmt, width, height);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    };
    CPascalHDR10Scanout direct{{{{target[0]}, {target[1]}}}, fb[0]};
    direct.m_width = 4;
    glGenVertexArrays(1, &direct.m_packVao);
    for (int i = 0; i < 2; ++i)
    {
      plane(tex[i], i ? 0x805B : GL_RGBA8, i ? 2 : 4, 2);
      glBindFramebuffer(GL_FRAMEBUFFER, target[i]);
      glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex[i], 0);
      assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    }
    GLushort rgba[32];
    for (int i = 0; i < 8; ++i)
    {
      rgba[4*i] = y[i ^ 4];
      rgba[4*i+1] = uv[i & 2];
      rgba[4*i+2] = uv[(i & 2) + 1];
      rgba[4*i+3] = 65535;
    }
    glGenTextures(1, &direct.m_texture);
    plane(direct.m_texture, 0x805B, 4, 2);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 2, GL_RGBA, GL_UNSIGNED_SHORT, rgba);
    glActiveTexture(GL_TEXTURE1);
    plane(tex[3], 0x822C, 2, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RG, GL_UNSIGNED_SHORT, uv);
    glActiveTexture(GL_TEXTURE0);
    plane(tex[2], 0x822A, 4, 2);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 2, GL_RED, GL_UNSIGNED_SHORT, y);
    for (unsigned bits : {10u, 12u})
    {
      direct.m_packProgram = CreatePack422Program(bits);
      direct.m_directProgram = CreatePack422Program(bits, HDR10Packing::Y422, true);
      assert(direct.m_packProgram && direct.m_directProgram);
      assert(direct.Pack422(target[0]));
      assert(direct.Pack422(target[1], matrix));
      GLubyte bytes[32]{};
      GLushort words[16]{};
      glBindFramebuffer(GL_READ_FRAMEBUFFER, target[0]);
      glReadPixels(0, 0, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, bytes);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, target[1]);
      glReadPixels(0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_SHORT, words);
      assert(glGetError() == GL_NO_ERROR);
      for (int i = 0; i < 8; ++i)
      {
        assert(words[2*i] == ((bytes[4*i+1] << 8) | bytes[4*i+2]));
        assert(words[2*i+1] == (0xff00 | bytes[4*i]));
      }
      glDeleteProgram(direct.m_packProgram);
      glDeleteProgram(direct.m_directProgram);
    }
    glDeleteFramebuffers(2, target);
    glDeleteTextures(4, tex);
    glDeleteTextures(1, &direct.m_texture);
    glDeleteVertexArrays(1, &direct.m_packVao);
  }
  packed.m_width = 4096;
  packed.m_packedBits = 12;
  glGenVertexArrays(1, &packed.m_packVao);
  GLuint wide[3];
  glGenTextures(3, wide);
  for (int i = 1; i < 3; ++i)
  {
    glBindTexture(GL_TEXTURE_2D, wide[i]);
    glTexStorage2D(GL_TEXTURE_2D, 1, 0x805B, 4096, 2);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[i]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, wide[i], 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
  }
  for (auto layout : {HDR10Packing::Expand422, HDR10Packing::Y444,
                      HDR10Packing::Expand422AB48, HDR10Packing::Y444AB48})
  {
    glGenTextures(1, &packed.m_texture);
    glBindTexture(GL_TEXTURE_2D, packed.m_texture);
    const bool ab48 = layout == HDR10Packing::Expand422AB48 || layout == HDR10Packing::Y444AB48;
    const bool expand = layout == HDR10Packing::Expand422 || layout == HDR10Packing::Expand422AB48;
    const auto word = [ab48](int code) {
      const auto stored = (code << 4) | (ab48 ? code >> 8 : 0);
      if (ab48)
        assert((stored * 4095 + 32767) / 65535 == code);
      return stored;
    };
    glTexStorage2D(GL_TEXTURE_2D, 1, expand ? GL_RGBA8 : 0x805B, 4096, 2);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, packed.m_texture, 0);
    packed.m_packing = layout;
    packed.m_packProgram = CreatePack422Program(12, layout);
    assert(packed.m_packProgram && packed.Probe422());
    if (expand)
    {
      GLubyte input[2][4096][4]{};
      for (int row = 0; row < 2; ++row)
        for (int x = 0; x < 4096; ++x)
        {
          const int y = x ^ (row * 4095);
          const int c = ((x & 1) ? 4095 : 0) ^ ((x & ~1) + row);
          auto* p = input[row][x];
          p[0] = c >> 4;
          p[1] = y >> 4;
          p[2] = ((c & 15) << 4) | (y & 15);
          p[3] = 255;
        }
      glBindTexture(GL_TEXTURE_2D, packed.m_texture);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4096, 2, GL_RGBA, GL_UNSIGNED_BYTE, input);
      assert(packed.Pack422(fb[1]));
      glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[1]);
      GLushort output[2][4096][4]{};
      glReadPixels(0, 0, 4096, 2, GL_RGBA, GL_UNSIGNED_SHORT, output);
      for (int row = 0; row < 2; ++row)
        for (int x = 0; x < 4096; ++x)
        {
          auto* p = output[row][x];
          const int sourceRow = 1 - row;
          assert(p[ab48 ? 2 : 0] == word((x & ~1) + sourceRow));
          assert(p[1] == word(x ^ (sourceRow * 4095)));
          assert(p[ab48 ? 0 : 2] == word(4095 ^ ((x & ~1) + sourceRow)));
          assert(p[3] == (ab48 ? 65535 : 0));
        }
    }
    else
    {
      // Adjacent red and blue pixels must keep independent chroma and flip once.
      GLushort rgb[2][2][4]{{{65535,0,0,65535},{0,0,65535,65535}},
                           {{0,0,0,65535},{65535,65535,65535,65535}}};
      glBindTexture(GL_TEXTURE_2D, packed.m_texture);
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_SHORT, rgb);
      assert(packed.Pack422(fb[2]));
      glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[2]);
      GLushort out[16]{};
      glReadPixels(0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_SHORT, out);
      const int expect[][3]{{2048,256,2048},{2048,3760,2048},{1548,1177,3840},{3840,464,1904}};
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 3; ++j)
          assert(out[i*4+j] == word(expect[i][ab48 ? 2-j : j]));
    }
    assert(glGetError() == GL_NO_ERROR);
    glDeleteProgram(packed.m_packProgram);
    glDeleteTextures(1, &packed.m_texture);
  }
  eglTerminate(display);
}
'''.replace("METHOD", "\n".join((bindings.group(), *packing))).replace("LAYOUT", layout)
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
