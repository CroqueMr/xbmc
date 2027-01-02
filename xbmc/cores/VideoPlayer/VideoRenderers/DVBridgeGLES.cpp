/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/CB1ToneCurveChoices.h"
#include "cores/VideoPlayer/CB1ToneCurveColor.h"
#include "DVBridgeGLES.h"

#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "rendering/capture/StudioVideoAnalyzer.h"

#include <bit>
#ifdef CB1_HAS_HDR10_AI
#include "cores/VideoPlayer/CB1ToneCurveRuntime.h"
#include "GeneratedCurveAdmission.h"
#include "GuidedPilotEvidence.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#endif
#include "UpscalerSettings.h"
#include "ShaderUpscalerPresets.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlayerLedOutput.h"
#if defined(HAS_GL)
#include "VideoShaders/VideoFilterShaderGL.h"
#else
#include "VideoShaders/VideoFilterShaderGLES.h"
#endif
#include "utils/DVBridgeDiagnosticLog.h"
#include "DVBridgeShaders.h"
#include "DVBridgeScreenshot.h"
#include "StudioGpuPreview.h"
#include "rendering/capture/CaptureTypes.h"
#include "rendering/capture/CaptureService.h"
#include "rendering/capture/CaptureReadback.h"
#include "cores/VideoSourceSideData.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVStreamTelemetry.h"
#include "utils/log.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/Crc32.h"
#include "utils/SystemInfo.h"
#include "utils/StringUtils.h"
extern "C"
{
#include <libavutil/dovi_meta.h>
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libplacebo/dispatch.h>
#include <libplacebo/renderer.h>
#include "dvbridge_placebo.h"
#include "dvbridge_metadata_bounds.h"
#include "dvbridge_cache.h"
#include "cb1_hdr10plus_dovi.h"
#include "cb1_lldv_cpu.h"
#include "cb1_hdr10_expert.h"
}

#include <EGL/egl.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <filesystem>
#include "system_gl.h"

#if defined(HAS_GL)
namespace DVFilterShaders = Shaders::GL;
#else
namespace DVFilterShaders = Shaders::GLES;
#endif
#include <limits>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>
#include <fmt/ranges.h>
#include <cerrno>
#include <gbm.h>
#include <linux/dma-buf.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <utility>

#if !defined(DVBRIDGE_L2_TRIMS_API) || DVBRIDGE_L2_TRIMS_API < 1
#error "Matching CB1 L2 output-trim API required"
#endif

namespace
{
// Kodi's ordinary drawing can leave GL errors pending (seen on desktop GL). libplacebo takes
// any pending error as its own failure and marks its GPU failed, so clear them first.
void ClearInheritedGLErrors()
{
#if defined(HAS_GL)
  for (int i = 0; i < 64 && glGetError() != GL_NO_ERROR; ++i)
    ;
#endif
}

void BackendLog(void*, pl_log_level level, const char* message)
{
  try
  {
  // Error-only callback: no debug shader dumps or GPU timing/readback queries.
  // Shared across renderer recreation so repeated setup errors stay bounded.
  static std::mutex mutex;
  static DVBRIDGE::DiagnosticFailures failures;
  std::lock_guard<std::mutex> lock(mutex);
  if (failures.Record(DVBRIDGE::DiagnosticNowMs(), "graphics", int(level)))
    DVBRIDGE::DiagnosticLog(LOGERROR, "DVBridge graphics: association=backend-unscoped level={} detail={}", int(level),
        std::string_view(message ? message : "unavailable").substr(0, 768));
  }
  catch (...) {} // libplacebo invokes this as a C callback.
}

// Keep source timestamps intact for FEL pairing, presentation and HDR10+ replay.
// Only authored DV layers still carry FFmpeg ticks at the renderer boundary.
double EnginePtsSeconds(const CDVBridgeGLES::Layer& base)
{
  return base.sourceInfo.profile ? base.pts / AV_TIME_BASE : base.pts;
}

pl_chroma_location SourceChroma(AVChromaLocation source, unsigned profile)
{
  const auto location = dvbridge_map_chroma(source);
  if (source == AVCHROMA_LOC_UNSPECIFIED && profile == 7) return PL_CHROMA_TOP_LEFT;
  return location == PL_CHROMA_UNKNOWN ? PL_CHROMA_LEFT : location;
}

bool ImportDVLayer(dvbridge_gl_frame* frame, pl_gpu gpu, const CDVBridgeGLES::Layer& layer,
                   unsigned* hdrInputUsed = nullptr, bool managedSDR = false)
{
  if (hdrInputUsed) *hdrInputUsed = 0;
  if (!dvbridge_gl_frame_import(frame,gpu,layer.layout,layer.width,layer.height,layer.planes))
    return false;
  dvbridge_gl_frame_set_chroma(frame,SourceChroma(layer.chromaLocation,layer.sourceInfo.profile));
  if (layer.sdrInput)
  {
    auto& color=frame->frame.color;
    auto& repr=frame->frame.repr;
    color.hdr={};
    if (managedSDR)
    {
      const auto resolved=CB1::ToneCurves::ResolveSDRSourceColor(layer.sdrMatrix,layer.sdrPrimaries,
                                                               layer.sdrTransfer,layer.height<=576);
      if (!resolved) return false;
      color.primaries=resolved->primaries;
      color.transfer=resolved->transfer;
      repr.sys=resolved->matrix;
      repr.levels=layer.fullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
      return true;
    }
    color.primaries=layer.sdrPrimaries==AVCOL_PRI_BT2020 ? PL_COLOR_PRIM_BT_2020 :
        layer.sdrPrimaries==AVCOL_PRI_SMPTE170M ? PL_COLOR_PRIM_BT_601_525 :
        layer.sdrPrimaries==AVCOL_PRI_BT470BG ? PL_COLOR_PRIM_BT_601_625 : PL_COLOR_PRIM_BT_709;
    color.transfer=layer.sdrTransfer==AVCOL_TRC_GAMMA22 ? PL_COLOR_TRC_GAMMA22 :
        layer.sdrTransfer==AVCOL_TRC_GAMMA28 ? PL_COLOR_TRC_GAMMA28 :
        layer.sdrTransfer==AVCOL_TRC_IEC61966_2_1 ? PL_COLOR_TRC_SRGB : PL_COLOR_TRC_BT_1886;
    repr.sys=layer.sdrMatrix==AVCOL_SPC_BT2020_NCL ? PL_COLOR_SYSTEM_BT_2020_NC :
        layer.sdrMatrix==AVCOL_SPC_BT709 ? PL_COLOR_SYSTEM_BT_709 :
        layer.sdrMatrix==AVCOL_SPC_UNSPECIFIED && layer.sdrPrimaries==AVCOL_PRI_BT2020 ?
        PL_COLOR_SYSTEM_BT_2020_NC :
        layer.sdrMatrix==AVCOL_SPC_UNSPECIFIED && layer.sdrPrimaries==AVCOL_PRI_BT709 ?
        PL_COLOR_SYSTEM_BT_709 : PL_COLOR_SYSTEM_BT_601;
    repr.levels=layer.fullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
    return true;
  }
  if (!layer.sourceInfo.profile)
  {
    frame->frame.repr.sys=PL_COLOR_SYSTEM_BT_2020_NC;
    frame->frame.color.primaries=PL_COLOR_PRIM_BT_2020;
    frame->frame.color.transfer=layer.hlg ? PL_COLOR_TRC_HLG : PL_COLOR_TRC_PQ;
    frame->frame.color.hdr=layer.hdr;
    // Only statistics from this exact immutable original-source snapshot apply.
    const auto& side=layer.sourceSideData;
    if (!layer.hlg && layer.binding.Valid() && side && layer.sourceSerial &&
        side->Serial()==layer.sourceSerial &&
        side->Generation()==layer.sourceInfo.informationGeneration && side->HDR10Plus())
    {
      cb1_hdr10plus_dovi_result described{};
      if (cb1_hdr10plus_dovi_describe(&described,side->HDR10Plus(),nullptr)==CB1_HDR10PLUS_DOVI_OK)
      {
        // ST 2094-40 statistics use fractions of 10000 nits (FFmpeg rationals).
        // Match libplacebo's libav adapter without its optional FFmpeg dependency.
        const auto& statistics=side->HDR10Plus()->params[0];
        const unsigned count=statistics.num_distribution_maxrgb_percentiles;
        const double fallback=count ? 10000*av_q2d(statistics.distribution_maxrgb[count-1].percentile) : 0;
        for (unsigned c=0;c<3;++c)
        {
          const double maximum=10000*av_q2d(statistics.maxscl[c]);
          frame->frame.color.hdr.scene_max[c]=maximum>0 ? maximum : fallback;
        }
        frame->frame.color.hdr.scene_avg=10000*av_q2d(statistics.average_maxrgb);
      }
    }
    if (hdrInputUsed && !layer.hlg)
    {
      // Attest the same nominal input selection the SDR tone mapper consumes.
      const auto& hdr=frame->frame.color.hdr;
      float minimum=0, maximum=0;
      struct pl_nominal_luma_params params{};
      params.color=&frame->frame.color; params.metadata=PL_HDR_METADATA_ANY;
      params.scaling=PL_HDR_NITS; params.out_min=&minimum; params.out_max=&maximum;
      pl_color_space_nominal_luma_ex(&params);
      const bool suppliedRange=hdr.min_luma<=minimum;
      const bool dynamic=pl_hdr_metadata_contains(&hdr,PL_HDR_METADATA_HDR10PLUS);
      if (hdr.min_luma>0 && suppliedRange) *hdrInputUsed |= 1u;
      if (dynamic && suppliedRange) *hdrInputUsed |= 24u;
      else if (suppliedRange && !dynamic && hdr.max_luma>0 && maximum==hdr.max_luma) *hdrInputUsed |= 2u;
      else if (suppliedRange && !dynamic && !hdr.max_luma && hdr.max_cll>0 && maximum==hdr.max_cll) *hdrInputUsed |= 4u;
    }
    frame->frame.repr.levels=layer.fullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
  }
  return true;
}
}


// Copy the live query context into a call-local value; never retain imports.
// Decision: origin(DV=1/raw=2), allowPacked, usable, target, query(-1=not run), attempt, draw(-1=not run).
std::string SDRPreparationAudit(const pl_frame& source,const pl_frame* enhancement,
    const CDVMetadataBuffer& metadata,dvbridge_geometry geometry,pl_tex target,
    unsigned bits,bool limited,double pts,double elPts,const std::array<int,7>& decision) try
{
  unsigned aliases[2]{};
  const auto frame = [&](const pl_frame& f,unsigned origin) {
    std::string planes;
    for (int p=0;p<std::clamp(f.num_planes,0,4);++p)
    {
      const auto& plane=f.planes[p];
      if (plane.texture==target) aliases[origin]|=1u<<p;
      const auto* tex=plane.texture;
      const auto* fmt=tex ? tex->params.format : nullptr;
      const std::array<int,8> storage{tex ? tex->params.w : 0,tex ? tex->params.h : 0,
          fmt ? int(fmt->type) : -1,fmt ? fmt->num_components : 0,
          fmt ? fmt->component_depth[0] : 0,fmt ? fmt->component_depth[1] : 0,
          fmt ? fmt->component_depth[2] : 0,fmt ? fmt->component_depth[3] : 0};
      planes+=fmt::format("[{};{}:{}]",fmt::join(storage,","),plane.components,
          fmt::join(plane.component_mapping,","));
    }
    // np/sys/alpha/rotation/overlays/profile/icc/lut/primaries/transfer/sample/color/shift/levels.
    const std::array<int,14> description{f.num_planes,int(f.repr.sys),int(f.repr.alpha),
        f.rotation,f.num_overlays,bool(f.profile.len),bool(f.icc),bool(f.lut),
        int(f.color.primaries),int(f.color.transfer),f.repr.bits.sample_depth,
        f.repr.bits.color_depth,f.repr.bits.bit_shift,int(f.repr.levels)};
    return fmt::format("{};{:.9g};{}",fmt::join(description,","),
        fmt::join(std::array<float,4>{f.crop.x0,f.crop.y0,f.crop.x1,f.crop.y1},","),planes);
  };
  const auto sourceText=frame(source,0);
  const auto elText=enhancement ? frame(*enhancement,1) : "na";
  const auto* format=target ? target->params.format : nullptr;
  const std::array<int,8> targetInfo{target ? target->params.w : 0,target ? target->params.h : 0,
      format ? int(format->type) : -1,format ? format->num_components : 0,
      format ? format->component_depth[0] : 0,format ? format->component_depth[1] : 0,
      format ? format->component_depth[2] : 0,target && target->params.renderable};
  const std::array<int,8> g{geometry.source_width,geometry.source_height,geometry.x,geometry.y,
      geometry.width,geometry.height,geometry.target_width,geometry.target_height};
  unsigned margins[4]{};
  const auto area=!metadata.Data() ? "na" :
      dvbridge_frame_area(margins,metadata.Data(),metadata.Size(),geometry) ?
      fmt::format("{}",fmt::join(margins,",")) : "invalid";
  const auto& h=source.color.hdr;
  const std::array<float,9> hdr{h.min_luma,h.max_luma,h.max_cll,h.max_pq_y,h.avg_pq_y,
      h.scene_max[0],h.scene_max[1],h.scene_max[2],h.scene_avg};
  return fmt::format(" sdr={} s={} e={} t={} g={} c={:.9g} p={:.9g} b={},{},1 m={}/{} a={},{} l5={}/{} v={} h={:.9g}",
      fmt::join(decision,","),sourceText,elText,fmt::join(targetInfo,","),fmt::join(g,","),
      fmt::join(geometry.crop,","),fmt::join(geometry.placement,","),bits,limited,
      bool(metadata.Data()),metadata.Size(),aliases[0],aliases[1],area,geometry.ignore_l5,
      fmt::join(std::array<int,3>{std::isfinite(pts),std::isfinite(elPts),pts==elPts},","),fmt::join(hdr,","));
}
catch (...) { return {}; } // Observation cannot change preparation or fence/release results.

namespace
{
std::pair<ESCALINGMETHOD, ESCALINGMETHOD> OutputScalingMethod(
    const CDVBridgeGLES::Layer& layer, const dvbridge_geometry& geometry)
{
  using namespace KODI::VIDEO::UPSCALER;
  const float width = geometry.crop[2] - geometry.crop[0];
  const float height = geometry.crop[3] - geometry.crop[1];
  const float targetWidth = geometry.placement[2] - geometry.placement[0];
  const float targetHeight = geometry.placement[3] - geometry.placement[1];
  // Both hardware and software layers reach this final physical crop.
  if (UseKodiZoom(width, height, targetWidth, targetHeight))
    return {layer.scalingMethod,
            UsesShaderHooks(layer.scalingMethod) ? layer.autoScalingMethod : VS_SCALINGMETHOD_MAX};

  if (!Enlarges(width, height, targetWidth, targetHeight))
    return {UsesShaderHooks(layer.scalingMethod) ? layer.autoScalingMethod : layer.scalingMethod,
            VS_SCALINGMETHOD_MAX};

  const bool minor = IsMinorExternalEnlargement(width, height, targetWidth, targetHeight);
  const auto resolve = [&](int method, ESCALINGMETHOD fallback) {
    if (method == VS_SCALINGMETHOD_AUTO)
      return layer.autoScalingMethod;
    if (minor && ExternalSkipsMinorUpscaling(method))
      return fallback;
    return static_cast<ESCALINGMETHOD>(method);
  };
  const auto fallback = resolve(Get(layer.scalingMethod), layer.autoScalingMethod);
  const auto rule = RuleMethod(geometry.source_width, geometry.source_height);
  const auto preferred = rule ? resolve(Select(*rule, layer.scalingMethod), fallback) : fallback;
  if (preferred != fallback)
    return {preferred, fallback};
  // Keep the native scaler available when the configured shader cannot run.
  return {preferred, UsesShaderHooks(preferred) ? layer.autoScalingMethod : VS_SCALINGMETHOD_MAX};
}
} // namespace

/* Native spatial interpolation only. Colour processing and transport stay in CB1. */
class DVNativeScaler
{
public:
  explicit DVNativeScaler(pl_gpu gpu, pl_log log) : m_gpu(gpu), m_log(log) {}
  ~DVNativeScaler()
  {
    KODI::VIDEO::UPSCALER::DestroyHooks(m_hooks);
    if (m_externalRenderer)
      pl_renderer_destroy(&m_externalRenderer);
    if (m_externalGL)
    {
      for (auto& texture : m_externalAdapted)
        pl_tex_destroy(m_externalGL->gpu, &texture);
      pl_opengl_destroy(&m_externalGL);
    }
    if (m_externalLog)
      pl_log_destroy(&m_externalLog);
    if (m_hookRenderer)
      pl_renderer_destroy(&m_hookRenderer);
    for (auto& texture : m_adapted)
      pl_tex_destroy(m_gpu, &texture);
    pl_tex_destroy(m_gpu, &m_easu);
    pl_tex_destroy(m_gpu, &m_texture);
    glDeleteSamplers(1, &m_sampler);
    glDeleteBuffers(1, &m_vertices);
    glDeleteVertexArrays(1, &m_vao);
  }

  void SetMethod(ESCALINGMETHOD method, ESCALINGMETHOD fallback, bool exact, uint64_t stream)
  {
    if (m_method != method || m_fallback != fallback || m_exact != exact || m_stream != stream)
      m_tryFallback = false;
    m_stream = stream;
    m_method = method;
    m_fallback = fallback;
    m_exact = exact;
    m_upscaler = -1;
  }
  int Upscaler() const { return m_upscaler; }

  static bool Fit(void* priv, const pl_frame* image, const pl_frame* target, pl_frame* fitted,
                  dvbridge_spatial_domain domain)
  {
    auto& scaler = *static_cast<DVNativeScaler*>(priv);
    const auto preferred = scaler.m_method;
    if (!scaler.m_tryFallback && scaler.Fit(*image, *target, *fitted, domain))
      return true;
    if (scaler.m_fallback == VS_SCALINGMETHOD_MAX)
      return false;
    scaler.m_method = scaler.m_fallback;
    const bool success = scaler.Fit(*image, *target, *fitted, domain);
    scaler.m_method = preferred;
    scaler.m_tryFallback = success;
    return success;
  }

private:
  struct State
  {
    GLint program{}, vao{}, buffer{}, draw{}, read{}, viewport[4]{}, active{};
    GLint textures[2]{}, samplers[2]{};
    GLboolean mask[4]{}, enabled[9]{};
    static constexpr GLenum caps[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST,
        GL_SCISSOR_TEST, GL_DITHER, GL_CULL_FACE, GL_RASTERIZER_DISCARD,
        GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE};
    State()
    {
      glGetIntegerv(GL_CURRENT_PROGRAM, &program);
      glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
      glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffer);
      glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
      glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
      glGetIntegerv(GL_VIEWPORT, viewport);
      glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
      glGetBooleanv(GL_COLOR_WRITEMASK, mask);
      for (int i = 0; i < 2; ++i)
      {
        glActiveTexture(i ? GL_TEXTURE2 : GL_TEXTURE0);
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &textures[i]);
        glGetIntegerv(GL_SAMPLER_BINDING, &samplers[i]);
        glBindSampler(i ? 2 : 0, 0);
      }
      for (size_t i = 0; i < std::size(caps); ++i)
      {
        enabled[i] = glIsEnabled(caps[i]);
        glDisable(caps[i]);
      }
      glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }
    ~State()
    {
      for (int i = 0; i < 2; ++i)
      {
        glActiveTexture(i ? GL_TEXTURE2 : GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glBindSampler(i ? 2 : 0, samplers[i]);
      }
      glActiveTexture(active);
      glBindVertexArray(vao);
      glBindBuffer(GL_ARRAY_BUFFER, buffer);
      glUseProgram(program);
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
      glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
      glColorMask(mask[0], mask[1], mask[2], mask[3]);
      for (size_t i = 0; i < std::size(caps); ++i)
        if (enabled[i]) glEnable(caps[i]); else glDisable(caps[i]);
    }
  };

  bool ExternalContext()
  {
    if (m_externalRenderer)
      return true;
    if (!m_externalGL)
    {
      pl_opengl_params params{};
      params.get_proc_addr = reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress);
      params.egl_display = eglGetCurrentDisplay();
      params.egl_context = eglGetCurrentContext();
      if (!m_externalLog)
        m_externalLog = KODI::VIDEO::UPSCALER::ExternalBackendLog(m_externalMessages);
      m_externalGL = pl_opengl_create_with_gles_compute(m_externalLog, &params);
    }
    if (!m_externalGL)
      return false;
    m_externalRenderer = pl_renderer_create(m_externalLog, m_externalGL->gpu);
    return m_externalRenderer != nullptr;
  }

  pl_tex BorrowTexture(pl_gpu gpu, pl_tex texture)
  {
    pl_opengl_wrap_params params{};
    params.texture = pl_opengl_unwrap(m_gpu, texture, &params.target,
                                      &params.iformat, &params.framebuffer);
    params.width = texture->params.w;
    params.height = texture->params.h;
    return params.texture ? pl_opengl_wrap(gpu, &params) : nullptr;
  }

  bool RenderSpatialShader(const pl_frame& image, const pl_frame& fitted,
                           dvbridge_spatial_domain domain)
  {
    using namespace KODI::VIDEO::UPSCALER;
    const bool carrier = domain == DVBRIDGE_SPATIAL_DOVI_CARRIER;
    const bool external = UsesExternalHooks(m_method);
    const bool compute = UsesComputeHooks(m_method);
    const int signal = carrier || image.color.transfer == PL_COLOR_TRC_PQ ||
        image.color.transfer == PL_COLOR_TRC_HLG || image.color.transfer == PL_COLOR_TRC_LINEAR;
    const bool referenceCoefficients = carrier || image.color.primaries == PL_COLOR_PRIM_BT_2020;
    std::array<float, 4> sourceRect{image.crop.x0, image.crop.y0, image.crop.x1, image.crop.y1};
    std::array<float, 4> destRect{fitted.crop.x0, fitted.crop.y0, fitted.crop.x1, fitted.crop.y1};
    if (m_method == VS_SCALINGMETHOD_ARTCNN &&
        !CnnEnlargement(sourceRect[2] - sourceRect[0], sourceRect[3] - sourceRect[1],
                        destRect[2] - destRect[0], destRect[3] - destRect[1]))
      return false;
    std::optional<ExternalRequest> request;
    if (external)
    {
      const auto& size = image.planes[0].texture->params;
      if (!ClipExternalSource(sourceRect, destRect, size.w, size.h))
        return false;
      request = ExternalRequest::Create(m_method, signal, size.w, size.h, sourceRect, destRect,
          fitted.planes[0].texture->params.w, fitted.planes[0].texture->params.h,
          ExternalSkipsMinorUpscaling(m_method));
      if (!request || !ExternalSupportsSignal(m_method, signal))
        return false;
    }
    if (compute)
    {
      // The selected compute upscaler has its own context.
      if (!ExternalContext())
        return false;
    }
    else if (!m_hookRenderer)
      m_hookRenderer = pl_renderer_create(m_log, m_gpu);
    const auto gpu = compute ? m_externalGL->gpu : m_gpu;
    const auto renderer = compute ? m_externalRenderer : m_hookRenderer;
    if (!renderer)
      return false;

    if (m_hookMethod != m_method || m_referenceCoefficients != referenceCoefficients ||
        (request && m_externalKey != request->key))
    {
      DestroyHooks(m_hooks);
      m_externalKey.reset();
      m_reported = false;
      const bool loaded = external ?
          LoadExternalHooks(gpu, *request, m_hooks, m_externalPasses) :
          LoadHooks(gpu, m_method, m_hooks,
                    m_method == VS_SCALINGMETHOD_FSRCNNX || referenceCoefficients,
                    &m_externalPasses);
      if (!loaded)
      {
        DestroyHooks(m_hooks);
        m_hookMethod = VS_SCALINGMETHOD_MAX;
        return false;
      }
      if (request)
        m_externalKey = request->key;
      m_hookMethod = m_method;
      m_referenceCoefficients = referenceCoefficients;
      pl_renderer_reset_errors(renderer, nullptr);
    }

    auto input = image;
    auto output = fitted;
    struct Borrowed
    {
      pl_gpu gpu;
      pl_tex source{}, destination{};
      ~Borrowed()
      {
        pl_tex_destroy(gpu, &source);
        pl_tex_destroy(gpu, &destination);
      }
    } borrowed{gpu};
    if (compute)
    {
      borrowed.source = BorrowTexture(gpu, image.planes[0].texture);
      borrowed.destination = BorrowTexture(gpu, fitted.planes[0].texture);
      if (!borrowed.source || !borrowed.destination)
        return false;
      input.planes[0].texture = borrowed.source;
      output.planes[0].texture = borrowed.destination;
    }
    const bool luma = compute || m_method == VS_SCALINGMETHOD_FSRCNNX;
    if (carrier)
    {
      // The transport texture contains encoded intensity and two opponent
      // components, not display RGB. Keep its three channels and tags intact.
      input.color = output.color = pl_color_space_bt709;
      if (luma)
      {
        input.repr.sys = PL_COLOR_SYSTEM_BT_2020_NC;
        input.repr.levels = PL_COLOR_LEVELS_FULL;
        input.repr.bits.sample_depth = input.repr.bits.color_depth = 16;
        output.repr = input.repr;
        input.color = output.color = pl_color_space_hdr10;
      }
    }

    if (luma)
    {
      pl_frame adapted{};
      if (!AdaptExternalInput(gpu, renderer, compute ? m_externalAdapted : m_adapted,
                              input, signal, adapted))
        return false;
      input = adapted;
    }
    if (external)
    {
      input.crop = {sourceRect[0],sourceRect[1],sourceRect[2],sourceRect[3]};
      output.crop = {destRect[0],destRect[1],destRect[2],destRect[3]};
    }

    auto params = pl_render_default_params;
    params.hooks = m_hooks.data();
    params.num_hooks = static_cast<int>(m_hooks.size());
    params.upscaler = &pl_filter_bilinear;
    params.downscaler = &pl_filter_hermite;
    params.min_fbo_precision = m_exact && !carrier &&
        (image.color.transfer == PL_COLOR_TRC_PQ || domain == DVBRIDGE_SPATIAL_DISPLAY_LINEAR) ? 32 : 16;
    params.dither_params = nullptr;
    params.peak_detect_params = nullptr;
    params.sigmoid_params = nullptr;
    params.disable_linear_scaling = true;
    params.skip_caching_single_frame = true;
    params.border = PL_CLEAR_SKIP;
    params.cb1_nearest_identity = true;
    params.cb1_dovi_transport = carrier && !luma;
    if (compute)
    {
      m_externalPasses.Reset();
      params.info_callback = ObserveExternalPasses;
      params.info_priv = &m_externalPasses;
    }
    const bool drawn = pl_render_image(renderer, &input, &output, &params);
    const auto errors = pl_renderer_get_errors(renderer);
    if (!drawn || errors.errors || errors.num_disabled_hooks ||
        (compute && !m_externalPasses.AllExecuted()))
    {
      CLog::Log(LOGERROR, "Spatial upscaler {} failed (drawn={}, errors={}, hooks={})",
                m_method, drawn, static_cast<unsigned>(errors.errors), errors.num_disabled_hooks);
      return false;
    }
    if (external && !m_reported)
    {
      CLog::Log(LOGDEBUG, "External video upscaler {} executed for {}x{} to {}x{} (signal {})",
          m_method, request->key.sourceWidth, request->key.sourceHeight,
          request->key.targetWidth, request->key.targetHeight, signal);
      m_reported = true;
    }
    return true;
  }

  bool Draw(DVFilterShaders::BaseVideoFilterShader& shader, GLuint source, GLuint target,
            int width, int height, int inputWidth, int inputHeight, GLint filter,
            const GLfloat (&vertices)[20])
  {
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glViewport(0, 0, width, height);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, source);
    shader.GetTextureFilter(filter);
    glSamplerParameteri(m_sampler, GL_TEXTURE_MIN_FILTER, filter);
    glSamplerParameteri(m_sampler, GL_TEXTURE_MAG_FILTER, filter);
    glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(m_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindSampler(0, m_sampler);
    constexpr GLfloat identity[16] = {1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    shader.SetWidth(inputWidth);
    shader.SetHeight(inputHeight);
    shader.SetSourceTexture(0);
    shader.SetAlpha(1);
    shader.SetMatrices(identity, identity);
    if (!shader.Enable())
      return false;
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vertices);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
#if defined(HAS_GL)
    const auto position = shader.GetVertexLoc(), coord = shader.GetCoordLoc();
#else
    const auto position = shader.GetVertexLoc(), coord = shader.GetcoordLoc();
#endif
    glVertexAttribPointer(position, 3, GL_FLOAT, GL_FALSE, 5 * sizeof(GLfloat), nullptr);
    glVertexAttribPointer(coord, 2, GL_FLOAT, GL_FALSE, 5 * sizeof(GLfloat),
        reinterpret_cast<const void*>(3 * sizeof(GLfloat)));
    glEnableVertexAttribArray(position);
    glEnableVertexAttribArray(coord);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    shader.Disable();
    return glGetError() == GL_NO_ERROR;
  }

  bool Fit(const pl_frame& image, const pl_frame& target, pl_frame& fitted,
           dvbridge_spatial_domain domain)
  {
    if (image.num_planes != 1 || target.num_planes != 1 || image.rotation ||
        !image.planes[0].texture || !target.planes[0].texture ||
        m_method == VS_SCALINGMETHOD_AUTO || glGetError() != GL_NO_ERROR)
      return false;
    const bool enlarging = KODI::VIDEO::UPSCALER::Enlarges(
        image.crop.x1 - image.crop.x0, image.crop.y1 - image.crop.y0,
        target.crop.x1 - target.crop.x0, target.crop.y1 - target.crop.y0);
    if (domain == DVBRIDGE_SPATIAL_DISPLAY_LINEAR && m_method == VS_SCALINGMETHOD_LINEAR &&
        !image.planes[0].flipped &&
        (image.planes[0].texture->params.format->caps & PL_FMT_CAP_LINEAR))
    {
      // The final pass can perform the same GL_LINEAR sample without a full-size copy.
      fitted = image;
      if (enlarging)
        m_upscaler = m_method;
      return true;
    }
    State state;
    const int width = target.planes[0].texture->params.w;
    const int height = target.planes[0].texture->params.h;
    const int depth = m_exact ? 32 : 16;
    const auto format = pl_find_fmt(m_gpu, PL_FMT_FLOAT, 4, depth, depth,
        static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE));
    pl_tex_params allocation{};
    allocation.w = width; allocation.h = height; allocation.format = format;
    allocation.sampleable = true; allocation.renderable = true;
    if (!format || !pl_tex_recreate(m_gpu, &m_texture, &allocation)) return false;
    fitted = image;
    fitted.planes[0].texture = m_texture;
    fitted.planes[0].flipped = false;
    fitted.crop = target.crop;
    if (enlarging && KODI::VIDEO::UPSCALER::UsesShaderHooks(m_method))
    {
      if (!RenderSpatialShader(image, fitted, domain))
        return false;
      m_upscaler = m_method;
      return true;
    }

    const bool rcas = enlarging && m_method == VS_SCALINGMETHOD_FSR1_RCAS;
    const auto method = m_method == VS_SCALINGMETHOD_FSR1_RCAS ? VS_SCALINGMETHOD_FSR1 : m_method;
    if (!m_shader || m_compiledMethod != method)
    {
      std::unique_ptr<DVFilterShaders::BaseVideoFilterShader> shader;
      if (method == VS_SCALINGMETHOD_NEAREST || method == VS_SCALINGMETHOD_LINEAR)
        shader = std::make_unique<DVFilterShaders::DefaultFilterShader>();
      else if (method == VS_SCALINGMETHOD_FSR1)
        shader = std::make_unique<DVFilterShaders::FSR1FilterShader>();
      else
#if defined(HAS_GL)
        shader = std::make_unique<DVFilterShaders::ConvolutionFilterShader>(method, false, false);
#else
        shader = std::make_unique<DVFilterShaders::ConvolutionFilterShader>(method, false);
#endif
      if (!shader->CompileAndLink())
        return false;
      m_shader = std::move(shader);
      m_compiledMethod = method;
    }
    GLenum inputTarget{};
    const auto input = pl_opengl_unwrap(m_gpu, image.planes[0].texture, &inputTarget, nullptr, nullptr);
    GLuint fbo{};
    pl_opengl_unwrap(m_gpu, m_texture, nullptr, nullptr, &fbo);
    if (!input || inputTarget != GL_TEXTURE_2D || !fbo)
      return false;
    if (!m_vao) glGenVertexArrays(1, &m_vao);
    if (!m_vertices) glGenBuffers(1, &m_vertices);
    if (!m_sampler) glGenSamplers(1, &m_sampler);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    if (target.crop.x0 || target.crop.y0 || target.crop.x1 != width || target.crop.y1 != height)
    {
      constexpr GLfloat black[4] = {0, 0, 0, 1};
      glClearBufferfv(GL_COLOR, 0, black);
    }
    const float sw = image.planes[0].texture->params.w;
    const float sh = image.planes[0].texture->params.h;
    float y0 = image.crop.y0 / sh, y1 = image.crop.y1 / sh;
    if (image.planes[0].flipped) { y0 = 1 - y0; y1 = 1 - y1; }
    const float x0 = 2 * target.crop.x0 / width - 1;
    const float x1 = 2 * target.crop.x1 / width - 1;
    const float top = 2 * target.crop.y0 / height - 1;
    const float bottom = 2 * target.crop.y1 / height - 1;
    const float u0 = image.crop.x0 / sw, u1 = image.crop.x1 / sw;
    if (method == VS_SCALINGMETHOD_FSR1)
      static_cast<DVFilterShaders::FSR1FilterShader*>(m_shader.get())->SetInputSize(sw, sh);

    if (rcas)
    {
      if (!m_rcas)
      {
        auto shader = std::make_unique<DVFilterShaders::FSR1FilterShader>(true);
        if (!shader->CompileAndLink())
          return false;
        m_rcas = std::move(shader);
      }
      allocation.w = std::lround(target.crop.x1 - target.crop.x0);
      allocation.h = std::lround(target.crop.y1 - target.crop.y0);
      if (!pl_tex_recreate(m_gpu, &m_easu, &allocation))
        return false;
      GLuint scratchFbo{};
      const auto scratch = pl_opengl_unwrap(m_gpu, m_easu, nullptr, nullptr, &scratchFbo);
      const GLfloat easu[] = {-1,-1,0,u0,y0, 1,-1,0,u1,y0, -1,1,0,u0,y1, 1,1,0,u1,y1};
      const GLfloat sharp[] = {x0,top,0,0,0, x1,top,0,1,0, x0,bottom,0,0,1, x1,bottom,0,1,1};
      if (!scratch || !scratchFbo ||
          !Draw(*m_shader, input, scratchFbo, allocation.w, allocation.h, sw, sh, GL_NEAREST, easu) ||
          !Draw(*m_rcas, scratch, fbo, width, height, allocation.w, allocation.h, GL_NEAREST, sharp))
        return false;
    }
    else
    {
      const GLfloat vertices[] = {
          x0,top,0,u0,y0, x1,top,0,u1,y0, x0,bottom,0,u0,y1, x1,bottom,0,u1,y1};
      const GLint filter = method == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
      if (!Draw(*m_shader, input, fbo, width, height, sw, sh, filter, vertices))
        return false;
    }
    if (enlarging)
      m_upscaler = m_method;
    return true;
  }

  ESCALINGMETHOD m_fallback{VS_SCALINGMETHOD_MAX};
  bool m_tryFallback{false};
  uint64_t m_stream{};
  int m_upscaler{-1};
  bool m_exact{true};
  pl_gpu m_gpu{};
  pl_log m_log{};
  pl_tex m_texture{}, m_easu{};
  std::array<pl_tex, 2> m_adapted{};
  pl_renderer m_hookRenderer{};
  pl_opengl m_externalGL{};
  pl_renderer m_externalRenderer{};
  pl_log m_externalLog{};
  std::atomic<unsigned> m_externalMessages{};
  std::array<pl_tex, 2> m_externalAdapted{};
  std::vector<const pl_hook*> m_hooks;
  std::optional<KODI::VIDEO::UPSCALER::ExternalKey> m_externalKey;
  KODI::VIDEO::UPSCALER::ExternalPasses m_externalPasses;
  bool m_reported{};
  bool m_referenceCoefficients{};
  ESCALINGMETHOD m_hookMethod{VS_SCALINGMETHOD_MAX};
  std::unique_ptr<DVFilterShaders::FSR1FilterShader> m_rcas;
  GLuint m_vao{}, m_vertices{}, m_sampler{};
  ESCALINGMETHOD m_method{VS_SCALINGMETHOD_LINEAR}, m_compiledMethod{VS_SCALINGMETHOD_MAX};
  std::unique_ptr<DVFilterShaders::BaseVideoFilterShader> m_shader;
};

#ifdef CB1_HAS_HDR10_AI
struct GuidedPilot
{
  enum class Stage { Create, Correct, Submit, Collect, Decide, Retire };
  Stage stage{Stage::Create};
  uint64_t token{}, deadline{}, progressPage{}, gpuNs{}, hostNs{};
  CB1::GuidedPilotEvidence evidence;
  HDR10AISource model;
  std::optional<CB1::Processing::Config> curve;
  cb1_hdr10_ai_curve* scratch{};
  const pl_frame* corrected{};
  std::optional<CDVBridgeGLES::Layer> source;
  GLsync fence{};
  GLuint marks[4]{};
#if defined(HAS_GL)
  PFNGLQUERYCOUNTERPROC mark{};
  PFNGLGETQUERYOBJECTUI64VPROC readMark{};
#else
  PFNGLQUERYCOUNTEREXTPROC mark{};
  PFNGLGETQUERYOBJECTUI64VEXTPROC readMark{};
#endif

  void Timers(pl_opengl gl)
  {
#if defined(HAS_GL)
    // Desktop GL has timer queries in core 3.3 (ARB_timer_query), without a disjoint state.
    if (!pl_opengl_has_ext(gl,"GL_ARB_timer_query") && (gl->major < 3 || (gl->major == 3 && gl->minor < 3)))
      return;
    mark = reinterpret_cast<PFNGLQUERYCOUNTERPROC>(eglGetProcAddress("glQueryCounter"));
    readMark = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VPROC>(eglGetProcAddress("glGetQueryObjectui64v"));
    if (!mark || !readMark) return;
    glGenQueries(4,marks);
#else
    if (!pl_opengl_has_ext(gl,"GL_EXT_disjoint_timer_query")) return;
    mark = reinterpret_cast<PFNGLQUERYCOUNTEREXTPROC>(eglGetProcAddress("glQueryCounterEXT"));
    readMark = reinterpret_cast<PFNGLGETQUERYOBJECTUI64VEXTPROC>(eglGetProcAddress("glGetQueryObjectui64vEXT"));
    if (!mark || !readMark) return;
    glGenQueries(4,marks);
    GLboolean disjoint{};
    glGetBooleanv(GL_GPU_DISJOINT_EXT,&disjoint);
#endif
  }
  void Stamp(unsigned index) const
  {
#if defined(HAS_GL)
    if (marks[0]) mark(marks[index],GL_TIMESTAMP);
#else
    if (marks[0]) mark(marks[index],GL_TIMESTAMP_EXT);
#endif
  }
  uint64_t GpuTime() const
  {
    if (!marks[0]) return 0;
#if !defined(HAS_GL)
    GLboolean disjoint{};
    glGetBooleanv(GL_GPU_DISJOINT_EXT,&disjoint);
    if (disjoint) return 0;
#endif
    GLuint64EXT times[4]{};
    for (unsigned i=0;i<4;++i)
    {
      GLuint ready{};
      glGetQueryObjectuiv(marks[i],GL_QUERY_RESULT_AVAILABLE,&ready);
      if (!ready) return 0;
      readMark(marks[i],GL_QUERY_RESULT,&times[i]);
    }
    if (times[1]<times[0] || times[3]<times[2]) return 0;
    return times[1]-times[0] + times[3]-times[2];
  }
  ~GuidedPilot()
  {
    if (marks[0]) glDeleteQueries(4,marks);
    model.ReleaseRetired();
    cb1_hdr10_ai_curve_destroy(&scratch);
  }
};
#endif

struct CDVBridgeGLES::Context::State
{
  pl_opengl gl{};
  std::unique_ptr<DVNativeScaler> spatial;
  pl_log log{};
  dvbridge_shader_cache* shaderCache{};
  dvbridge_retirement_owner* owner{};
  struct SourceUse
  {
    GLsync fence{};
    std::vector<std::shared_ptr<void>> leases;
  };
  std::deque<SourceUse> inFlight;
  bool attached{}, quarantined{};
  uint64_t preparationStream{};
  bool asyncPreparation{};
  uint64_t felVppStream{};
  bool felVppEnabled{};
  std::vector<std::shared_ptr<void>> foreign;
#ifdef CB1_HAS_HDR10_AI
  std::unique_ptr<GuidedPilot> guidedPilot;
  CB1::GeneratedCurveAdmission aiAdmission;
  std::array<int,12> aiAdmissionFormat{};
  uint64_t aiAdmissionStream{}, aiAdmissionSelection{};
  uint64_t aiLastPresentedStream{}, aiLastPresentedSelection{};
  std::unique_ptr<HDR10AISource> ai;
  struct NextHDR10AI
  {
    Layer layer;
    DVBRIDGE::SourceBinding head;
    DVBRIDGE::OutputPreferences preferences;
  };
  std::optional<NextHDR10AI> aiNext;
  bool aiNextFailed{};
  GLsync aiFence{};
  bool aiStopping{};
  uint64_t aiFencedSubmission{};
  std::optional<CB1::Processing::Config> aiCurve;
  std::string aiCurveName;
  cb1_hdr10_ai_curve* aiCurveScratch{};
  struct AICurveSnapshot
  {
    DVBRIDGE::SourceBinding binding;
    uint64_t generation, sourceSerial;
    double pts;
    cb1_hdr10_ai_scene scene{};
  };
  std::deque<AICurveSnapshot> aiCurveSnapshots;
  std::optional<AICurveSnapshot> aiPresentedScene;
  uint64_t aiCurveGeneration{};
  uint64_t aiSceneEpoch{};
  std::optional<CB1::ToneCurves::CurveCircuit> aiCurveCircuit;
  std::shared_ptr<void> aiCurveLease;
#endif
};

CDVBridgeGLES::Context::Context() : m_state(std::make_unique<State>()) {}

CDVBridgeGLES::Context::~Context()
{
  if (!Close())
  {
    // Native window teardown retains the matching EGL/GBM/DRM ownership too.
    // Never reclaim foreign imports or the borrowed GPU after refused retirement.
    // Reachable process-lifetime quarantine, never a replacement allocation loop.
    m_stranded = m_state.release();
  }
}

bool CDVBridgeGLES::Context::Initialize(bool allowSoftware)
{
  ClearInheritedGLErrors();
  if (m_state->gl) return !m_state->quarantined;
  if (NewContextBlocked()) return false;
  pl_opengl_params params{};
  params.get_proc_addr = reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress);
  params.egl_display = eglGetCurrentDisplay();
  params.egl_context = eglGetCurrentContext();
  params.allow_software = allowSoftware;
  if (params.egl_context == EGL_NO_CONTEXT) return false;
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    static std::once_flag versions;
    std::call_once(versions, [] {
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge build: Kodi=28ea2eac1eb7af8fdcbd2672d933ce87f594be79 cb1=b852bd0b5e4c1422e0aa5e005520bca765dcb00a FFmpeg={} libplacebo_api={}",
          av_version_info(), PL_API_VER);
    });
    pl_log_params logging{};
    logging.log_cb = BackendLog; logging.log_level = PL_LOG_ERR;
    m_state->log = pl_log_create(PL_API_VER, &logging);
  }
  m_state->gl = pl_opengl_create(m_state->log, &params);
  if (!m_state->gl) return false;
  const auto* vendor = glGetString(GL_VENDOR);
  const auto* renderer = glGetString(GL_RENDERER);
  const auto* version = glGetString(GL_VERSION);
  if (vendor && renderer && version)
  {
    const std::string identity = std::string(reinterpret_cast<const char*>(vendor)) + '\n' +
        reinterpret_cast<const char*>(renderer) + '\n' + reinterpret_cast<const char*>(version) +
        '\n' + CSysInfo::GetOsPrettyNameWithVersion() + '\n' + pl_version();
    const auto folder = CSpecialProtocol::TranslatePath("special://temp/cb1-programs/");
    std::error_code error;
    std::filesystem::create_directories(folder,error);
    const auto path = folder + StringUtils::Format("programs-{:08x}.plcache",Crc32::Compute(identity));
    m_state->shaderCache = dvbridge_shader_cache_open(path.c_str(),32 * 1024 * 1024,m_state->log);
    if (m_state->shaderCache)
    {
      pl_gpu_set_cache(m_state->gl->gpu,dvbridge_shader_cache_get(m_state->shaderCache));
      DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 shader cache: loaded={} api={}",
          dvbridge_shader_cache_loaded(m_state->shaderCache),PL_API_VER);
    }
  }
  m_state->owner = dvbridge_retirement_owner_create(m_state->gl->gpu);
  return m_state->owner != nullptr;
}

const char* CDVBridgeGLES::Context::AttachRefusal() const
{
  if (m_state->quarantined) return "context-quarantined";
  if (!m_state->inFlight.empty()) return "context-in-flight";
  if (m_state->gl && pl_gpu_is_failed(m_state->gl->gpu)) return "context-gpu-failed";
  return "renderer-create";
}

dvbridge_renderer* CDVBridgeGLES::Context::Attach()
{
  ClearInheritedGLErrors();
  if (m_state->quarantined || !m_state->inFlight.empty()) return nullptr;
  auto* renderer = dvbridge_renderer_create_with_owner(m_state->owner);
  if (renderer)
  {
    if (!m_state->spatial) m_state->spatial = std::make_unique<DVNativeScaler>(m_state->gl->gpu, m_state->log);
    dvbridge_renderer_set_spatial_fit(renderer, DVNativeScaler::Fit, m_state->spatial.get());
    m_state->attached = true;
  }
  return renderer;
}

void CDVBridgeGLES::Context::Detach(dvbridge_renderer* renderer)
{
  ClearInheritedGLErrors();
#ifdef CB1_HAS_HDR10_AI
  ClearNextHDR10AI();
#endif
  dvbridge_renderer_destroy(renderer);
  if (m_state->shaderCache && dvbridge_shader_cache_save(m_state->shaderCache) < 0)
    DVBRIDGE::DiagnosticLog(LOGWARNING,"CB1 shader cache: save failed; normal compilation remains available");
  m_state->attached = false;
}

dvbridge_dv_policy_status CDVBridgeGLES::Context::Poll(bool allowAhead)
{
  if (m_state->quarantined) return DVBRIDGE_DV_FAILED;
  while (!m_state->inFlight.empty())
  {
    const auto& use = m_state->inFlight.front();
    const auto status = glClientWaitSync(use.fence, 0, 0);
    if (status == GL_TIMEOUT_EXPIRED)
      return allowAhead && m_state->attached && m_state->foreign.empty() &&
          m_state->inFlight.size() < 2 ? DVBRIDGE_DV_IDLE : DVBRIDGE_DV_BUSY;
    if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
    {
      m_state->quarantined = true;
      return DVBRIDGE_DV_FAILED;
    }
    glDeleteSync(use.fence);
    m_state->inFlight.pop_front();
  }
#ifdef CB1_HAS_HDR10_AI
  if (!m_state->attached && m_state->guidedPilot)
  {
    m_state->guidedPilot->stage=GuidedPilot::Stage::Retire;
    if (!RetireGuidedPilot()) return Quarantined() ? DVBRIDGE_DV_FAILED : DVBRIDGE_DV_BUSY;
  }
#endif
  if (m_state->attached) return DVBRIDGE_DV_IDLE;
#ifdef CB1_HAS_HDR10_AI
  if (m_state->aiFence)
  {
    const auto status = glClientWaitSync(m_state->aiFence, 0, 0);
    if (status == GL_TIMEOUT_EXPIRED) return DVBRIDGE_DV_BUSY;
    if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
    {
      m_state->quarantined = true;
      return DVBRIDGE_DV_FAILED;
    }
    glDeleteSync(m_state->aiFence); m_state->aiFence = nullptr;
    m_state->aiCurveLease.reset();
  }
#endif
  const auto status = dvbridge_retirement_owner_poll(m_state->owner);
  if (status == DVBRIDGE_DV_FAILED) m_state->quarantined = true;
  if (status == DVBRIDGE_DV_IDLE) SourceReadComplete();
  return status;
}

bool CDVBridgeGLES::Context::Close()
{
#ifdef CB1_HAS_HDR10_AI
  ClearNextHDR10AI();
#endif
#ifdef CB1_HAS_HDR10_AI
  if (m_state->guidedPilot)
  {
    m_state->guidedPilot->stage=GuidedPilot::Stage::Retire;
    if (!RetireGuidedPilot()) return false;
  }
  if (m_state->aiFence) return false;
#endif
  if (m_state->quarantined || !m_state->inFlight.empty() || m_state->attached ||
      !dvbridge_retirement_owner_destroy(&m_state->owner)) return false;
  SourceReadComplete();
#ifdef CB1_HAS_HDR10_AI
  if (m_state->ai) m_state->ai->ReleaseRetired();
  m_state->ai.reset();
  m_state->aiCurveLease.reset();
  cb1_hdr10_ai_curve_destroy(&m_state->aiCurveScratch);
#endif
  if (m_state->shaderCache) dvbridge_shader_cache_save(m_state->shaderCache);
  m_state->spatial.reset();
  pl_opengl_destroy(&m_state->gl);
  dvbridge_shader_cache_close(m_state->shaderCache); m_state->shaderCache = nullptr;
  pl_log_destroy(&m_state->log);
  return true;
}
bool CDVBridgeGLES::Context::Quarantined() const { return m_state->quarantined; }
bool CDVBridgeGLES::Context::AsyncPreparationConfigured() const
{
  return m_state->preparationStream && m_state->asyncPreparation;
}
bool CDVBridgeGLES::Context::AsyncPreparation(uint64_t stream)
{
  if (stream && stream != m_state->preparationStream)
  {
    m_state->preparationStream = stream;
    m_state->asyncPreparation = true;
  }
  return stream && m_state->asyncPreparation;
}
bool CDVBridgeGLES::Context::FELHardwareUpscaling(uint64_t stream)
{
  if (stream && stream != m_state->felVppStream)
  {
    m_state->felVppStream = stream;
    m_state->felVppEnabled = DVBRIDGE::FELHardwareUpscalingEnabled();
  }
  return stream && m_state->felVppEnabled;
}
void CDVBridgeGLES::Context::SetSpatialMethod(ESCALINGMETHOD method,
                                            ESCALINGMETHOD fallback,
                                            bool exact,
                                            uint64_t stream)
{
  if (m_state->spatial)
    m_state->spatial->SetMethod(method, fallback, exact, stream);
}
int CDVBridgeGLES::Context::Upscaler() const
{
  return m_state->spatial ? m_state->spatial->Upscaler() : -1;
}

pl_opengl CDVBridgeGLES::Context::GL() const { return m_state->gl; }
pl_log CDVBridgeGLES::Context::Log() const { return m_state->log; }
void CDVBridgeGLES::Context::Retain(std::shared_ptr<void> base, std::shared_ptr<void> enhancement)
{
  m_state->foreign = {std::move(base), std::move(enhancement)};
}
void CDVBridgeGLES::Context::SourceReadComplete() { m_state->foreign.clear(); }
bool CDVBridgeGLES::Context::FenceLastUse()
{
  ClearInheritedGLErrors();
  if (m_state->quarantined) return false;
  auto fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
  glFlush();
  if (!fence || glGetError() != GL_NO_ERROR)
  {
    m_state->quarantined = true;
    return false;
  }
  if (m_state->foreign.empty() && !m_state->inFlight.empty())
  {
    // Ordered GL commands extend the latest use without adding a third batch.
    glDeleteSync(m_state->inFlight.back().fence);
    m_state->inFlight.back().fence = fence;
  }
  else if (m_state->inFlight.size() < 2)
    m_state->inFlight.push_back({fence,std::move(m_state->foreign)});
  else
  {
    glDeleteSync(fence);
    m_state->quarantined = true;
    return false;
  }
  return true;
}

#ifdef CB1_HAS_HDR10_AI
HDR10AISource& CDVBridgeGLES::Context::HDR10AI()
{
  if (!m_state->ai) m_state->ai = std::make_unique<HDR10AISource>();
  return *m_state->ai;
}

bool CDVBridgeGLES::Context::FenceHDR10AIUse(bool force)
{
  ClearInheritedGLErrors();
  if (m_state->quarantined) return false;
  const auto submission = HDR10AI().Metrics().gpu_submissions;
  if (!force && (!submission || submission == m_state->aiFencedSubmission)) return true;
  auto fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
  glFlush();
  if (!fence || glGetError() != GL_NO_ERROR)
  {
    m_state->quarantined = true;
    return false;
  }
  if (m_state->aiFence) glDeleteSync(m_state->aiFence);
  m_state->aiFence = fence;
  m_state->aiFencedSubmission = submission;
  return true;
}

namespace
{
uint64_t AdmissionNow()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

auto AdmissionFormat(const CDVBridgeGLES::Layer& layer, const dvbridge_geometry& g)
{
  // Crop and placement are already constrained by reference_curve_geometry_supported.
  return std::array<int,12>{int(layer.layout),layer.width,layer.height,int(layer.chromaLocation),
      int(layer.scalingMethod),int(layer.autoScalingMethod),g.x,g.y,g.width,g.height,g.target_width,g.target_height};
}
}

CB1::GeneratedCurveAdmission& CDVBridgeGLES::Context::GeneratedAdmission()
{
  return m_state->aiAdmission;
}

bool CDVBridgeGLES::Context::GeneratedCurveUnpresented(uint64_t generation, uint64_t selection) const
{
  return generation && selection && m_state->aiAdmission.phase != CB1::GeneratedCurveAdmission::Phase::Off &&
      generation == m_state->aiCurveGeneration && selection == m_state->aiAdmissionSelection &&
      (m_state->aiLastPresentedStream != m_state->aiAdmissionStream ||
       m_state->aiLastPresentedSelection != selection);
}

void CDVBridgeGLES::Context::GeneratedCurvePresented(uint64_t stream, uint64_t selection)
{
  if (stream == m_state->aiAdmissionStream && selection == m_state->aiAdmissionSelection &&
      m_state->aiAdmission.phase == CB1::GeneratedCurveAdmission::Phase::Admitted)
  {
    m_state->aiLastPresentedStream = stream;
    m_state->aiLastPresentedSelection = selection;
  }
}

bool CDVBridgeGLES::Context::StopHDR10AI()
{
  ClearNextHDR10AI();
  m_state->aiNextFailed = false;
  if (!m_state->ai) return true;
  if (!m_state->aiStopping)
  {
    if (!FenceLastUse()) return false;
    m_state->aiStopping=true;
  }
  if (Poll()!=DVBRIDGE_DV_IDLE) return false;
  // The stop fence covers all analysis commands before releasing their lease.
  if (m_state->aiFence) glDeleteSync(m_state->aiFence);
  m_state->aiFence=nullptr;
  m_state->aiFencedSubmission=0;
  m_state->ai->ReleaseRetired();
  m_state->ai.reset();m_state->aiStopping=false;
  m_state->aiCurveLease.reset();
  m_state->aiCurve.reset();
  m_state->aiCurveSnapshots.clear();
  m_state->aiPresentedScene.reset();
  cb1_hdr10_ai_curve_destroy(&m_state->aiCurveScratch);
  m_state->aiAdmission = {};
  m_state->aiCurveGeneration=0;
  m_state->aiCurveCircuit.reset();
  m_state->aiCurveName.clear();
  return true;
}

namespace
{
// HDR10 ingress reconstructs its own coded grid; imported planes remain unshifted.
void HDR10Color(pl_frame& frame, const CDVBridgeGLES::Layer& layer)
{
  frame.repr.sys = PL_COLOR_SYSTEM_BT_2020_NC;
  frame.repr.levels = layer.fullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
  frame.color.primaries = PL_COLOR_PRIM_BT_2020;
  frame.color.transfer = layer.hlg ? PL_COLOR_TRC_HLG : PL_COLOR_TRC_PQ;
  frame.color.hdr = layer.hdr;
}
}

bool CDVBridgeGLES::Context::HasGuidedPilot() const
{
  return bool(m_state->guidedPilot);
}

bool CDVBridgeGLES::Context::RetireGuidedPilot()
{
  auto& active=m_state->guidedPilot;
  if (!active) return true;
  if (Quarantined()) return false;
  if (active->fence)
  {
    const auto ready=glClientWaitSync(active->fence,0,0);
    if (ready==GL_TIMEOUT_EXPIRED) return false;
    if (ready!=GL_ALREADY_SIGNALED && ready!=GL_CONDITION_SATISFIED)
    {
      m_state->quarantined=true;
      return false;
    }
    glDeleteSync(active->fence);
    active->fence=nullptr;
  }
  if (active->stage==GuidedPilot::Stage::Retire)
    active.reset();
  return true;
}

void CDVBridgeGLES::Context::PollGuidedPilot(bool playing)
{
  if (!m_state->guidedPilot) return;
  auto& p=*m_state->guidedPilot;
  if (p.stage!=GuidedPilot::Stage::Retire)
  {
    const auto request=DVBRIDGE::GetDeferredGuidedCurve();
    if (!request || request->token!=p.token || !playing || AdmissionNow()>=p.deadline)
    {
      if (DVBRIDGE::FinishDeferredGuidedCurve(p.token,false))
        CLog::Log(LOGINFO,"CB1 guided pilot interrupted: token={} reason={}",p.token,
                  playing ? "expired" : "playback-change");
      p.stage=GuidedPilot::Stage::Retire;
    }
  }
  RetireGuidedPilot();
}

void CDVBridgeGLES::Context::GuidedPilotPage(const DVBRIDGE::GeneratedCurveSelection& owner,
    uint64_t picture, uint64_t period, const Layer* layer, const char* bundle)
{
  using namespace CB1::ToneCurves;
  using Stage=GuidedPilot::Stage;
  if (!picture) return;
  const auto request=DVBRIDGE::GetDeferredGuidedCurve();
  if (!request || request->previous!=owner) return;
  if (!m_state->gl || Quarantined() || ActiveHDR10AICurve() ||
      !m_state->ai || !m_state->ai->MetadataOnly())
  {
    const bool handoff=m_state->gl && !Quarantined() && !ActiveHDR10AICurve();
    if (DVBRIDGE::FinishDeferredGuidedCurve(request->token,handoff))
      CLog::Log(LOGINFO,"CB1 guided pilot bypass: token={} R4={} reason=ineligible-A",request->token,handoff);
    return;
  }
  if (!m_state->guidedPilot)
  {
    m_state->guidedPilot=std::make_unique<GuidedPilot>();
    auto& p=*m_state->guidedPilot;
    p.token=request->token;
    p.evidence.period=period;
    p.deadline=AdmissionNow()+2000000000;
  }
  auto& p=*m_state->guidedPilot;
  if (p.token!=request->token || p.stage==Stage::Retire || picture<=p.progressPage) return;
  p.progressPage=picture;
  auto finish=[&](bool promote,const char* why) {
    if (DVBRIDGE::FinishDeferredGuidedCurve(p.token,promote))
    {
      CLog::Log(LOGINFO,"CB1 guided pilot {}: token={} reason={} samples={} lost={} gpu_ns={} host_ns={} A={} picture={}",
                promote ? "handoff" : "stopped",p.token,why,p.evidence.samples,p.evidence.lost,
                p.gpuNs,p.hostNs,owner.revision,picture);
      if (!promote)
      {
        const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
        CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,strings.Get(42625),strings.Get(42627));
      }
    }
    p.stage=Stage::Retire;
  };
  if (period<1000000 || period>100000000 || p.evidence.period!=period)
  {
    finish(false,"period-changed");
    return;
  }
  if (p.evidence.Page(picture))
  {
    finish(false,"A-source-gaps");
    return;
  }
  if (!RetireGuidedPilot()) return;
  auto prefs=DVBRIDGE::FrameOutputSettings(true,false);
  if (prefs.revision!=owner.revision) return;
  const auto circuit=CurveCircuit::Hdr10PlusToDv;
  prefs.curveChoices[static_cast<size_t>(circuit)]=request->profile;
  auto configured=[&]() {
    auto config=BaseCurveConfig(true,true,prefs);
    config.target_nits=10000;
    std::string name;
    return RunningCurves::Get().ConfiguredCurve(circuit,config,prefs,name);
  };
  if (p.stage==Stage::Decide)
  {
    p.gpuNs=p.GpuTime();
    const bool slow=p.evidence.Sample(p.gpuNs,p.hostNs);
    CLog::Log(LOGINFO,"CB1 guided pilot sample: token={} sample={} gpu_ns={} host_ns={} lost={}",
              p.token,p.evidence.samples,p.gpuNs,p.hostNs,p.evidence.lost);
    if (p.evidence.samples>=2)
    {
      const auto current=configured();
      if (!current || current->profile_id!=request->profile || current->profile_revision!=request->profileRevision)
        finish(false,"profile-changed");
      else
        finish(!slow,slow ? "repeated-service" : "R4-required");
    }
    else
    {
      p.source.reset();
      p.corrected=nullptr;
      p.hostNs=0;
      p.stage=Stage::Correct;
    }
    return;
  }
  if (p.stage==Stage::Create || p.stage==Stage::Correct)
  {
    if (!layer || layer->binding.stream!=owner.stream || layer->binding.revision!=owner.sourceRevision ||
        layer->binding.picture!=picture || layer->sourceInfo.informationGeneration!=owner.generation ||
        !layer->generatedCurveSource || layer->sourceInfo.profile || !layer->hdr10PlusSource || layer->hlg ||
        !layer->lease || !DVBRIDGE::HDR10PlusDVSnapshotMatches(layer->sourceSideData,layer->binding,
            layer->binding,owner.generation,layer->sourceSerial,true) ||
        layer->sourceSideData->HDR10Plus()->num_windows!=1)
      return;
  }
  cb1_ai_status status=CB1_AI_READY;
  const auto start=AdmissionNow();
  if (p.stage==Stage::Create)
  {
    p.curve=configured();
    if (!p.curve || p.curve->profile_id!=request->profile ||
        p.curve->profile_revision!=request->profileRevision)
    {
      finish(false,"profile");
      return;
    }
    if (cb1_hdr10_ai_curve_identity(&*p.curve))
    {
      finish(true,"identity-R4");
      return;
    }
    p.Timers(m_state->gl);
    status=p.model.Begin(m_state->gl->gpu,bundle,prefs,layer->binding,layer->pts,
                         DVBRIDGE::DiagnosticNowMs(),true,false);
    p.stage=Stage::Correct;
  }
  else if (p.stage==Stage::Correct)
  {
    p.source=*layer;
    dvbridge_gl_frame imported{};
    if (!dvbridge_gl_frame_import(&imported,m_state->gl->gpu,layer->layout,layer->width,layer->height,layer->planes))
    {
      finish(false,"import");
      return;
    }
    HDR10Color(imported.frame,*layer);
    p.Stamp(0);
    p.corrected=cb1_hdr10_ai_curve_render(&p.scratch,m_state->gl->gpu,&imported.frame,
        SourceChroma(layer->chromaLocation,layer->sourceInfo.profile),&*p.curve);
    p.Stamp(1);
    dvbridge_gl_frame_release(&imported);
    p.hostNs=AdmissionNow()-start;
    status=p.corrected ? CB1_AI_READY : CB1_AI_INCOMPATIBLE;
    p.stage=Stage::Submit;
  }
  else if (p.stage==Stage::Submit)
  {
    const auto& src=*p.source;
    const std::shared_ptr<const AVDynamicHDRPlus> metadata(src.sourceSideData,src.sourceSideData->HDR10Plus());
    p.Stamp(2);
    status=p.model.Submit(p.corrected,src.binding,src.pts,src.lease,metadata,src.sourceSerial);
    p.Stamp(3);
    p.hostNs+=AdmissionNow()-start;
    p.stage=Stage::Collect;
  }
  else
  {
    status=p.model.Collect();
    if (status==CB1_AI_READY && p.model.LastSubmitted()==p.source->binding.picture)
      p.stage=Stage::Decide;
  }
  // Collect can launch a follow-up reduction. Cover every command before releasing the source.
  p.fence=glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
  glFlush();
  if (!p.fence)
  {
    m_state->quarantined=true;
    finish(false,"gpu-fence");
  }
  else if (status!=CB1_AI_READY && status!=CB1_AI_PENDING)
    finish(false,"analysis-error");
}

cb1_ai_status CDVBridgeGLES::Context::BeginHDR10AI(const char* bundle,
    const DVBRIDGE::OutputPreferences& preferences, DVBRIDGE::SourceBinding binding,
    double pts, uint64_t now, bool buffered)
{
  ClearNextHDR10AI();
  m_state->aiNextFailed = false;
  return m_state->gl && !Quarantined() ?
      HDR10AI().Begin(m_state->gl->gpu,bundle,preferences,binding,pts,now,buffered) :
      HDR10AI().RecordStatus("analysis-context",CB1_AI_INCOMPATIBLE);
}

const CB1::Processing::Config* CDVBridgeGLES::Context::ActiveHDR10AICurve() const
{
  return m_state->aiCurve ? &*m_state->aiCurve : nullptr;
}

std::string_view CDVBridgeGLES::Context::ActiveHDR10AICurveName() const
{
  return m_state->aiCurveName;
}

bool CDVBridgeGLES::Context::HDR10AICurveSourceMatches(const Layer& base) const
{
  return base.generatedCurveSource && base.sourceInfo.informationGeneration &&
      base.sourceInfo.informationGeneration==m_state->aiCurveGeneration &&
      !base.sourceInfo.profile && !base.sdrInput && m_state->aiCurveCircuit &&
      CB1::ToneCurves::GeneratedDVCircuit(base.hdr10PlusSource,base.hlg,
          base.hdr10PlusSource ? DVBRIDGE::HDR10SourceMode::HDR10PlusDV : DVBRIDGE::HDR10SourceMode::ReferenceDV)
          ==m_state->aiCurveCircuit;
}
const pl_frame* CDVBridgeGLES::Context::CorrectHDR10AI(const Layer& base,
    const pl_frame& source, bool analyse)
{
  const auto* curve=ActiveHDR10AICurve();
  if (!curve) return &source;
  if (!HDR10AICurveSourceMatches(base))
    return nullptr;
  const auto chroma = SourceChroma(base.chromaLocation,base.sourceInfo.profile);
  if (!pl_cb1_dynamic_mapping(curve->hdr_mapping.mode))
    return cb1_hdr10_ai_curve_render(&m_state->aiCurveScratch,m_state->gl->gpu,&source,chroma,curve);

  auto& snapshots=m_state->aiCurveSnapshots;
  const auto matches=[&](const State::AICurveSnapshot& entry) {
    return entry.binding==base.binding && entry.generation==base.sourceInfo.informationGeneration &&
        entry.sourceSerial==base.sourceSerial && entry.pts==base.pts;
  };
  const auto found=std::ranges::find_if(snapshots,matches);
  if (found==snapshots.end() && !analyse &&
      (!m_state->aiPresentedScene || !matches(*m_state->aiPresentedScene)))
    return nullptr;

  const bool needsSample=found==snapshots.end() && analyse;
  auto snapshot = found!=snapshots.end() ? *found : needsSample ?
      State::AICurveSnapshot{base.binding,base.sourceInfo.informationGeneration,base.sourceSerial,base.pts} :
      *m_state->aiPresentedScene;
  const auto* corrected=cb1_hdr10_ai_curve_render_frame(&m_state->aiCurveScratch,
      m_state->gl->gpu,&source,chroma,curve,&snapshot.scene,m_state->aiSceneEpoch,needsSample,base.pts);
  if (!corrected)
    return nullptr;
  if (needsSample)
  {
    if (snapshots.size()>=256)
      snapshots.pop_front();
    snapshots.push_back(snapshot);
  }
  if (!analyse)
  {
    m_state->aiPresentedScene=snapshot;
    while (!snapshots.empty() && snapshots.front().binding.picture < base.binding.picture)
      snapshots.pop_front();
  }
  return corrected;
}

std::array<float, 3> CDVBridgeGLES::Context::HDR10AIPresentedScene(DVBRIDGE::SourceBinding binding) const
{
  const auto& scene=m_state->aiPresentedScene;
  if (!scene || !(scene->binding==binding))
    return {};
  return {scene->scene.peak,scene->scene.mastering_peak,scene->scene.average};
}

cb1_ai_status CDVBridgeGLES::Context::AnalyseHDR10AI(const Layer& base)
{
  if (!m_state->gl || Quarantined())
    return HDR10AI().RecordStatus("analysis-context",CB1_AI_INVALID);
  if (!base.lease) return HDR10AI().RecordStatus("source-lease",CB1_AI_INVALID);
  const auto collected = HDR10AI().Collect();
  if (!FenceHDR10AIUse()) return HDR10AI().RecordStatus("analysis-fence",CB1_AI_INVALID);
  if (collected != CB1_AI_READY) return collected;
  auto& admission = m_state->aiAdmission;
  if (admission.phase == CB1::GeneratedCurveAdmission::Phase::Prime)
  {
    const uint64_t stamp = AdmissionNow();
    admission.Completed(HDR10AI().LastSubmitted(),stamp);
    if (!admission.cadence) admission.Submit(base.binding.picture,stamp);
  }
  dvbridge_gl_frame imported{};
  if (!dvbridge_gl_frame_import(&imported,m_state->gl->gpu,base.layout,base.width,base.height,base.planes))
    return HDR10AI().RecordStatus("analysis-import",CB1_AI_INCOMPATIBLE);
  HDR10Color(imported.frame,base);
  const auto* curve=ActiveHDR10AICurve();
  const bool adjusted=curve && !cb1_hdr10_ai_curve_identity(curve);
  std::shared_ptr<const AVDynamicHDRPlus> metadata;
  if (adjusted && base.hdr10PlusSource)
  {
    if (!DVBRIDGE::HDR10PlusDVSnapshotMatches(base.sourceSideData,base.binding,base.binding,
        base.sourceInfo.informationGeneration,base.sourceSerial,true) ||
        base.sourceSideData->HDR10Plus()->num_windows!=1)
    {
      dvbridge_gl_frame_release(&imported);
      return HDR10AI().RecordStatus("curve-guidance-snapshot",CB1_AI_INCOMPATIBLE);
    }
    metadata=std::shared_ptr<const AVDynamicHDRPlus>(base.sourceSideData,base.sourceSideData->HDR10Plus());
  }
  if (adjusted && m_state->aiCurveLease)
  {
    const auto wait=m_state->aiFence ? glClientWaitSync(m_state->aiFence,0,0) : GL_ALREADY_SIGNALED;
    if (wait!=GL_ALREADY_SIGNALED && wait!=GL_CONDITION_SATISFIED)
    {
      dvbridge_gl_frame_release(&imported);
      if (wait==GL_TIMEOUT_EXPIRED) return CB1_AI_PENDING;
      m_state->quarantined=true;
      return HDR10AI().RecordStatus("curve-analysis-fence",CB1_AI_INVALID);
    }
    m_state->aiCurveLease.reset();
  }
  if (adjusted) m_state->aiCurveLease=base.lease;
  const bool measureJob = admission.cadence && admission.phase == CB1::GeneratedCurveAdmission::Phase::Prime;
  const auto jobStart = measureJob ? AdmissionNow() : 0;
  const auto submissions = measureJob ? HDR10AI().Metrics().gpu_submissions : 0;
  const auto* frame=CorrectHDR10AI(base,imported.frame,true);
  const auto status=frame ? HDR10AI().Submit(frame,base.binding,base.pts,base.lease,metadata,base.sourceSerial) :
      HDR10AI().RecordStatus("curve-analysis-input",CB1_AI_INCOMPATIBLE);
  if (measureJob && (HDR10AI().Metrics().gpu_submissions != submissions ||
                     (status == CB1_AI_READY && HDR10AI().LastSubmitted() == base.binding.picture)))
    admission.Submit(base.binding.picture,jobStart);
  const bool fenced=FenceHDR10AIUse(adjusted);
  dvbridge_gl_frame_release(&imported);
  return fenced ? status : HDR10AI().RecordStatus("analysis-fence",CB1_AI_INVALID);
}

cb1_ai_status CDVBridgeGLES::BeginHDR10AI(const char* bundle,
    const DVBRIDGE::OutputPreferences& preferences, DVBRIDGE::SourceBinding binding,
    double pts, uint64_t now)
{
  return m_context ? m_context->BeginHDR10AI(bundle,preferences,binding,pts,now) : CB1_AI_INCOMPATIBLE;
}
cb1_ai_status CDVBridgeGLES::AnalyseHDR10AI(const Layer& base)
{
  return m_context ? m_context->AnalyseHDR10AI(base) : CB1_AI_INCOMPATIBLE;
}

cb1_ai_status CDVBridgeGLES::CollectHDR10AI()
{
  if (!m_context) return CB1_AI_INCOMPATIBLE;
  const auto status = m_context->HDR10AI().Collect();
  return m_context->FenceHDR10AIUse() ? status : CB1_AI_INCOMPATIBLE;
}
cb1_ai_status CDVBridgeGLES::SealHDR10AI(double pts)
{
  return m_context ? m_context->HDR10AI().Seal(pts) : CB1_AI_INCOMPATIBLE;
}
void CDVBridgeGLES::EndHDR10AI() { if (m_context) m_context->HDR10AI().End(); }
HDR10AISource::Decision CDVBridgeGLES::PredictHDR10AI(DVBRIDGE::SourceBinding binding,
    const DVBRIDGE::OutputPreferences& preferences, uint64_t now, cb1_ai_result* result)
{
  return m_context ? m_context->HDR10AI().Prediction(binding,preferences,now,result) :
      HDR10AISource::Decision::Native;
}
const std::optional<cb1_ai_result>& CDVBridgeGLES::CommittedHDR10AI() const
{
  return m_context->HDR10AI().Committed();
}

void CDVBridgeGLES::Context::ClearNextHDR10AI()
{
  m_state->aiNext.reset();
}

void CDVBridgeGLES::Context::AdvanceNextHDR10AI(DVBRIDGE::SourceBinding accepted,
    const DVBRIDGE::OutputPreferences& preferences)
{
  // One GUI-owned captured lease, consumed once. Never predict, drain, or wait here.
  auto next = std::move(m_state->aiNext);
  m_state->aiNext.reset();
  auto& source = HDR10AI();
  const auto collected = source.Collect();
  const bool fenced = FenceHDR10AIUse();
  if (!fenced) source.RecordStatus("analysis-fence",CB1_AI_INCOMPATIBLE);
  if (!fenced ||
      (collected != CB1_AI_READY && collected != CB1_AI_PENDING))
  {
    m_state->aiNextFailed = true;
    return;
  }
  if (!next || collected != CB1_AI_READY || m_state->aiStopping ||
      !source.Active() || source.ResetPending() ||
      accepted.stream != next->head.stream || accepted.picture != next->head.picture ||
      accepted.revision != next->head.revision ||
      preferences.revision != next->preferences.revision ||
      !preferences.SameValues(next->preferences) ||
      !source.Current(accepted,preferences) ||
      next->layer.binding.picture <= source.LastSubmitted())
    return;
  const auto status = AnalyseHDR10AI(next->layer);
  // The accepted current output cannot be undone by a future sample failure.
  // Preserve fatal analysis handling at the next queue preparation, without
  // charging a speculative job against the cumulative required-wait budget.
  if (status != CB1_AI_READY && status != CB1_AI_PENDING)
    m_state->aiNextFailed = true;
}

HDR10AISource::Decision CDVBridgeGLES::Context::PrepareHDR10AIQueue(
    std::span<const Layer> queue, const DVBRIDGE::OutputPreferences& preferences,
    const char* bundle, uint64_t now, bool end, cb1_ai_result* result, bool paused,
    uint64_t presentationDeadline, const dvbridge_geometry& geometry)
{
  using Decision = HDR10AISource::Decision;
  // Every GUI capture replaces or invalidates the sole unsubmitted boundary.
  ClearNextHDR10AI();
  if (preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::Native ||
      preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::SDR)
    return StopHDR10AI() ? Decision::Native : Decision::Wait;
  const bool retiring = m_state->aiStopping;
  if (retiring && !StopHDR10AI()) return Decision::Wait;
  if (queue.empty() || !result) return Decision::Ignore;
  // Retire completed RGB leases even while anticipation is incomplete.
  if (Poll() == DVBRIDGE_DV_FAILED)
  {
    HDR10AI().RecordStatus("rgb-retirement",CB1_AI_INCOMPATIBLE);
    return Decision::Native;
  }
  const auto started = std::chrono::steady_clock::now();
  const auto& head = queue.front();
  using namespace CB1::ToneCurves;
  std::optional<CB1::Processing::Config> curve;
  std::string curveName;
  const auto circuit=GeneratedDVCircuit(head.hdr10PlusSource,head.hlg,preferences.hdr10Source);
  if (circuit && !head.sdrInput && !head.sourceInfo.profile && HasCurveChoice(*circuit,preferences))
  {
    auto config=BaseCurveConfig(true,true,preferences);
    config.target_nits=10000;
    curve=RunningCurves::Get().ConfiguredCurve(*circuit,config,preferences,curveName);
    if (!curve || !head.generatedCurveSource || !head.sourceInfo.informationGeneration ||
        !dvbridge_reference_curve_geometry_supported(DVBRIDGE_MODE_STANDARD,geometry))
    {
      const auto requested=preferences.curveChoices[static_cast<size_t>(*circuit)];
      if (!head.sourceInfo.informationGeneration ||
          (DVBRIDGE::AwaitingCurveSwitch(preferences.revision) &&
           !DVBRIDGE::CurveSwitchMatches(head.sourceInfo.informationGeneration,preferences.revision,0,0) &&
           !DVBRIDGE::PermitInheritedCurveRefusal(head.sourceInfo.informationGeneration,preferences.revision,requested)))
      {
        HDR10AI().RecordStatus("curve-profile",CB1_AI_INCOMPATIBLE);
        return Decision::Native;
      }
      auto key=std::make_tuple(head.sourceInfo.informationGeneration,preferences.revision,requested);
      static thread_local decltype(key) reported{};
      if (reported!=key)
      {
        const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
        CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,strings.Get(42625),strings.Get(42627));
        reported=key;
      }
      curve.reset();
      curveName.clear();
    }
  }
  const auto* active=ActiveHDR10AICurve();
  const bool curveChanged=bool(curve)!=bool(active) ||
      (curve && active && (circuit!=m_state->aiCurveCircuit || head.sourceInfo.informationGeneration!=m_state->aiCurveGeneration ||
          curve->revision!=active->revision ||
          curve->profile_id!=active->profile_id || curve->profile_revision!=active->profile_revision));
  if (curveChanged && HDR10AI().Current(head.binding,preferences) &&
      !HDR10AI().ResetPending() && !StopHDR10AI()) return Decision::Wait;
  const bool buffered = end || queue.back().pts >= head.pts + 1.0 - 1e-9;
  const bool guided=preferences.hdr10Source==DVBRIDGE::HDR10SourceMode::HDR10PlusDV;
  const bool guidedCurve=guided && curve && !cb1_hdr10_ai_curve_identity(&*curve);
  const bool snapshot=guided && DVBRIDGE::HDR10PlusDVSnapshotMatches(head.sourceSideData,
      head.binding,head.binding,head.sourceInfo.informationGeneration,head.sourceSerial,true);
  const std::shared_ptr<const AVDynamicHDRPlus> metadata=snapshot ?
      std::shared_ptr<const AVDynamicHDRPlus>(head.sourceSideData,head.sourceSideData->HDR10Plus()) : nullptr;
  if (guidedCurve && (!metadata || metadata->num_windows!=1))
  {
    HDR10AI().RecordStatus("curve-guidance-snapshot",CB1_AI_INCOMPATIBLE);
    return Decision::Native;
  }
  HDR10AI().SetPaused(paused,now);
  if (curveChanged || !HDR10AI().Current(head.binding,preferences) || HDR10AI().ResetPending())
  {
    cb1_hdr10plus_dovi_result description{};
    const bool direct = !guidedCurve && metadata &&
        HDR10AISource::DescribeHDR10PlusMetadata(description, *metadata, head.hdr) == CB1_HDR10PLUS_DOVI_OK;
    // A stop completed at entry already retired prior analysis/leases.
    if(direct && !retiring && !StopHDR10AI())return Decision::Wait;
    const auto status = direct ? (m_state->gl && !Quarantined() ?
        HDR10AI().Begin(m_state->gl->gpu,bundle,preferences,head.binding,head.pts,now,true,true) :
        HDR10AI().RecordStatus("metadata-context",CB1_AI_INCOMPATIBLE)) :
        BeginHDR10AI(bundle,preferences,head.binding,head.pts,now,buffered);
    if (status == CB1_AI_PENDING) { FenceLastUse(); return Decision::Wait; }
    if (status == CB1_AI_INVALID) { StopHDR10AI(); return Decision::Wait; }
    if (status == CB1_AI_INCOMPATIBLE) { FenceLastUse(); return Decision::Native; }
    m_state->aiCurveSnapshots.clear();
    m_state->aiPresentedScene.reset();
    ++m_state->aiSceneEpoch;
    m_state->aiCurveGeneration=curve ? head.sourceInfo.informationGeneration : 0;
    m_state->aiCurve=curve;
    m_state->aiCurveCircuit=curve ? circuit : std::nullopt;
    m_state->aiCurveName=curveName;
    m_state->aiAdmission = {};
    if (curve && !cb1_hdr10_ai_curve_identity(&*curve))
    {
      m_state->aiAdmission.Begin(head.binding.picture);
      m_state->aiAdmission.cadence = !head.hlg &&
          (*circuit==CurveCircuit::Hdr10ToDv || *circuit==CurveCircuit::Hdr10PlusToDv);
      m_state->aiAdmissionStream = head.binding.stream;
      m_state->aiAdmissionSelection = preferences.revision;
      m_state->aiAdmissionFormat = AdmissionFormat(head,geometry);
    }
  }
  auto& source=HDR10AI();
  source.SetPaused(paused,now);
  auto& admission = m_state->aiAdmission;
  using Phase = CB1::GeneratedCurveAdmission::Phase;
  if (admission.phase != Phase::Off)
  {
    // A pause or head change in a partial trial cannot be used as service time.
    const bool probing = admission.phase == Phase::Prime || admission.phase == Phase::Draw;
    const bool matching = std::all_of(queue.begin(),queue.end(),[&](const Layer& layer) {
      return HDR10AICurveSourceMatches(layer) && layer.binding.stream == head.binding.stream &&
          layer.binding.revision == head.binding.revision &&
          AdmissionFormat(layer,geometry) == m_state->aiAdmissionFormat;
    });
    if (!matching || (probing && ((head.binding.picture != admission.head &&
        (!admission.cadence || admission.phase==Phase::Draw)) || (paused && admission.firstSubmit))) ||
        !admission.Grid(queue,end,[](const Layer& layer) { return layer.pts; }))
    {
      admission.Refuse();
      source.RecordStatus("curve-budget-input",CB1_AI_INCOMPATIBLE);
      return Decision::Native;
    }
    if (probing && paused) return Decision::Wait;
  }
  // A fatal future sample belongs to the current activation only. A new
  // binding/policy/reset must first enter Begin's existing GPU retirement path.
  if (m_state->aiNextFailed) return Decision::Native;
  if (buffered) source.InputReady(now);
  // Only drain a complete snapshot; partial queues must let the decoder enqueue.
  source.DiscardBefore(head.binding, now);
  source.SetPresentationDeadline(presentationDeadline);
  if(source.MetadataOnly())
    return source.DescribeHDR10Plus(head.binding, metadata, head.pts, now, result, head.hdr);
  const bool drain = !paused && !source.AwaitingPresentation() && buffered;
  for (;;)
  {
    bool covered = false;
    const Layer* anticipation = nullptr;
    for (const auto& layer : queue)
    {
      if (source.Collect() != CB1_AI_READY) break;
      if (layer.pts >= head.pts + 1.0 - 1e-9)
      {
        if (guidedCurve && layer.pts<=head.pts+1.0+1e-9 && layer.binding.picture>source.LastSubmitted())
        {
          const auto status=AnalyseHDR10AI(layer);
          if (status==CB1_AI_PENDING) break;
          if (status!=CB1_AI_READY) return Decision::Native;
        }
        anticipation = &layer;
        covered = source.Seal(layer.pts) == CB1_AI_READY;
        break;
      }
      if (layer.binding.picture <= source.LastSubmitted()) continue;
      const auto status=AnalyseHDR10AI(layer);
      if (status!=CB1_AI_READY)
      {
        if (guidedCurve && status!=CB1_AI_PENDING) return Decision::Native;
        break;
      }
    }
    if (!covered && end && source.Collect() == CB1_AI_READY &&
        source.LastSubmitted() >= queue.back().binding.picture)
      source.End();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    const bool required = drain && now + elapsed >= presentationDeadline;
    const bool timing = admission.phase == Phase::Prime;
    const uint64_t beforePrediction = timing ? AdmissionNow() : 0;
    const auto decision=source.Prediction(head.binding,preferences,now+elapsed,result,required);
    if (timing)
    {
      const uint64_t stamp = AdmissionNow();
      admission.Completed(source.LastSubmitted(),stamp);
      admission.Predicted(decision == Decision::Prepare ? head.binding.picture : 0,
                          stamp,stamp-beforePrediction);
      if (admission.phase == Phase::Refused)
      {
        CLog::Log(LOGWARNING,"CB1 generated curve refused before flip: stream={} head={} selection={} samples={} max_ns={} analysis_ns={} budget_ns={}",
                  head.binding.stream,head.binding.picture,preferences.revision,admission.samples,
                  admission.slowest,admission.analysis,admission.budget);
        if (!FenceHDR10AIUse())
          source.RecordStatus("analysis-fence",CB1_AI_INCOMPATIBLE);
        else
          source.RecordStatus("curve-budget-analysis",CB1_AI_INCOMPATIBLE);
        return Decision::Native;
      }
    }
    // The first sample at or beyond the sealed horizon belongs to the next
    // prediction. Its GPU work follows the current draw, including at 23.976 Hz.
    if (decision == Decision::Prepare && !paused && m_state->attached && anticipation &&
        anticipation->binding.picture > source.LastSubmitted() &&
        source.Collect() == CB1_AI_READY)
    {
      m_state->aiNext = State::NextHDR10AI{*anticipation,head.binding,preferences};
    }
    // Collect may dispatch follow-up reductions after the initial import fence.
    if (!FenceHDR10AIUse())
    {
      source.RecordStatus("analysis-fence",CB1_AI_INCOMPATIBLE);
      return Decision::Native;
    }
    // Let the current image present while speculative analysis is pending.
    if (decision != Decision::Wait || !required)
      return decision==Decision::Prepare && guided && !guidedCurve ?
          source.DescribeHDR10Plus(head.binding,metadata,head.pts,now+elapsed,result) : decision;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

bool CDVBridgeGLES::GeneratedCurvePresented(const Submission& submitted)
{
  if (!m_aiFrame || !m_aiBudgetRequired || !m_aiOutputAccepted || !m_pendingCurveId ||
      !m_context || m_effectiveMode != DVBRIDGE_MODE_STANDARD ||
      submitted.informationGeneration != m_pendingSourceInfo.informationGeneration ||
      submitted.selectionRevision != m_requested.revision ||
      submitted.identity.stream != m_committedBinding.stream ||
      submitted.identity.picture != m_committedBinding.picture ||
      submitted.identity.revision != m_committedRevision ||
      !m_context->GeneratedCurveUnpresented(submitted.informationGeneration,submitted.selectionRevision) ||
      m_context->GeneratedAdmission().phase != CB1::GeneratedCurveAdmission::Phase::Admitted)
    return false;
  m_context->GeneratedCurvePresented(submitted.identity.stream,submitted.selectionRevision);
  return true;
}

std::optional<DVBRIDGE::GeneratedCurveSelection> CDVBridgeGLES::GeneratedPage(const Submission& s) const
{
  if (!m_aiFrame || m_sourceHLG || !m_context || !m_pendingBinding.Valid() ||
      m_effectiveMode != DVBRIDGE_MODE_STANDARD || s.informationGeneration == 0 ||
      s.selectionRevision != m_requested.revision || s.informationGeneration != m_pendingSourceInfo.informationGeneration ||
      s.identity.stream != m_pendingBinding.stream || s.identity.picture != m_pendingBinding.picture ||
      !m_context->HDR10AI().OwnsPrediction(m_pendingBinding,{s.identity.stream,s.identity.picture,s.identity.revision}))
    return {};
  const auto* curve = m_context->ActiveHDR10AICurve();
  if ((curve && (curve->profile_id!=m_pendingCurveId || curve->profile_revision!=m_pendingCurveRevision)) ||
      (!curve && m_pendingCurveId))
    return {};
  using namespace CB1::ToneCurves;
  const bool plus=m_context->HDR10AI().HDR10Plus();
  if ((plus && !m_aiGuidance) || (!plus && m_requested.hdr10Source!=DVBRIDGE::HDR10SourceMode::ReferenceDV))
    return {};
  return DVBRIDGE::GeneratedCurveSelection{s.informationGeneration,s.selectionRevision,
      m_pendingBinding.stream,m_pendingBinding.revision,
      static_cast<size_t>(plus ? CurveCircuit::Hdr10PlusToDv : CurveCircuit::Hdr10ToDv),
      m_pendingCurveId,m_pendingCurveRevision};
}

bool CDVBridgeGLES::GeneratedAdmissionPending() const
{
  if (!m_aiFrame || !m_aiBudgetRequired || !m_pendingCurveId) return false;
  return !m_context || !m_context->ActiveHDR10AICurve() ||
      !m_context->HDR10AI().OwnsPrediction(m_pendingBinding,
          {m_pendingIdentity.stream,m_pendingIdentity.picture,m_pendingIdentity.revision}) ||
      m_context->GeneratedAdmission().phase != CB1::GeneratedCurveAdmission::Phase::Admitted;
}

bool CDVBridgeGLES::FinishGeneratedAdmission(bool final)
{
  if (!GeneratedAdmissionPending()) return true;
  if (!m_context) return false;
  auto& gate = m_context->GeneratedAdmission();
  const auto* curve = m_context->ActiveHDR10AICurve();
  const auto current = DVBRIDGE::FrameOutputSettings(m_context->HDR10AI().HDR10Plus(),m_sourceHLG);
  if (!curve || current.revision != m_requested.revision ||
      m_pendingSourceInfo.informationGeneration != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
      curve->profile_id != m_pendingCurveId || curve->profile_revision != m_pendingCurveRevision ||
      !m_context->HDR10AI().OwnsPrediction(m_pendingBinding,
          {m_pendingIdentity.stream,m_pendingIdentity.picture,m_pendingIdentity.revision}))
    return false; // A stale frame cannot refuse a newer activation.
  const uint64_t remaining = gate.Remaining(m_pendingBinding.picture,AdmissionNow());
  auto fence = remaining ? glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0) : nullptr;
  const auto wait = fence ? glClientWaitSync(fence,GL_SYNC_FLUSH_COMMANDS_BIT,remaining) : GL_WAIT_FAILED;
  if (fence) glDeleteSync(fence);
  // A selection or seek may supersede this head while its fence is pending.
  if (current.revision != DVBRIDGE::FrameOutputSettings(m_context->HDR10AI().HDR10Plus(),m_sourceHLG).revision ||
      m_pendingSourceInfo.informationGeneration != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
    return false;
  const uint64_t stamp = AdmissionNow();
  const uint64_t draw = gate.drawSpent + (gate.drawStart ? stamp-gate.drawStart : 0);
  const bool ok = gate.Finished(m_pendingBinding.picture,stamp,
      wait == GL_ALREADY_SIGNALED || wait == GL_CONDITION_SATISFIED,final);
  if (!ok || final)
    CLog::Log(LOGINFO,"CB1 generated curve admission: pass={} final={} stream={} head={} selection={} profile={} samples={} max_ns={} prediction_ns={} analysis_ns={} draw_ns={} budget_ns={} fence={}",
              ok,final,m_pendingBinding.stream,m_pendingBinding.picture,current.revision,
              m_pendingCurveRevision,gate.samples,gate.slowest,gate.predictionCost,
              gate.analysis,draw,gate.budget,wait);
  return ok;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PrepareHDR10AIFrame(const Layer& base,
    dvbridge_geometry geometry, const DVBRIDGE::OutputPreferences& preferences,
    const cb1_ai_result& prediction, dvbridge_policy policy, bool allowAsync, bool allowPacked,
    bool allowFittedPacked)
{
  if (m_submission.asyncEligible) m_submission = {};
  if (m_hdr10 || !m_renderer || !m_context || m_context->Quarantined() || !base.binding.Valid() ||
      !base.lease || prediction.id.stream != base.binding.stream ||
      prediction.id.picture != base.binding.picture || !std::isfinite(base.pts))
  { m_asyncEligible = false; return FrameStatus::Failed; }
  const auto* curve=m_context->ActiveHDR10AICurve();
  if (curve && (policy.mode!=DVBRIDGE_MODE_STANDARD || !m_context->HDR10AICurveSourceMatches(base) ||
      !dvbridge_reference_curve_geometry_supported(policy.mode,geometry) ||
      !m_context->HDR10AI().Current(base.binding,preferences) ||
      !m_context->HDR10AI().DescribesAt(base.binding,prediction,base.pts)))
    return FrameStatus::Failed;
  if (curve && !cb1_hdr10_ai_curve_identity(curve))
  {
    auto& admission = m_context->GeneratedAdmission();
    if (admission.phase != CB1::GeneratedCurveAdmission::Phase::Admitted &&
        admission.phase != CB1::GeneratedCurveAdmission::Phase::Draw)
      return FrameStatus::Failed;
    if (admission.phase == CB1::GeneratedCurveAdmission::Phase::Draw)
      admission.Drawing(base.binding.picture,AdmissionNow());
  }
  cb1_ai_result rendition = prediction;
  std::optional<cb1_hdr10plus_dovi_result> guidance;
  if (preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::HDR10PlusDV)
  {
    cb1_hdr10plus_dovi_result described{};
    const auto& analysis = m_context->HDR10AI();
    const bool correctedGuidance=curve && !cb1_hdr10_ai_curve_identity(curve);
    const bool wholeSource = DVBRIDGE::HDR10PlusDVWholeSource(
        geometry.crop, geometry.source_width, geometry.source_height, geometry.full_source_zoom);
    if (policy.mode != DVBRIDGE_MODE_STANDARD || !(prediction.source_flags&CB1_SOURCE_HDR10PLUS) ||
        !analysis.Current(base.binding, preferences) || !analysis.Describes(base.binding, prediction) ||
        (correctedGuidance && (!analysis.DescribesAt(base.binding,prediction,base.pts) ||
            !analysis.GuidedSourceMatches(base.binding,base.sourceSerial) ||
            !prediction.model || (prediction.source_flags&CB1_SOURCE_STATISTICS))) ||
        !DVBRIDGE::HDR10PlusDVSnapshotMatches(base.sourceSideData,
            {prediction.id.stream, prediction.id.picture, base.binding.revision}, base.binding,
            base.sourceInfo.informationGeneration, base.sourceSerial, wholeSource))
    {
      Cancel();
      auto& current = m_context->HDR10AI();
      current.RecordStatus("hdr10plus-source", CB1_AI_INCOMPATIBLE);
      current.Preparation(base.binding, CB1_AI_INCOMPATIBLE, DVBRIDGE::DiagnosticNowMs());
      return FrameStatus::Unsupported;
    }
    described.metadata=prediction.raw;
    const auto* source=base.sourceSideData->HDR10Plus();
    const bool peak=!correctedGuidance && (source->params[0].maxscl[0].num || source->params[0].maxscl[1].num || source->params[0].maxscl[2].num);
    const bool distribution=prediction.source_flags&CB1_SOURCE_STATISTICS;
    described.source_fields=(peak ? CB1_HDR10PLUS_DOVI_MAX : 0) | (distribution ? CB1_HDR10PLUS_DOVI_AVG : 0);
    described.estimated_fields=CB1_HDR10PLUS_DOVI_MIN | (distribution ? 0 : CB1_HDR10PLUS_DOVI_AVG) |
        (peak ? 0 : CB1_HDR10PLUS_DOVI_MAX);
    described.untranslated_curve=source->params[0].tone_mapping_flag;
    described.untranslated_saturation=source->params[0].color_saturation_mapping_flag;
    guidance = described;
  }
  BeginDiagnosticStream(base.binding.stream);
  dvbridge_renderer_set_l2_trims_disabled(m_renderer, false);
  // Quarantined policy work cannot be bypassed by historical frame reuse.
  if (m_dvPolicyActive && dvbridge_render_dv_policy_poll(m_renderer) == DVBRIDGE_DV_FAILED)
    return FrameStatus::Failed;
  const bool asyncSetting = m_context->AsyncPreparation(base.binding.stream);
  const auto scalingMethod = OutputScalingMethod(base, geometry);
  geometry.linear_zoom = preferences.optimizedDV && !curve && !base.hlg &&
                         policy.mode == DVBRIDGE_MODE_STANDARD &&
                         scalingMethod.first == VS_SCALINGMETHOD_LINEAR &&
                         geometry.width == geometry.source_width &&
                         geometry.height < geometry.source_height && geometry.y > 0;
  // A new capture or a layered menu must also invalidate a reusable packed frame.
  if (geometry.linear_zoom && !allowFittedPacked)
    allowPacked = false;
  const bool sameGeometry = m_geometryKnown &&
      geometry.linear_zoom == m_sourceGeometry.linear_zoom &&
      geometry.ignore_l5 == m_sourceGeometry.ignore_l5 &&
      geometry.full_source_zoom == m_sourceGeometry.full_source_zoom &&
      geometry.source_width == m_sourceGeometry.source_width &&
      geometry.source_height == m_sourceGeometry.source_height &&
      geometry.x == m_sourceGeometry.x && geometry.y == m_sourceGeometry.y &&
      geometry.width == m_sourceGeometry.width && geometry.height == m_sourceGeometry.height &&
      geometry.target_width == m_sourceGeometry.target_width &&
      geometry.target_height == m_sourceGeometry.target_height &&
      std::equal(std::begin(geometry.crop), std::end(geometry.crop), std::begin(m_sourceGeometry.crop)) &&
      std::equal(std::begin(geometry.placement), std::end(geometry.placement), std::begin(m_sourceGeometry.placement)) &&
      scalingMethod == m_spatialMethod;
  if (m_aiFrame && m_aiOutputAccepted && !m_pending && m_hasCommitted && base.binding == m_committedBinding &&
      m_pendingBinding == m_committedBinding &&
      prediction.id.revision == m_committedRevision && policy.mode == m_committedMode &&
      preferences.revision == m_requested.revision && m_requested.SameValues(preferences) &&
      m_committedOverlayRevision == m_nativeOverlayRevision &&
      sameGeometry && (!m_direct || allowPacked))
    return FrameStatus::Reused;
  if (m_pending)
  {
    const bool sameAITransaction = base.binding == m_pendingBinding && prediction.id.revision == m_pendingIdentity.revision &&
        preferences.revision == m_requested.revision && m_requested.SameValues(preferences) &&
        m_pendingOverlayRequiresFullRaster == m_overlayRequiresFullRaster &&
        sameGeometry && (!m_direct || allowPacked);
    if (sameAITransaction && policy.mode == DVBRIDGE_MODE_ENHANCED_DV && policy.mode == m_effectiveMode &&
        m_dvPolicyActive && !m_direct &&
        (m_pendingOverlayVisible != m_overlayVisible || m_pendingOverlayRevision != m_nativeOverlayRevision))
    {
      if (dvbridge_render_dv_policy_update_overlay(m_renderer,nullptr,m_overlayVisible))
      {
        m_pendingOverlayVisible = m_overlayVisible;
        m_pendingOverlayRevision = m_nativeOverlayRevision;
        return PollReady() ? FrameStatus::Ready : FrameStatus::Pending;
      }
    }
    else if (sameAITransaction && (!m_direct || m_pendingOverlayRevision == m_nativeOverlayRevision) &&
             m_pendingOverlayVisible == m_overlayVisible)
      return PollReady() ? FrameStatus::Ready : FrameStatus::Pending;
    Cancel();
  }
  const bool eligible = allowAsync && asyncSetting && !m_fallback && m_hasCommitted && m_aiOutputAccepted &&
      sameGeometry && m_aiFrame && base.binding.stream == m_committedBinding.stream &&
      base.binding.revision == m_committedBinding.revision &&
      prediction.id.revision == m_committedRevision && policy.mode == m_committedMode &&
      policy.mode == preferences.HDR10Policy().mode;
  if (m_dvPolicyActive)
  {
    const auto status = eligible && allowPacked ?
        dvbridge_render_dv_policy_advance(m_renderer) : dvbridge_render_dv_policy_poll(m_renderer);
    if (status != DVBRIDGE_DV_IDLE)
      return status == DVBRIDGE_DV_FAILED ? FrameStatus::Failed : FrameStatus::Busy;
    m_dvPolicyActive = false;
    m_context->SourceReadComplete();
  }
  const auto retired = m_context->Poll(eligible);
  if (retired != DVBRIDGE_DV_IDLE)
    return retired == DVBRIDGE_DV_FAILED ? FrameStatus::Failed : FrameStatus::Busy;
  dvbridge_gl_frame imported{};
  if (!dvbridge_gl_frame_import(&imported,m_gl->gpu,base.layout,base.width,base.height,base.planes))
    return FrameStatus::Unsupported;
  HDR10Color(imported.frame,base);
  m_spatialMethod = scalingMethod;
  m_context->SetSpatialMethod(m_spatialMethod.first, m_spatialMethod.second,
      dvbridge_mode_native_reference(policy.mode), base.binding.stream);
  m_context->Retain(base.lease);
  const auto* frame=m_context->CorrectHDR10AI(base,imported.frame,false);
  if (!frame)
  {
    m_context->FenceLastUse();
    dvbridge_gl_frame_release(&imported);
    return FrameStatus::Failed;
  }
  m_pendingCurveInputHdr.reset();
  m_pendingHDR10NativeProfile = false;
  m_pendingCurveName.clear();
  m_pendingCurveId=m_pendingCurveRevision=0;
  m_pendingCurveTarget=0;
  if (curve)
  {
    m_pendingCurveInputHdr=true;
    m_pendingCurveName=m_context->ActiveHDR10AICurveName();
    m_pendingCurveTarget=curve->target_nits;
    m_pendingCurveId = curve->profile_id;
    m_pendingCurveRevision = curve->profile_revision;
  }
  policy.revision = prediction.id.revision;
  m_pendingExpansion=false;
  m_aiBudgetRequired = curve && !cb1_hdr10_ai_curve_identity(curve);
  m_live = m_advanced = m_aiFrame = true;
  m_sourceHLG = base.hlg;
  // Attempt state may replace geometry/settings and touch the accepted output.
  // Only a new accepted presentation can make that state reusable again.
  m_aiOutputAccepted = false;
  m_asyncEligible = eligible;
  m_fallback = policy.mode != preferences.HDR10Policy().mode;
  m_effectiveMode = policy.mode;
  m_pendingRecipe = base.hlg || base.hdr10PlusSource || base.sourceInfo.profile
      ? DVBRIDGE::CurveRecipe::Unspecified : DVBRIDGE::PreparedCurveRecipe(policy, true);
  m_requested = preferences;
  dvbridge_renderer_set_optimized_dv(m_renderer,preferences.optimizedDV);
  dvbridge_renderer_set_processing_optimizations(m_renderer,preferences.processingOptimizations);
  ApplyOverlayVisibility(policy.mode);
  m_pendingOverlayRequiresFullRaster = m_overlayRequiresFullRaster;
  m_pendingOverlayRevision = m_nativeOverlayRevision;
  m_pendingOverlayVisible = m_overlayVisible;
  m_sourceGeometry = geometry;m_geometryKnown = true;
  m_pendingBinding = base.binding;m_pendingSourceInfo = base.sourceInfo;
  m_analyzerMasteringNits = preferences.fixedTonePeak.AnalyzerReference(base.sdrInput);
  m_pendingSdrSource = VideoSdrSource::Unknown;
  m_aiGuidance = guidance;
  m_pendingMetadata = {};
  m_pendingIdentity = {prediction.id.stream,prediction.id.picture,prediction.id.revision};
  BeginStudioPeak(base.pts);
  m_pendingInfo = CDVPlaybackInfo::HDMI;
  m_dvPolicyActive = true;
  m_guiComposed = m_prepared = m_packed = m_pending = false;
  m_direct = false;
  const auto renderStart=std::chrono::steady_clock::now();
  bool rendered = false;
  if (allowPacked && m_directUsable && m_scanout &&
      (policy.mode == DVBRIDGE_MODE_STANDARD ||
       (policy.mode == DVBRIDGE_MODE_ENHANCED_DV && !m_overlayVisible)) &&
      (policy.mode == DVBRIDGE_MODE_ENHANCED_DV ||
       (geometry.x == 0 && geometry.y == 0 &&
        geometry.width == geometry.target_width && geometry.height == geometry.target_height) ||
       (preferences.optimizedDV && geometry.width == geometry.source_width && geometry.height == geometry.source_height) ||
       (geometry.linear_zoom && dvbridge_renderer_can_fit_hdr10_rows(m_renderer, frame, geometry))))
  {
    rendered = dvbridge_render_hdr10_ai_packed_overlay(m_renderer,&policy,&rendition,frame,
        &geometry,m_scanout,m_scanoutFramebuffer,true,m_nativeOverlayEnabled ? &m_nativeOverlay : nullptr);
    m_direct = rendered;
    if (m_direct && m_nativeOverlayEnabled) m_nativeOverlayPrimed = true;
    if (!rendered)
    {
      m_directUsable = m_asyncEligible = false;
      // A false return can follow partial GPU submission. Preserve its source
      // lease in the existing fence owner and drain before drawing RGB again.
      const bool fenced = m_context->FenceLastUse();
      const auto policyRetired = dvbridge_render_dv_policy_poll(m_renderer);
      const auto sourceRetired = m_context->Poll();
      m_dvPolicyActive = policyRetired != DVBRIDGE_DV_IDLE;
      if (!fenced || policyRetired == DVBRIDGE_DV_FAILED || sourceRetired == DVBRIDGE_DV_FAILED ||
          policyRetired != DVBRIDGE_DV_IDLE || sourceRetired != DVBRIDGE_DV_IDLE)
      {
        m_aiRenderSubmitNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now()-renderStart).count();
        dvbridge_gl_frame_release(&imported);
        return !fenced || policyRetired == DVBRIDGE_DV_FAILED || sourceRetired == DVBRIDGE_DV_FAILED ?
            FrameStatus::Failed : FrameStatus::Busy;
      }
      // Both owners completed. The fallback draw needs its own source lease.
      m_context->Retain(base.lease);
      m_dvPolicyActive = true;
    }
  }
  if (!rendered)
    rendered = dvbridge_render_hdr10_ai_rgb(m_renderer,&policy,&rendition,frame,&geometry);
  // Kodi composes RGB GUI into the intermediate; do not present an older prepack.
  if (rendered && !m_direct && m_overlayVisible && policy.mode == DVBRIDGE_MODE_ENHANCED_DV)
    rendered = dvbridge_render_dv_policy_update_overlay(m_renderer,nullptr,true);
  m_aiRenderSubmitNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now()-renderStart).count();
  const bool fenced = m_context->FenceLastUse();
  dvbridge_gl_frame_release(&imported);
  if (!rendered || !fenced) return FrameStatus::Failed;
  m_pending = true;
  if (policy.mode == DVBRIDGE_MODE_ENHANCED_DV)
    m_context->AdvanceNextHDR10AI(base.binding,preferences);
  return PollReady() ? FrameStatus::Ready : FrameStatus::Pending;
}
#endif

void CDVBridgeGLES::BeginDiagnosticStream(uint64_t stream)
{
  if (!stream || stream == m_diagnosticStream) return;
  if (m_diagnosticStream) Summary("stream-end");
  m_lastResetReported.reset();
  m_diagnosticStream = stream;
  m_failures.Reset();
  m_prepares = m_directFrames = m_presentations = m_failedPresentations = 0;
  m_lastPresentedSourcePicture = m_nonadvancingSource = m_sourceGaps = 0;
  m_lastSummary = m_lastReported = m_rawELImports = m_rawELHits = 0;
  m_hdr10plusDiagnostics = {};
  m_hdr10plusAnalyzed = m_hdr10plusGenerated = m_hdr10plusAccepted = {};
  m_hdr10plusSubmits = 0;
  m_hdr10plusLight = {};
  m_firstFrame = true;
}

bool CDVBridgeGLES::Failure(const char* stage)
{
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    const auto now=DVBRIDGE::DiagnosticNowMs();
    const bool changed = m_failures.Record(now, stage);
    DVBRIDGE::DiagnosticFailureLog(stage, changed, LOGERROR,
          "DVBridge renderer: stage={} failures={} mode={} master_ipt={} hdr10={} target={} pending={} prepared={} output_bits={}",
          stage,m_failures.Count(),int(m_effectiveMode),m_requested.masterIPT,m_hdr10,
          m_scanout != nullptr,m_pending,m_prepared,m_outputBits);
    const bool eligible=m_live && m_advanced && m_hasCommitted &&
        m_pendingBinding.stream==m_committedBinding.stream &&
        m_pendingBinding.revision==m_committedBinding.revision;
    if (m_failures.ReferenceDue(now,eligible))
    {
      DVBRIDGE::StreamTelemetry::ReferenceWarning();
      DVBRIDGE::DiagnosticLog(LOGWARNING, "DVBridge sustained render failure: consider Reference; policy unchanged");
    }
  }
  return false;
}

void CDVBridgeGLES::PreparedAudit(std::string_view sdr)
{
  DVBRIDGE::StreamTelemetry::NativeStage({m_pendingIdentity.stream,m_pendingIdentity.picture,
      m_pendingIdentity.revision},"Prepared");
  // An unevaluated SDR selector leaves both the epoch and retry limiter pending.
  if (m_effectiveMode==DVBRIDGE_MODE_SDR && sdr.empty()) return;
  if (m_auditPreparedSerial!=m_auditSerial && DVBRIDGE::DetailedDiagnosticsEnabled() &&
      m_auditPrepared.Record(DVBRIDGE::DiagnosticNowMs(),"prepared",m_auditSerial))
  {
    try
    {
      const auto message=fmt::format("DVBridge policy prepared: source={}/{}/{} policy={} mode={}{}",
          m_pendingBinding.stream,m_pendingBinding.picture,m_pendingBinding.revision,
          m_pendingIdentity.revision,int(m_effectiveMode),sdr);
      // Never consume the epoch with a truncated or suppressed snapshot.
      if (message.size()<=640 && DVBRIDGE::DiagnosticLog(LOGINFO,"{}",message))
        m_auditPreparedSerial=m_auditSerial;
    }
    catch (...) {} // A failed observation leaves this epoch available for a bounded retry.
  }
}

void CDVBridgeGLES::Summary(const char* event)
{
  if (!DVBRIDGE::DiagnosticsEnabled()) return;
  const bool reset = std::string_view(event) == "reset";
  // Reset mutates GPU/resource state, not this persistent work/counter identity.
  const ResetDiagnosticSnapshot resetSnapshot{m_diagnosticStream,m_pendingBinding.stream,
      m_pendingBinding.revision,m_requested.revision,int(m_effectiveMode),m_advanced,
      m_prepares,m_directFrames,m_presentations,m_failedPresentations,m_failures.Count(),
      m_rawELImports,m_rawELHits};
  if (reset && m_lastResetReported == resetSnapshot) return;
  if (m_advanced)
  {
    if (std::string_view(event) == "summary" && m_lastReported == m_presentations) return;
    const bool emitted = DVBRIDGE::DiagnosticRendererCounterLog(LOGINFO,"DVBridge advanced renderer {}: presented={} presentation_failures={} stage_failures={} counter_stream={} source_picture={} nonadvancing_source={} source_gaps={}",
        event,m_presentations,m_failedPresentations,m_failures.Count(),m_diagnosticStream,
        m_lastPresentedSourcePicture,m_nonadvancingSource,m_sourceGaps);
    if (reset && emitted) m_lastResetReported = resetSnapshot;
    m_lastReported = m_presentations;
    return;
  }
  if (std::string_view(event) == "summary" && m_lastReported == m_prepares)
    return;
  const bool emitted = DVBRIDGE::DiagnosticRendererCounterLog(LOGINFO,
      "DVBridge renderer {}: prepared={} direct={} composed={} presented={} presentation_failures={} stage_failures={} raw_el_imports={} raw_el_hits={} counter_stream={}",
      event, m_prepares, m_directFrames, m_prepares - m_directFrames,
      m_presentations, m_failedPresentations, m_failures.Count(),m_rawELImports,m_rawELHits,m_diagnosticStream);
  if (reset && emitted) m_lastResetReported = resetSnapshot;
  m_lastReported = m_prepares;
}

struct CDVBridgeGLES::FELPrefetch
{
  FELSuccessor successor;
  DVBRIDGE::OutputPreferences preferences;
  const void* pool{};
  int64_t pts{};
  int width{}, height{}, format{}, chroma{};
  std::shared_ptr<dvbridge_fel_vpp> vpp;
  const dvbridge_fel_vpp_image* image{};

  FELPrefetch(const FELSuccessor& source, const DVBRIDGE::OutputPreferences& settings)
    : successor(source), preferences(settings), pool(source.frame->hw_frames_ctx->data),
      pts(source.frame->pts), width(source.frame->width), height(source.frame->height),
      format(source.frame->format), chroma(source.frame->chroma_location)
  {}
  ~FELPrefetch()
  {
    if (image) dvbridge_fel_vpp_release(vpp.get(), image);
  }
  bool Matches(const std::shared_ptr<AVFrame>& frame, DVBRIDGE::SourceBinding binding,
      const DVBRIDGE::OutputPreferences& settings) const
  {
    return frame && frame == successor.frame && binding == successor.binding &&
        settings.revision == preferences.revision && settings.SameValues(preferences) &&
        frame->hw_frames_ctx && frame->hw_frames_ctx->data == pool && frame->pts == pts &&
        frame->width == width && frame->height == height && frame->format == format &&
        frame->chroma_location == chroma;
  }
};

void CDVBridgeGLES::ClearFELPrefetch()
{
  m_felPrefetch.reset();
}

void CDVBridgeGLES::PrefetchHardwareFEL(const FELSuccessor& successor,
    const DVBRIDGE::OutputPreferences& preferences)
{
  const auto current = m_hardwareFrame.lock();
  const auto& frame = successor.frame;
  dvbridge_color color{};
  if (!m_pending || !m_dvPolicyActive || !m_asyncEligible ||
      m_effectiveMode != DVBRIDGE_MODE_ENHANCED_DV ||
      preferences.felUpscaling != 0 ||
      preferences.revision != m_requested.revision || !preferences.SameValues(m_requested) ||
      !m_hardwareFELVpp || !m_felVppEnabled || !m_felVpp || !current || !frame ||
      !(m_hardwareBinding == m_pendingBinding) || !successor.binding.Valid() ||
      !(successor.binding == successor.metadata.Binding()) ||
      successor.binding.stream != m_pendingBinding.stream ||
      successor.binding.revision != m_pendingBinding.revision ||
      successor.binding.picture == m_pendingBinding.picture ||
      !std::isfinite(double(frame->pts)) || frame->pts <= current->pts ||
      double(frame->pts) - double(current->pts) >= 250000 ||
      !frame->hw_frames_ctx || !current->hw_frames_ctx ||
      frame->hw_frames_ctx->data != current->hw_frames_ctx->data ||
      frame->format != current->format || frame->format != AV_PIX_FMT_VAAPI ||
      frame->width != current->width || frame->height != current->height ||
      !dvbridge_map_color(&color,successor.metadata.Data(),successor.metadata.Size(),true) ||
      !color.dovi.nlq_active)
  {
    ClearFELPrefetch();
    return;
  }
  if (m_felPrefetch && m_felPrefetch->Matches(frame,successor.binding,preferences)) return;
  ClearFELPrefetch();
  auto pending = std::make_shared<FELPrefetch>(successor,preferences);
  pending->vpp = m_felVpp;
  if (dvbridge_fel_vpp_prefetch_chroma(pending->vpp.get(),frame.get(),SourceChroma(frame->chroma_location,7),
      &pending->image) == DVBRIDGE_VPP_PENDING)
    m_felPrefetch = std::move(pending);
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::TakeFELPrefetch(const std::shared_ptr<AVFrame>& frame,
    DVBRIDGE::SourceBinding binding, const DVBRIDGE::OutputPreferences& preferences,
    std::shared_ptr<dvbridge_fel_vpp>& vpp, const dvbridge_fel_vpp_image*& image)
{
  if (!m_felPrefetch) return FrameStatus::Unsupported;
  if (!m_felPrefetch->Matches(frame,binding,preferences))
  {
    ClearFELPrefetch();
    return FrameStatus::Unsupported;
  }
  if (dvbridge_fel_vpp_finish(m_felPrefetch->vpp.get(),m_felPrefetch->image) != DVBRIDGE_VPP_OK)
  {
    ClearFELPrefetch();
    return FrameStatus::Failed;
  }
  vpp = m_felPrefetch->vpp;
  image = m_felPrefetch->image;
  m_felPrefetch->image = nullptr;
  ClearFELPrefetch();
  return FrameStatus::Ready;
}

struct CDVBridgeGLES::PlayerLedCpu
{
  static constexpr unsigned WIDTH = 3840, HEIGHT = 2160;
  struct Carrier
  {
    ~Carrier()
    {
      if (data) munmap(data, size);
      if (fd >= 0) close(fd);
      if (buffer) gbm_bo_destroy(buffer);
    }

    static std::shared_ptr<Carrier> Create(gbm_device* device)
    {
      auto carrier = std::make_shared<Carrier>();
      carrier->buffer = gbm_bo_create(device, WIDTH, HEIGHT, GBM_FORMAT_XRGB8888,
          GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING | GBM_BO_USE_LINEAR);
      if (!carrier->buffer || gbm_bo_get_plane_count(carrier->buffer) != 1 ||
          gbm_bo_get_modifier(carrier->buffer) != 0 || gbm_bo_get_offset(carrier->buffer, 0))
        return {};
      carrier->stride = gbm_bo_get_stride(carrier->buffer);
      if (carrier->stride < WIDTH * 4 || carrier->stride % 32) return {};
      carrier->size = size_t(carrier->stride) * HEIGHT;
      carrier->fd = gbm_bo_get_fd(carrier->buffer);
      if (carrier->fd < 0) return {};
      void* mapped = mmap(nullptr, carrier->size, PROT_WRITE, MAP_SHARED, carrier->fd, 0);
      if (mapped == MAP_FAILED) return {};
      carrier->data = static_cast<uint32_t*>(mapped);
      return carrier;
    }

    bool Sync(uint64_t flags) const
    {
      dma_buf_sync sync{flags | DMA_BUF_SYNC_WRITE};
      int result;
      do
        result = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
      while (result < 0 && (errno == EINTR || errno == EAGAIN));
      return result == 0;
    }

    gbm_bo* buffer{};
    uint32_t* data{};
    int fd{-1};
    size_t size{};
    unsigned stride{};
  };
  struct Slot
  {
    pl_buf host{};
    std::optional<PlayerLedFrame> frame;
    std::shared_ptr<Carrier> carrier;
    dvbridge_policy policy{};
    double pts{};
    double renderPts{};
    unsigned activeRows[2]{};
    int acquire{-1};
    bool packed{};
  };

  PlayerLedCpu(pl_gpu gpu, gbm_device* device) : gpu(gpu), device(device)
  {
    const auto format = pl_find_fmt(gpu, PL_FMT_UNORM, 4, 8, 8, PL_FMT_CAP_RENDERABLE);
    if (!format || gpu->limits.max_ssbo_size < size_t(WIDTH) * HEIGHT * 16 ||
        gpu->limits.max_mapped_size < size_t(WIDTH) * HEIGHT * 16)
      return;
    pl_tex_params params{};
    params.w = WIDTH;
    params.h = HEIGHT;
    params.format = format;
    params.renderable = true;
    scratch = pl_tex_create(gpu, &params);
    if (scratch) carriers[0] = Carrier::Create(device);
    if (carriers[0]) worker = cb1_lldv_cpu_create(4);
    if (worker)
    {
      try
      {
        packer = std::jthread([this](std::stop_token stop) { Pack(stop); });
      }
      catch (const std::system_error&)
      {
        cb1_lldv_cpu_destroy(worker);
        worker = nullptr;
      }
    }
  }

  ~PlayerLedCpu()
  {
    if (packer.joinable())
    {
      packer.request_stop();
      packer.join();
    }
    cb1_lldv_cpu_destroy(worker);
    for (auto& slot : slots)
    {
      if (slot.acquire >= 0) close(slot.acquire);
      pl_buf_destroy(gpu, &slot.host);
    }
    pl_tex_destroy(gpu, &scratch);
  }

  std::optional<unsigned> Reserve()
  {
    if (prepared) return {};
    for (unsigned index = 0; index < slots.size(); ++index)
    {
      auto& slot = slots[index];
      if (slot.frame) continue;
      if (!slot.host)
      {
        pl_buf_params params{};
        params.size = size_t(WIDTH) * HEIGHT * 16;
        params.host_mapped = params.storable = true;
        params.memory_type = PL_BUF_MEM_HOST;
        slot.host = pl_buf_create(gpu, &params);
      }
      if (!slot.host || !slot.host->data) return {};
      return index;
    }
    return {};
  }

  std::shared_ptr<Carrier> LeaseCarrier()
  {
    for (auto& carrier : carriers)
    {
      if (!carrier) carrier = Carrier::Create(device);
      if (carrier && carrier.use_count() == 1) return carrier;
    }
    return {};
  }

  bool Backpressured() const
  {
    return queue.size() == slots.size() ||
        std::none_of(carriers.begin(), carriers.end(),
                     [](const auto& carrier) { return !carrier || carrier.use_count() == 1; });
  }

  void Pack(std::stop_token stop)
  {
    std::unique_lock lock(mutex);
    while (changed.wait(lock, stop, [&] {
      return std::any_of(queue.begin(), queue.end(), [&](unsigned index) {
        return slots[index].carrier && !slots[index].packed;
      });
    }))
    {
      if (stop.stop_requested()) break;
      const auto next = std::find_if(queue.begin(), queue.end(), [&](unsigned index) {
        return slots[index].carrier && !slots[index].packed;
      });
      auto& slot = slots[*next];
      lock.unlock();
      const auto gpuReady = std::chrono::steady_clock::now();
      const bool ready = WaitForSource(slot.acquire, stop);
      const auto begin = std::chrono::steady_clock::now();
      const bool packed = ready && !stop.stop_requested() && Write(slot);
      const auto end = std::chrono::steady_clock::now();
      lock.lock();
      if (!packed)
      {
        failed = !stop.stop_requested();
        lock.unlock();
        changed.notify_all();
        return;
      }
      slot.packed = true;
      if (primeWindow.count() && !primeUntil)
        primeUntil = end + primeWindow;
      lock.unlock();
      changed.notify_all();
      waitMs += std::chrono::duration<double,std::milli>(begin - gpuReady).count();
      packMs += std::chrono::duration<double,std::milli>(end - begin).count();
      if (++samples == 120)
      {
        if (DVBRIDGE::DetailedDiagnosticsEnabled() && std::getenv("CB1_PRESENTATION_AUDIT"))
          CLog::Log(LOGINFO, "CB1 LLDV packing: gpu_wait_ms={:.3f} cpu_ms={:.3f}", waitMs / samples, packMs / samples);
        samples = 0;
        waitMs = packMs = 0;
      }
      lock.lock();
    }
  }

  static bool WaitForSource(int fd, std::stop_token stop)
  {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    while (!stop.stop_requested() && std::chrono::steady_clock::now() < deadline)
    {
      pollfd fence{fd, POLLIN, 0};
      const int ready = poll(&fence, 1, 5);
      if (!ready || (ready < 0 && errno == EINTR)) continue;
      sync_file_info info{};
      return ready > 0 && (fence.revents & POLLIN) &&
             ioctl(fd, SYNC_IOC_FILE_INFO, &info) == 0 && info.status > 0;
    }
    return false;
  }

  bool Write(const Slot& slot)
  {
    if (!slot.carrier->Sync(DMA_BUF_SYNC_START)) return false;
    const auto primaries = cb1_display_primaries(&slot.policy);
    const auto* bt2020 = pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020);
    const bool identity = pl_raw_primaries_equal(&primaries, bt2020);
    const auto matrix = identity ? pl_matrix3x3_identity : pl_get_color_mapping_matrix(
        &primaries, bt2020, PL_INTENT_RELATIVE_COLORIMETRIC);
    const cb1_lldv_cpu_frame input{reinterpret_cast<const float*>(slot.host->data),
        slot.carrier->data, slot.carrier->stride, identity ? nullptr : &matrix.m[0][0],
        slot.policy.tv.peak_nits,
        // The host rows already follow scanout order.
        slot.frame->transport.format == DVBRIDGE::LldvFormat::Y422_10 ? 10u : 12u, true, false,
        slot.activeRows[0], slot.activeRows[1]};
    const bool packed = cb1_lldv_cpu_submit(worker, &input) && cb1_lldv_cpu_ready(worker, true);
    return slot.carrier->Sync(DMA_BUF_SYNC_END) && packed;
  }

  pl_gpu gpu{};
  gbm_device* device{};
  cb1_lldv_cpu* worker{};
  pl_tex scratch{};
  std::array<Slot, 3> slots;
  // Host storage is reusable after packing. A carrier remains leased by KMS.
  std::array<std::shared_ptr<Carrier>, 4> carriers;
  std::deque<unsigned> queue;
  std::optional<unsigned> prepared;
  std::chrono::milliseconds primeWindow{};
  std::optional<std::chrono::steady_clock::time_point> primeUntil;
  std::mutex mutex;
  std::condition_variable_any changed;
  std::jthread packer;
  double waitMs{}, packMs{};
  unsigned samples{};
  bool announced{}, failed{};
  DVBRIDGE::SourceBinding source;
  uint64_t generation{}, revision{};
};

CDVBridgeGLES::CDVBridgeGLES(bool playerLed) : m_playerLed(playerLed)
{
}

CDVBridgeGLES::~CDVBridgeGLES()
{
  ClearInheritedGLErrors();
  m_studioGpuPreview.reset();
  m_playerLedCpu.reset();
  cb1_hdr10plus_analysis_destroy(&m_hdr10plusAnalysis);
  cb1_hdr10plus_analysis_destroy(&m_hdr10plusGradedAnalysis);
  ClearFELPrefetch();
  Summary("closed");
  if (!m_live) DVBRIDGE::StreamTelemetry::ClearOutput();
  glDeleteFramebuffers(1, &m_framebuffer);
  dvbridge_gl_packer_destroy(m_packer);
  if (m_context) m_context->Detach(m_renderer);
  if (m_gl)
  {
    pl_tex_destroy(m_gl->gpu, &m_nativeOverlay.texture);
    pl_tex_destroy(m_gl->gpu, &m_nativeOverlay.degamma);
    pl_tex_destroy(m_gl->gpu, &m_nativeOverlay.pq);
    pl_tex_destroy(m_gl->gpu, &m_scanout);
    pl_tex_destroy(m_gl->gpu, &m_playerLedSource);
    pl_tex_destroy(m_gl->gpu, &m_playerLedFitted);
    pl_tex_destroy(m_gl->gpu, &m_playerLedCarrier);
    glDeleteTextures(1, &m_playerLedTexture);
  }
}

void CDVBridgeGLES::SetOverlayVisibility(bool visible, bool requiresFullRaster)
{
  // Reprepare a paused or packed picture after a composition or metadata change.
  if (visible != m_overlayVisible || requiresFullRaster != m_overlayRequiresFullRaster)
    ++m_nativeOverlayRevision;
  m_overlayVisible = visible;
  m_overlayRequiresFullRaster = requiresFullRaster;
}

void CDVBridgeGLES::ApplyOverlayVisibility(dvbridge_mode mode)
{
#if CB1_OVERLAY_METADATA_API >= 2
  if (dvbridge_mode_native_reference(mode) || mode == DVBRIDGE_MODE_STANDARD ||
      mode == DVBRIDGE_MODE_ENHANCED_DV)
  {
    dvbridge_renderer_set_overlay_visibility(m_renderer, m_overlayVisible, m_overlayRequiresFullRaster);
    return;
  }
#endif
  dvbridge_renderer_set_overlay_visible(m_renderer, m_overlayVisible);
}

bool CDVBridgeGLES::SetNativeOverlay(unsigned texture, unsigned degamma, unsigned pq,
                                    const CRect& bounds, uint64_t content, bool inputPQ, bool optimized)
{
  const int width = m_scanout ? m_scanout->params.w : 0;
  const int height = m_scanout ? m_scanout->params.h : 0;
  const bool sizeChanged = m_nativeOverlay.texture &&
      (m_nativeOverlay.texture->params.w != width || m_nativeOverlay.texture->params.h != height);
  float nextRect[4]{};
  if (!bounds.IsEmpty())
  {
    nextRect[0] = std::clamp(std::floor(bounds.x1 / 2) * 2, 0.0f, float(width));
    nextRect[1] = std::clamp(std::floor(bounds.y1), 0.0f, float(height));
    nextRect[2] = std::clamp(std::ceil(bounds.x2 / 2) * 2, 0.0f, float(width));
    nextRect[3] = std::clamp(std::ceil(bounds.y2), 0.0f, float(height));
  }
  const bool formatChanged = inputPQ != m_nativeOverlay.input_pq;
  const bool enabled = m_gl && width > 0 && height > 0 && texture && degamma && pq &&
      (bounds.IsEmpty() || (nextRect[0] < nextRect[2] && nextRect[1] < nextRect[3]));
  const bool layoutChanged = m_nativeOverlayEnabled != enabled || (enabled &&
      (texture != m_nativeOverlayTextures[0] || degamma != m_nativeOverlayTextures[1] ||
       pq != m_nativeOverlayTextures[2] || formatChanged || sizeChanged ||
       optimized != m_nativeOverlay.optimized ||
       !std::equal(std::begin(nextRect),std::end(nextRect),std::begin(m_nativeOverlay.rect))));
  if (layoutChanged || (enabled && content != m_nativeOverlayContent))
    ++m_nativeOverlayRevision;
  m_nativeOverlayContent = content;
  m_nativeOverlayEnabled = false;
  if (!enabled)
    return false;
  m_nativeOverlay.input_pq = inputPQ;
  m_nativeOverlay.optimized = optimized;
#if DVBRIDGE_NATIVE_OVERLAY_API >= 2
  m_nativeOverlay.sdr_premultiplied = m_playerLed && !inputPQ;
#endif
  std::copy(std::begin(nextRect),std::end(nextRect),std::begin(m_nativeOverlay.rect));
  const unsigned ids[]{texture, degamma, pq};
  pl_tex* wrapped[]{&m_nativeOverlay.texture, &m_nativeOverlay.degamma, &m_nativeOverlay.pq};
  for (unsigned i = 0; i < 3; ++i)
  {
    if (ids[i] == m_nativeOverlayTextures[i] && *wrapped[i] && !(i == 0 && (formatChanged || sizeChanged))) continue;
    pl_tex_destroy(m_gl->gpu, wrapped[i]);
    pl_opengl_wrap_params params{};
    params.texture = ids[i];
    params.width = i ? 256 : width;
    params.height = i ? 1 : height;
    params.iformat = i ? GL_R16F : inputPQ ? GL_RGBA16F : GL_RGBA8;
    *wrapped[i] = pl_opengl_wrap(m_gl->gpu, &params);
    m_nativeOverlayTextures[i] = ids[i];
    if (!*wrapped[i]) return false;
  }
  m_nativeOverlayEnabled = true;
  return true;
}

bool CDVBridgeGLES::Initialize(bool allowSoftware, bool hdr10, std::shared_ptr<Context> context,
                              bool sdr, unsigned int framebuffer, bool packed422)
{
  if (m_gl)
    return m_renderer && m_packer;
  m_hdr10 = hdr10;
  m_context = context ? std::move(context) : std::make_shared<Context>();
  if (!m_context->Initialize(allowSoftware))
    return Failure("opengl-create");
  m_gl = m_context->GL(); m_log = m_context->Log();
  // GUI alpha blending takes place in the 32F PQ target, before transport packing.
#if !defined(HAS_GL)
  // Desktop OpenGL has both in core.
  if (!pl_opengl_has_ext(m_gl, "GL_EXT_float_blend") ||
      !pl_opengl_has_ext(m_gl, "GL_OES_texture_float_linear"))
    return Failure("float-blend-or-linear-unavailable");
#endif
  m_renderer = m_context->Attach();
  m_packer = dvbridge_gl_packer_create(DVBRIDGE_VERTEX, DVBRIDGE_FRAGMENT);
  if (!m_renderer)
    return Failure(m_context->AttachRefusal());
  if (!m_packer)
    return Failure("packer-create");
  if (!RebindOutputSurface(hdr10, sdr, framebuffer, packed422))
    return Failure("scanout-wrap");
  return true;
}

void CDVBridgeGLES::ResetPlayerLedCpu()
{
  m_playerLedCpu.reset();
  std::erase_if(m_analyzerReceipts, [](const auto& receipt) {
    return receipt.playerLed && receipt.pagePending;
  });
}

bool CDVBridgeGLES::RebindOutputSurface(bool hdr10, bool sdr, unsigned int framebuffer,
                                        bool packed422)
{
  ClearInheritedGLErrors();
  if (!m_gl || m_pending || m_prepared) return false;
  ResetPlayerLedCpu();
  pl_opengl_wrap_params output{};
  const auto display = eglGetCurrentDisplay();
  const auto surface = eglGetCurrentSurface(EGL_DRAW);
  if (display == EGL_NO_DISPLAY || surface == EGL_NO_SURFACE ||
      !eglQuerySurface(display, surface, EGL_WIDTH, &output.width) ||
      !eglQuerySurface(display, surface, EGL_HEIGHT, &output.height) ||
      output.width <= 0 || (output.width & 1) || output.height <= 0)
    return false;
  GLint draw, read, red, green, blue, samples, encoding;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  output.framebuffer = framebuffer;
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
#if defined(HAS_GL)
  // Core profiles dropped GL_RED_BITS and call the default colour buffer GL_BACK_LEFT.
  const GLenum attachment = framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK_LEFT;
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
      GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &red);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
      GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &green);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
      GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &blue);
  GLint componentType{};
  if (m_playerLed && red == 16)
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
        GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &componentType);
  glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER, attachment,
      GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
  // Mesa gives desktop default framebuffers sRGB formats; writes stay linear until
  // GL_FRAMEBUFFER_SRGB is enabled.
  if (encoding == GL_SRGB && !glIsEnabled(GL_FRAMEBUFFER_SRGB))
    encoding = GL_LINEAR;
#else
  glGetIntegerv(GL_RED_BITS, &red);
  glGetIntegerv(GL_GREEN_BITS, &green);
  glGetIntegerv(GL_BLUE_BITS, &blue);
  glGetFramebufferAttachmentParameteriv(
      GL_FRAMEBUFFER, framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK,
      GL_FRAMEBUFFER_ATTACHMENT_COLOR_ENCODING, &encoding);
  GLint componentType{};
  if (m_playerLed && red == 16)
    glGetFramebufferAttachmentParameteriv(
        GL_FRAMEBUFFER, framebuffer ? GL_COLOR_ATTACHMENT0 : GL_BACK,
        GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &componentType);
#endif
  glGetIntegerv(GL_SAMPLES, &samples);
  pl_tex candidate{};
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE &&
      ((packed422 && hdr10 && !sdr && red == 8 && green == 8 && blue == 8) ||
       (sdr && hdr10 && red >= 8 && green >= 8 && blue >= 8 && red <= 16 && green <= 16 && blue <= 16) ||
       (!sdr && hdr10 && red >= 10 && green >= 10 && blue >= 10) ||
       (!sdr && !hdr10 && red == green && green == blue &&
        (red == 8 || (m_playerLed &&
            (red == 10 || (red == 16 && componentType == GL_UNSIGNED_NORMALIZED)))))) &&
      samples <= 1 && (encoding == GL_LINEAR || (packed422 && encoding == GL_SRGB)))
    candidate = pl_opengl_wrap(m_gl->gpu, &output);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  if (!candidate && (hdr10 || m_live))
  {
    CLog::Log(LOGERROR, "CB1 scanout unavailable: rgb={}/{}/{} samples={} encoding={:#x} packed={}",
              red, green, blue, samples, encoding, packed422);
    return false;
  }
  // The caller has retired previous GPU use before replacing this borrowed wrapper.
  pl_tex_destroy(m_gl->gpu,&m_scanout);
  m_scanout = candidate;
  m_scanoutFramebuffer = output.framebuffer;
#ifdef CB1_HAS_HDR10_AI
  m_aiOutputAccepted = false;
  m_aiGuidance.reset();
#endif
  m_hdr10 = hdr10;
  m_hdr10Packed = packed422 && hdr10 && !sdr;
  m_outputBits = std::min(red, std::min(green, blue));
  m_failedIdentity = {};
  if (DVBRIDGE::DiagnosticsEnabled())
    DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge renderer init: rgb={}/{}/{} samples={} linear={} direct_target={} renderer={} packer={}",
        red, green, blue, samples, encoding == GL_LINEAR, m_scanout != nullptr,
        m_renderer != nullptr, m_packer != nullptr);
  // A half-float HDR drawable carries 10-bit PQ codes, not 16-bit integers.
  if (hdr10 && !sdr && m_outputBits == 16 && m_scanout->params.format->type == PL_FMT_FLOAT)
    m_outputBits = 10;
  return true;
}

bool CDVBridgeGLES::SetHDR10Session(const dvbridge_hdr10_session& session, uint64_t stream,
                                  bool limited, bool tenBit422)
{
  if (m_prepared || m_pending)
    return false;
  m_hdr10Limited = limited;
  m_hdr10PackedBits = tenBit422 ? 10 : 12;
  if (m_hdr10Session && stream && stream == m_hdr10SessionStream)
    return true;
  if (m_hdr10Session && !stream)
    return false;
  m_hdr10Session = session;
  m_hdr10SessionStream = stream;
  return true;
}

bool CDVBridgeGLES::SetSDROutputRange(bool limited)
{
  if (m_hdr10Limited == limited) return true;
  if (m_pending || m_prepared) return false;
  m_geometryRevision = DVBRIDGE::NextRevisionAfter(
      std::max({m_geometryRevision, m_committedRevision, m_pendingIdentity.revision}));
  if (!m_geometryRevision) return false;
  m_hdr10Limited = limited;
  return true;
}

void CDVBridgeGLES::Reset()
{
  ClearInheritedGLErrors();
  Summary("reset");
  Cancel();
  cb1_hdr10plus_analysis_clear_scene(m_hdr10plusAnalysis);
  cb1_hdr10plus_analysis_clear_scene(m_hdr10plusGradedAnalysis);
  m_rawELCache.clear();
  m_firstFrame = true;
  DVBRIDGE::StreamTelemetry::ClearOutput();
  m_pendingInfo = 0;
  m_direct = false;
#ifdef CB1_HAS_HDR10_AI
  m_aiFrame = false;
#endif
  m_pendingHDR10Fallback = 0;
  dvbridge_renderer_reset(m_renderer);
}

bool CDVBridgeGLES::Prepare(const Layer& base, const Layer* enhancement,
                          const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked,
                          const CB1::Processing::Config* curve)
{
  ClearInheritedGLErrors();
  m_prepared = m_packed = false;
  m_direct = false;
  if (!m_renderer)
    return Failure("renderer-unavailable");
  if (m_hdr10 && !m_hdr10Session)
    return Failure("hdr10-session-unavailable");
  if (enhancement && enhancement->pts != base.pts)
    return Failure("source-association");
  if (!metadata.Data())
    return Failure("metadata-unavailable");
  dvbridge_renderer_set_optimized_dv(m_renderer,m_requested.optimizedDV);
  dvbridge_renderer_set_processing_optimizations(m_renderer,m_requested.processingOptimizations);
  ApplyOverlayVisibility(m_effectiveMode);
  dvbridge_gl_frame bl{}, el{};
  if (!ImportDVLayer(&bl,m_gl->gpu,base))
    return Failure("base-import");
  const double ptsSeconds = EnginePtsSeconds(base);
  const double elPts = enhancement ? ptsSeconds : std::numeric_limits<double>::quiet_NaN();
  if (enhancement)
  {
    if (!ImportDVLayer(&el,m_gl->gpu,*enhancement))
    {
      dvbridge_gl_frame_release(&bl);
      return Failure("enhancement-import");
    }
    bl.frame.enhancement_layer = &el.frame;
  }
  if (curve && geometry.ignore_l5 &&
      !dvbridge_profile_picture_area(m_renderer, &bl.frame, metadata.Data(), metadata.Size(), &geometry))
  {
    dvbridge_gl_frame_release(&el);
    dvbridge_gl_frame_release(&bl);
    return Failure("profile-picture-area");
  }
  // HDR10+ analysis and its graded second pass share this picture boundary.
  if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS)
    m_sourceGeometry = geometry;
  // Subtitle-only frames compose before packing. Other GUI retains 32F composition.
  const bool hdr10plus = m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS;
  if (m_hdr10 && !hdr10plus && allowPacked && m_directUsable && m_scanout && !geometry.x && !geometry.y &&
      geometry.width == geometry.target_width && geometry.height == geometry.target_height)
  {
    m_direct = dvbridge_render_hdr10_direct_curve(m_renderer, &*m_hdr10Session, &bl.frame,
        metadata.Data(), metadata.Size(), ptsSeconds, elPts, geometry, m_scanout,
        true, m_hdr10Limited, m_outputBits, curve);
    if (!m_direct)
    {
      Failure("hdr10-direct-unavailable-using-composition");
      m_directUsable = false;
      m_asyncEligible = false;
      dvbridge_renderer_reset(m_renderer);
    }
  }
  if (!m_hdr10 && allowPacked && (m_directUsable || dvbridge_mode_native_reference(m_effectiveMode)) &&
      m_scanout)
  {
    if(dvbridge_mode_native_reference(m_effectiveMode))
    {
      auto renderMaster=m_effectiveMode == DVBRIDGE_MODE_REFERENCE_COMPACT ? dvbridge_render_reference_compact : m_requested.masterIPT ? dvbridge_render_master_reference_ipt : dvbridge_render_master_reference;
      const auto status=renderMaster(m_renderer,&bl.frame,metadata.Data(),metadata.Size(),
          ptsSeconds,elPts,geometry,m_scanout,true,m_nativeOverlayEnabled ? &m_nativeOverlay : nullptr);
      m_direct=status==CB1_MASTER_READY;
      if(!m_direct) Failure(status==CB1_MASTER_INVALID ? "master-reference-invalid-metadata" :
          status==CB1_MASTER_UNSUPPORTED ? "master-reference-unsupported-contract" :
          status==CB1_MASTER_GPU_UNAVAILABLE ? "master-reference-gpu-unavailable" : "master-reference-unavailable");
    }
    else m_direct = m_nativeOverlayEnabled ?
        dvbridge_render_packed_overlay(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
            ptsSeconds, elPts, geometry, m_scanout, true, &m_nativeOverlay) :
        dvbridge_render_packed(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
            ptsSeconds, elPts, geometry, m_scanout, true);
    if (m_direct && m_nativeOverlayEnabled)
      m_nativeOverlayPrimed = true;
    if (!m_direct)
    {
      if(!dvbridge_mode_native_reference(m_effectiveMode))
      {
        Failure("direct-path-unavailable-using-composition");
        m_directUsable = false;
      }
      m_asyncEligible = false;
      dvbridge_renderer_reset(m_renderer);
    }
  }
  m_prepared = m_direct || (!dvbridge_mode_native_reference(m_effectiveMode) && (m_hdr10 && !hdr10plus ?
      dvbridge_render_hdr10_rgb_curve(m_renderer, &*m_hdr10Session, &bl.frame,
          metadata.Data(), metadata.Size(), ptsSeconds, elPts, geometry, curve) :
      hdr10plus && m_hdr10plusGraded ?
      dvbridge_render_hdr10plus_rgb_curve(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
          ptsSeconds, elPts, geometry, curve) :
      hdr10plus && m_hdr10plusCurveSource ?
      dvbridge_render_hdr10plus_probe(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
          ptsSeconds, elPts, geometry) :
      dvbridge_render_rgb(m_renderer, &bl.frame, metadata.Data(), metadata.Size(),
          ptsSeconds, elPts, geometry)));
  m_pendingInfo = 0;
  if (m_prepared)
  {
    // The renderer has validated all metadata offsets and extension bounds.
    const auto* parsed = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
    if (m_hdr10 && !hdr10plus)
    {
      const auto* l1 = av_dovi_find_level(parsed, 1);
      const bool usable = l1 && l1->l1.min_pq <= l1->l1.avg_pq &&
          l1->l1.avg_pq <= l1->l1.max_pq && l1->l1.max_pq <= 4095 && l1->l1.max_pq;
      m_pendingHDR10Fallback = usable ? 0u : l1 ? 2u : 1u;
      if (m_pendingHDR10Fallback) m_asyncEligible = false;
    }
    // An enhancement surface can also belong to MEL. Report FEL only when
    // the same mapping used by the renderer actually reconstructs residuals.
    dvbridge_color color{};
    const bool fel = enhancement &&
                     dvbridge_map_color(&color, metadata.Data(), metadata.Size(), true) &&
                     color.dovi.nlq_active;
    if (!m_live) DVBRIDGE::StreamTelemetry::Metadata(parsed, fel, m_outputBits);
    else m_pendingMetadata = metadata;
    m_pendingInfo = (m_hdr10 ? CDVPlaybackInfo::HDR10 : CDVPlaybackInfo::HDMI) |
                   (fel ? CDVPlaybackInfo::FEL : 0u);
    for (int i = 0; i < parsed->num_ext_blocks; ++i)
    {
      const auto level = av_dovi_get_ext(parsed, i)->level;
      if (level == 3 || level == 8 || level == 9 || level == 10 || level == 11 || level == 254)
        m_pendingInfo |= CDVPlaybackInfo::CM4;
    }
  }
  dvbridge_gl_frame_release(&el);
  dvbridge_gl_frame_release(&bl);
  if (!m_prepared)
    return Failure("render-prepare");
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    ++m_prepares;
    m_directFrames += m_direct;
    if (m_firstFrame)
    {
      m_firstFrame = false;
      m_lastSummary = DVBRIDGE::DiagnosticNowMs();
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge first frame: source={}x{} output={}x{} offset={},{} enhancement={} fel={} cm4={} direct={} bl_layout={} bl_texture={}x{} el={}x{} el_layout={} el_texture={}x{} bl_chroma={} el_chroma={} bl_uv_texture={}x{} el_uv_texture={}x{} bl_texture_ids={},{} el_texture_ids={},{}",
          base.width, base.height, geometry.width, geometry.height, geometry.x, geometry.y,
          enhancement != nullptr, bool(m_pendingInfo & CDVPlaybackInfo::FEL),
          bool(m_pendingInfo & CDVPlaybackInfo::CM4), m_direct,
          int(base.layout), base.planes[0].width, base.planes[0].height,
          enhancement ? enhancement->width : 0, enhancement ? enhancement->height : 0,
          enhancement ? int(enhancement->layout) : -1,
          enhancement ? enhancement->planes[0].width : 0, enhancement ? enhancement->planes[0].height : 0,
          int(base.chromaLocation), enhancement ? int(enhancement->chromaLocation) : -1,
          base.planes[1].width,base.planes[1].height,
          enhancement ? enhancement->planes[1].width : 0,enhancement ? enhancement->planes[1].height : 0,
          base.planes[0].texture,base.planes[1].texture,
          enhancement ? enhancement->planes[0].texture : 0,enhancement ? enhancement->planes[1].texture : 0);
    }
  }
  return m_prepared;
}

DVBRIDGE::SourceBinding CDVBridgeGLES::SelectionIdentity(DVBRIDGE::SourceBinding binding,
    const DVBRIDGE::OutputPreferences& preferences, dvbridge_mode mode) const
{
  // Availability observes an existing processing transaction only with exact
  // original source, saved policy and effective-mode proof, never key ordering.
  if (!binding.Valid() || binding != m_pendingBinding || mode == DVBRIDGE_MODE_DISABLED ||
      !m_requested.SameValues(preferences) || m_requested.revision != preferences.revision ||
      mode != m_effectiveMode || dvbridge_identity_equal(&m_failedIdentity, &m_pendingIdentity))
    return {};
  if (!m_pending && (!m_hasCommitted || binding != m_committedBinding ||
      m_pendingIdentity.revision != m_committedRevision || mode != m_committedMode))
    return {};
  return {m_pendingIdentity.stream,m_pendingIdentity.picture,m_pendingIdentity.revision};
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PrepareFrame(const Layer& base, const Layer* enhancement,
    const CDVMetadataBuffer& metadata, dvbridge_geometry geometry,
    const DVBRIDGE::OutputPreferences& preferences, bool allowPacked, const dvbridge_policy* selected,
    bool allowAsync, const CB1::Processing::Config* curve, std::string_view curveName)
{
  if (base.binding.Valid()) BeginDiagnosticStream(base.binding.stream);
  DVBRIDGE::ObserveDiagnostic(base.binding.stream,base.binding.picture,base.binding.revision,
      preferences.revision,"prepare-entry",preferences.output != DVBRIDGE::OutputMode::Disabled,false);
  if (m_submission.asyncEligible) m_submission = {};
  const bool expansion = base.sdrInput && selected && !metadata.Data() && !enhancement &&
      (selected->mode == DVBRIDGE_MODE_HDR10_BASIC || selected->mode == DVBRIDGE_MODE_STANDARD);
  const bool plainSDR = selected && selected->mode == DVBRIDGE_MODE_SDR &&
      base.sourceInfo.profile == 0 && !metadata.Data() && !enhancement;
  const bool convertedPlayerLed = selected && selected->mode == DVBRIDGE_MODE_PLAYER_LED &&
      !base.sourceInfo.profile && !metadata.Data() && !enhancement;
  if (!base.binding.Valid() || (!plainSDR && !expansion && !convertedPlayerLed &&
      base.binding != metadata.Binding()) ||
      !std::isfinite(base.pts) ||
      (enhancement && (enhancement->binding != base.binding ||
          !std::isfinite(enhancement->pts) || enhancement->pts != base.pts)))
  { Failure("source-association"); m_asyncEligible = false; return FrameStatus::Failed; }
  if (!m_renderer || !m_context || m_context->Quarantined())
  { Failure("renderer-unavailable"); m_asyncEligible = false; return FrameStatus::Failed; }
  const bool asyncSetting = m_playerLed || m_context->AsyncPreparation(base.binding.stream);
  auto policy = selected ? *selected : preferences.Policy();
  cb1_master_el_source referenceEL{};
  if (enhancement && (policy.mode == DVBRIDGE_MODE_REFERENCE_COMPACT ||
                      policy.mode == DVBRIDGE_MODE_HDR10_EXPERT))
  {
    referenceEL.filter = enhancement->layout == DVBRIDGE_Y416 ? PL_CB1_DOVI_EL_PREFILTERED :
        preferences.felUpscaling == 2 ? PL_CB1_DOVI_EL_MASTER : PL_CB1_DOVI_EL_BILINEAR;
    referenceEL.native_width = enhancement->originalELWidth;
    referenceEL.native_height = enhancement->originalELHeight;
    referenceEL.native_phase = SourceChroma(enhancement->chromaLocation,7)==PL_CHROMA_TOP_LEFT;
  }
  dvbridge_renderer_set_reference_el_source(m_renderer,&referenceEL);
  const auto scalingMethod = OutputScalingMethod(base, geometry);
  // An explicit bilinear selection can use the same fused path.
  geometry.linear_zoom = scalingMethod.first == VS_SCALINGMETHOD_LINEAR && !curve &&
                         dvbridge_mode_native_reference(policy.mode) &&
                         geometry.full_source_zoom &&
                         dvbridge_geometry_native_zoom(geometry);
  if (policy.mode == DVBRIDGE_MODE_HDR10PLUS && !m_hdr10plusSubmits)
    DVBRIDGE::DiagnosticReserveProgress();
  if (dvbridge_mode_native_reference(policy.mode) && !allowPacked && !curve)
  {
    // The next GUI pass can create its composition target. No render was attempted.
    DVBRIDGE::DiagnosticStage("master-await-overlay");
    return FrameStatus::Busy;
  }
  // A selected policy already passed output admission, including compatibility routes.
  if (!selected &&
      (policy.mode == DVBRIDGE_MODE_HDR10_EXPERT || policy.mode == DVBRIDGE_MODE_ENHANCED_DV) && !preferences.ProfileValid(policy.mode))
    return FrameStatus::Unsupported;
  // Capture the proven observation key before geometry or refresh rekeys work.
  dvbridge_renderer_set_l2_trims_disabled(m_renderer, preferences.L2TrimsDisabled(policy.mode, expansion));
  auto cmv40 = preferences.CMv40Options(policy.mode, expansion);
  if (policy.mode == DVBRIDGE_MODE_PLAYER_LED || policy.mode == DVBRIDGE_MODE_HDR10_EXPERT)
    cmv40.tv_peak = policy.tv.peak_nits;
  dvbridge_renderer_set_cmv40(m_renderer, &cmv40);
  const auto admissionIdentity = SelectionIdentity(base.binding, preferences,
      policy.mode);
  const bool sameGeometry = geometry.source_width == m_sourceGeometry.source_width &&
      geometry.ignore_l5 == m_sourceGeometry.ignore_l5 &&
      geometry.linear_zoom == m_sourceGeometry.linear_zoom &&
      geometry.source_height == m_sourceGeometry.source_height &&
      geometry.x == m_sourceGeometry.x && geometry.y == m_sourceGeometry.y &&
      geometry.width == m_sourceGeometry.width && geometry.height == m_sourceGeometry.height &&
      geometry.target_width == m_sourceGeometry.target_width &&
      geometry.target_height == m_sourceGeometry.target_height &&
      std::equal(std::begin(geometry.crop), std::end(geometry.crop), std::begin(m_sourceGeometry.crop)) &&
      std::equal(std::begin(geometry.placement), std::end(geometry.placement), std::begin(m_sourceGeometry.placement)) &&
      scalingMethod == m_spatialMethod;
  if (curve)
  {
    const auto context = std::make_tuple(base.binding.stream, base.binding.revision,
        preferences.revision, curve->revision, curve->profile_id, curve->profile_revision,
        policy.mode, policy.lldv_edid_generation, policy.tv.peak_nits);
    if (!sameGeometry || context != m_dynamicContext)
    {
      m_dynamicContext = context;
      ++m_dynamicRevision;
    }
  }
  if ((m_geometryKnown && !sameGeometry) ||
      (policy.mode == DVBRIDGE_MODE_SDR && policy.sdr.gamut != m_sdrGamut) ||
      policy.lldv_edid_generation != m_lldvEdidGeneration)
    m_geometryRevision = DVBRIDGE::NextRevisionAfter(std::max({preferences.revision,base.binding.revision,m_geometryRevision}));
  if (policy.mode == DVBRIDGE_MODE_SDR) m_sdrGamut = policy.sdr.gamut;
  m_lldvEdidGeneration = policy.lldv_edid_generation;
  m_sourceGeometry = geometry;
  m_geometryKnown = true;
  uint64_t revision = std::max({preferences.revision, base.binding.revision, m_geometryRevision,
                                curve ? curve->revision : 0});
  // Retire stale work before rekeying the displayed picture in pause.
  if (m_pending && m_hasCommitted &&
      policy.mode == m_committedMode && base.binding == m_committedBinding &&
      m_committedOverlayRequiresFullRaster != m_overlayRequiresFullRaster &&
      (m_pendingBinding != base.binding ||
       m_pendingOverlayRequiresFullRaster != m_overlayRequiresFullRaster))
    Cancel();
  // A GUI rekey can return Busy while retiring the previous picture. Keep
  // async admission for the exact overlay-only transaction across retries.
  // SDR expansion may use the RGB pass despite an enabled native overlay.
  const bool overlayRefresh = m_hasCommitted &&
      m_committedMode == policy.mode && base.binding == m_committedBinding &&
      sameGeometry && allowPacked && allowAsync &&
      (((dvbridge_mode_native_reference(policy.mode) ||
         (policy.mode == DVBRIDGE_MODE_STANDARD && curve)) && m_committedPacked &&
        m_nativeOverlayRevision != m_committedOverlayRevision) ||
       (expansion && ((policy.mode == DVBRIDGE_MODE_STANDARD &&
        m_nativeOverlayRevision != m_committedOverlayRevision) ||
        (policy.mode == DVBRIDGE_MODE_HDR10_BASIC && !m_committedPacked))));
  if (!overlayRefresh || revision != m_overlayRefreshRevision)
    m_overlayRefreshRevision = 0;
  bool asyncOverlayRefresh = false;
  if (!m_pending && m_hasCommitted && base.binding == m_committedBinding &&
      revision == m_committedRevision && (!allowPacked || !m_committedPacked ||
          m_nativeOverlayRevision != m_committedOverlayRevision))
  {
    // Reblending GUI over the same picture needs a new render identity.
    // The transport and its presentation lead do not change with it.
    asyncOverlayRefresh = sameGeometry && allowPacked &&
        (policy.mode == DVBRIDGE_MODE_HDR10_EXPERT ||
         (policy.mode == DVBRIDGE_MODE_SDR && !m_committedPacked));
    // Explicit refresh of an equal-PTS source is a new processing transaction.
    revision = m_geometryRevision = DVBRIDGE::NextRevisionAfter(revision);
    if (!revision) return FrameStatus::Failed;
    if (overlayRefresh) m_overlayRefreshRevision = revision;
  }
  if (m_failedIdentity.stream == base.binding.stream &&
      m_failedIdentity.picture == base.binding.picture && m_failedIdentity.revision == revision)
    return FrameStatus::Failed;
  if (m_pending)
  {
    const bool sameTransaction = base.binding == m_pendingBinding &&
        revision == m_pendingIdentity.revision && policy.mode == m_effectiveMode &&
        (allowPacked || !m_direct) &&
        m_pendingOverlayRequiresFullRaster == m_overlayRequiresFullRaster;
    // GUI composition follows analysis; retain source work across GUI changes.
    if (sameTransaction && m_direct && m_dvPolicyActive &&
        (m_effectiveMode == DVBRIDGE_MODE_ENHANCED_DV ||
         ((m_effectiveMode == DVBRIDGE_MODE_STANDARD || dvbridge_mode_native_reference(m_effectiveMode)) &&
          curve && m_pendingCurveRevision)) && m_pendingMetadata.Data() &&
        (m_pendingOverlayRevision != m_nativeOverlayRevision || m_pendingOverlayVisible != m_overlayVisible) &&
        dvbridge_render_dv_policy_update_overlay(m_renderer,
            m_nativeOverlayEnabled ? &m_nativeOverlay : nullptr,m_overlayVisible))
    {
      m_pendingOverlayRevision = m_nativeOverlayRevision;
      m_pendingOverlayVisible = m_overlayVisible;
    }
    if (sameTransaction &&
        m_pendingOverlayVisible == m_overlayVisible &&
        (!m_direct || m_pendingOverlayRevision == m_nativeOverlayRevision))
      return PollReady() ? FrameStatus::Ready : FrameStatus::Pending;
    Cancel();
  }
  m_pendingCurveInputHdr.reset();
  m_pendingHDR10NativeProfile = false;
  m_pendingCurveName.clear();
  m_pendingCurveId = m_pendingCurveRevision = 0;
  m_pendingCurveTarget = 0;
  std::optional<CB1::Processing::Config> activeCurve;
  if (curve)
  {
    activeCurve = *curve;
    activeCurve->revision = revision;
    activeCurve->dynamic_revision = m_dynamicRevision;
    dvbridge_geometry_source(geometry, activeCurve->dynamic_source_crop);
    m_pendingCurveInputHdr = activeCurve->source_hdr;
    m_pendingCurveName = curveName;
    m_pendingCurveId = activeCurve->profile_id;
    m_pendingCurveRevision = activeCurve->profile_revision;
    m_pendingCurveTarget = activeCurve->target_nits;
  }
  const auto* dtm = activeCurve ? &*activeCurve : nullptr;
  m_pendingCurveSourceRevision = curve ? curve->revision : 0;
  const bool eligible = allowAsync && asyncSetting && !m_fallback && !m_pendingHDR10Fallback &&
      policy.mode != DVBRIDGE_MODE_DISABLED && m_hasCommitted && sameGeometry &&
      base.lease && (!enhancement || enhancement->lease) &&
      (m_directUsable || dvbridge_mode_native_reference(policy.mode)) &&
      m_committedMode == policy.mode && base.binding.stream == m_committedBinding.stream &&
      base.binding.revision == m_committedBinding.revision &&
      (revision == m_committedRevision || asyncOverlayRefresh ||
       (m_overlayRefreshRevision != 0 && revision == m_overlayRefreshRevision));
  if (m_dvPolicyActive)
  {
    const auto status = eligible && allowPacked ?
        dvbridge_render_dv_policy_advance(m_renderer) : dvbridge_render_dv_policy_poll(m_renderer);
    if (status != DVBRIDGE_DV_IDLE)
      return status == DVBRIDGE_DV_FAILED ? FrameStatus::Failed : FrameStatus::Busy;
    m_dvPolicyActive = false;
    m_context->SourceReadComplete();
  }
  if (m_playerLedCpu &&
      (!m_playerLedCpuDevice || m_playerLedCpu->source.stream != base.binding.stream ||
       m_playerLedCpu->source.revision != base.binding.revision ||
       m_playerLedCpu->revision != revision))
    ResetPlayerLedCpu();
  if (m_playerLedCpu)
  {
    // Do not abandon queued CPU carriers just to obtain a Studio GPU sample.
    // Their normal presentation owner drains them before admitting the sample.
    if (m_studioGpuSample && PlayerLedCpuPending())
      return FrameStatus::Busy;
    // Kodi may redraw the same source before its queued carrier reaches KMS.
    if (allowPacked && m_playerLedCpu->source == base.binding &&
        m_playerLedCpu->generation == base.sourceInfo.informationGeneration)
      return FrameStatus::Reused;
    if (m_playerLedCpu->Backpressured()) return FrameStatus::Busy;
  }
  const auto retired = m_context->Poll(eligible || (m_playerLedCpuDevice && m_playerLedCpu));
  if (retired != DVBRIDGE_DV_IDLE)
    return retired == DVBRIDGE_DV_FAILED ? FrameStatus::Failed : FrameStatus::Busy;
  if (m_hasCommitted && allowPacked && m_committedPacked &&
      base.binding == m_committedBinding && revision == m_committedRevision &&
      policy.mode == m_committedMode && policy.mode == m_effectiveMode)
    return FrameStatus::Reused;
  m_live = true;
#ifdef CB1_HAS_HDR10_AI
  m_aiFrame = m_aiOutputAccepted = false;
  m_sourceHLG = base.hlg;
#endif
  m_pendingExpansion = expansion;
  m_guiComposed = false;
  m_pendingOverlayRevision = m_nativeOverlayRevision;
  m_pendingOverlayVisible = m_overlayVisible;
  m_pendingOverlayRequiresFullRaster = m_overlayRequiresFullRaster;
  m_requested = preferences;
  m_spatialMethod = scalingMethod;
  m_context->SetSpatialMethod(m_spatialMethod.first, m_spatialMethod.second,
      dvbridge_mode_native_reference(policy.mode) ||
      policy.mode == DVBRIDGE_MODE_PLAYER_LED || policy.mode == DVBRIDGE_MODE_HDR10_EXPERT,
      base.binding.stream);
  policy.revision = revision;
  dvbridge_renderer_set_optimized_dv(m_renderer,preferences.optimizedDV);
  dvbridge_renderer_set_fel_filter(m_renderer, preferences.felUpscaling == 2 ? DVBRIDGE_FEL_REFERENCE : preferences.felUpscaling == 1 || (enhancement && enhancement->layout != DVBRIDGE_Y416) ? DVBRIDGE_FEL_BILINEAR : DVBRIDGE_FEL_DEFAULT);
  dvbridge_renderer_set_processing_optimizations(m_renderer,preferences.processingOptimizations);
  ApplyOverlayVisibility(policy.mode);
  m_fallback = false;
  m_asyncEligible = eligible;
  const auto previousMode=m_effectiveMode;
  m_effectiveMode = policy.mode;
  m_pendingRecipe = base.sourceInfo.profile && metadata.Data()
      ? DVBRIDGE::PreparedCurveRecipe(policy, false) : DVBRIDGE::CurveRecipe::Unspecified;
  m_hdr10plusMetadata.reset();
  if (policy.mode == DVBRIDGE_MODE_HDR10PLUS) m_pendingHDR10Fallback = 0;
  if (policy.mode == DVBRIDGE_MODE_DISABLED) return FrameStatus::Unsupported;
  m_pendingBinding = base.binding;
  m_pendingSourceInfo = base.sourceInfo;
  m_analyzerMasteringNits = preferences.fixedTonePeak.AnalyzerReference(base.sdrInput);
  m_pendingSdrSource = base.sourceInfo.profile ? VideoSdrSource::Unknown :
      base.hlg ? VideoSdrSource::HLG :
      base.hdr10PlusSource ? VideoSdrSource::HDR10Plus : VideoSdrSource::Unknown;
  m_pendingSDRHDRInputUsed = 0;
  m_pendingSDRHDRInputValues = {};
  m_pendingIdentity = {base.binding.stream,base.binding.picture,revision};
  BeginStudioPeak(base.pts, true);
  const auto requested = convertedPlayerLed ? policy : expansion ? preferences.SDRExpansionPolicy() :
      !base.sourceInfo.profile && policy.mode == DVBRIDGE_MODE_SDR ?
      preferences.HDR10Policy() : preferences.Policy();
  DVBRIDGE::StreamTelemetry::NativeRequest({base.binding.stream,base.binding.picture,revision},
      DVBRIDGE::PolicyCode(requested),DVBRIDGE::PolicyCode(policy),
      admissionIdentity.Valid() ? admissionIdentity :
          DVBRIDGE::SourceBinding{base.binding.stream,base.binding.picture,preferences.revision});
  if (m_auditStream!=base.binding.stream || m_auditSource!=base.binding.revision ||
      m_auditPolicy!=preferences.revision || previousMode!=m_effectiveMode)
  {
    m_auditStream=base.binding.stream; m_auditSource=base.binding.revision;
    m_auditPolicy=preferences.revision;
    if (++m_auditSerial==std::numeric_limits<int>::max())
    {
      m_auditSerial=1;
      m_auditRequestedSerial=m_auditPreparedSerial=m_auditCommittedSerial=0;
    }
  }
  // A phase remains pending across failed/superseded pictures and exhausted
  // log budgets. Only its emitted report consumes this source/settings epoch.
  if (m_auditRequestedSerial!=m_auditSerial && DVBRIDGE::DetailedDiagnosticsEnabled() &&
      m_auditRequested.Record(DVBRIDGE::DiagnosticNowMs(),"requested",m_auditSerial))
  {
    m_auditRequestedSerial=m_auditSerial;
    DVBRIDGE::DiagnosticLog(LOGINFO,"DVBridge policy requested: source={}/{}/{} policy={} requested={} effective={} eligible={} fallback={} l2_trims_disabled={} method={} tv_peak={} tv_panel={} tv_gamut={} tv_profile_valid={} l5_disabled={}",
        base.binding.stream,base.binding.picture,base.binding.revision,revision,
        int(requested.mode),int(policy.mode),!m_fallback,m_fallback,preferences.L2TrimsDisabled(policy.mode),
        preferences.method,preferences.peak,preferences.panel,preferences.gamut,preferences.ProfileValid(),geometry.ignore_l5);
    const auto admission=DVBRIDGE::StreamTelemetry::Read().transaction;
    DVBRIDGE::DiagnosticLog(LOGINFO,"DVBridge output admission: generation={} source_known={} gpu_known={} native_dv={} hdr10={} requested={} effective={} reason={}",
        admission.capabilities.generation,admission.capabilities.sourceKnown,admission.capabilities.processingKnown,
        admission.capabilities.nativeDV,admission.capabilities.hdr10,
        CDVPlaybackInfo::RequestedPolicy(admission.requested),CDVPlaybackInfo::RequestedPolicy(admission.effective),
        CDVPlaybackInfo::Reason(admission.reason));
  }
  const bool regradedDV = !expansion && dtm && dvbridge_mode_native_reference(policy.mode);
  m_advanced = expansion || regradedDV || policy.mode == DVBRIDGE_MODE_SDR || policy.mode == DVBRIDGE_MODE_HDR10_EXPERT ||
      policy.mode == DVBRIDGE_MODE_ENHANCED_DV || policy.mode == DVBRIDGE_MODE_PLAYER_LED;
  m_context->Retain(base.lease, enhancement ? enhancement->lease : nullptr);
  if (!m_advanced)
  {
    m_hdr10plusGraded = m_hdr10plusCreativeRefused = false;
    m_hdr10plusCurveSource.reset();
    if (policy.mode == DVBRIDGE_MODE_HDR10PLUS && dtm)
    {
      if (!CB1::ToneCurves::HDR10PlusCurveLabEnabled()) return FrameStatus::Unsupported;
      if (!m_hdr10 || m_hdr10plusVersion < 0 || !base.lease || (enhancement && !enhancement->lease) ||
          !std::isfinite(base.pts))
        return FrameStatus::Unsupported;
      m_hdr10plusSourcePts = base.pts;
      m_hdr10plusCurveSource.emplace(HDR10PlusCurveSource{base,
          enhancement ? std::optional<Layer>(*enhancement) : std::nullopt,*dtm});
    }
    const bool prepared = Prepare(base,enhancement,metadata,geometry,allowPacked,dtm);
    const auto hdr10plus = prepared && policy.mode == DVBRIDGE_MODE_HDR10PLUS ?
        BeginHDR10Plus() : FrameStatus::Ready;
    const bool fenced = m_context->FenceLastUse();
    m_pending = prepared && fenced &&
        (hdr10plus == FrameStatus::Ready || hdr10plus == FrameStatus::Pending);
    if (m_pending && m_prepared) PreparedAudit();
    if (!fenced || !prepared) return FrameStatus::Failed;
    return hdr10plus;
  }
  if (!base.lease || (enhancement && !enhancement->lease))
  { Failure("policy-source-lease"); return FrameStatus::Failed; }
  dvbridge_gl_frame bl{}, el{};
  if (!ImportDVLayer(&bl,m_gl->gpu,base,&m_pendingSDRHDRInputUsed))
  { Failure("policy-base-import"); return FrameStatus::Failed; }
  const auto& importedHDR=bl.frame.color.hdr;
  m_pendingSDRHDRInputValues={importedHDR.scene_max[0],importedHDR.scene_max[1],
      importedHDR.scene_max[2],importedHDR.scene_avg};
  if (enhancement)
  {
    if (!ImportDVLayer(&el,m_gl->gpu,*enhancement))
    {
      dvbridge_gl_frame_release(&bl);
      Failure("policy-enhancement-import");
      return FrameStatus::Failed;
    }
    bl.frame.enhancement_layer = &el.frame;
  }
  if (metadata.Data() && !geometry.ignore_l5 &&
      (policy.mode == DVBRIDGE_MODE_PLAYER_LED || policy.mode == DVBRIDGE_MODE_HDR10_EXPERT))
    dvbridge_lldv_picture_area(m_renderer, &m_pendingIdentity, &bl.frame, metadata.Data(),
                               metadata.Size(), &geometry);
  if (dtm && geometry.ignore_l5 && metadata.Data() &&
      !dvbridge_profile_picture_area(m_renderer, &bl.frame, metadata.Data(), metadata.Size(), &geometry))
  {
    dvbridge_gl_frame_release(&el);
    dvbridge_gl_frame_release(&bl);
    m_context->FenceLastUse();
    Failure("profile-picture-area");
    return FrameStatus::Failed;
  }
  const double ptsSeconds = EnginePtsSeconds(base);
  const double elPts = ptsSeconds;
  FrameStatus result = FrameStatus::Failed;
  std::string sdrAudit;
  m_prepared = m_packed = m_direct = false;
#ifdef CB1_HAS_HDR10_AI
  if (expansion)
  {
    const bool dv = policy.mode == DVBRIDGE_MODE_STANDARD;
    if (!dv)
    {
      m_prepared=dvbridge_render_sdr_hdr10_curve(m_renderer,&policy,&m_pendingIdentity,
          &bl.frame,base.pts,geometry,dtm);
      m_pending=m_prepared;
      result=m_prepared ? FrameStatus::Ready : FrameStatus::Failed;
    }
    else
    {
      pl_frame pq{};
      cb1_ai_result description{};
#if CB1_SDR_EXPANSION_API >= 3
      dvbridge_renderer_set_sdr_source_epoch(m_renderer,base.binding.revision);
#endif
      const auto status=dvbridge_prepare_sdr_expansion_curve(m_renderer,&m_pendingIdentity,
          &bl.frame,base.pts,true,&pq,&description,dtm);
      if (status == CB1_AI_READY)
      {
        const auto& raw=description.raw;
        m_pendingExpansionL1L3={raw.l1_min,raw.l1_max,raw.l1_avg,raw.l3_min,raw.l3_max,raw.l3_avg};
        const bool fullRaster=!geometry.x && !geometry.y &&
            geometry.width==geometry.target_width && geometry.height==geometry.target_height;
        m_dvPolicyActive=true;
        bool rendered=false;
        if (allowPacked && m_directUsable && m_scanout &&
            (fullRaster || (preferences.optimizedDV && geometry.width==geometry.source_width &&
             geometry.height==geometry.source_height)))
        {
          rendered=dvbridge_render_hdr10_ai_packed_overlay(m_renderer,&policy,&description,&pq,
              &geometry,m_scanout,m_scanoutFramebuffer,true,
              m_nativeOverlayEnabled ? &m_nativeOverlay : nullptr);
          m_direct=rendered;
          if (m_direct && m_nativeOverlayEnabled) m_nativeOverlayPrimed=true;
          if (!rendered)
          {
            m_directUsable=m_asyncEligible=false;
            // Packed submission can have partially queued GPU work. Retry only
            // after the existing source and policy fences have retired.
            result=FrameStatus::Busy;
          }
        }
        else
          rendered=dvbridge_render_hdr10_ai_rgb(m_renderer,&policy,&description,&pq,&geometry);
        m_pending=rendered;
        if (rendered) result=FrameStatus::Pending;
      }
      else if (status==CB1_AI_PENDING)
        result=FrameStatus::Busy;
    }
    if (!m_context->FenceLastUse())
    {
      Cancel();
      result=FrameStatus::Failed;
    }
    else if (m_pending && dv && PollReady())
      result=FrameStatus::Ready;
  }
  else
#endif
  if (policy.mode == DVBRIDGE_MODE_PLAYER_LED)
  {
    m_playerLedCircuit = !convertedPlayerLed ? CB1_DV_DV_LLDV :
        base.sdrInput ? CB1_SDR_LLDV : base.hlg ? CB1_HLG_LLDV :
        base.hdr10PlusSource ? CB1_HDR10PLUS_LLDV : CB1_HDR10_LLDV;
    m_prepared = PreparePlayerLed(bl.frame, metadata, geometry, policy, ptsSeconds, elPts, dtm);
    const bool fenced = m_context->FenceLastUse();
    m_pending = m_prepared && fenced;
    result = m_pending ? FrameStatus::Ready : FrameStatus::Failed;
  }
  else if (regradedDV || policy.mode == DVBRIDGE_MODE_ENHANCED_DV)
  {
    auto status = DVBRIDGE_DV_UNSUPPORTED;
    const bool fullRaster = !geometry.x && !geometry.y &&
        geometry.width == geometry.target_width && geometry.height == geometry.target_height;
    const bool emptyOverlay = m_nativeOverlayEnabled && m_nativeOverlay.rect[0] == m_nativeOverlay.rect[2];
    // A placed picture can keep its native reconstruction with GUI. The core
    // composites the overlay in the final draw instead of prepacking the image.
    const bool placedRows = (!m_overlayVisible || m_nativeOverlayEnabled) &&
        dvbridge_adaptive_placed_rows(geometry) >= 0;
    if (regradedDV)
    {
      const bool reuseFilm = !dvbridge_identity_equal(&m_pendingIdentity,&m_studioPeakIdentity) &&
          m_committedDirectRegrade && m_hasCommitted &&
          base.binding == m_committedBinding && sameGeometry &&
          m_overlayRefreshRevision == revision && m_pendingCurveSourceRevision &&
          m_pendingCurveSourceRevision == m_committedCurveSourceRevision &&
          m_committedMode == policy.mode && allowPacked && m_directUsable && m_scanout &&
          (m_nativeOverlayEnabled || !m_overlayVisible);
      if (reuseFilm)
      {
        const dvbridge_identity prior{base.binding.stream,base.binding.picture,m_committedRevision};
        status = dvbridge_render_dv_reference_curve_reuse(m_renderer,&policy,&m_pendingIdentity,
            &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,dtm,&prior);
      }
      if (status == DVBRIDGE_DV_UNSUPPORTED)
        status = dvbridge_render_dv_reference_curve_prepare(m_renderer,&policy,&m_pendingIdentity,
            &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,dtm);
      if (allowPacked && m_directUsable && m_scanout && (m_nativeOverlayEnabled || !m_overlayVisible) &&
          (status == DVBRIDGE_DV_READY || status == DVBRIDGE_DV_PENDING))
      {
        m_direct = !m_nativeOverlayEnabled || dvbridge_render_dv_policy_update_overlay(m_renderer,
            &m_nativeOverlay, m_overlayVisible);
        if (m_direct && m_nativeOverlayEnabled) m_nativeOverlayPrimed = true;
      }
    }
    else if (allowPacked && m_directUsable && m_scanout && (fullRaster || placedRows))
    {
      status = dvbridge_render_dv_policy_prepare_packed(m_renderer,&policy,&m_pendingIdentity,
          &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,m_scanout,true,
          m_nativeOverlayEnabled && !(placedRows && emptyOverlay && !m_overlayVisible) ? &m_nativeOverlay : nullptr);
      m_direct = status == DVBRIDGE_DV_READY || status == DVBRIDGE_DV_PENDING;
      if (m_direct && m_nativeOverlayEnabled) m_nativeOverlayPrimed = true;
      if (status == DVBRIDGE_DV_UNSUPPORTED)
      {
        m_directUsable = false;
        m_asyncEligible = false;
        // Drain admitted packed work before reusing RGB fallback resources.
        const auto policyRetired = dvbridge_render_dv_policy_poll(m_renderer);
        m_dvPolicyActive = policyRetired != DVBRIDGE_DV_IDLE;
        const auto sourceRetired = m_context->Poll();
        if (policyRetired != DVBRIDGE_DV_IDLE || sourceRetired != DVBRIDGE_DV_IDLE)
        {
          dvbridge_gl_frame_release(&el);
          dvbridge_gl_frame_release(&bl);
          m_context->SourceReadComplete();
          return policyRetired == DVBRIDGE_DV_FAILED || sourceRetired == DVBRIDGE_DV_FAILED ?
              FrameStatus::Failed : FrameStatus::Busy;
        }
      }
    }
    if (!regradedDV && status == DVBRIDGE_DV_UNSUPPORTED)
      status = dvbridge_render_dv_policy_prepare(m_renderer,&policy,&m_pendingIdentity,
          &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry);
    m_dvPolicyActive = status == DVBRIDGE_DV_PENDING || status == DVBRIDGE_DV_READY ||
        status == DVBRIDGE_DV_BUSY || status == DVBRIDGE_DV_FAILED;
    m_pending = status == DVBRIDGE_DV_PENDING || status == DVBRIDGE_DV_READY;
    // Ready output can be resolved now; retain decoder surfaces through GPU use.
    const bool fenced = m_context->FenceLastUse();
    m_prepared = status == DVBRIDGE_DV_READY && fenced;
    result = status == DVBRIDGE_DV_UNSUPPORTED ? FrameStatus::Unsupported :
        status == DVBRIDGE_DV_BUSY ? FrameStatus::Busy :
        m_prepared ? FrameStatus::Ready : m_pending ? FrameStatus::Pending : FrameStatus::Failed;
    if (!fenced) { Cancel(); result = FrameStatus::Failed; }
  }
  else
  {
    // Reserve the film's representable ceiling before the GUI is composed.
    policy.expert_output_bits=m_hdr10Packed ? m_hdr10PackedBits : m_outputBits;
    policy.expert_output_limited=m_hdr10Packed || m_hdr10Limited;
    // Original decoded DV and original raw HDR are distinct from generated RPU work.
    const bool originalDV = base.sourceInfo.profile && base.sourceInfo.rpu && metadata.Data();
    const bool originalHDR = !base.sourceInfo.profile && !base.sourceInfo.rpu &&
        !base.sourceInfo.el && !base.hlg && !metadata.Data() && !enhancement;
    int directQuery=-1; // Not evaluated is distinct from a negative C query.
    const bool attemptedSDR = policy.mode == DVBRIDGE_MODE_SDR &&
        (originalDV || originalHDR) && allowPacked && m_directUsable && m_scanout &&
        (directQuery=dvbridge_render_sdr_policy_direct_eligible(m_renderer,&policy,&m_pendingIdentity,
            &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,m_scanout,m_outputBits));
    if (attemptedSDR)
      m_direct = dvbridge_render_sdr_policy_direct_curve(m_renderer,&policy,&m_pendingIdentity,
          &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,m_scanout,
          true,m_hdr10Limited,m_outputBits,dtm);
    if (policy.mode != DVBRIDGE_MODE_SDR && allowPacked && m_directUsable && m_scanout && !geometry.x && !geometry.y &&
        geometry.width == geometry.target_width && geometry.height == geometry.target_height)
    {
      m_direct = dvbridge_render_hdr10_policy_direct_curve(m_renderer,&policy,&m_pendingIdentity,
          &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,m_scanout,
          true,m_hdr10Limited,m_outputBits,dtm);
      if (!m_direct)
      {
        Failure("hdr10-policy-direct-unavailable-using-composition");
        m_directUsable = false;
        m_asyncEligible = false;
        dvbridge_render_policy_cancel(m_renderer);
      }
    }
    m_prepared = m_direct;
    if (!m_prepared && !attemptedSDR)
    {
      if (policy.mode == DVBRIDGE_MODE_SDR)
        m_prepared = dvbridge_render_sdr_policy_rgb(m_renderer,&policy,&m_pendingIdentity,
            &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry);
      else
        m_prepared = dvbridge_render_hdr10_policy_rgb_curve(m_renderer,&policy,&m_pendingIdentity,
            &bl.frame,metadata.Data(),metadata.Size(),ptsSeconds,elPts,geometry,dtm);
    }
    if (m_prepared && policy.mode==DVBRIDGE_MODE_SDR && !m_direct)
    {
      // Compose the GUI on the resolved BT.709 target, after movie tone mapping.
      // The direct-target accessor also marks paused GUI redraws for film refresh.
      m_direct = m_scanout && dvbridge_render_sdr_policy_resolve_curve(
          m_renderer,m_scanout,true,m_hdr10Limited,m_outputBits,dtm);
      m_prepared = m_direct;
    }
    const bool fenced = m_context->FenceLastUse();
    m_pending = m_prepared && fenced;
    result = m_pending ? FrameStatus::Ready : FrameStatus::Failed;
    if (result==FrameStatus::Ready && policy.mode==DVBRIDGE_MODE_SDR && directQuery>=0 &&
        m_auditPreparedSerial!=m_auditSerial && DVBRIDGE::DetailedDiagnosticsEnabled())
      sdrAudit=SDRPreparationAudit(bl.frame,enhancement ? &el.frame : nullptr,metadata,
          geometry,m_scanout,m_outputBits,m_hdr10Limited,ptsSeconds,elPts,
          {int(originalDV)+2*int(originalHDR),allowPacked,m_directUsable,bool(m_scanout),
              directQuery,attemptedSDR,attemptedSDR ? int(m_prepared) : -1});
  }
  dvbridge_gl_frame_release(&el); dvbridge_gl_frame_release(&bl);
  if (m_pending)
  {
    m_pendingMetadata = metadata;
    dvbridge_color color{};
    const bool fel = enhancement && dvbridge_map_color(&color,metadata.Data(),metadata.Size(),true) &&
        color.dovi.nlq_active;
    if (expansion)
      m_pendingInfo = policy.mode == DVBRIDGE_MODE_STANDARD ? CDVPlaybackInfo::HDMI : CDVPlaybackInfo::HDR10;
    else
      CaptureMetadata(metadata,fel);
  }
  if (result == FrameStatus::Ready) PreparedAudit(sdrAudit);
  if (result == FrameStatus::Failed) { m_failedIdentity = m_pendingIdentity; Failure("policy-prepare"); }
  return result;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PrepareCurveFrame(
    const Layer& base, dvbridge_geometry geometry, const DVBRIDGE::OutputPreferences& preferences,
    const dvbridge_policy& policy, const CB1::Processing::Config& config, const std::string& name)
{
  if (!m_renderer || !m_scanout || !m_context || !base.lease || !base.binding.Valid())
    return FrameStatus::Unsupported;
  if (m_dvPolicyActive)
  {
    const auto status = dvbridge_render_dv_policy_poll(m_renderer);
    if (status != DVBRIDGE_DV_IDLE)
      return status == DVBRIDGE_DV_FAILED ? FrameStatus::Failed : FrameStatus::Busy;
    m_dvPolicyActive = false;
    m_context->SourceReadComplete();
  }
  const auto retired = m_context->Poll();
  if (retired == DVBRIDGE_DV_FAILED) return FrameStatus::Failed;
  if (retired != DVBRIDGE_DV_IDLE) return FrameStatus::Busy;
  BeginDiagnosticStream(base.binding.stream);
  m_requested=preferences;
  m_sourceGeometry=geometry;
  m_live=true;
  m_advanced=true;
#ifdef CB1_HAS_HDR10_AI
  m_aiFrame=false;
#endif
  m_guiComposed=false;
  m_pendingOverlayRevision=m_nativeOverlayRevision;
  m_pendingHDR10Fallback=0;
  m_pendingSDRHDRInputUsed=0;
  m_pendingSDRHDRInputValues={};
  m_asyncEligible=false;
  m_effectiveMode = policy.mode;
  m_pendingRecipe = DVBRIDGE::CurveRecipe::Unspecified;
  m_pendingBinding=base.binding;
  m_pendingSourceInfo=base.sourceInfo;
  m_analyzerMasteringNits = preferences.fixedTonePeak.AnalyzerReference(base.sdrInput);
  m_pendingSdrSource = VideoSdrSource::Unknown;
  m_pendingExpansion = false;
  m_pendingExpansionL1L3 = {};
  m_pendingMetadata={};
  m_hdr10plusMetadata.reset();
  m_pendingIdentity={base.binding.stream,base.binding.picture,config.revision};
  BeginStudioPeak(base.pts, true);
  m_prepared=m_packed=m_pending=m_direct=false;
  dvbridge_gl_frame imported{};
  if (!ImportDVLayer(&imported,m_gl->gpu,base,nullptr,true))
    return FrameStatus::Failed;
  m_spatialMethod = OutputScalingMethod(base, geometry);
  m_context->SetSpatialMethod(m_spatialMethod.first, m_spatialMethod.second,
                              policy.mode == DVBRIDGE_MODE_HDR10_EXPERT, base.binding.stream);
  m_context->Retain(base.lease, nullptr);
  const bool rendered = m_hdr10Packed ?
      dvbridge_render_sdr_hdr10_422_prepare(m_renderer, &policy, &config, &m_pendingIdentity,
          &imported.frame, base.pts, geometry, m_hdr10PackedBits) :
      dvbridge_render_circuit_curve(m_renderer, &policy, &config, &m_pendingIdentity,
          &imported.frame, base.pts, geometry, m_scanout, true, m_hdr10Limited, m_outputBits);
  m_direct = rendered && !m_hdr10Packed;
  dvbridge_gl_frame_release(&imported);
  const bool fenced=m_context->FenceLastUse();
  m_pending=m_prepared=rendered && fenced;
  if (m_pending)
  {
    CaptureMetadata(CDVMetadataBuffer{},false);
    if (config.output_hdr10) m_pendingInfo |= CDVPlaybackInfo::HDR10;
    m_pendingCurveInputHdr = config.source_hdr;
    m_pendingHDR10NativeProfile = config.source_hdr && config.output_hdr10 &&
        preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::Native &&
        pl_cb1_processing_value(&config.processing, PL_CB1_TWEAK_MAPPING);
    m_pendingCurveName = dvbridge_curve_active(&config) ? name : std::string{};
    m_pendingCurveId = dvbridge_curve_active(&config) ? config.profile_id : 0;
    m_pendingCurveRevision = dvbridge_curve_active(&config) ? config.profile_revision : 0;
    m_pendingCurveTarget = config.target_nits;
#ifdef CB1_HAS_HDR10_AI
    m_sourceHLG = base.hlg;
#endif
  }
  return m_pending ? FrameStatus::Ready : FrameStatus::Failed;
}

void CDVBridgeGLES::Cancel()
{
  FinishStudioAnalyzer(false);
  m_overlayRefreshRevision = 0;
  m_committedDirectRegrade = false;
  ResetPlayerLedCpu();
  cb1_hdr10plus_analysis_reset(m_hdr10plusAnalysis);
  cb1_hdr10plus_analysis_reset(m_hdr10plusGradedAnalysis);
  m_hdr10plusCurveSource.reset();
  m_hdr10plusGraded = false;
  m_hdr10plusMetadata.reset();
  ClearFELPrefetch();
#ifdef CB1_HAS_HDR10_AI
  if (m_context) m_context->ClearNextHDR10AI();
  m_aiOutputAccepted = false;
  m_aiGuidance.reset();
#endif
  if (m_dvPolicyActive) dvbridge_render_dv_policy_cancel(m_renderer);
  else dvbridge_render_policy_cancel(m_renderer);
  m_prepared = m_packed = m_pending = false;
  m_pendingCurveInputHdr.reset();
  m_pendingHDR10NativeProfile = false;
  m_pendingCurveName.clear();
  m_pendingCurveId = m_pendingCurveRevision = 0;
  m_pendingCurveTarget = 0;
  m_submission = {};
  m_asyncEligible = false;
}

bool CDVBridgeGLES::PollReady()
{
  return PollStatus(0) == FrameStatus::Ready;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PollStatus(uint64_t timeoutNs)
{
  if (!m_pending) return FrameStatus::Failed;
  DVBRIDGE::ObserveDiagnostic(m_pendingBinding.stream,m_pendingBinding.picture,
      m_pendingBinding.revision,m_requested.revision,"gpu-pending",true,false);
  if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS && !m_prepared)
    return PollHDR10Plus();
  if (!m_dvPolicyActive) return m_prepared ? FrameStatus::Ready : FrameStatus::Pending;
  const auto status = dvbridge_render_dv_policy_wait(m_renderer,timeoutNs);
  if (status == DVBRIDGE_DV_READY)
  {
    m_context->SourceReadComplete();
    m_prepared = true;
    PreparedAudit();
    return FrameStatus::Ready;
  }
  if (status == DVBRIDGE_DV_FAILED)
  {
    m_failedIdentity = m_pendingIdentity;
    Failure("policy-analysis");
    Cancel();
    return FrameStatus::Failed;
  }
  return FrameStatus::Pending;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::BeginHDR10Plus()
{
  m_prepared = false;
  m_hdr10plusMetadata.reset();
  auto& analysis = m_hdr10plusGraded ? m_hdr10plusGradedAnalysis : m_hdr10plusAnalysis;
  if (!analysis) analysis = cb1_hdr10plus_analysis_create(m_log, m_gl->gpu);
  const auto rgb = dvbridge_render_texture(m_renderer);
  unsigned margins[4];
  if (analysis && rgb && dvbridge_frame_area(margins,
      m_pendingMetadata.Data(), m_pendingMetadata.Size(), m_sourceGeometry))
  {
    const pl_rect2d area{static_cast<int>(margins[0]), static_cast<int>(margins[2]),
        rgb->params.w - static_cast<int>(margins[1]), rgb->params.h - static_cast<int>(margins[3])};
    const auto status = cb1_hdr10plus_analysis_submit(analysis, rgb, area,
        m_pendingIdentity, m_hdr10plusVersion);
    if (status == CB1_HDR10PLUS_ANALYSIS_PENDING)
    {
      if (DVBRIDGE::DiagnosticsEnabled()) ++m_hdr10plusSubmits;
      return FrameStatus::Pending;
    }
    if (status == CB1_HDR10PLUS_ANALYSIS_BUSY) return FrameStatus::Busy;
  }
  m_failedIdentity = m_pendingIdentity;
  Failure("hdr10plus-analysis-submit");
  Cancel();
  return FrameStatus::Failed;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PollHDR10PlusClassification()
{
  auto source = std::move(*m_hdr10plusCurveSource);
  m_hdr10plusCurveSource.reset();
  if (m_hdr10plusMetadata->params[0].tone_mapping_flag ||
      !dvbridge_hdr10plus_trims_neutral(m_pendingMetadata.Data(),m_pendingMetadata.Size()))
  {
    // The original reconstruction is still current. A pending switch with a different
    // curve identity is refused by PrepareDVOutputFrame before this surface can flip.
    m_hdr10plusCreativeRefused = true;
    dvbridge_hdr10plus_probe_rejected(m_renderer);
    m_pendingCurveName.clear();
    m_pendingCurveId = m_pendingCurveRevision = 0;
    m_pendingCurveInputHdr = false;
    m_pendingHDR10NativeProfile = false;
    DVBRIDGE::DiagnosticStage("hdr10plus-authored-guidance");
    m_prepared = true;
    PreparedAudit();
    return FrameStatus::Ready;
  }
  m_hdr10plusGraded = true;
  const auto* el = source.enhancement ? &*source.enhancement : nullptr;
  m_context->Retain(source.base.lease,el ? el->lease : nullptr);
  const bool drawn = Prepare(source.base,el,m_pendingMetadata,m_sourceGeometry,false,&source.curve);
  const auto status = drawn ? BeginHDR10Plus() : FrameStatus::Failed;
  const bool fenced = m_context->FenceLastUse();
  if (fenced && status == FrameStatus::Pending) return status;
  m_failedIdentity = m_pendingIdentity;
  Failure("hdr10plus-curve-analysis");
  Cancel();
  return FrameStatus::Failed;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PollHDR10Plus()
{
  cb1_hdr10plus_statistics statistics{};
  auto* analysis = m_hdr10plusGraded ? m_hdr10plusGradedAnalysis : m_hdr10plusAnalysis;
  const auto status = cb1_hdr10plus_analysis_poll(analysis, m_pendingIdentity, &statistics);
  if (status == CB1_HDR10PLUS_ANALYSIS_PENDING)
  {
    ReportHDR10Plus();
    return FrameStatus::Pending;
  }
  if (status == CB1_HDR10PLUS_ANALYSIS_READY && DVBRIDGE::DiagnosticsEnabled())
  {
    Crc32 fingerprint;
    fingerprint.Compute(reinterpret_cast<const char*>(statistics.histogram),sizeof(statistics.histogram));
    fingerprint.Compute(reinterpret_cast<const char*>(&statistics.average_maxrgb),sizeof(statistics.average_maxrgb));
    fingerprint.Compute(reinterpret_cast<const char*>(statistics.maxscl),sizeof(statistics.maxscl));
    m_hdr10plusAnalyzed.Observe({m_pendingIdentity.stream,m_pendingIdentity.picture,m_pendingIdentity.revision},fingerprint);
    m_hdr10plusLight={statistics.average_maxrgb,statistics.maxscl[0],statistics.maxscl[1],statistics.maxscl[2]};
  }
  if (status == CB1_HDR10PLUS_ANALYSIS_READY)
  {
    const auto* dovi = reinterpret_cast<const AVDOVIMetadata*>(m_pendingMetadata.Data());
    cb1_hdr10plus_analysis_stage_scene(analysis, &statistics,
        m_committedMode != DVBRIDGE_MODE_HDR10PLUS || av_dovi_get_color(dovi)->scene_refresh_flag);
  }
  AVDynamicHDRPlus metadata{};
  if (status != CB1_HDR10PLUS_ANALYSIS_READY || !(m_hdr10plusGraded ?
      cb1_hdr10plus_describe_for_version(&metadata,&statistics,992,m_hdr10plusVersion) :
      cb1_dv_hdr10plus_metadata_for_version(&metadata,&m_hdr10plusReport,
          m_pendingMetadata.Data(),m_pendingMetadata.Size(),&statistics,m_hdr10plusVersion)))
  {
    m_failedIdentity = m_pendingIdentity;
    Failure("hdr10plus-analysis");
    Cancel();
    return FrameStatus::Failed;
  }
  if (m_hdr10plusGraded)
  {
    metadata.targeted_system_display_maximum_luminance = {0,1};
    m_hdr10plusReport = {};
  }
  m_hdr10plusMetadata = metadata;
  if (m_hdr10plusCurveSource) return PollHDR10PlusClassification();
  ReportHDR10Plus();
  m_prepared = true;
  PreparedAudit();
  return FrameStatus::Ready;
}

void CDVBridgeGLES::ObserveHDR10PlusSubmission(const Submission& submission) const
{
  if (!DVBRIDGE::DiagnosticsEnabled() || !submission.hdr10plus) return;
  Crc32 fingerprint;
  fingerprint.Compute(reinterpret_cast<const char*>(submission.hdr10plus->data()),submission.hdr10plus->size());
  m_hdr10plusGenerated.Observe({submission.identity.stream,submission.identity.picture,submission.identity.revision},fingerprint);
}

void CDVBridgeGLES::ReportHDR10Plus()
{
  const auto now=DVBRIDGE::DiagnosticNowMs();
  if (!DVBRIDGE::DiagnosticsEnabled() || !m_hdr10plusDiagnostics.Due(now)) return;
  const auto& a=m_hdr10plusAnalyzed;
  const auto& g=m_hdr10plusGenerated;
  const auto& p=m_hdr10plusAccepted;
  if (DVBRIDGE::DiagnosticProgressLog(LOGINFO,
      "CB1 HDR10+ progress: submitted={} analyzed={} stats_changes={} generated={} packet_changes={} accepted={} accepted_changes={} analysis={}/{}/{} packet={}/{}/{} accepted_source={}/{}/{} stats_crc={:#x} packet_crc={:#x} accepted_crc={:#x} avg_maxrgb={} maxscl={},{},{} version={} coverage={} reason={}",
      m_hdr10plusSubmits,a.count,a.changes,g.count,g.changes,p.count,p.changes,
      a.identity[0],a.identity[1],a.identity[2],g.identity[0],g.identity[1],g.identity[2],
      p.identity[0],p.identity[1],p.identity[2],a.crc,g.crc,p.crc,
      m_hdr10plusLight[0],m_hdr10plusLight[1],m_hdr10plusLight[2],m_hdr10plusLight[3],
      m_hdr10plusVersion,int(m_hdr10plusReport.coverage),int(m_hdr10plusReport.reason)))
    m_hdr10plusDiagnostics.Emitted(now);
}

const dvbridge_hdr10_policy_output* CDVBridgeGLES::HDR10Output() const
{
  return m_advanced && !m_dvPolicyActive ? dvbridge_render_policy_output(m_renderer) : nullptr;
}

void CDVBridgeGLES::CaptureMetadata(const CDVMetadataBuffer& metadata, bool fel)
{
  m_pendingMetadata = metadata;
  if (!metadata.Data())
  {
    m_pendingInfo = m_effectiveMode == DVBRIDGE_MODE_SDR ? static_cast<unsigned>(CDVPlaybackInfo::SDR) : 0u;
    return;
  }
  const auto* parsed = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
  m_pendingInfo = (m_hdr10 ? CDVPlaybackInfo::HDR10 : CDVPlaybackInfo::HDMI) |
      (fel ? CDVPlaybackInfo::FEL : 0u);
  for (int i=0;i<parsed->num_ext_blocks;i++)
  {
    const auto level = av_dovi_get_ext(parsed,i)->level;
    if (level == 3 || level == 8 || level == 9 || level == 10 || level == 11 || level == 254)
      m_pendingInfo |= CDVPlaybackInfo::CM4;
  }
}

unsigned int CDVBridgeGLES::GetPQTexture() const
{
  const auto* dv = m_advanced && m_dvPolicyActive ?
      dvbridge_render_dv_policy_output(m_renderer) : nullptr;
  const auto texture = m_prepared ? (dv ? dvbridge_render_dv_policy_rgb(m_renderer) : dvbridge_render_texture(m_renderer)) : nullptr;
  return texture ? pl_opengl_unwrap(m_gl->gpu, texture, nullptr, nullptr, nullptr) : 0;
}

bool CDVBridgeGLES::UsesMasterSourceCarrier(dvbridge_mode mode, bool masterIPT,
                                            const CDVMetadataBuffer& metadata)
{
  if (!dvbridge_mode_native_reference(mode))
    return false;
  if (mode == DVBRIDGE_MODE_REFERENCE_COMPACT || !masterIPT)
    return true;
  // Authored IPT retains its source matrices. Converted YCC uses the output IPT matrices.
  if (!dvbridge_metadata_bounds(metadata.Data(), metadata.Size()))
    return false;
  const auto* parsed = reinterpret_cast<const AVDOVIMetadata*>(metadata.Data());
  return av_dovi_get_color(parsed)->signal_color_space == 2;
}

KODI::RENDERING::CAPTURE::StudioFrameIdentity CDVBridgeGLES::StudioScreenshotIdentity() const
{
  return {m_pendingSourceInfo.informationGeneration, m_pendingIdentity.stream,
          m_pendingIdentity.picture, PendingSelectionRevision(),
          m_pendingCurveId, m_pendingCurveRevision};
}

void CDVBridgeGLES::BeginStudioPeak(double pts, bool source)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (VideoAnalyzer().Active() || !m_analyzerReceipts.empty())
    CollectStudioAnalyzer();
  m_analyzerSeconds =
      std::chrono::duration<double>(StudioVideoAnalyzer::Clock::now().time_since_epoch()).count();
  m_analyzerPending = VideoAnalyzer().Active() && std::isfinite(pts);
  // A managed picture may have been prepared before a Studio request arrived.
  // Bind the attempt to the request and actual picture; a later preparation
  // may replace an unsubmitted one while that same request is still latched.
  const auto studio = CServiceBroker::GetCaptureService();
  const auto requested = studio ? studio->StudioPeakRequest() : nullptr;
  if (requested && requested != m_studioPeakRequest.lock())
    dvbridge_renderer_begin_studio_peak(m_renderer, nullptr);
  m_studioPeakRequest = requested;
  m_studioPeakIdentity = requested ? m_pendingIdentity : dvbridge_identity{};
  if (!m_analyzerPending || !dvbridge_renderer_begin_studio_analyzer(m_renderer, &m_pendingIdentity))
    dvbridge_renderer_begin_studio_peak_for_domain(m_renderer, requested ? &m_pendingIdentity : nullptr,
                                                  source);
}

void CDVBridgeGLES::FinishStudioAnalyzer(bool accepted, float target, bool pagePending,
                                       std::optional<std::array<float, 3>> preparedDynamicPeak)
{
  using namespace KODI::RENDERING::CAPTURE;
  const auto dynamicPeak = accepted ?
      (preparedDynamicPeak ? *preparedDynamicPeak : StudioDynamicPeak()) : std::array<float, 3>{};
  if (accepted)
    m_studioPresentedDynamicPeak.Remember(StudioScreenshotIdentity(), dynamicPeak);
  if (!m_analyzerPending)
    return;
  const bool sampled = dvbridge_renderer_finish_studio_analyzer(m_renderer, accepted);
  if (sampled && accepted && VideoAnalyzer().Active())
  {
    const auto id = StudioScreenshotIdentity();
    const float dtm = dynamicPeak[0];
    m_analyzerReceipts.push_back({m_pendingIdentity, id, m_analyzerSeconds,
                                 dtm > 0 ? dtm : -1.0f, target, m_analyzerMasteringNits,
                                 !m_hdr10 && !m_playerLed && m_effectiveMode != DVBRIDGE_MODE_SDR,pagePending,m_playerLed});
    if (m_analyzerReceipts.size() > 8)
    {
      const auto& lost = m_analyzerReceipts.front();
      const auto& f = lost.presented;
      if (!lost.pagePending)
        VideoAnalyzer().Publish({f.generation,f.stream,f.selectionRevision,f.profileId,f.profileRevision},
                              {f.picture,lost.seconds,-1,-1,lost.dtm}, {});
      m_analyzerReceipts.erase(m_analyzerReceipts.begin());
    }
  }
  m_analyzerPending = false;
}

void CDVBridgeGLES::ConfirmStudioAnalyzerPage()
{
  // The window retires the only in-flight atomic page before submitting another.
  // Drain here, when the confirmation for the submitted renderer identity is final.
  if (m_analyzerReceipts.empty())
    return;
  for (auto& sample : m_analyzerReceipts)
    if (!sample.playerLed)
      sample.pagePending = false;
  CollectStudioAnalyzer();
}

void CDVBridgeGLES::ConfirmPlayerLedAnalyzer(const dvbridge_identity& identity, bool accepted)
{
  const auto found = std::find_if(m_analyzerReceipts.begin(), m_analyzerReceipts.end(),
      [&identity](const auto& receipt) {
        return receipt.playerLed && dvbridge_identity_equal(&receipt.identity, &identity);
      });
  if (found != m_analyzerReceipts.end())
  {
    if (accepted)
      found->pagePending = false;
    else
      m_analyzerReceipts.erase(found);
  }
  CollectStudioAnalyzer();
}

void CDVBridgeGLES::CollectStudioAnalyzer()
{
  using namespace KODI::RENDERING::CAPTURE;
  std::array<uint32_t, PL_CB1_SCOPE_WORDS> words;
  dvbridge_identity id{};
  while (std::none_of(m_analyzerReceipts.begin(), m_analyzerReceipts.end(),
                     [](const auto& receipt) { return receipt.pagePending; }) &&
         dvbridge_renderer_read_studio_analyzer(m_renderer, &id, words.data(), words.size()))
  {
    const auto found = std::find_if(m_analyzerReceipts.begin(), m_analyzerReceipts.end(),
        [&id](const auto& receipt) { return dvbridge_identity_equal(&receipt.identity, &id); });
    if (found == m_analyzerReceipts.end())
      continue;
    if (found->pagePending)
    {
      m_analyzerReceipts.erase(found);
      continue;
    }

    const auto decode = [&words](unsigned bank) {
      AnalyzerImage image{PL_CB1_SCOPE_WIDTH, PL_CB1_SCOPE_HEIGHT, {}};
      image.luminance.reserve(PL_CB1_SCOPE_PIXELS);
      for (unsigned i = 0; i < PL_CB1_SCOPE_PIXELS; ++i)
      {
        const auto encoded = words[768 + bank + i];
        image.luminance.push_back(encoded ? std::bit_cast<float>(encoded - 1u) : -1.0f);
      }
      const auto rgb = words.begin() + PL_CB1_SCOPE_RGB_START + bank;
      image.pqRgb.assign(rgb, rgb + PL_CB1_SCOPE_PIXELS);
      const auto matrix = words.begin() + PL_CB1_SCOPE_MATRIX_START + (bank ? 9 : 0);
      std::transform(matrix, matrix + 9, image.rgbToXyz.begin(),
                     [](uint32_t word) { return std::bit_cast<float>(word); });
      return image;
    };
    const auto& f = found->presented;
    auto source = decode(0);
    auto output = found->tvLed ? AnalyzerImage{} : decode(PL_CB1_SCOPE_PIXELS);
    ExcludeAnalyzerBars(source, &output);
    const auto in = AnalyzeStudioImage(source, found->masteringNits);
    const auto out = AnalyzeStudioImage(output, found->masteringNits);
    const AnalyzerKey key{f.generation,f.stream,f.selectionRevision,f.profileId,f.profileRevision};
    for (auto skipped = m_analyzerReceipts.begin(); skipped != found; ++skipped)
    {
      if (skipped->pagePending)
        continue;
      const auto& previous = skipped->presented;
      VideoAnalyzer().Publish({previous.generation,previous.stream,previous.selectionRevision,
                               previous.profileId,previous.profileRevision},
                              {previous.picture,skipped->seconds,-1,-1,skipped->dtm}, {});
    }
    AnalyzerScopes scopes;
    if (in.peak >= 0)
      scopes.input = in;
    if (out.peak >= 0)
    {
      scopes.output = out;
      scopes.outputLimit = found->target;
    }
    VideoAnalyzer().Publish(key, {f.picture,found->seconds,in.peak,out.peak,found->dtm},
                            std::move(scopes),
                            StudioVideoAnalyzer::Clock::now(),
                            CompareStudioImages(source,output,found->target));
    m_analyzerReceipts.erase(m_analyzerReceipts.begin(), found + 1);
  }
}

std::shared_ptr<KODI::RENDERING::CAPTURE::CaptureRequest> CDVBridgeGLES::StudioPeakAttempt() const
{
  return dvbridge_identity_equal(&m_pendingIdentity,&m_studioPeakIdentity) ? m_studioPeakRequest.lock() : nullptr;
}

float CDVBridgeGLES::StudioInputPeak() const
{
  float peak=-1.0f;
  return dvbridge_renderer_read_studio_peak(m_renderer,&m_pendingIdentity,&peak) ? peak : -1.0f;
}

float CDVBridgeGLES::StudioSourcePeak() const
{
  float peak = -1.0f;
  return dvbridge_renderer_read_studio_source_peak(m_renderer, &m_pendingIdentity, &peak) ? peak : -1.0f;
}

std::array<float, 3> CDVBridgeGLES::StudioDynamicPeak() const
{
  std::array<float, 3> result{};
#ifdef CB1_HAS_HDR10_AI
  if (m_context && m_aiFrame && m_pendingCurveRevision)
    result=m_context->HDR10AIPresentedScene(m_pendingBinding);
  else
#endif
  if (m_pendingCurveRevision)
    dvbridge_renderer_studio_dynamic_peak(m_renderer,&result[0],&result[1],&result[2]);
  return m_studioPresentedDynamicPeak.Resolve(StudioScreenshotIdentity(), result);
}

float CDVBridgeGLES::StudioOutputPeak() const
{
  // Dolby TV-led presentation can apply another mapping after this output.
  if (!m_hdr10 && !m_playerLed && m_effectiveMode != DVBRIDGE_MODE_SDR)
    return -1.0f;
  float peak=-1.0f;
  return dvbridge_renderer_read_studio_output_peak(m_renderer,&m_pendingIdentity,&peak) ? peak : -1.0f;
}

bool CDVBridgeGLES::ResolvedPolicyDVScreenshot() const
{
  if (!m_prepared || !m_packed || !m_scanout || !m_advanced || !m_dvPolicyActive ||
      m_hdr10 || m_playerLed ||
      (m_effectiveMode != DVBRIDGE_MODE_ENHANCED_DV &&
       (m_effectiveMode != DVBRIDGE_MODE_STANDARD || StandardDVScreenshot())))
    return false;

  // Generated/Adaptive output has already packed the actual composition. Its
  // serialized candidate declares the carrier matrices (YCbCr, not assumed IPT).
  const auto* policy = dvbridge_render_dv_policy_output(m_renderer);
  return policy && policy->candidate && policy->value.resolved &&
         policy->value.final_target == m_scanout &&
         policy->value.final_framebuffer == m_scanoutFramebuffer &&
         policy->resolve_serial && policy->resolve_serial == m_submission.resolveSerial &&
         m_submission.target == m_scanout &&
         dvbridge_identity_equal(&policy->value.identity, &m_pendingIdentity) &&
         dvbridge_identity_equal(&m_submission.identity, &m_pendingIdentity);
}

bool CDVBridgeGLES::ReadScaledScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out,
                                        unsigned int width, unsigned int height,
                                        KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred)
{
  using namespace KODI::RENDERING::CAPTURE;
  if (!m_prepared || !m_scanout || !width || !height)
    return false;

  if (dvbridge_mode_native_reference(m_effectiveMode) || RegradedNativeDV() || StandardDVScreenshot() ||
      ResolvedPolicyDVScreenshot() || (deferred && m_effectiveMode == DVBRIDGE_MODE_SDR))
    return ReadScreenshot(out, false, width, height, deferred);

  const bool sdr = m_effectiveMode == DVBRIDGE_MODE_SDR;
  const bool directHDR = m_hdr10 && m_direct && !sdr;
  const bool scanout = sdr || directHDR;
  if ((sdr && !m_direct) ||
      (!m_playerLed && !sdr && !m_hdr10))
    return false;

  const auto gpu = m_gl->gpu;
  const auto readWidth = m_scanout->params.w;
  const auto readHeight = m_scanout->params.h;
  GLint previousRead = 0, previousDraw = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousRead);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);

  pl_tex linear = nullptr, pq = nullptr;
  GLuint framebuffer = 0;
  int sourceWidth = readWidth, sourceHeight = readHeight;
  if (m_playerLed)
  {
    if (!m_playerLedPicture || m_playerLedPicture->params.w != readWidth ||
        m_playerLedPicture->params.h != readHeight)
      return false;
    const double scale = std::min({1.0, double(width) / readWidth, double(height) / readHeight});
    sourceWidth = std::max(1, int(readWidth * scale));
    sourceHeight = std::max(1, int(readHeight * scale));
    pl_tex_params params{};
    params.w = sourceWidth;
    params.h = sourceHeight;
    params.format = m_playerLedPicture->params.format;
    params.renderable = true;
    pl_tex picture = m_playerLedPicture;
    if (sourceWidth != readWidth || sourceHeight != readHeight)
    {
      params.sampleable = true;
      linear = pl_tex_create(gpu, &params);
      GLuint src = 0, dst = 0;
      pl_opengl_unwrap(gpu, picture, nullptr, nullptr, &src);
      if (linear) pl_opengl_unwrap(gpu, linear, nullptr, nullptr, &dst);
      picture = nullptr;
      if (src && dst)
      {
        // Preserve the display-linear sample before the existing gamut/PQ resolve.
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        glDisable(GL_SCISSOR_TEST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, src);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dst);
        glBlitFramebuffer(0, 0, readWidth, readHeight, 0, 0, sourceWidth, sourceHeight,
                          GL_COLOR_BUFFER_BIT, GL_NEAREST);
        if (glGetError() == GL_NO_ERROR) picture = linear;
        if (scissor) glEnable(GL_SCISSOR_TEST);
      }
    }
    params.sampleable = false;
    if (picture) pq = pl_tex_create(gpu, &params);
    if (pq && dvbridge_resolve_player_led_rgb10(m_renderer, &m_playerLedPolicy, picture, pq, false))
      pl_opengl_unwrap(gpu, pq, nullptr, nullptr, &framebuffer);
  }
  else
    framebuffer = scanout ? m_scanoutFramebuffer : GetPQFramebuffer(false);

  ReadbackBuffer pixels;
  bool read = false;
  // The wrapped EGL scanout is ordinarily the default framebuffer (name 0).
  // Only an absent logical PQ/LLDV offscreen attachment is an invalid zero.
  if ((scanout && !m_playerLed) || framebuffer)
  {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
    read = ReadScaledFramebufferRegion(0, 0, sourceWidth, sourceHeight, width, height,
                                       scanout ? m_outputBits : 16, scanout, pixels);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER, previousRead);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previousDraw);
  pl_tex_destroy(gpu, &pq);
  pl_tex_destroy(gpu, &linear);
  if (!read || !pixels.colorEncodingVerified)
    return false;

  if (sdr || (directHDR && m_hdr10Limited))
  {
    DVBRIDGE::SDRScreenshotFormat format;
    switch (pixels.format)
    {
      case AV_PIX_FMT_RGBA: format = DVBRIDGE::SDRScreenshotFormat::RGBA8; break;
      case AV_PIX_FMT_BGRA: format = DVBRIDGE::SDRScreenshotFormat::BGRA8; break;
      case AV_PIX_FMT_RGBA64LE: format = DVBRIDGE::SDRScreenshotFormat::RGBA16; break;
      case AV_PIX_FMT_X2BGR10LE: format = DVBRIDGE::SDRScreenshotFormat::RGB10; break;
      default: return false;
    }
    const std::optional<double> gamma = sdr
        ? std::optional<double>{m_requested.sdrPreset == 0 ? 2.4 :
                               m_requested.sdrPreset == 1 ? 2.2 : m_requested.sdrGamma}
        : std::nullopt;
    const auto* output = sdr ? HDR10Output() : nullptr;
    const bool wide = output && output->container.primaries == PL_COLOR_PRIM_BT_2020;
    const auto matrix = wide ? pl_get_color_mapping_matrix(pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020),
        pl_raw_primaries_get(PL_COLOR_PRIM_BT_709), PL_INTENT_RELATIVE_COLORIMETRIC) : pl_matrix3x3_identity;
    auto rgb = std::make_unique<uint8_t[]>(size_t(pixels.width) * pixels.height * 8);
    if (!DVBRIDGE::DecodeRGBScreenshot(pixels.pixels.get(), pixels.width, pixels.height,
        format, m_outputBits, m_hdr10Limited, gamma, reinterpret_cast<uint16_t*>(rgb.get()),
        wide ? matrix.m : nullptr))
      return false;
    pixels.pixels = std::move(rgb);
    pixels.stride = -int(pixels.width * 8);
    pixels.format = AV_PIX_FMT_RGBA64LE;
  }
  out = std::move(pixels);
  return true;
}

bool CDVBridgeGLES::ReadPlayerLedScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out)
{
  ClearInheritedGLErrors();
  if (!m_playerLedPicture || m_playerLedPicture->params.w != m_scanout->params.w ||
      m_playerLedPicture->params.h != m_scanout->params.h)
    return false;

  const auto gpu = m_gl->gpu;
  GLint readFramebuffer, drawFramebuffer;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFramebuffer);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);

  pl_tex_params params{};
  params.w = m_playerLedPicture->params.w;
  params.h = m_playerLedPicture->params.h;
  params.format = m_playerLedPicture->params.format;
  params.renderable = true;
  pl_tex pq = pl_tex_create(gpu, &params);
  KODI::RENDERING::CAPTURE::ReadbackBuffer pixels;
  bool read = false;
  // The fitted picture includes the GUI in display-linear RGB. Preserve its
  // row order for capture.
  if (pq && dvbridge_resolve_player_led_rgb10(m_renderer, &m_playerLedPolicy,
                                             m_playerLedPicture, pq, false))
  {
    GLuint framebuffer = 0;
    pl_opengl_unwrap(gpu, pq, nullptr, nullptr, &framebuffer);
    if (framebuffer)
    {
      glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
      read = KODI::RENDERING::CAPTURE::ReadFramebufferRegion(0, 0, params.w, params.h, 16, false,
                                                            pixels);
    }
  }
  pl_tex_destroy(gpu, &pq);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, readFramebuffer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, drawFramebuffer);
  if (!read)
    return false;
  out = std::move(pixels);
  return true;
}

float CDVBridgeGLES::ScreenshotPeakNits() const
{
  if (m_effectiveMode == DVBRIDGE_MODE_SDR)
    return 0;
  if (m_playerLed)
    return m_playerLedPolicy.tv.peak_nits;
  if (m_pendingCurveRevision && m_pendingCurveTarget > 0)
    return m_pendingCurveTarget;
  if (const auto* output = HDR10Output())
    return output->nominal_target.hdr.max_luma;
  if (m_hdr10 && m_hdr10Session)
    return m_hdr10Session->target.hdr.max_luma;
  if (m_pendingExpansion)
    return 600.0f;

  // For a source-mapped TV-led picture the peak comes from the title, not the
  // display's capabilities or a transient frame/GUI measurement.
  if (m_pendingMetadata.Data())
  {
    const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(m_pendingMetadata.Data());
    const auto* level6 = av_dovi_find_level(metadata, 6);
    if (level6)
    {
      if (level6->l6.max_cll > 0 && level6->l6.max_cll <= 10000)
        return level6->l6.max_cll;
      if (level6->l6.max_luminance > 0 && level6->l6.max_luminance <= 10000)
        return level6->l6.max_luminance;
    }
  }
  if (m_pendingSourceInfo.maxCLL && m_pendingSourceInfo.maxCLL <= 10000)
    return m_pendingSourceInfo.maxCLL;
  if (m_pendingSourceInfo.maxLuma > 0 && m_pendingSourceInfo.maxLuma <= 10000)
    return m_pendingSourceInfo.maxLuma;
  if (m_pendingMetadata.Data())
  {
    const auto* color = av_dovi_get_color(
        reinterpret_cast<const AVDOVIMetadata*>(m_pendingMetadata.Data()));
    if (color->source_max_pq > 0 && color->source_max_pq <= 4095)
      return pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NITS, color->source_max_pq / 4095.0f);
  }
  return 1000.0f;
}

bool CDVBridgeGLES::ReadScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out, bool videoOnly,
                                   unsigned int maxWidth, unsigned int maxHeight,
                                   KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred)
{
  using namespace KODI::RENDERING::CAPTURE;
  const auto failed = [&](const char* stage, int format = -1) {
    if (DVBRIDGE::DiagnosticsEnabled() &&
        m_captureFailures.Record(DVBRIDGE::DiagnosticNowMs(),stage))
      DVBRIDGE::DiagnosticLog(LOGWARNING,
          "CB1 screenshot failed: stage={} prepared={} direct={} mode={} output_bits={} target={}x{} format={} source={}/{}/{}",
          stage,m_prepared,m_direct,int(m_effectiveMode),m_outputBits,
          m_scanout ? m_scanout->params.w : 0,m_scanout ? m_scanout->params.h : 0,format,
          m_pendingIdentity.stream,m_pendingIdentity.picture,m_pendingIdentity.revision);
    return false;
  };
  const bool master=dvbridge_mode_native_reference(m_effectiveMode);
  const bool regraded=RegradedNativeDV();
  const bool sdr=m_effectiveMode==DVBRIDGE_MODE_SDR;
  if (!m_prepared) return failed("unprepared");
  // Master can bake a cached GUI or subtitles into the carrier before the video tap.
  const bool nativeOverlay = m_nativeOverlayEnabled && m_nativeOverlay.rect[0] < m_nativeOverlay.rect[2] &&
                             m_nativeOverlay.rect[1] < m_nativeOverlay.rect[3];
  if (videoOnly && (m_guiComposed || nativeOverlay))
  {
    CLog::Log(LOGWARNING, "CB1 video screenshot unavailable: the prepared picture includes an overlay");
    return false;
  }
  if (!m_scanout) return failed("no-scanout");
  if (m_playerLed)
    return (!videoOnly && ReadPlayerLedScreenshot(out)) || failed("player-led-readback");
  // Capture taps precede Flip: resolve the actual corrected carrier once,
  // then let Pack reuse this identity and resolve receipt for presentation.
  if (regraded && (videoOnly || ((!m_packed || master) &&
      !Pack(m_scanoutFramebuffer, m_scanout->params.w, m_scanout->params.h, true))))
    return failed("regraded-carrier");
  if ((master || sdr) && !m_direct && !regraded) return failed("direct-target");
  const bool directHDR = m_hdr10 && m_direct && !sdr;
  const bool standard = StandardDVScreenshot();
  const bool policyCarrier = ResolvedPolicyDVScreenshot();
  if (m_packed && m_advanced && m_dvPolicyActive && !m_hdr10 &&
      !master && !standard && !policyCarrier)
    return failed("unconfirmed-carrier");
  const bool carrier = master || regraded || policyCarrier || (standard && m_direct);
  const bool policyFrame = regraded || policyCarrier || (standard && m_pendingExpansion);
  const auto* policy = policyFrame ? dvbridge_render_dv_policy_output(m_renderer) : nullptr;
  if (policyFrame && (!policy || !dvbridge_identity_equal(&policy->value.identity, &m_pendingIdentity) ||
                      (regraded && !policy->value.resolved)))
    return failed("carrier-identity");
  const bool scanout = carrier || sdr || directHDR;
  const auto framebuffer = scanout ? m_scanoutFramebuffer : GetPQFramebuffer(false);
  if (!scanout && !framebuffer) return failed("direct-target");
  float decode[12];
  pl_matrix3x3 linear{};
  if (carrier)
  {
    dvbridge_carrier_color color{};
    if (!dvbridge_candidate_color(policy ? policy->candidate : dvbridge_render_candidate(m_renderer), &color))
      return failed("carrier-color");
    pl_matrix3x3 rgbToLms{};
    std::memcpy(rgbToLms.m, color.linear, sizeof(rgbToLms.m));
    linear={{{3.06441879f,-2.16597676f,.10155818f},
        {-.65612108f,1.78554118f,-.12943749f},{.01736321f,-.04725154f,1.03004253f}}};
    pl_matrix3x3_mul(&linear, &rgbToLms);
    for (unsigned int row = 0; row < 3; ++row)
    {
      decode[4 * row + 3] = 0.0f;
      for (unsigned int col = 0; col < 3; ++col)
      {
        decode[4 * row + col] = color.nonlinear[row][col];
        decode[4 * row + 3] -= color.nonlinear[row][col] * color.offset[col];
      }
    }
    if (deferred && maxWidth && maxHeight && m_gl)
    {
      if (!m_studioGpuPreview)
        m_studioGpuPreview = std::make_unique<StudioGpuPreview>(m_gl->gpu);
      if (m_studioGpuPreview->Read(framebuffer, m_scanout->params.w, m_scanout->params.h,
                                   maxWidth, maxHeight, decode, &linear.m[0][0], out))
        return true;
    }
  }
  GLint previous=0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&previous);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,framebuffer);
  ReadbackBuffer pixels;
  if (deferred && !videoOnly && (sdr || (carrier && !maxWidth && !maxHeight)))
    pixels.transfer = out.transfer;
  const unsigned bits = carrier ? 8 : scanout ? m_outputBits : 16;
  const bool read = (maxWidth || maxHeight)
      ? ReadScaledFramebufferRegion(0, 0, m_scanout->params.w, m_scanout->params.h,
            maxWidth, maxHeight, bits, scanout, pixels, carrier)
      : ReadFramebufferRegion(0, 0, m_scanout->params.w, m_scanout->params.h,
            bits, scanout, pixels);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,previous);
  if (!read) return failed("readback",int(pixels.format));
  if (sdr || (directHDR && m_hdr10Limited))
  {
    DVBRIDGE::SDRScreenshotFormat format;
    switch (pixels.format)
    {
      case AV_PIX_FMT_RGBA: format=DVBRIDGE::SDRScreenshotFormat::RGBA8; break;
      case AV_PIX_FMT_BGRA: format=DVBRIDGE::SDRScreenshotFormat::BGRA8; break;
      case AV_PIX_FMT_RGBA64LE: format=DVBRIDGE::SDRScreenshotFormat::RGBA16; break;
      case AV_PIX_FMT_X2BGR10LE: format=DVBRIDGE::SDRScreenshotFormat::RGB10; break;
      default: return failed("unsupported-format",int(pixels.format));
    }
    const std::optional<double> gamma = sdr ?
        std::optional<double>{m_requested.sdrPreset==0 ? 2.4 :
                             m_requested.sdrPreset==1 ? 2.2 : m_requested.sdrGamma} : std::nullopt;
    const auto* output = sdr ? HDR10Output() : nullptr;
    const bool wide=output && output->container.primaries==PL_COLOR_PRIM_BT_2020;
    const auto matrix=wide ? pl_get_color_mapping_matrix(pl_raw_primaries_get(PL_COLOR_PRIM_BT_2020),
        pl_raw_primaries_get(PL_COLOR_PRIM_BT_709),PL_INTENT_RELATIVE_COLORIMETRIC) : pl_matrix3x3_identity;
    if (sdr && deferred && !videoOnly)
    {
      auto& target = deferred->sdr.emplace(m_outputBits, m_hdr10Limited, *gamma, wide);
      std::memcpy(target.gamut, matrix.m, sizeof(target.gamut));
      deferred->pending = true;
      pixels.colorEncodingVerified = false;
      out = std::move(pixels);
      return true;
    }
    auto rgb=std::make_unique<uint8_t[]>(size_t(pixels.width)*pixels.height*8);
    if (!DVBRIDGE::DecodeRGBScreenshot(pixels.pixels.get(),pixels.width,pixels.height,
        format,m_outputBits,m_hdr10Limited,gamma,reinterpret_cast<uint16_t*>(rgb.get()),
        wide ? matrix.m : nullptr)) return failed("decode",int(pixels.format));
    pixels.pixels=std::move(rgb);
    pixels.stride=-int(pixels.width*8);
    pixels.format=AV_PIX_FMT_RGBA64LE;
  }
  else if (carrier)
  {
    if (pixels.format==AV_PIX_FMT_BGRA)
    {
      // Desktop GL reads the XRGB8888 scanout back as BGRA.
      const size_t row=std::abs(pixels.stride);
      for (unsigned y=0; y<pixels.height; ++y)
      {
        uint8_t* p=pixels.pixels.get()+y*row;
        for (unsigned x=0; x<pixels.width; ++x, p+=4) std::swap(p[0],p[2]);
      }
      pixels.format=AV_PIX_FMT_RGBA;
    }
    if (pixels.format!=AV_PIX_FMT_RGBA) return failed("unsupported-format",int(pixels.format));
    if (deferred)
    {
      std::copy_n(decode, deferred->decode.size(), deferred->decode.begin());
      std::memcpy(deferred->linear.data(), linear.m, sizeof(linear.m));
      deferred->pending = true;
    }
    else
    {
      auto rgb=std::make_unique<uint8_t[]>(size_t(pixels.width)*pixels.height*8);
      if (!DVBRIDGE::DecodeReferenceScreenshot(pixels.pixels.get(),pixels.width,pixels.height,
          decode,&linear.m[0][0],reinterpret_cast<uint16_t*>(rgb.get()))) return failed("decode",int(pixels.format));
      pixels.pixels=std::move(rgb);
      pixels.stride=-int(pixels.width*8);
      pixels.format=AV_PIX_FMT_RGBA64LE;
    }
  }
  // SDR expansion and ordinary Reference both have a BT.2020 PQ RGB composition target.
  pixels.colorEncodingVerified = (sdr || carrier || standard || m_hdr10) &&
      !(deferred && deferred->pending);
  out=std::move(pixels);
  return true;
}

bool CDVBridgeGLES::PrepareHardware(const Layer& base, const AVFrame* enhancement,
                                  const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked)
{
  ClearInheritedGLErrors();
  m_prepared = m_packed = false;
  if (!enhancement)
    return Prepare(base, nullptr, metadata, geometry, allowPacked);
  dvbridge_dmabuf imported{};
  if (!dvbridge_dmabuf_import(&imported, enhancement))
    return Failure("enhancement-dmabuf-import");
  Layer layer{};
  layer.layout = imported.layout;
  layer.width = enhancement->width;
  layer.height = enhancement->height;
  layer.pts = static_cast<double>(enhancement->pts);
  layer.chromaLocation = enhancement->chroma_location == AVCHROMA_LOC_UNSPECIFIED ?
      AVCHROMA_LOC_TOPLEFT : enhancement->chroma_location;
  for (int i = 0; i < 3; ++i)
    layer.planes[i] = imported.planes[i];
  bool result = Prepare(base, &layer, metadata, geometry, allowPacked);
  dvbridge_dmabuf_release(&imported);
  return result;
}

CDVBridgeGLES::FrameStatus CDVBridgeGLES::PrepareHardwareFrame(const Layer& base,
    std::shared_ptr<AVFrame> enhancement, DVBRIDGE::SourceBinding enhancementBinding,
    const CDVMetadataBuffer& metadata, dvbridge_geometry geometry,
    const DVBRIDGE::OutputPreferences& preferences, bool allowPacked, const dvbridge_policy* selected,
    bool allowAsync, const CB1::Processing::Config* curve, std::string_view curveName)
{
  if (!enhancement)
  {
    ClearFELPrefetch();
    return PrepareFrame(base,nullptr,metadata,geometry,preferences,allowPacked,selected,allowAsync,
                        curve,curveName);
  }
  if (!enhancementBinding.Valid() || enhancementBinding != base.binding ||
      !std::isfinite(base.pts) || static_cast<double>(enhancement->pts) != base.pts)
  {
    if (m_submission.asyncEligible) m_submission = {};
    m_asyncEligible = false;
    return FrameStatus::Failed;
  }
  BeginDiagnosticStream(base.binding.stream);
  struct Import
  {
    struct Raw
    {
      dvbridge_dmabuf_key key{};
      dvbridge_dmabuf image{};
      AVBufferRef* pool{};
      ~Raw() { dvbridge_dmabuf_release(&image); av_buffer_unref(&pool); }
    };
    dvbridge_dmabuf image{};
    std::shared_ptr<Raw> raw;
    std::shared_ptr<AVFrame> frame;
    std::shared_ptr<dvbridge_fel_vpp> vpp;
    const dvbridge_fel_vpp_image* scaled{};
    ~Import()
    {
      if (scaled) dvbridge_fel_vpp_release(vpp.get(),scaled);
      else dvbridge_dmabuf_release(&image);
    }
  };
  std::shared_ptr<Import> imported;
  const auto mode = (selected ? *selected : preferences.Policy()).mode;
  const bool master = mode == DVBRIDGE_MODE_MASTER_REFERENCE || mode == DVBRIDGE_MODE_PLAYER_LED;
  const bool prefetchEnabled = allowAsync && allowPacked && m_context &&
      m_context->AsyncPreparation(base.binding.stream) &&
      mode == DVBRIDGE_MODE_ENHANCED_DV &&
      preferences.felUpscaling == 0;
  if (!prefetchEnabled) ClearFELPrefetch();
  const int effectiveFilter = master ? 2 : preferences.felUpscaling;
  const auto chroma = SourceChroma(enhancement->chroma_location,7);
  if (m_hardwareBinding == enhancementBinding && m_hardwareLease &&
      m_hardwareFELFilter == effectiveFilter && m_hardwareFELChroma == chroma)
    imported = std::static_pointer_cast<Import>(m_hardwareLease);
  else
  {
    imported = std::make_shared<Import>();
    imported->frame = enhancement;
    if (prefetchEnabled && TakeFELPrefetch(enhancement,enhancementBinding,preferences,
        imported->vpp,imported->scaled) == FrameStatus::Failed)
      return FrameStatus::Failed;
    if (m_hardwareFELFilter != effectiveFilter)
      DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 FEL filter selection: requested={} backend={}",
          master || preferences.felUpscaling == 2 ? "reference" : preferences.felUpscaling == 1 ? "bilinear" : "vaapi",
          master || preferences.felUpscaling == 2 ? "reference-gpu" : preferences.felUpscaling == 1 ? "shader" : "vaapi-vpp");
    if (m_felVppStream != base.binding.stream)
    {
      m_rawELCache.clear();
      m_felVppStream = base.binding.stream;
      m_felVppEnabled = m_context && m_context->FELHardwareUpscaling(base.binding.stream);
      m_felVppReported = false;
      m_felVpp.reset();
    }
    dvbridge_color color{};
    if (!imported->scaled && !master && preferences.felUpscaling == 0 && m_felVppEnabled && m_gl && enhancement->hw_frames_ctx &&
        dvbridge_map_color(&color,metadata.Data(),metadata.Size(),true) && color.dovi.nlq_active &&
        !(base.width & 1) && !(base.height & 1) &&
        enhancement->width == base.width / 2 && enhancement->height == base.height / 2)
    {
      // Existing source-read fences retain leases until either image is reusable.
      if (m_context) m_context->Poll(true);
      m_hardwareLease.reset();
      if (!m_felVpp)
      {
        const auto* frames = reinterpret_cast<const AVHWFramesContext*>(enhancement->hw_frames_ctx->data);
        m_felVpp = std::shared_ptr<dvbridge_fel_vpp>(
            dvbridge_fel_vpp_create(frames->device_ref,base.width,base.height),
            [](dvbridge_fel_vpp* owner) { dvbridge_fel_vpp_destroy(&owner); });
      }
      auto status = m_felVpp ? dvbridge_fel_vpp_acquire_chroma(m_felVpp.get(),enhancement.get(),chroma,
          &imported->scaled) : DVBRIDGE_VPP_FAILED;
      if (status == DVBRIDGE_VPP_BUSY && prefetchEnabled) return FrameStatus::Busy;
      if (status == DVBRIDGE_VPP_OK && !m_felVppReported)
      {
        dvbridge_gl_frame probe{};
        const dvbridge_gl_plane planes[3]{imported->scaled->plane};
        if (!dvbridge_gl_frame_import(&probe,m_gl->gpu,DVBRIDGE_Y416,
            base.width,base.height,planes))
        {
          dvbridge_fel_vpp_release(m_felVpp.get(),imported->scaled);
          imported->scaled = nullptr;
          status = DVBRIDGE_VPP_FAILED;
        }
        dvbridge_gl_frame_release(&probe);
      }
      if (status == DVBRIDGE_VPP_OK)
      {
        imported->vpp = m_felVpp;
        if (!m_felVppReported)
        {
          m_felVppReported = true;
          DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 FEL upscaling: VAAPI {}x{} to {}x{} format=Y416, two leased surfaces, zero CPU pixel copies",
              enhancement->width,enhancement->height,base.width,base.height);
        }
      }
      else if (status == DVBRIDGE_VPP_FAILED)
      {
        m_felVppEnabled = false;
        DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 FEL upscaling: VAAPI unavailable, using bilinear GPU reconstruction");
      }
    }
    if (!imported->scaled)
    {
      if (!dvbridge_dmabuf_map(&imported->image,enhancement.get()))
      {
        if (m_submission.asyncEligible) m_submission = {};
        m_asyncEligible = false;
        return FrameStatus::Failed;
      }
      dvbridge_dmabuf_key key{};
      const bool cacheable = dvbridge_dmabuf_make_key(&key,
          reinterpret_cast<const AVDRMFrameDescriptor*>(imported->image.mapping->data[0]),
          imported->image.width,imported->image.height,enhancement->hw_frames_ctx->data,
          imported->image.display,eglGetCurrentContext());
      if (cacheable && !m_rawELImports)
        DVBRIDGE::DiagnosticLog(LOGINFO,
            "CB1 FEL DMA: source={}/{}/{} objects={} format={:#x}/{:#x} pitch={}/{} offset={}/{} modifier={:#x}/{:#x}",
            base.binding.stream,base.binding.picture,base.binding.revision,key.objects_count,
            key.layers[0][0],key.layers[1][0],key.layers[0][4],key.layers[1][4],key.layers[0][3],key.layers[1][3],
            key.objects[key.layers[0][2]][3],key.objects[key.layers[1][2]][3]);
      if (cacheable && !m_rawELCache.empty() &&
          std::static_pointer_cast<Import::Raw>(m_rawELCache.front())->key.pool != key.pool)
        m_rawELCache.clear();
      if (cacheable)
        for (const auto& entry : m_rawELCache)
        {
          auto raw = std::static_pointer_cast<Import::Raw>(entry);
          if (dvbridge_dmabuf_key_equal(&key,&raw->key))
          { imported->raw = std::move(raw); ++m_rawELHits; break; }
        }
      if (!imported->raw)
      {
        if (!dvbridge_dmabuf_import_mapped(&imported->image))
        {
          if (m_submission.asyncEligible) m_submission = {};
          m_asyncEligible = false;
          return FrameStatus::Failed;
        }
        auto raw = std::make_shared<Import::Raw>();
        raw->key = key;
        raw->image = imported->image;
        raw->image.mapping = nullptr;
        raw->pool = av_buffer_ref(enhancement->hw_frames_ctx);
        std::fill(std::begin(imported->image.images),std::end(imported->image.images),nullptr);
        std::fill(std::begin(imported->image.planes),std::end(imported->image.planes),dvbridge_gl_plane{});
        imported->raw = raw;
        ++m_rawELImports;
        if (cacheable && raw->pool)
        {
          if (m_rawELCache.size() == 32) m_rawELCache.erase(m_rawELCache.begin());
          m_rawELCache.push_back(std::move(raw));
        }
      }
    }
    m_hardwareLease = imported;
    m_hardwareFrame = enhancement;
    m_hardwareBinding = enhancementBinding;
    m_hardwareFELFilter = effectiveFilter;
    m_hardwareFELChroma = chroma;
    m_hardwareFELVpp = imported->scaled != nullptr;
  }
  Layer layer{};
  layer.layout = imported->scaled ? DVBRIDGE_Y416 : imported->raw->image.layout;
  layer.width = imported->scaled ? imported->scaled->width : enhancement->width;
  layer.height = imported->scaled ? imported->scaled->height : enhancement->height;
  layer.originalELWidth = enhancement->width;
  layer.originalELHeight = enhancement->height;
  layer.pts = static_cast<double>(enhancement->pts);
  layer.binding = enhancementBinding;
  layer.lease = imported;
  layer.chromaLocation = enhancement->chroma_location == AVCHROMA_LOC_UNSPECIFIED ?
      AVCHROMA_LOC_TOPLEFT : enhancement->chroma_location;
  if (imported->scaled)
  {
    layer.planes[0] = imported->scaled->plane;
  }
  else std::copy(std::begin(imported->raw->image.planes),std::end(imported->raw->image.planes),layer.planes);
  return PrepareFrame(base,&layer,metadata,geometry,preferences,allowPacked,selected,allowAsync,
                      curve,curveName);
}

bool CDVBridgeGLES::Pack(unsigned int framebuffer, int width, int height, bool flipY)
{
  m_packed = false;
  if (!m_prepared)
    return Failure("pack-without-prepared-frame");
  if (m_advanced && m_dvPolicyActive)
  {
    if (!m_scanout || framebuffer != m_scanoutFramebuffer ||
        width != m_scanout->params.w || height != m_scanout->params.h)
      return Failure("enhanced-pack-target");
    const auto* ready = RegradedNativeDV() && flipY ? dvbridge_render_dv_policy_output(m_renderer) : nullptr;
    if (ready && ready->value.resolved && ready->value.final_target == m_scanout &&
        ready->value.final_framebuffer == framebuffer && m_submission.target == m_scanout &&
        m_submission.resolveSerial == ready->resolve_serial &&
        dvbridge_identity_equal(&ready->value.identity, &m_pendingIdentity) &&
        dvbridge_identity_equal(&m_submission.identity, &m_pendingIdentity))
      return m_packed = true;
    m_packed = dvbridge_render_dv_policy_resolve(m_renderer,m_scanout,m_scanoutFramebuffer,flipY);
    if (m_packed)
    {
      const auto* output = dvbridge_render_dv_policy_output(m_renderer);
      if (!output) return m_packed = false;
      m_submission = {m_pendingIdentity,m_scanout,output->resolve_serial,++m_submissionSequence,m_asyncEligible};
    }
    return m_packed;
  }
  if (m_direct)
  {
    m_packed = m_scanout && framebuffer == m_scanoutFramebuffer &&
        width == m_scanout->params.w && height == m_scanout->params.h && flipY;
    if (m_packed && m_live)
      m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,
          m_asyncEligible && (m_directUsable || dvbridge_mode_native_reference(m_effectiveMode))};
    return m_packed || Failure("direct-pack-target");
  }
  unsigned int count;
  const auto* packets = dvbridge_packets(dvbridge_render_candidate(m_renderer), &count);
  m_packed = dvbridge_gl_pack(m_packer, GetPQTexture(), framebuffer, width, height,
                             packets, count, flipY);
  if (m_packed && m_live)
    m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,m_asyncEligible && m_directUsable};
  return m_packed || Failure("composition-pack");
}

bool CDVBridgeGLES::PreparePlayerLed(const pl_frame& source, const CDVMetadataBuffer& metadata,
                                     dvbridge_geometry geometry, const dvbridge_policy& policy,
                                     double pts, double elPts, const CB1::Processing::Config* curve)
{
  const auto gpu = m_gl->gpu;
  m_playerLedPolicy = policy;
  m_playerLedPicture = nullptr;
  float crop[4], dest[4];
  constexpr int width = PlayerLedCpu::WIDTH, height = PlayerLedCpu::HEIGHT;
  if (!m_studioGpuSample && m_playerLedCpuDevice && !m_playerLedCpuUnavailable && source.enhancement_layer &&
      geometry.source_width == width && geometry.source_height == height &&
      geometry.target_width == width && geometry.target_height == height &&
      dvbridge_geometry_source(geometry, crop) && dvbridge_geometry_destination(geometry, dest) &&
      !crop[0] && !crop[1] && crop[2] == width && crop[3] == height &&
      !dest[0] && !dest[1] && dest[2] == width && dest[3] == height)
  {
    if (!m_playerLedCpu)
    {
      m_playerLedCpu = std::make_unique<PlayerLedCpu>(gpu, m_playerLedCpuDevice);
      if (!m_playerLedCpu->worker)
      {
        ResetPlayerLedCpu();
        m_playerLedCpuUnavailable = true;
      }
      else
      {
        m_playerLedCpu->source = {metadata.Binding().stream, 0, metadata.Binding().revision};
        m_playerLedCpu->revision = m_pendingIdentity.revision;
      }
    }
    if (m_playerLedCpu)
    {
      auto& cpu = *m_playerLedCpu;
      if (const auto slot = cpu.Reserve())
      {
        const auto* gui = m_nativeOverlayEnabled ? &m_nativeOverlay : nullptr;
        if (dvbridge_render_player_led_frame(m_renderer, &policy, &source, metadata.Data(),
              metadata.Size(), pts, elPts, cpu.scratch, cpu.slots[*slot].host,
              &m_playerLedPlan, cpu.slots[*slot].activeRows, gui, curve, &geometry) == CB1_MASTER_READY)
        {
          m_guiComposed = gui != nullptr;
          cpu.prepared = slot;
          return true;
        }
        ResetPlayerLedCpu();
        m_playerLedCpuUnavailable = true;
        dvbridge_renderer_reset(m_renderer);
      }
    }
  }
  const auto format = pl_find_fmt(gpu, PL_FMT_FLOAT, 4, 32, 32,
                                  static_cast<pl_fmt_caps>(PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_RENDERABLE));
  pl_tex_params params{};
  params.w = geometry.source_width;
  params.h = geometry.source_height;
  params.format = format;
  params.sampleable = params.renderable = true;
  if (m_playerLed && format && pl_tex_recreate(gpu, &m_playerLedSource, &params))
  {
    const bool fullRaster = geometry.target_width == geometry.source_width &&
        geometry.target_height == geometry.source_height &&
        dvbridge_geometry_source(geometry,crop) && dvbridge_geometry_destination(geometry,dest) &&
        !crop[0] && !crop[1] && crop[2] == params.w && crop[3] == params.h &&
        !dest[0] && !dest[1] && dest[2] == params.w && dest[3] == params.h;
    if (m_playerLedCircuit != CB1_DV_DV_LLDV)
    {
      m_playerLedPlan = {};
      m_playerLedPlan.status = DVBRIDGE_CREATIVE_NEUTRAL;
      m_playerLedPlan.policy = policy;
      const auto* gui = fullRaster && m_nativeOverlayEnabled ? &m_nativeOverlay : nullptr;
      if (dvbridge_render_player_led_source_curve(m_renderer, &policy, &source,
            m_playerLedSource, gui, curve, m_pendingIdentity.stream, pts))
      {
        m_guiComposed = gui != nullptr;
        m_playerLedPicture = dvbridge_fit_player_led_frame(m_renderer, m_playerLedSource,
            &m_playerLedFitted, geometry, nullptr, 0, &policy, curve);
      }
      return m_playerLedPicture != nullptr;
    }
    if (fullRaster && m_nativeOverlayEnabled)
    {
      m_guiComposed = dvbridge_render_player_led_frame(m_renderer, &policy, &source,
          metadata.Data(),metadata.Size(),pts,elPts,m_playerLedSource,nullptr,
          &m_playerLedPlan,nullptr,&m_nativeOverlay,curve,&geometry) == CB1_MASTER_READY;
    }
    if (m_guiComposed ||
        dvbridge_render_player_led_frame(m_renderer, &policy, &source, metadata.Data(), metadata.Size(),
          pts,elPts,m_playerLedSource,nullptr,&m_playerLedPlan,nullptr,nullptr,curve,&geometry) == CB1_MASTER_READY)
      m_playerLedPicture = dvbridge_fit_player_led_frame(m_renderer, m_playerLedSource,
          &m_playerLedFitted, geometry, metadata.Data(), metadata.Size(), &policy, curve);
  }
  return m_playerLedPicture != nullptr;
}

bool CDVBridgeGLES::PlayerLedCpuPrepared() const
{
  return m_playerLedCpu && m_playerLedCpu->prepared.has_value();
}

bool CDVBridgeGLES::PlayerLedCpuReserve() const
{
  return m_playerLedCpu && m_playerLedCpu->primeWindow.count() > 0;
}

bool CDVBridgeGLES::PlayerLedCpuPending() const
{
  return m_playerLedCpu && !m_playerLedCpu->queue.empty();
}

bool CDVBridgeGLES::PlayerLedCpuHasNewPicture(DVBRIDGE::SourceBinding displayed) const
{
  if (!PlayerLedCpuPending()) return false;
  const auto& cpu = *m_playerLedCpu;
  return std::any_of(cpu.queue.begin(), cpu.queue.end(), [&](unsigned index)
  {
    return cpu.slots[index].frame->decoded != displayed;
  });
}

bool CDVBridgeGLES::PlayerLedCpuCurrent(uint64_t generation) const
{
  if (!PlayerLedCpuPending()) return true;
  const auto& cpu = *m_playerLedCpu;
  return cpu.slots[cpu.queue.front()].frame->source.informationGeneration == generation;
}

bool CDVBridgeGLES::QueuePlayerLedCpu(DVBRIDGE::LldvTransport transport, double pts, double renderPts, int acquire,
                                     std::shared_ptr<const VideoSourceSideData> source,
                                     std::chrono::milliseconds primeWindow)
{
  if (acquire < 0 || !transport.connectorId || !PlayerLedCpuPrepared())
  {
    if (acquire >= 0) close(acquire);
    m_playerLedCpuUnavailable = true;
    Cancel();
    return false;
  }
  auto& cpu = *m_playerLedCpu;
  const auto index = *cpu.prepared;
  auto& slot = cpu.slots[index];
  cpu.prepared.reset();
  slot.acquire = acquire;
  slot.policy = m_playerLedPolicy;
  slot.pts = pts;
  slot.renderPts = renderPts;
  m_playerLedTransport = transport;
  m_packed = true;
  m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,m_asyncEligible};
  auto submission = CaptureSubmission();
  submission.sourceSideData = std::move(source);
  slot.frame = SubmitPlayerLed(true, submission);
  if (!slot.frame)
  {
    m_playerLedCpuUnavailable = true;
    Cancel();
    return false;
  }
  slot.carrier = cpu.LeaseCarrier();
  if (!slot.carrier)
  {
    m_playerLedCpuUnavailable = true;
    Cancel();
    return false;
  }
  {
    std::lock_guard lock(cpu.mutex);
    if (!cpu.announced)
      cpu.primeWindow = primeWindow;
    cpu.queue.push_back(index);
  }
  cpu.source = slot.frame->decoded;
  cpu.generation = slot.frame->source.informationGeneration;
  cpu.changed.notify_one();
  if (!cpu.announced)
  {
    CLog::Log(LOGINFO, "CB1 LLDV: CPU packing to an XRGB8888 scanout buffer");
    cpu.announced = true;
  }
  return true;
}

bool CDVBridgeGLES::PlayerLedCpuHealthy()
{
  if (!m_playerLedCpu) return true;
  {
    std::lock_guard lock(m_playerLedCpu->mutex);
    if (!m_playerLedCpu->failed) return true;
  }
  m_playerLedCpuUnavailable = true;
  Cancel();
  return false;
}

std::optional<CDVBridgeGLES::PlayerLedCpuOutput> CDVBridgeGLES::TakePlayerLedCpu()
{
  if (!PlayerLedCpuPending()) return {};
  auto& cpu = *m_playerLedCpu;
  std::unique_lock lock(cpu.mutex);
  auto& slot = cpu.slots[cpu.queue.front()];
  const auto priming = [&] {
    return cpu.primeUntil && std::chrono::steady_clock::now() < *cpu.primeUntil;
  };
  const auto ready = [&] {
    return slot.packed && (!priming() ||
        (cpu.queue.size() >= 2 && cpu.slots[cpu.queue[1]].packed));
  };
  cpu.changed.wait_for(lock, std::chrono::milliseconds(1), [&] { return ready() || cpu.failed; });
  if (!ready() || cpu.failed) return {};
  if (priming()) cpu.primeUntil = std::chrono::steady_clock::now();
  PlayerLedCpuOutput output{std::move(*slot.frame), slot.pts, slot.renderPts, slot.carrier->buffer,
      std::move(slot.carrier), std::exchange(slot.acquire, -1)};
  slot.frame.reset();
  slot.packed = false;
  cpu.queue.pop_front();
  return output;
}

bool CDVBridgeGLES::EnsurePacked422Carrier()
{
  const auto gpu = m_gl->gpu;
  const int w = m_scanout->params.w, h = m_scanout->params.h;
  if (!m_playerLedCarrier || m_playerLedCarrier->params.w != w || m_playerLedCarrier->params.h != h)
  {
    pl_tex_destroy(gpu, &m_playerLedCarrier);
    glDeleteTextures(1, &m_playerLedTexture);
    glGenTextures(1, &m_playerLedTexture);
    GLint previous;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
    glBindTexture(GL_TEXTURE_2D, m_playerLedTexture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glBindTexture(GL_TEXTURE_2D, previous);
    pl_opengl_wrap_params params{};
    params.texture = m_playerLedTexture;
    params.width = w;
    params.height = h;
    params.iformat = GL_RGBA8;
    m_playerLedCarrier = pl_opengl_wrap(gpu, &params);
  }

  return m_playerLedCarrier != nullptr;
}

bool CDVBridgeGLES::BlitPacked422Carrier()
{
  const int w = m_scanout->params.w, h = m_scanout->params.h;
  const auto gpu = m_gl->gpu;
  GLuint carrierFramebuffer = 0;
  pl_opengl_unwrap(gpu, m_playerLedCarrier, nullptr, nullptr, &carrierFramebuffer);
  GLint read, draw;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  const bool dither = glIsEnabled(GL_DITHER);
#if defined(HAS_GL)
  const bool srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
  glDisable(GL_FRAMEBUFFER_SRGB);
#endif
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_DITHER);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, carrierFramebuffer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_scanoutFramebuffer);
  glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  if (scissor) glEnable(GL_SCISSOR_TEST);
  if (dither) glEnable(GL_DITHER);
#if defined(HAS_GL)
  if (srgb) glEnable(GL_FRAMEBUFFER_SRGB);
#endif
  return glGetError() == GL_NO_ERROR;
}

bool CDVBridgeGLES::PackPlayerLed(DVBRIDGE::LldvTransport transport)
{
  m_packed = false;
  if (!m_playerLed || !m_prepared || !m_playerLedPicture || !m_scanout ||
      !(DVBRIDGE::LldvBit(transport.format) & DVBRIDGE::LLDV_IMPLEMENTED))
    return Failure("player-led-pack-target");

  if (transport.rgbScanoutBits > 8)
  {
    // The existing RGB resolve writes full-precision PQ into the selected target.
    m_packed = m_outputBits == transport.rgbScanoutBits &&
        dvbridge_resolve_player_led_rgb10(
        m_renderer, &m_playerLedPolicy, m_playerLedPicture, m_scanout, true) &&
        m_context->FenceLastUse();
    if (!m_packed) return Failure("player-led-deep-rgb");
    m_playerLedTransport = transport;
    m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,m_asyncEligible};
    return true;
  }

  if (!EnsurePacked422Carrier() || !dvbridge_pack_player_led_422(m_renderer, &m_playerLedPolicy,
      m_playerLedPicture, m_playerLedCarrier,
      transport.format == DVBRIDGE::LldvFormat::Y422_10 ? 10 : 12, true))
    return Failure("player-led-pack");

  const bool copied = BlitPacked422Carrier();
  const bool fenced = m_context->FenceLastUse();
  m_packed = copied && fenced;
  if (m_packed)
  {
    m_playerLedTransport = transport;
    m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,m_asyncEligible};
  }
  return m_packed || Failure("player-led-copy");
}

std::optional<CDVBridgeGLES::PlayerLedFrame> CDVBridgeGLES::SubmitPlayerLed(
    bool accepted, const Submission& submission)
{
  if (!m_playerLed || !m_packed || !submission.sequence ||
      submission.sequence != m_submission.sequence || submission.target != m_scanout ||
      !dvbridge_identity_equal(&submission.identity, &m_pendingIdentity))
    return {};
  if (!accepted)
  {
    CountPresentation(false);
    m_failedIdentity = submission.identity;
    Cancel();
    return {};
  }

  // The GPU sample belongs to this submitted picture even if the CPU
  // carrier queue or an asynchronous page advances preparation before KMS.
  FinishStudioAnalyzer(true,static_cast<float>(m_playerLedPlan.policy.tv.peak_nits),true);
  m_pending = m_prepared = m_packed = false;
  return PlayerLedFrame{submission,m_pendingSourceInfo,m_pendingBinding,m_pendingMetadata,
      m_playerLedTransport,m_playerLedPlan,m_pendingOverlayRevision,
      (m_pendingInfo & CDVPlaybackInfo::FEL) != 0,
      m_requested.L2TrimsDisabled(m_effectiveMode), !m_guiComposed, std::move(m_pendingCurveName),
      m_pendingCurveId, m_pendingCurveRevision, m_playerLedCircuit,
      m_requested.ManualLldvTarget().Valid(), m_sourceGeometry.ignore_l5};
}

bool CDVBridgeGLES::ConfirmPlayerLed(const PlayerLedFrame& frame,
                                     const DVBRIDGE::LldvConnectorStatus& connector)
{
  const auto& id = frame.submission.identity;
  const DVBRIDGE::SourceBinding identity{id.stream,id.picture,id.revision};
  auto output = DVBRIDGE::PlayerLedOutput(CB1_MASTER_READY, identity, identity,
      frame.transport, connector, frame.plan, frame.fel, frame.fel);
  CountPresentation(output.has_value(), id.stream, frame.decoded.picture);
  ConfirmPlayerLedAnalyzer(id,output.has_value());
  if (!output) return Failure("player-led-presentation");
  m_hasCommitted = true;
  m_committedBinding = frame.decoded;
  m_committedMode = DVBRIDGE_MODE_PLAYER_LED;
  m_committedRevision = id.revision;
  m_committedOverlayRevision = frame.overlayRevision;
  m_committedPacked = frame.withoutGui;
  output->l2TrimsDisabled = frame.l2Disabled && frame.circuit == CB1_DV_DV_LLDV;
  output->ignoreL5 = frame.ignoreL5 && frame.circuit == CB1_DV_DV_LLDV;
  output->playerLedCircuit = frame.circuit;
  output->lldv->manualTarget = frame.manualTarget;
  if (frame.circuit != CB1_DV_DV_LLDV)
  {
    output->creativeKnown = false;
    output->renderingCircuit = frame.circuit == CB1_SDR_LLDV ? 43845 :
        frame.circuit == CB1_HDR10_LLDV ? 43846 : frame.circuit == CB1_HDR10PLUS_LLDV ? 43847 : 43848;
  }
  output->selectionRevision = frame.submission.selectionRevision;
  output->toneCurve = frame.curveName;
  output->toneCurveId = frame.curveId;
  output->toneCurveRevision = frame.curveRevision;
  CServiceBroker::GetDataCacheCore().SetVideoUpscaler(frame.submission.upscaler,
                                                      frame.source.informationGeneration);
  DVBRIDGE::StreamTelemetry::NativePresented(frame.source, frame.metadata, *output, frame.decoded);
  return true;
}

bool CDVBridgeGLES::ResolveHDR10(bool limited, bool packed422)
{
  if (packed422)
  {
    m_packed = m_hdr10 && m_prepared && !m_direct && m_scanout && m_outputBits == 8 &&
        EnsurePacked422Carrier() &&
        dvbridge_render_hdr10_policy_pack422_depth(m_renderer, m_playerLedCarrier, m_hdr10PackedBits) &&
        BlitPacked422Carrier() && m_context->FenceLastUse();
    if (m_packed)
      m_submission = {m_pendingIdentity,m_playerLedCarrier,0,++m_submissionSequence,m_asyncEligible};
    return m_packed || Failure("hdr10-hdmi-422-pack");
  }
  if (m_hdr10 && m_prepared && m_direct)
  {
    if (limited != m_hdr10Limited) return Failure("hdr10-output-range-changed");
    m_packed = true;
    if (m_live)
      m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,
          m_asyncEligible && !m_pendingHDR10Fallback};
    return true;
  }
  if (m_advanced && !m_dvPolicyActive)
  {
    const auto resolvePolicy = m_effectiveMode == DVBRIDGE_MODE_SDR ?
        dvbridge_render_sdr_policy_resolve : dvbridge_render_hdr10_policy_resolve;
    m_packed = m_hdr10 && m_prepared && resolvePolicy(
        m_renderer,m_scanout,true,limited,m_outputBits) && m_context->FenceLastUse();
    if (m_packed)
      m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,m_asyncEligible};
    return m_packed;
  }
  m_packed = m_hdr10 && m_prepared &&
      dvbridge_render_hdr10(m_renderer, m_scanout, true, limited, m_outputBits);
  if (m_packed && m_live)
    m_submission = {m_pendingIdentity,m_scanout,0,++m_submissionSequence,m_asyncEligible && !m_pendingHDR10Fallback};
  return m_packed || Failure("hdr10-resolve");
}

unsigned int CDVBridgeGLES::GetPQFramebuffer(bool forGUI)
{
  const auto texture = m_playerLed && m_prepared && m_playerLedPicture ?
      pl_opengl_unwrap(m_gl->gpu, m_playerLedPicture, nullptr, nullptr, nullptr) : GetPQTexture();
  if (!texture)
    return 0;
  GLint previous;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previous);
  if (!m_framebuffer)
    glGenFramebuffers(1, &m_framebuffer);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_framebuffer);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
  const bool valid = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previous);
  if (valid && m_live && forGUI)
  {
    m_guiComposed = true;
    dvbridge_render_dv_reference_curve_forget(m_renderer);
  }
  return valid ? m_framebuffer : 0;
}

void CDVBridgeGLES::CountPresentation(bool committed, uint64_t receiptStream, uint64_t sourcePicture)
{
  if (committed) DVBRIDGE::DiagnosticPresented(receiptStream ? receiptStream : m_pendingBinding.stream);
  if (!DVBRIDGE::DiagnosticsEnabled() ||
      (receiptStream ? receiptStream != m_diagnosticStream : !m_prepared))
    return;
  m_presentations += committed;
  m_failedPresentations += !committed;
  if (committed && sourcePicture)
  {
    if (sourcePicture <= m_lastPresentedSourcePicture)
      ++m_nonadvancingSource;
    else
    {
      if (m_lastPresentedSourcePicture)
        m_sourceGaps += sourcePicture - m_lastPresentedSourcePicture - 1;
      m_lastPresentedSourcePicture = sourcePicture;
    }
  }
  if ((m_presentations + m_failedPresentations) % 120 == 0)
  {
    const auto now = DVBRIDGE::DiagnosticNowMs();
    if (now - m_lastSummary >= 30000)
    {
      m_lastSummary = now;
      Summary("summary");
    }
  }
}

bool CDVBridgeGLES::Presented(bool success)
{
  if (m_live) return Presented(success,m_submission);
  const bool transmittedL5 = (m_pendingInfo & CDVPlaybackInfo::HDMI) &&
                             dvbridge_candidate_has_l5(dvbridge_render_candidate(m_renderer));
  const bool committed = success && m_prepared && m_packed && dvbridge_render_commit(m_renderer);
  FinishStudioAnalyzer(committed);
  CountPresentation(committed);
  if (!committed && m_prepared) Failure("presentation");
  if (committed)
  {
    const float target = m_hdr10 && m_hdr10Session ? m_hdr10Session->target.hdr.max_luma : 0.0f;
    const bool level6 = m_hdr10 && m_hdr10Session && m_hdr10Session->output.level6;
    DVBRIDGE::StreamTelemetry::Presented(m_pendingInfo, m_outputBits, target, level6, transmittedL5);
    // Immutable session policy is announced only on its first accepted frame.
    // Picture reset and changing CM/FEL metadata do not start a new session.
    if (m_hdr10 && DVBRIDGE::DiagnosticsEnabled() && m_presentations == 1)
      DVBRIDGE::DiagnosticEssentialLog(LOGINFO, "DVBridge presented: policy=Basic target={} nits origin={} creative_trims=not-applied framebuffer_bits={}",
          target, level6 ? "RPU-L6" : "RPU-source-PQ", m_outputBits);
    if (m_hdr10 && m_pendingHDR10Fallback != m_hdr10FallbackReason)
    {
      m_hdr10FallbackReason = m_pendingHDR10Fallback;
      if (DVBRIDGE::DiagnosticsEnabled())
      {
        const auto now = DVBRIDGE::DiagnosticNowMs();
        const char* reason = m_hdr10FallbackReason == 1 ? "missing-L1" : "unusable-L1";
        if (m_hdr10FallbackReason && m_hdr10Fallbacks.Record(now, reason))
          DVBRIDGE::DiagnosticEssentialLog(LOGINFO, "DVBridge Basic HDR10: presented static fallback reason={}", reason);
        else if (!m_hdr10FallbackReason && m_hdr10Fallbacks.Recovered(now))
          DVBRIDGE::DiagnosticEssentialLog(LOGINFO, "DVBridge Basic HDR10: presented L1 mapping recovered");
      }
    }
  }
  if (!committed)
    dvbridge_renderer_reset(m_renderer);
  m_prepared = m_packed = false;
  m_direct = false;
  return committed;
}

bool CDVBridgeGLES::Presented(bool success, const Submission& submission, bool pagePending)
{
  if (!m_live) return Presented(success);
  // A delayed callback must not consume or cancel a newer resolve.
  if (!submission.sequence || submission.sequence != m_submission.sequence ||
      submission.target != m_submission.target ||
      submission.resolveSerial != m_submission.resolveSerial ||
      submission.asyncEligible != m_submission.asyncEligible ||
      submission.identity.stream != m_pendingIdentity.stream ||
      submission.identity.picture != m_pendingIdentity.picture ||
      submission.identity.revision != m_pendingIdentity.revision)
    return false;
#ifdef CB1_HAS_HDR10_AI
  const cb1_ai_identity aiIdentity{submission.identity.stream,submission.identity.picture,
      submission.identity.revision};
  if (m_aiFrame && (!m_context->HDR10AI().OwnsPrediction(m_pendingBinding,aiIdentity) ||
      (m_pendingCurveId && (submission.selectionRevision!=m_requested.revision ||
       submission.informationGeneration!=m_pendingSourceInfo.informationGeneration))))
    return false;
#endif
  if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS && m_hdr10plusGraded)
  {
    const auto& expected = m_submission;
    if (!submission.requireHDR10Plus || !expected.hdr10plus || submission.hdr10plus != expected.hdr10plus ||
        submission.hdr10plusSourcePts != m_hdr10plusSourcePts || submission.hdr10plusCurveId != m_pendingCurveId ||
        submission.hdr10plusCurveRevision != m_pendingCurveRevision ||
        submission.informationGeneration != m_pendingSourceInfo.informationGeneration ||
        submission.selectionRevision != PendingSelectionRevision())
      return false;
    success = success && submission.hdr10plusAccepted;
  }
  const auto* hdrOutput = HDR10Output();
  // Capture the executed mapping before commit releases its pending plan.
  const double displayBlack = hdrOutput ? hdrOutput->policy.expert_black_nits : 0;
  const int displayGamut = !hdrOutput ? 0 : m_effectiveMode == DVBRIDGE_MODE_SDR ?
      (hdrOutput->container.primaries == PL_COLOR_PRIM_BT_2020 ?
          DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709) : hdrOutput->policy.tv.gamut;
  const float peak = m_pendingExpansion ?
      (hdrOutput ? hdrOutput->nominal_target.hdr.max_luma : (m_pendingCurveTarget > 0 ? m_pendingCurveTarget : 600.0f)) :
      m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS ? 992.0f :
      hdrOutput ? hdrOutput->nominal_target.hdr.max_luma :
      m_advanced && m_effectiveMode == DVBRIDGE_MODE_ENHANCED_DV ? static_cast<float>(m_requested.peak) :
      m_hdr10 && m_hdr10Session ? m_hdr10Session->target.hdr.max_luma : 0.0f;
  const float analyzerPeak = !hdrOutput && m_hdr10 && m_hdr10Session && m_pendingCurveTarget > 0 ?
      m_pendingCurveTarget : peak;
  const auto preparedDynamicPeak = StudioDynamicPeak();
  const auto* dvOutput = m_dvPolicyActive ? dvbridge_render_dv_policy_output(m_renderer) : nullptr;
  const bool transmittedL5 = (m_pendingInfo & CDVPlaybackInfo::HDMI) &&
      dvbridge_candidate_has_l5(dvOutput ? dvOutput->candidate : dvbridge_render_candidate(m_renderer));
  const bool committed = success && m_prepared && m_packed &&
      (m_advanced ? (m_dvPolicyActive ?
          dvbridge_render_dv_policy_commit(m_renderer,&submission.identity,
              submission.target,submission.resolveSerial) :
          dvbridge_render_policy_commit(m_renderer,&submission.identity,submission.target)) :
          dvbridge_render_commit(m_renderer));
  FinishStudioAnalyzer(committed, analyzerPeak, pagePending, preparedDynamicPeak);
  CountPresentation(committed);
  if (!committed)
  {
#ifdef CB1_HAS_HDR10_AI
    if (m_aiFrame) m_context->HDR10AI().Presented(m_pendingBinding,aiIdentity,false);
#endif
    m_failedIdentity = submission.identity;
    DVBRIDGE::StreamTelemetry::NativeStage({submission.identity.stream,submission.identity.picture,
        submission.identity.revision},"Failed commit");
    DVBRIDGE::StreamTelemetry::PublishNativePending(submission.informationGeneration);
    Failure("presentation-commit");
    Cancel();
    return false;
  }
  if (m_pendingCurveInputHdr)
  {
    const auto key = std::make_tuple(submission.identity.stream, submission.selectionRevision,
                                     m_pendingCurveId, m_pendingCurveRevision);
    if (key != m_reportedCurve)
    {
      DVBRIDGE::DiagnosticLog(LOGINFO,
          "CB1 curve presented: input={} output={} curve_envelope={} nits revision={} framebuffer_bits={}",
          *m_pendingCurveInputHdr ? "HDR" : "SDR",
          m_effectiveMode == DVBRIDGE_MODE_SDR ? "SDR" :
          m_hdr10 ? "HDR10" : m_playerLed ? "LLDV" : "Dolby Vision",
          m_pendingCurveTarget, submission.selectionRevision, m_outputBits);
      m_reportedCurve = key;
    }
  }
  else
    m_reportedCurve = {};
  m_hasCommitted = true;
  const int felKey=submission.felBackend*4+submission.felFilter;
  if ((m_reportedFELStream != submission.identity.stream || m_reportedFELKey != felKey) &&
      DVBRIDGE::DiagnosticLog(LOGINFO,
          "CB1 FEL presented: applicable={} requested={} executed={} backend={}",
          submission.felBackend != 0,
          submission.felFilter < 0 ? "not-applicable" : submission.felFilter == 2 ? "reference" : submission.felFilter == 1 ? "bilinear" : "vaapi",
          submission.felBackend == 3 ? "reference" : submission.felBackend == 0 ? "not-applicable" : submission.felBackend == 2 ? "vaapi" : "bilinear",
          submission.felBackend == 3 ? "reference-gpu" : submission.felBackend == 2 ? "vaapi-vpp" : submission.felBackend == 1 ? "shader" : "not-applicable"))
  {
    m_reportedFELStream=submission.identity.stream;
    m_reportedFELKey=felKey;
  }
#ifdef CB1_HAS_HDR10_AI
  if (m_aiFrame && !m_context->HDR10AI().Presented(m_pendingBinding,aiIdentity,true))
  {
    m_context->ClearNextHDR10AI();
    return false;
  }
#endif
  m_committedBinding = m_pendingBinding;
  m_committedMode = m_effectiveMode;
  CServiceBroker::GetDataCacheCore().SetVideoUpscaler(submission.upscaler,
                                                      submission.informationGeneration);
  m_committedRevision = m_pendingIdentity.revision;
  m_overlayRefreshRevision = 0;
  m_committedOverlayRevision = m_pendingOverlayRevision;
  m_committedOverlayRequiresFullRaster = m_pendingOverlayRequiresFullRaster;
  m_committedPacked = !m_guiComposed;
  m_committedDirectRegrade = RegradedNativeDV() && m_direct && !m_guiComposed;
  m_committedCurveSourceRevision = m_pendingCurveSourceRevision;
#ifdef CB1_HAS_HDR10_AI
  m_aiOutputAccepted = m_aiFrame;
#endif
  DVBRIDGE::StreamSnapshot::Output output{m_pendingInfo,m_outputBits,peak,
      m_hdr10 && !m_advanced && m_hdr10Session && m_hdr10Session->output.level6};
  output.minimumLinkBits = submission.hdr10LinkBits;
  output.requested = DVBRIDGE::PolicyCode(m_pendingExpansion ? m_requested.SDRExpansionPolicy() : m_requested.Policy());
  output.sdrExpanded=m_pendingExpansion;
  output.felUpscaling = submission.felBackend == 3 ? 2 : submission.felBackend == 2 ? 0 : submission.felBackend == 1 ? 1 : -1;
#ifdef CB1_HAS_HDR10_AI
  if (m_pendingExpansion && m_effectiveMode == DVBRIDGE_MODE_STANDARD)
    output.aiL1L3=m_pendingExpansionL1L3;
  if (m_aiFrame)
  {
    output.requested=static_cast<int>(m_requested.HDR10Policy().mode);
    const auto& prediction=m_context->HDR10AI().Committed();
    if (prediction)
    {
      output.hdr10AI=true; output.hlgAI=m_sourceHLG;
      const auto& raw=prediction->raw;
      output.aiL1L3={raw.l1_min,raw.l1_max,raw.l1_avg,raw.l3_min,raw.l3_max,raw.l3_avg};
      if (prediction->model && !(prediction->source_flags & CB1_SOURCE_STATISTICS))
      {
        output.aiModel=prediction->model;
        output.aiBaseline={prediction->base[0],prediction->base[2],prediction->base[1]};
      }
      if (m_aiGuidance)
      {
        output.hdr10PlusDV = true;
        output.guidedSourceFields = m_aiGuidance->source_fields;
        output.guidedEstimatedFields = m_aiGuidance->estimated_fields;
        output.untranslatedCurve = m_aiGuidance->untranslated_curve;
        output.untranslatedSaturation = m_aiGuidance->untranslated_saturation;
      }
    }
  }
#endif
  output.iptTransport = (output.flags & CDVPlaybackInfo::HDMI) &&
      (m_pendingSourceInfo.profile == 5 ||
       (m_pendingSourceInfo.profile == 20 && m_pendingSourceInfo.compatibility == 0 &&
        m_effectiveMode != DVBRIDGE_MODE_ENHANCED_DV) ||
       (m_effectiveMode == DVBRIDGE_MODE_MASTER_REFERENCE && m_requested.masterIPT));
  output.effective = m_effectiveMode==DVBRIDGE_MODE_REFERENCE_COMPACT ? 1 : static_cast<int>(m_effectiveMode);
  if (CB1::ToneCurves::AdaptivePresetLab)
  {
    if (submission.recipe == DVBRIDGE::CurveRecipe::AuthoredAdaptive)
      output.renderingCircuit = 42914;
    if (submission.recipe == DVBRIDGE::CurveRecipe::GeneratedAdaptive)
      output.renderingCircuit = 42868;
  }
  if ((output.flags & CDVPlaybackInfo::HDMI) &&
      (dvbridge_mode_native_reference(m_effectiveMode) || m_effectiveMode == DVBRIDGE_MODE_STANDARD))
    output.nativeCurveGeometry = dvbridge_reference_curve_geometry_supported(m_effectiveMode, m_sourceGeometry);
  if (m_pendingCurveInputHdr)
  {
    output.toneCurve = m_pendingCurveName;
    output.toneCurveId = m_pendingCurveId;
    output.toneCurveRevision = m_pendingCurveRevision;
    if (!m_pendingExpansion && !m_pendingSourceInfo.profile
#ifdef CB1_HAS_HDR10_AI
        && !m_aiFrame
#endif
        )
      output.renderingCircuit = m_effectiveMode == DVBRIDGE_MODE_SDR ?
          (*m_pendingCurveInputHdr ? 41130 : 42656) : (*m_pendingCurveInputHdr ? 42603 : 42629);
    if (m_pendingHDR10NativeProfile)
    {
      output.renderingCircuit = 41310;
      output.nativeCurveGeometry = true;
    }
  }
  if (m_effectiveMode == DVBRIDGE_MODE_SDR)
  {
    output.effective=8;
    output.sdrSource = m_pendingSdrSource;
    output.sdrHDRInputUsed=m_pendingSourceInfo.profile ? 0 : m_pendingSDRHDRInputUsed;
    if (!m_pendingSourceInfo.profile) output.sdrHDRInputValues=m_pendingSDRHDRInputValues;
    if (!m_pendingSourceInfo.profile) output.requested=DVBRIDGE::PolicyCode(m_requested.HDR10Policy());
    output.flags &= ~(CDVPlaybackInfo::HDR10 | CDVPlaybackInfo::HDR10PLUS | CDVPlaybackInfo::HDMI | CDVPlaybackInfo::CM4);
    output.flags |= CDVPlaybackInfo::SDR;
#ifdef CB1_HAS_HDR10_AI
    output.sdrHDRSource=!m_pendingSourceInfo.profile && m_pendingCurveInputHdr.value_or(true);
    output.sdrHLGSource=output.sdrHDRSource && m_sourceHLG;
#endif
    output.level6=false; output.iptTransport=false;
  }
  if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS) output.effective = 7;
  if(m_effectiveMode==DVBRIDGE_MODE_ENHANCED_DV &&
#ifdef CB1_HAS_HDR10_AI
      !output.hdr10AI &&
#endif
      m_requested.output==DVBRIDGE::OutputMode::AdaptiveB)output.effective=6;
  output.ignoreL5 = m_sourceGeometry.ignore_l5;
  output.transmittedL5 = transmittedL5;
  output.method = m_requested.method;
  output.cmv40Appended = submission.cmv40Status == CB1_CMV40_APPEND;
  if (output.cmv40Appended) output.flags |= CDVPlaybackInfo::CM4;
  if (m_cmv40LogStream != submission.identity.stream)
  {
    m_auditCMv40 = {};
    m_cmv40LogStream = submission.identity.stream;
  }
  if (m_auditCMv40.Record(DVBRIDGE::DiagnosticNowMs(), "cmv40", int(submission.cmv40Status)))
    DVBRIDGE::DiagnosticLog(LOGINFO,
        "CB1 CM4 output: mode={} result={} source_cm4={} appended={} l2_removed={} tv_peak={} trigger={} headroom={} source={}/{}",
        m_requested.cmv40Mode, int(submission.cmv40Status), bool(m_pendingInfo & CDVPlaybackInfo::CM4),
        output.cmv40Appended, m_requested.L2TrimsDisabled(m_effectiveMode),
        m_requested.peak, m_requested.cmv40Trigger, m_requested.cmv40Headroom,
        submission.identity.stream, submission.identity.picture);
  output.l2TrimsDisabled = m_requested.L2TrimsDisabled(m_effectiveMode
#ifdef CB1_HAS_HDR10_AI
      , m_aiFrame
#endif
  );
  const bool expert=m_effectiveMode==DVBRIDGE_MODE_HDR10_EXPERT;
  output.panel = m_requested.panel; output.gamut = expert?displayGamut:m_requested.gamut;
  output.manualPeak = expert?peak:m_requested.peak;
  output.displayBlack = expert?displayBlack:0;
  if (m_effectiveMode==DVBRIDGE_MODE_SDR && hdrOutput)
  {
    output.gamut=displayGamut; output.manualPeak=peak;
    output.displayBlack=hdrOutput->nominal_target.hdr.min_luma;
    output.sdrGamma=m_requested.sdrPreset==0 ? 2.4 : m_requested.sdrPreset==1 ? 2.2 : m_requested.sdrGamma;
  }
  output.revision = m_pendingIdentity.revision;
  output.selectionRevision = submission.selectionRevision;
  output.fallback = m_fallback;
  if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS)
  {
    if (submission.hdr10plusAccepted)
    {
      cb1_hdr10plus_analysis_commit_scene(m_hdr10plusAnalysis);
      if (m_hdr10plusGraded) cb1_hdr10plus_analysis_commit_scene(m_hdr10plusGradedAnalysis);
      if (DVBRIDGE::DiagnosticsEnabled() && submission.hdr10plus)
      {
        Crc32 fingerprint;
        fingerprint.Compute(reinterpret_cast<const char*>(submission.hdr10plus->data()),submission.hdr10plus->size());
        m_hdr10plusAccepted.Observe({submission.identity.stream,submission.identity.picture,submission.identity.revision},fingerprint);
      }
      output.flags |= CDVPlaybackInfo::HDR10PLUS;
      if (m_hdr10plusCreativeRefused)
        output.reason = DVBRIDGE::OutputReason::HDR10PlusAuthoredGuidance;
      if (m_hdr10plusReport.coverage >= CB1_DV_HDR10PLUS_L1) output.creativeEdited |= 1u<<1;
      if (m_hdr10plusReport.coverage == CB1_DV_HDR10PLUS_L2) output.creativeEdited |= 1u<<2;
      if (m_hdr10plusReport.coverage == CB1_DV_HDR10PLUS_L8) output.creativeEdited |= 1u<<8;
      if (m_hdr10plusReport.l3_used && output.creativeEdited) output.creativeEdited |= 1u<<3;
    }
    else
    {
      output.fallback = true;
      output.reason = DVBRIDGE::OutputReason::NoHDR10PlusTransport;
    }
    if (m_auditCreative.Record(DVBRIDGE::DiagnosticNowMs(), "hdr10plus",
        int(m_hdr10plusReport.coverage)*32 + int(m_hdr10plusReport.reason)*2 + submission.hdr10plusAccepted))
    {
      Crc32 packet;
      if (submission.hdr10plus)
        packet.Compute(reinterpret_cast<const char*>(submission.hdr10plus->data()),submission.hdr10plus->size());
      DVBRIDGE::DiagnosticLog(LOGINFO,
          "CB1 HDR10+ output: active={} coverage={} reason={} l3={} curve_error_pq={} color_error_pq={} packet_present={} packet_crc={:#x} source={}/{}/{}",
          submission.hdr10plusAccepted, int(m_hdr10plusReport.coverage), int(m_hdr10plusReport.reason),
          m_hdr10plusReport.l3_used, m_hdr10plusReport.maximum_curve_pq_error,
          m_hdr10plusReport.maximum_color_pq_error,bool(submission.hdr10plus),uint32_t(packet),
          submission.identity.stream,submission.identity.picture,submission.identity.revision);
    }
    ReportHDR10Plus();
  }
  output.stream=m_pendingIdentity.stream; output.picture=m_pendingIdentity.picture;
  const char* pixelAlgorithm=nullptr;
  const char* analysisModel=nullptr;
  unsigned expansionReason=0;
  if (m_dvPolicyActive)
  {
    dvbridge_dv_policy_snapshot snapshot{};
    // Only the committed boundary can attest authored output and reduction data.
    if (dvbridge_render_dv_policy_committed(m_renderer,&snapshot) &&
        dvbridge_identity_equal(&snapshot.identity,&submission.identity))
    {
      output.authoredLegacy=snapshot.output_generation==DVBRIDGE_ETSI_LEGACY_LITERAL;
      if (m_pendingCurveRevision && dvbridge_mode_native_reference(snapshot.policy.mode))
      {
        output.iptTransport = snapshot.policy.mode == DVBRIDGE_MODE_MASTER_REFERENCE && snapshot.policy.master_ipt;
        if (output.authoredLegacy)
          output.flags &= ~CDVPlaybackInfo::CM4;
        output.emittedL1Known=true;
        std::copy(std::begin(snapshot.l1),std::end(snapshot.l1),output.emittedL1.begin());
      }
#ifdef CB1_HAS_HDR10_AI
      if (output.hdr10AI || output.sdrExpanded)
      {
        output.emittedL1Known=true;
        std::copy(std::begin(snapshot.l1),std::end(snapshot.l1),output.emittedL1.begin());
      }
#endif
      if (snapshot.output_generation==DVBRIDGE_RECONSTRUCTED_ENHANCED)
      {
        output.creativeKnown=true;
        output.creativeApplied=(1u<<1) | (snapshot.guidance_family==8 ? 1u<<8 :
            snapshot.guidance_family==2 ? 1u<<2 : 0);
        output.creativeStatus=DVBRIDGE_CREATIVE_READY;
#ifdef CB1_HAS_HDR10_AI
        output.emittedL1Known=true;
        std::copy(std::begin(snapshot.l1),std::end(snapshot.l1),output.emittedL1.begin());
#endif
      }
      else if (!output.authoredLegacy)
      {
        output.creativeKnown=true;
        output.creativeEdited=(snapshot.creative_edit.l2_coverage.edited ? 1u<<2 : 0) |
            (snapshot.creative_edit.l8_coverage.edited ? 1u<<8 : 0);
        output.creativeStatus=snapshot.creative_edit.status;
        output.creativeReason=snapshot.creative_edit.reason;
      }
      std::copy(std::begin(snapshot.raw_statistics),std::end(snapshot.raw_statistics),
          output.rawStatistics.begin());
      output.rawSum=snapshot.raw_sum; output.sampleCount=snapshot.sample_count;
      pixelAlgorithm=snapshot.pixel_algorithm;analysisModel=snapshot.analysis_model;
      expansionReason=snapshot.expansion_reason;
    }
  }
  if (m_advanced && (m_effectiveMode==DVBRIDGE_MODE_HDR10_EXPERT || m_effectiveMode==DVBRIDGE_MODE_SDR))
  {
    dvbridge_hdr10_policy_output snapshot;
    if (dvbridge_render_policy_committed(m_renderer,&snapshot) &&
        dvbridge_identity_equal(&snapshot.identity,&submission.identity))
    {
      output.creativeKnown=true; output.creativeApplied=snapshot.creative.applied_levels;
      output.creativeStatus=snapshot.creative.status; output.creativeReason=snapshot.creative.reason;
      output.creativeL2BypassedByProfile=snapshot.l2_bypassed_by_profile;
      // Report the committed post-L3 scene, leaving the RPU's L1 intact.
      if (m_effectiveMode == DVBRIDGE_MODE_HDR10_EXPERT && snapshot.creative.analysis_valid &&
          (snapshot.creative.applied_levels & (1u << 3)))
        output.hdr10ScenePQ = std::array<unsigned, 2>{snapshot.creative.analysis[1],
                                                     snapshot.creative.analysis[2]};
    }
  }
  DVBRIDGE::StreamTelemetry::NativePresented(m_pendingSourceInfo,m_pendingMetadata,output);
  DVBRIDGE::StreamTelemetry::PublishNativeInfo(submission.informationGeneration);
  const auto acceptedOutput=DVBRIDGE::StreamTelemetry::Read().output;
#ifdef CB1_HAS_HDR10_AI
  if (m_aiFrame && DVBRIDGE::DetailedDiagnosticsEnabled() && m_aiSummary.Due(DVBRIDGE::DiagnosticNowMs()))
  {
    m_aiSummary.Emitted(DVBRIDGE::DiagnosticNowMs());
    const auto metrics=m_context->HDR10AI().Metrics();
    DVBRIDGE::DiagnosticLog(LOGINFO,
        "CB1 AI summary: engine={} circuit={} bundle={} source={}/{}/{} pictures={} readback_bytes={} inferences={} analysis_submit_us={} readback_latency_us={} inference_us={} render_submit_us={}",
        cb1_engine_version(),acceptedOutput.Circuit(),cb1_l1l3_bundle_id(),
        m_committedBinding.stream,m_committedBinding.picture,m_committedBinding.revision,
        metrics.pictures,metrics.readback_bytes,metrics.inferences,
        metrics.analysis_submit_ns/1000,metrics.readback_latency_ns/1000,metrics.inference_ns/1000,
        m_aiRenderSubmitNs/1000);
    if (acceptedOutput.hdr10PlusDV)
      DVBRIDGE::DiagnosticLog(LOGINFO,
          "CB1 HDR10+ guidance: source_fields={} estimated_fields={} untranslated_curve={} untranslated_saturation={} source={}/{}/{}",
          acceptedOutput.guidedSourceFields, acceptedOutput.guidedEstimatedFields,
          acceptedOutput.untranslatedCurve, acceptedOutput.untranslatedSaturation,
          m_committedBinding.stream, m_committedBinding.picture, m_committedBinding.revision);
  }
#endif
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    const auto now=DVBRIDGE::DiagnosticNowMs();
    const int creativeKey=acceptedOutput.effective*1024+
        acceptedOutput.creativeStatus*32+acceptedOutput.creativeReason;
    if (acceptedOutput.creativeKnown && m_auditCreative.Record(now,"creative",creativeKey))
      DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 treatment: mode={} source={}/{} status={} reason={} applied={} edited={}",
          acceptedOutput.effective,m_committedBinding.stream,m_committedBinding.picture,
          acceptedOutput.creativeStatus,acceptedOutput.creativeReason,
          acceptedOutput.creativeApplied,acceptedOutput.creativeEdited);
    if (m_auditCommittedSerial!=m_auditSerial && m_auditCommitted.Record(now,"committed",m_auditSerial))
    {
      m_auditCommittedSerial=m_auditSerial;
      if (pixelAlgorithm)
        DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 Enhanced: algorithm={} analysis={} generation={} reason={}",
            pixelAlgorithm,analysisModel ? analysisModel : "source",acceptedOutput.sampleCount ? 3 : 2,expansionReason);
      DVBRIDGE::DiagnosticLog(LOGINFO,"DVBridge policy committed: source={}/{}/{} policy={} mode={} bits={} authored_legacy={} samples={} creative_status={} creative_reason={} applied={} edited={}",
          m_committedBinding.stream,m_committedBinding.picture,m_committedBinding.revision,
          m_committedRevision,acceptedOutput.effective,acceptedOutput.bits,acceptedOutput.authoredLegacy,acceptedOutput.sampleCount,
          acceptedOutput.creativeStatus,acceptedOutput.creativeReason,acceptedOutput.creativeApplied,acceptedOutput.creativeEdited);
      DVBRIDGE::DiagnosticEssentialLog(LOGINFO,"DVBridge output selection: requested={} effective={} reason={} minimum_link_bits={} profile={} bl={} el={} rpu={} hdr_origin={}",
          CDVPlaybackInfo::RequestedPolicy(acceptedOutput.requested,CDVPlaybackInfo::IsHDR10AI(acceptedOutput),CDVPlaybackInfo::IsHDR10PlusDV(acceptedOutput)),
          CDVPlaybackInfo::RequestedPolicy(acceptedOutput.effective,CDVPlaybackInfo::IsHDR10AI(acceptedOutput),CDVPlaybackInfo::IsHDR10PlusDV(acceptedOutput)),
          CDVPlaybackInfo::Reason(acceptedOutput.reason),acceptedOutput.minimumLinkBits,
          m_pendingSourceInfo.profile,m_pendingSourceInfo.bl,m_pendingSourceInfo.el,m_pendingSourceInfo.rpu,
          CDVPlaybackInfo::IsHDR10PlusDV(acceptedOutput) ?
              (acceptedOutput.guidedSourceFields & CB1_HDR10PLUS_DOVI_AVG ?
                  "source-HDR10+-statistics" : "source-HDR10+-and-estimates") :
          acceptedOutput.effective == 7 ? "reconstructed-picture-statistics" :
          acceptedOutput.flags & CDVPlaybackInfo::HDR10 ? (acceptedOutput.effective>=3 ? "manual-tv-profile" :
              acceptedOutput.level6 ? "source-L6" : "reference-default") : "source-RPU");
    }
    if (m_failures.Recovered(now)) DVBRIDGE::DiagnosticEssentialLog(LOGINFO,"DVBridge renderer recovered: policy unchanged");
  }
  m_prepared = m_packed = m_pending = false;
  m_submission = {};
#ifdef CB1_HAS_HDR10_AI
  // The accepted page owns its immutable current fence; future commands follow it.
  if (m_aiFrame) m_context->AdvanceNextHDR10AI(m_committedBinding,
      DVBRIDGE::FrameOutputSettings(m_requested.hdr10Source == DVBRIDGE::HDR10SourceMode::HDR10PlusDV,m_sourceHLG));
#endif
  return true;
}
