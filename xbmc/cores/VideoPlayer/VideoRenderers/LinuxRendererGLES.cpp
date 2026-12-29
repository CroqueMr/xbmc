/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LinuxRendererGLES.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/CB1ToneCurveColor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackNotification.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "P20GLESRenderer.h"
#endif

#include "RenderFactory.h"
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "VideoShaders/VideoFilterShaderGLES.h"
#include "VideoShaders/YUV2RGBShaderGLES.h"
#include "VideoShaders/dither.h"
#include "application/Application.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "guilib/Texture.h"
#include "rendering/GLExtensions.h"
#include "rendering/MatrixGL.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "settings/AdvancedSettings.h"
#include "settings/DisplaySettings.h"
#include "settings/MediaSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/GLUtils.h"
#include "utils/HDRUtils.h"
#include "utils/MathUtils.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoSourceSideData.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/HDR10SourceType.h"
#include "cores/VideoPlayer/DVDCodecs/Video/SDRSourceType.h"
#ifdef CB1_HAS_HDR10_AI
#include "cores/VideoPlayer/DVDCodecs/Video/HDR10AIBuffers.h"
#endif
#include "UpscalerSettings.h"
#include "ShaderUpscalerPresets.h"
#include "ShaderUpscalerRedraw.h"
#include "windowing/GraphicContext.h"
#include "NativeToneCurve.h"
#include "NativeStudioPeak.h"
#include "rendering/capture/CaptureService.h"
#include "windowing/gbm/SDROutputGamut.h"
#include "cores/VideoPlayer/CB1ToneCurveChoices.h"
#include "cores/VideoPlayer/CB1ToneCurveRuntime.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"

extern "C"
{
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>
}

#include <array>
#include <iterator>
#endif

#include <algorithm>
#include <mutex>

extern "C"
{
#include <libavutil/dovi_meta.h>
}

using namespace Shaders;
using namespace Shaders::GLES;

#ifdef HAVE_DVBRIDGE
struct CLinuxRendererGLES::ShaderUpscaler
{
  pl_log log{};
  std::atomic<unsigned> backendMessages{};
  pl_opengl gl{};
  pl_renderer renderer{};
  std::vector<const pl_hook*> hooks;
  int preset{-1};
  bool ready{};
  std::optional<KODI::VIDEO::UPSCALER::ExternalKey> externalKey;
  KODI::VIDEO::UPSCALER::ExternalPasses externalPasses;
  KODI::VIDEO::UPSCALER::ShaderUpscalerRedraw redraw;
  std::array<pl_tex, 2> adaptedInput{};
  bool reported{};

  ~ShaderUpscaler()
  {
    KODI::VIDEO::UPSCALER::DestroyHooks(hooks);
    if (renderer)
      pl_renderer_destroy(&renderer);
    if (gl)
    {
      for (auto& texture : adaptedInput)
        pl_tex_destroy(gl->gpu, &texture);
      pl_opengl_destroy(&gl);
    }
    if (log)
      pl_log_destroy(&log);
  }

  bool Load(int method, const std::optional<KODI::VIDEO::UPSCALER::ExternalRequest>& request)
  {
    preset = method;
    const bool compute = KODI::VIDEO::UPSCALER::UsesComputeHooks(method);
    if (request)
      externalKey = request->key;
    if (compute)
      log = KODI::VIDEO::UPSCALER::ExternalBackendLog(backendMessages);
    pl_opengl_params context{};
    context.get_proc_addr = reinterpret_cast<pl_voidfunc_t (*)(const char*)>(eglGetProcAddress);
    context.egl_display = eglGetCurrentDisplay();
    context.egl_context = eglGetCurrentContext();
    gl = compute ? pl_opengl_create_with_gles_compute(log, &context)
                 : pl_opengl_create(log, &context);
    if (!gl)
      return false;
    if (compute)
    {
      const auto gpu = gl->gpu;
      CLog::Log(LOGDEBUG, "External upscaler graphics: GLSL={} GLES={} compute={} threads={} "
                "max_texture={} max_ssbo={}", gpu->glsl.version, gpu->glsl.gles,
                gpu->glsl.compute, gpu->glsl.max_group_threads, gpu->limits.max_tex_2d_dim,
                gpu->limits.max_ssbo_size);
    }
    renderer = pl_renderer_create(log, gl->gpu);
    if (!renderer)
      return false;
    return request ? KODI::VIDEO::UPSCALER::LoadExternalHooks(gl->gpu, *request, hooks, externalPasses)
                   : KODI::VIDEO::UPSCALER::LoadHooks(gl->gpu, method, hooks, false,
                                                      &externalPasses);
  }
};
#endif

CLinuxRendererGLES::CLinuxRendererGLES()
{
  m_format = AV_PIX_FMT_NONE;

  m_fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();

  m_renderSystem = dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());

  std::tie(m_useDithering, m_ditherDepth) = CServiceBroker::GetWinSystem()->GetDitherSettings();
  if (m_useDithering)
  {
    if (m_renderSystem && !CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_norm16))
    {
      CLog::Log(LOGWARNING,
                "GLES: dithering requested but GL_EXT_texture_norm16 not supported, disabling");
      m_useDithering = false;
    }
    else
    {
#if defined(GL_R16_EXT)
      glGenTextures(1, &m_ditherTex);
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D, m_ditherTex);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_R16_EXT, dither_size, dither_size, 0, GL_RED,
                   GL_UNSIGNED_SHORT, dither_matrix);
      glActiveTexture(GL_TEXTURE0);
      if (m_ditherDepth == 0)
        CLog::Log(LOGDEBUG, "GLES: dithering auto");
      else
        CLog::Log(LOGDEBUG, "GLES: dithering enabled, depth={}", m_ditherDepth);
#else
      // GL_EXT_texture_norm16 not exposed by this GL header (e.g. iOS):
      // no 16-bit single-channel format available for the dither texture.
      CLog::Log(LOGWARNING, "GLES: GL_R16_EXT undefined at build time; dithering disabled");
      m_useDithering = false;
#endif
    }
  }

#if defined(GL_ES_VERSION_3_0)
  int32_t intermediatePrecision = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERPRECISION);
  if (intermediatePrecision == 16)
  {
    m_intermediateFormat = GL_RGBA16F;
    m_intermediateType = GL_FLOAT;
  }
  else if (intermediatePrecision == 10)
  {
    m_intermediateFormat = GL_RGB10_A2;
    m_intermediateType = GL_UNSIGNED_INT_2_10_10_10_REV;
  }
  CLog::Log(LOGDEBUG, "GLES: HQ scaler precision={}, intermediate format={:#x}",
            intermediatePrecision, static_cast<unsigned>(m_intermediateFormat));
#endif

#if defined (GL_UNPACK_ROW_LENGTH_EXT)
  if (CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_unpack_subimage))
  {
    m_pixelStoreKey = GL_UNPACK_ROW_LENGTH_EXT;
  }
#endif
}

CLinuxRendererGLES::~CLinuxRendererGLES()
{
  UnInit();

  ReleaseShaders();

  if (m_ditherTex)
    glDeleteTextures(1, &m_ditherTex);

  free(m_planeBuffer);
  m_planeBuffer = nullptr;
}

CBaseRenderer* CLinuxRendererGLES::Create(CVideoBuffer *buffer)
{
  return new CLinuxRendererGLES();
}

bool CLinuxRendererGLES::Register()
{
  VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CLinuxRendererGLES::Create);
  return true;
}

bool CLinuxRendererGLES::ValidateRenderTarget()
{
  if (!m_bValidated)
  {
    // function pointer for texture might change in
    // call to LoadShaders
    glFinish();

    for (int i = 0 ; i < MAX_RENDER_BUFFERS ; i++)
    {
      DeleteTexture(i);
    }

    // trigger update of video filters
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;

    // create the yuv textures
    UpdateVideoFilter();
    LoadShaders();

    if (m_renderMethod < 0)
    {
      return false;
    }

    for (int i = 0; i < m_NumYUVBuffers; i++)
    {
      CreateTexture(i);
    }

    m_bValidated = true;

    return true;
  }

  return false;
}

#ifdef CB1_HAS_HDR10_AI
namespace
{
DVBRIDGE::HDR10SourceMode SoftwareHDR10AIMode(StreamHdrType type)
{
  if (type == StreamHdrType::HDR_TYPE_HLG)
    return DVBRIDGE::hlgPlaybackMode.load();
  if (type == StreamHdrType::HDR_TYPE_HDR10PLUS)
    return DVBRIDGE::hdr10PlusPlaybackMode.load();
  return DVBRIDGE::hdr10PlaybackMode.load();
}

bool SoftwarePlanarRed8(const VideoPicture& picture)
{
  if (picture.videoBuffer->GetFormat() != AV_PIX_FMT_YUV420P || !(picture.IsLimitedHLG8() || DVBRIDGE::IsSDRExpansionSource(picture)))
    return false;
  unsigned int major, minor;
  CServiceBroker::GetRenderSystem()->GetRenderVersion(major, minor);
  return major >= 3;
}

unsigned SoftwareHDR10AIBufferCount(const VideoPicture& picture, float fps, unsigned orientation)
{
  const auto format = picture.videoBuffer->GetFormat();
  const bool planar = format == AV_PIX_FMT_YUV420P10LE || format == AV_PIX_FMT_YUV444P10LE ||
      SoftwarePlanarRed8(picture);
  const bool supported = planar && orientation == 0 && !picture.doviSourceInfo.profile &&
      picture.stereoMode.empty() && picture.iWidth <= 3840 && picture.iHeight <= 2160;
  const auto mode = SoftwareHDR10AIMode(picture.hdrType);
  const bool source = supported &&
      DVBRIDGE::IsHDR10AIInput(picture.hdrType, mode == DVBRIDGE::HDR10SourceMode::HDR10PlusDV) &&
      !KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::ToneCurvePreviewActive();
  return DVBRIDGE::HDR10AIBuffers::Count(source, mode, fps, picture.iFlags & DVP_FLAG_INTERLACED);
}
}
#endif

bool CLinuxRendererGLES::Configure(const VideoPicture& picture, float fps, unsigned int orientation)
{
  return Configure(picture, fps, orientation, RetainedOutput::None);
}

bool CLinuxRendererGLES::Configure(const VideoPicture& picture, float fps,
                                   unsigned int orientation, RetainedOutput retainedOutput)
{
  SnapshotProcessingTweaks();
  auto colorimetry = KODI::UTILS::GetColorimetry(picture);
  bool inferred = (picture.color_space == AVCOL_SPC_UNSPECIFIED);
  CLog::Log(LOGDEBUG,
            "LinuxRendererGLES::Configure: fps: {:0.3f}, {}x{}, colorimetry: {}{}, {}bit, {} range",
            fps, picture.iWidth, picture.iHeight, KODI::UTILS::ColorimetryToString(colorimetry),
            inferred ? " (inferred)" : "", picture.colorBits,
            picture.color_range == 1 ? "full" : "limited");
  m_format = picture.videoBuffer->GetFormat();
#ifdef CB1_HAS_HDR10_AI
  m_planarRed8 = SoftwarePlanarRed8(picture);
#endif

  // CPU-upload renderer: HWACCEL pix_fmts (e.g. AV_PIX_FMT_DRM_PRIME) have no host planes.
  if (GetShaderFormat() == SHADER_NONE)
  {
    CLog::Log(LOGDEBUG, "LinuxRendererGLES::Configure: refusing unsupported pix_fmt {}",
              m_format == AV_PIX_FMT_NONE ? "none" : av_get_pix_fmt_name(m_format));
    return false;
  }

  m_sourceWidth = picture.iWidth;
  m_sourceHeight = picture.iHeight;
  m_renderOrientation = orientation;
  m_fps = fps;

  m_iFlags =
      GetFlagsChromaPosition(picture.chroma_position) | GetFlagsStereoMode(picture.stereoMode);

  m_srcPrimaries = picture.color_primaries;
  m_srcColorBits = picture.colorBits;
  m_srcFullRange = picture.color_range == 1;
  m_toneMap = false;
#ifdef HAVE_DVBRIDGE
  m_p20IPT = DVBRIDGE::P20IPT(picture.doviSourceInfo.profile, picture.doviSourceInfo.compatibility);
#endif

  // Calculate the input frame aspect ratio.
  CalculateFrameAspectRatio(picture.iDisplayWidth, picture.iDisplayHeight);
  SetViewMode(m_videoSettings.m_ViewMode);
  ManageRenderArea();

  m_bConfigured = true;
  m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  m_scalingMethod = EffectiveScalingMethod();
#ifdef HAVE_DVBRIDGE
  m_pendingHdrFbo.reset();
  m_reportedUpscaler = -2;
#endif

  // Ensure that textures are recreated and rendering starts only after the 1st
  // frame is loaded after every call to Configure().
  m_bValidated = false;
#ifdef HAVE_DVBRIDGE
  if (m_p20IPT && !DVBRIDGE::WantsNativeOutput(&picture))
    return ConfigureP20Output(picture);
  m_p20Renderer.reset();
#endif

#ifdef CB1_HAS_HDR10_AI
  if (retainedOutput == RetainedOutput::HDR10)
  {
    auto& window = static_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext&>(
        *CServiceBroker::GetWinSystem());
    m_passthroughHDR = true;
    m_hdrFboActive = window.IsHdrComposite();
    m_reloadShaders = true;
    window.BeginHDR10Handoff();
    return true;
  }
  m_softwareAIBuffers = SoftwareHDR10AIBufferCount(picture, fps, orientation);
  m_aiLookahead = HDR10AIQueueEligible();
  m_aiOutputPending = HDR10AILookahead() &&
      SoftwareHDR10AIMode(picture.hdrType) != DVBRIDGE::HDR10SourceMode::Native;
  if (m_aiOutputPending)
  {
    // An already committed HDR10-to-DV output can outlive the renderer.
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    m_dvRequested = window && window->OwnsHDR10DVOutput();
    m_passthroughHDR = m_hdrFboActive = false;
    return true;
  }
#endif
#ifdef HAVE_DVBRIDGE
  if (retainedOutput == RetainedOutput::NativeDV)
  {
    // The renderer owns cleanup now. Source admission happens after import.
    m_dvRequested = m_hdrFboActive = true;
    m_passthroughHDR = false;
    CLog::Log(LOGDEBUG, "DVBridge: retained Master Reference HDMI output across renderer replacement");
    return true;
  }
#endif
  return ConfigureVideoOutput(picture);
}

#ifdef HAVE_DVBRIDGE
namespace
{
void P20Signal(VideoPicture& picture, bool hdr)
{
  picture.hdrType = hdr ? StreamHdrType::HDR_TYPE_HDR10 : StreamHdrType::HDR_TYPE_NONE;
  picture.colorBits = hdr ? 10 : 8;
  picture.color_primaries = hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
  picture.color_transfer = hdr ? AVCOL_TRC_SMPTE2084 : AVCOL_TRC_BT709;
  picture.color_space = hdr ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
  // Content-light metadata describes the encoded source, not a reconstruction.
  picture.hasLightMetadata = false;
}
} // namespace

bool CLinuxRendererGLES::ConfigureP20Output(const VideoPicture& picture)
{
  auto* window = CServiceBroker::GetWinSystem();
  m_bConfigured = m_dvRequested = m_passthroughHDR = m_hdrFboActive = false;
  if (!window->SupportsP20Compatibility() || m_renderOrientation ||
      (m_format != AV_PIX_FMT_YUV420P10LE && m_format != AV_PIX_FMT_YUV444P10LE) ||
      (picture.iFlags & DVP_FLAG_INTERLACED))
  {
    CLog::Log(LOGERROR, "Dolby Vision P20.0 requires progressive 10-bit GLES reconstruction");
    return false;
  }

  VideoPicture signal{};
  signal.SetParams(picture);
  if (window->IsHDRDisplay() && window->GetDisplayHDRCapabilities().SupportsHDR10() &&
      DVBRIDGE::FrameOutputSettings().output != DVBRIDGE::OutputMode::SDR)
  {
    P20Signal(signal, true);
    if (window->SetVideoOutput(&signal) && window->GetOutputBitDepth() >= 10 &&
        window->SetHDR(&signal))
    {
      window->SetColorimetry(&signal);
      m_passthroughHDR = true;
      m_hdrFboActive = window->SetGuiCompositing(AVCOL_TRC_SMPTE2084);
    }
  }

  if (!m_passthroughHDR)
  {
    P20Signal(signal, false);
    if (!window->SetVideoOutput(&signal))
      return false;
    window->SetColorimetry(&signal);
    window->SetHDR(nullptr);
    window->SetGuiCompositing(0);
  }
  m_reloadShaders = true;
  m_bConfigured = true;
  return true;
}
#endif

bool CLinuxRendererGLES::ConfigureVideoOutput(const VideoPicture& picture)
{
#ifdef HAVE_DVBRIDGE
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (window && window->SelectedDVOutput(&picture).curve)
  {
    // The imported frame owns the target drawable and colorimetry transaction.
    // Renderer Configure must not restart while scanout is still retiring it.
    m_dvRequested = m_hdrFboActive = m_bConfigured = true;
    m_passthroughHDR = false;
    return true;
  }
#endif
#ifdef CB1_HAS_HDR10_AI
  if (m_aiOutputPending &&
      KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::DVBridgeRequested(&picture))
  {
    // Queue preparation already owns the final surface and its first DV frame.
    m_dvRequested = true;
    m_passthroughHDR = false;
    m_hdrFboActive = window && window->BeginDVBridge();
    m_bConfigured = m_hdrFboActive;
    return m_hdrFboActive;
  }
#endif
  if (!CServiceBroker::GetWinSystem()->SetVideoOutput(&picture))
  {
    CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: SetVideoOutput failed");
#ifdef HAVE_DVBRIDGE
    if ((picture.hdrType == StreamHdrType::HDR_TYPE_HDR10 &&
         picture.color_transfer == AVCOL_TRC_SMPTE2084) ||
        KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::DVBridgeRequested(&picture) ||
        (window && window->HasPendingDVBridgeRestore()))
    {
      m_bConfigured = false;
      return false;
    }
#endif
  }


#ifdef HAVE_DVBRIDGE
  m_dvRequested = KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::DVBridgeRequested(&picture);
  if (m_dvRequested)
  {
    const auto route = window ? window->SelectedDVOutput(&picture).route : DVBRIDGE::OutputRoute::Vanilla;
    const bool refusedPreview = window && route == DVBRIDGE::OutputRoute::Vanilla &&
        window->ToneCurvePreviewActive();
    if (route != DVBRIDGE::OutputRoute::NativeDV && route != DVBRIDGE::OutputRoute::SDR && !refusedPreview)
      CServiceBroker::GetWinSystem()->SetColorimetry(&picture);
    m_passthroughHDR = false;
    m_hdrFboActive = window &&
        (route != DVBRIDGE::OutputRoute::HDR10 || window->ConfigureHDR10Conversion(picture));
    if (!m_hdrFboActive)
    {
      m_bConfigured = false;
      CLog::Log(LOGERROR, "DVBridge: native output initialization rejected");
      return false;
    }
    m_bConfigured = true;
    return true;
  }
#endif

  CServiceBroker::GetWinSystem()->SetColorimetry(&picture, true);
  m_passthroughHDR = CServiceBroker::GetWinSystem()->SetHDR(&picture);
  CLog::Log(LOGDEBUG, "LinuxRendererGLES::Configure: HDR passthrough: {}",
            m_passthroughHDR ? "on" : "off");

  m_hdrFboActive =
      m_passthroughHDR && CServiceBroker::GetWinSystem()->SetGuiCompositing(picture.color_transfer);
  if (m_passthroughHDR && !m_hdrFboActive)
    CLog::Log(LOGWARNING, "LinuxRendererGLES::Configure: HDR passthrough active but GUI "
                          "compositing not supported by windowing system");

  // AI priming may have compiled the ordinary shader before HDR was selected.
  m_reloadShaders = true;
  m_bConfigured = true;
  return true;
}

#ifdef CB1_HAS_HDR10_AI
void CLinuxRendererGLES::PreserveHDR10AIOutputOnReconfigure(const VideoPicture& picture)
{
  // Growing the software analysis queue must keep native HLG until the DV frame is ready.
  m_preserveHLGOutput = picture.hdrType == StreamHdrType::HDR_TYPE_HLG &&
      m_passthroughHDR && !m_dvRequested && picture.videoBuffer->GetFormat() == m_format &&
      SoftwareHDR10AIBufferCount(picture, m_fps, m_renderOrientation) > m_softwareAIBuffers;
}
#endif

bool CLinuxRendererGLES::ConfigChanged(const VideoPicture &picture)
{
  if (picture.videoBuffer->GetFormat() != m_format)
  {
    return true;
  }
#ifdef HAVE_DVBRIDGE
  if (m_p20IPT != DVBRIDGE::P20IPT(picture.doviSourceInfo.profile,
                                   picture.doviSourceInfo.compatibility))
    return true;
#endif

#ifdef CB1_HAS_HDR10_AI
  // Kodi can rebuild the queue when Quick Switch first enables analysis.
  return SoftwarePlanarRed8(picture) != m_planarRed8 ||
      SoftwareHDR10AIBufferCount(picture, m_fps, m_renderOrientation) > m_softwareAIBuffers;
#else
  return false;
#endif
}

int CLinuxRendererGLES::NextYUVTexture()
{
  return (m_iYUVRenderBuffer + 1) % m_NumYUVBuffers;
}

void CLinuxRendererGLES::AddVideoPicture(const VideoPicture &picture, int index)
{
  CPictureBuffer &buf = m_buffers[index];
  if (buf.videoBuffer)
  {
    CLog::LogF(LOGERROR, "unreleased video buffer");
    buf.videoBuffer->Release();
  }
  buf.videoBuffer = picture.videoBuffer;
  buf.videoBuffer->Acquire();
  buf.loaded = false;
  buf.doviMetadata = picture.doviMetadata;
#ifdef HAVE_DVBRIDGE
  buf.shaderPicture = ++m_shaderPicture;
  buf.informationGeneration = picture.sourceSideData ? picture.sourceSideData->Generation() : 0;
  buf.sourceSerial = picture.sourceSideData ? picture.sourceSideData->Serial() : 0;
  buf.captureEligible = picture.sourceSideData && !picture.doviSourceInfo.profile &&
      !picture.sourceSideData->HasDolbyVision() && !picture.sourceSideData->HDR10Plus() &&
      (picture.hdrType == StreamHdrType::HDR_TYPE_NONE || picture.hdrType == StreamHdrType::HDR_TYPE_HDR10);
  buf.curveSource = picture.sourceSideData ? picture.sourceSideData->PrimaryType(picture.hdrType) : picture.hdrType;
  buf.hdr10PlusCurveSource=buf.curveSource==StreamHdrType::HDR_TYPE_HDR10PLUS ? picture.sourceSideData : nullptr;
  buf.hdr10PlusCurvePts=picture.pts;
  const bool dolby = buf.curveSource == StreamHdrType::HDR_TYPE_DOLBYVISION;
  buf.staticPQBase = (dolby || buf.curveSource == StreamHdrType::HDR_TYPE_HDR10PLUS) &&
      !picture.colorPrimariesGuessed && picture.colorBits >= 10 && picture.sourceSideData &&
      picture.doviSourceInfo.informationGeneration == buf.informationGeneration &&
      picture.sourceSideData->StaticPQBase(dolby);
  buf.doviEnhancement = picture.doviEnhancement;
  buf.doviEnhancementBinding = picture.doviEnhancementBinding;
  if (picture.doviSourceBinding.Valid() || picture.doviMetadata.Data())
  {
    if (DVBRIDGE::IsSDRExpansionSource(picture) && buf.recycledSDRPicture)
      buf.doviSourcePicture = std::move(buf.recycledSDRPicture);
    else
    {
      buf.recycledSDRPicture.reset();
      buf.doviSourcePicture = std::make_shared<VideoPicture>();
    }
    buf.doviSourcePicture->CopyRef(picture);
  }
  else buf.doviSourcePicture.reset();
#endif
  buf.doviPts = picture.doviSourcePts == AV_NOPTS_VALUE ? DVD_NOPTS_VALUE :
                  static_cast<double>(picture.doviSourcePts);
  buf.m_srcPrimaries = picture.color_primaries;
  buf.m_srcColSpace = picture.color_space;
  buf.m_srcColTransfer = picture.color_transfer;
  buf.m_srcFullRange = picture.color_range == 1;
  buf.m_srcBits = picture.colorBits;

  buf.hasDisplayMetadata = picture.hasDisplayMetadata;
  buf.displayMetadata = picture.displayMetadata;
  buf.lightMetadata = picture.lightMetadata;
  buf.hasHDR10LightMetadata = picture.hasLightMetadata;
  buf.hdrType = picture.hdrType;
  if (picture.hasLightMetadata && picture.lightMetadata.MaxCLL)
  {
    buf.hasLightMetadata = picture.hasLightMetadata;
  }
}

void CLinuxRendererGLES::ReleaseBuffer(int idx)
{
  CPictureBuffer &buf = m_buffers[idx];
  buf.doviMetadata.Reset();
#ifdef HAVE_DVBRIDGE
  buf.doviEnhancement.reset();
  buf.doviEnhancementBinding = {};
  // Reuse the allocation only after all renderer/GPU leases retired.
  if (buf.doviSourcePicture.use_count() == 1 &&
      DVBRIDGE::IsSDRExpansionSource(*buf.doviSourcePicture))
  {
    buf.doviSourcePicture->Reset();
    buf.recycledSDRPicture = std::move(buf.doviSourcePicture);
  }
  else
    buf.doviSourcePicture.reset();
#endif
  buf.doviPts = DVD_NOPTS_VALUE;
  if (buf.videoBuffer)
  {
    buf.videoBuffer->Release();
    buf.videoBuffer = nullptr;
  }
}

void CLinuxRendererGLES::CalculateTextureSourceRects(int source, int num_planes)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  // calculate the source rectangle
  for(int field = 0; field < 3; field++)
  {
    for(int plane = 0; plane < num_planes; plane++)
    {
      CYuvPlane& p = buf.fields[field][plane];

      p.rect = m_sourceRect;
      p.width  = im->width;
      p.height = im->height;

      if(field != FIELD_FULL)
      {
        // correct for field offsets and chroma offsets
        float offset_y = 0.5;
        if(plane != 0)
        {
          offset_y += 0.5f;
        }

        if(field == FIELD_BOT)
        {
          offset_y *= -1;
        }

        p.rect.y1 += offset_y;
        p.rect.y2 += offset_y;

        // half the height if this is a field
        p.height  *= 0.5f;
        p.rect.y1 *= 0.5f;
        p.rect.y2 *= 0.5f;
      }

      if(plane != 0)
      {
        p.width   /= 1 << im->cshift_x;
        p.height  /= 1 << im->cshift_y;

        p.rect.x1 /= 1 << im->cshift_x;
        p.rect.x2 /= 1 << im->cshift_x;
        p.rect.y1 /= 1 << im->cshift_y;
        p.rect.y2 /= 1 << im->cshift_y;
      }

      // protect against division by zero
      if (p.texheight == 0 || p.texwidth == 0 ||
          p.pixpertex_x == 0 || p.pixpertex_y == 0)
      {
        continue;
      }

      p.height  /= p.pixpertex_y;
      p.rect.y1 /= p.pixpertex_y;
      p.rect.y2 /= p.pixpertex_y;
      p.width   /= p.pixpertex_x;
      p.rect.x1 /= p.pixpertex_x;
      p.rect.x2 /= p.pixpertex_x;

      if (m_textureTarget == GL_TEXTURE_2D)
      {
        p.height  /= p.texheight;
        p.rect.y1 /= p.texheight;
        p.rect.y2 /= p.texheight;
        p.width   /= p.texwidth;
        p.rect.x1 /= p.texwidth;
        p.rect.x2 /= p.texwidth;
      }
    }
  }
}

void CLinuxRendererGLES::LoadPlane(CYuvPlane& plane, int type,
                                   unsigned width, unsigned height,
                                   int stride, int bpp, void* data)
{
  const GLvoid *pixelData = data;
  int bps = bpp * KODI::UTILS::GL::glFormatElementByteCount(type);

  glBindTexture(m_textureTarget, plane.id);

  bool pixelStoreChanged = false;
  if (stride != static_cast<int>(width * bps))
  {
    if (m_pixelStoreKey > 0)
    {
      pixelStoreChanged = true;
      glPixelStorei(m_pixelStoreKey, stride / bps);
    }
    else
    {
      size_t planeSize = width * height * bps;
      if (m_planeBufferSize < planeSize)
      {
        m_planeBuffer = static_cast<unsigned char*>(realloc(m_planeBuffer, planeSize));
        m_planeBufferSize = planeSize;
      }

      unsigned char *src(static_cast<unsigned char*>(data)),
                    *dst(m_planeBuffer);

      for (unsigned int y = 0; y < height; ++y, src += stride, dst += width * bps)
        memcpy(dst, src, width * bps);

      pixelData = m_planeBuffer;
    }
  }
  GLenum datatype = (bpp == 2) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
  glTexSubImage2D(m_textureTarget, 0, 0, 0, width, height, type, datatype, pixelData);

  if (m_pixelStoreKey > 0 && pixelStoreChanged)
    glPixelStorei(m_pixelStoreKey, 0);

  // check if we need to load any border pixels
  if (height < plane.texheight)
  {
    glTexSubImage2D(m_textureTarget, 0, 0, height, width, 1, type, datatype,
                    static_cast<const unsigned char*>(pixelData) + stride * (height - 1));
  }

  if (width  < plane.texwidth)
  {
    glTexSubImage2D(m_textureTarget, 0, width, 0, 1, height, type, datatype,
                    static_cast<const unsigned char*>(pixelData) + bps * (width - 1));
  }

  glBindTexture(m_textureTarget, 0);
}

bool CLinuxRendererGLES::Flush(bool saveBuffers)
{
  glFinish();
#ifdef HAVE_DVBRIDGE
  m_nativePeakLookaheadSlot = -1;
  m_nativeDynamicPeak.reset();
#endif

  // When asked to save buffers, leave the currently held textures/picture
  // references alone so the renderer can keep presenting the last frame.
  if (!saveBuffers)
  {
#ifdef HAVE_DVBRIDGE
    if (m_dvRequested)
      if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
              CServiceBroker::GetWinSystem()))
        window->DiscardDVBridgeFrame();
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      window->CancelDeferredOrdinaryVideo();
    m_pendingHdrFbo.reset();
#endif
    for (int i = 0; i < m_NumYUVBuffers; i++)
    {
      DeleteTexture(i);
    }

    m_iYUVRenderBuffer = 0;

    // Only invalidate the render target when we actually tore the buffers
    // down above.
    m_bValidated = false;
  }

  glFinish();
  m_fbo.fbo.Cleanup();

  return saveBuffers;
}

void CLinuxRendererGLES::Update()
{
  if (!m_bConfigured)
  {
    return;
  }

  ManageRenderArea();
  ValidateRenderTarget();
}

void CLinuxRendererGLES::UpdateActiveArea(int index)
{
  CRect area;
  // The decoder retains only bounded metadata. Without L5, the whole frame is active.
  const auto* metadata =
      reinterpret_cast<const AVDOVIMetadata*>(m_buffers[index].doviMetadata.Data());
#ifdef HAVE_DVBRIDGE
  if (metadata && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool("dvbridge.disablel5"))
    metadata = nullptr; // Also clear any active area left by the preceding picture.
#endif
  for (int i = 0; metadata && i < metadata->num_ext_blocks; ++i)
  {
    const AVDOVIDmData* block = av_dovi_get_ext(metadata, i);
    if (block->level != 5)
      continue;
    const unsigned left = block->l5.left_offset, right = block->l5.right_offset;
    const unsigned top = block->l5.top_offset, bottom = block->l5.bottom_offset;
    if (left + right < m_sourceWidth && top + bottom < m_sourceHeight)
      area.SetRect(left, top, m_sourceWidth - right, m_sourceHeight - bottom);
    break;
  }
  SetActiveArea(area);
}

void CLinuxRendererGLES::ClearBackBuffer()
{
  //set the entire backbuffer to black
  //if we do a two pass render, we have to draw a quad. else we might occlude OSD elements.
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
      RENDER_ORDER_ALL_BACK_TO_FRONT)
  {
    CServiceBroker::GetWinSystem()->GetGfxContext().Clear(0xff000000);
  }
  else
  {
    ClearBackBufferQuad();
  }
}

void CLinuxRendererGLES::ClearBackBufferQuad()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());
  struct Svertex
  {
    float x, y;
  };

  std::vector<Svertex> vertices{
      {windowRect.x1, windowRect.y2 * 2},
      {windowRect.x1, windowRect.y1},
      {windowRect.x2 * 2, windowRect.y1},
  };

  glDisable(GL_BLEND);

  m_renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);
  GLint posLoc = m_renderSystem->GUIShaderGetPos();
  GLint uniCol = m_renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);
  glUniform1f(depthLoc, -1);

  GLuint vertexVBO;
  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(Svertex) * vertices.size(), vertices.data(), GL_STATIC_DRAW);

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, sizeof(Svertex), 0);
  glEnableVertexAttribArray(posLoc);

  glDrawArrays(GL_TRIANGLES, 0, vertices.size());

  glDisableVertexAttribArray(posLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  m_renderSystem->DisableGUIShader();
}

void CLinuxRendererGLES::DrawBlackBars()
{
  CRect windowRect(0, 0, CServiceBroker::GetWinSystem()->GetGfxContext().GetWidth(),
                   CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());

  auto quads = windowRect.SubtractRect(m_destRect);

  struct Svertex
  {
    float x, y;
  };

  std::vector<Svertex> vertices(6 * quads.size());

  GLubyte count = 0;
  for (const auto& quad : quads)
  {
    vertices[count + 1].x = quad.x1;
    vertices[count + 1].y = quad.y1;

    vertices[count + 0].x = vertices[count + 5].x = quad.x1;
    vertices[count + 0].y = vertices[count + 5].y = quad.y2;

    vertices[count + 2].x = vertices[count + 3].x = quad.x2;
    vertices[count + 2].y = vertices[count + 3].y = quad.y1;

    vertices[count + 4].x = quad.x2;
    vertices[count + 4].y = quad.y2;

    count += 6;
  }

  glDisable(GL_BLEND);

  CRenderSystemGLES* renderSystem =
      dynamic_cast<CRenderSystemGLES*>(CServiceBroker::GetRenderSystem());
  if (!renderSystem)
    return;

  renderSystem->EnableGUIShader(ShaderMethodGLES::SM_DEFAULT);
  GLint posLoc = renderSystem->GUIShaderGetPos();
  GLint uniCol = renderSystem->GUIShaderGetUniCol();
  GLint depthLoc = m_renderSystem->GUIShaderGetDepth();

  glUniform4f(uniCol, 0.0f, 0.0f, 0.0f, 1.0f);
  glUniform1f(depthLoc, -1);

  GLuint vertexVBO;
  glGenBuffers(1, &vertexVBO);
  glBindBuffer(GL_ARRAY_BUFFER, vertexVBO);
  glBufferData(GL_ARRAY_BUFFER, sizeof(Svertex) * vertices.size(), vertices.data(), GL_STATIC_DRAW);

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, sizeof(Svertex), 0);
  glEnableVertexAttribArray(posLoc);

  glDrawArrays(GL_TRIANGLES, 0, vertices.size());

  glDisableVertexAttribArray(posLoc);
  glBindBuffer(GL_ARRAY_BUFFER, 0);
  glDeleteBuffers(1, &vertexVBO);

  renderSystem->DisableGUIShader();
}

void CLinuxRendererGLES::RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha)
{
  SnapshotProcessingTweaks();
#ifdef HAVE_DVBRIDGE
  if (const auto& picture = m_buffers[index].doviSourcePicture)
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
            CServiceBroker::GetWinSystem()))
      window->MarkDeferredOrdinaryVideoAttempted(*picture);
#endif
  m_frameRendered = false;
#ifdef CB1_HAS_HDR10_AI
  m_aiFrameRendered = false;
#endif
#ifdef HAVE_DVBRIDGE
  if (m_pendingHdrFbo)
  {
    if (m_hdrFboActive != *m_pendingHdrFbo)
      return;
    m_pendingHdrFbo.reset();
  }
#endif
  m_iYUVRenderBuffer = index;

  if (!m_bConfigured)
  {
    return;
  }

  if (const bool fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();
      fullRange != m_fullRange)
  {
    m_fullRange = fullRange;
    m_reloadShaders = true;
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  }

  // if its first pass, just init textures and return
  if (ValidateRenderTarget())
  {
    if (clear) //if clear is set, we're expected to overwrite all backbuffer pixels, even if we have nothing to render
      ClearBackBuffer();

    return;
  }

  if (!IsGuiLayer())
  {
    RenderUpdateVideo(clear, flags, alpha);
    return;
  }

  CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
  {
    return;
  }

  UpdateActiveArea(index);
  ManageRenderArea();

  if (clear)
  {
    if (alpha == 255)
      DrawBlackBars();
    else
    {
      ClearBackBuffer();
    }
  }

#ifdef HAVE_DVBRIDGE
  m_nativeCurveAlpha = alpha / 255.0f;
#endif
  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (m_pYUVProgShader)
    {
      m_pYUVProgShader->SetAlpha(alpha / 255.0f);
    }

    if (m_pYUVBobShader)
    {
      m_pYUVBobShader->SetAlpha(alpha / 255.0f);
    }
  }
  else
  {
    glDisable(GL_BLEND);
    if (m_pYUVProgShader)
    {
      m_pYUVProgShader->SetAlpha(1.0f);
    }

    if (m_pYUVBobShader)
    {
      m_pYUVBobShader->SetAlpha(1.0f);
    }
  }

  const bool rendered = Render(flags, index);
  m_frameRendered = rendered;
#ifdef CB1_HAS_HDR10_AI
  m_aiFrameRendered = rendered;
#endif
  if (!rendered && clear)
    ClearBackBuffer();

  VerifyGLState();
  glEnable(GL_BLEND);
}

void CLinuxRendererGLES::RenderUpdateVideo(bool clear, unsigned int flags, unsigned int alpha)
{
  m_frameRendered = false;
  if (!m_bConfigured)
    return;

  if (const bool fullRange = !CServiceBroker::GetWinSystem()->UseLimitedColor();
      fullRange != m_fullRange)
  {
    m_fullRange = fullRange;
    m_reloadShaders = true;
    m_scalingMethodGui = VS_SCALINGMETHOD_MAX;
  }

  if (IsGuiLayer())
    return;

  int index = m_iYUVRenderBuffer;
  CPictureBuffer& buf = m_buffers[index];

  if (!buf.fields[FIELD_FULL][0].id)
    return;

  UpdateActiveArea(index);
  ManageRenderArea();

  if (clear)
  {
    if (alpha == 255)
      DrawBlackBars();
    else
      ClearBackBuffer();
  }

#ifdef HAVE_DVBRIDGE
  m_nativeCurveAlpha = alpha / 255.0f;
#endif
  if (alpha < 255)
  {
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (m_pYUVProgShader)
      m_pYUVProgShader->SetAlpha(alpha / 255.0f);
    if (m_pYUVBobShader)
      m_pYUVBobShader->SetAlpha(alpha / 255.0f);
  }
  else
  {
    glDisable(GL_BLEND);
    if (m_pYUVProgShader)
      m_pYUVProgShader->SetAlpha(1.0f);
    if (m_pYUVBobShader)
      m_pYUVBobShader->SetAlpha(1.0f);
  }

  const bool rendered = Render(flags, index);
  m_frameRendered = rendered;
#ifdef CB1_HAS_HDR10_AI
  m_aiFrameRendered = rendered;
#endif
  if (!rendered && clear)
    ClearBackBuffer();

  VerifyGLState();
  glEnable(GL_BLEND);
}

ESCALINGMETHOD CLinuxRendererGLES::SelectScalingMethod() const
{
  return ResolveScalingMethod(EffectiveScalingMethod());
}

ESCALINGMETHOD CLinuxRendererGLES::ResolveScalingMethod(ESCALINGMETHOD method) const
{
  if (!Supports(method))
    method = VS_SCALINGMETHOD_LINEAR;

  if (method == VS_SCALINGMETHOD_AUTO)
  {
    bool scaleSD = m_sourceHeight < 720 && m_sourceWidth < 1280;
    bool scaleUp =
        (int)m_sourceHeight < m_viewRect.Height() && (int)m_sourceWidth < m_viewRect.Width();
    bool scaleFps =
        m_fps <
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoAutoScaleMaxFps +
            0.01f;

    if (Supports(VS_SCALINGMETHOD_LANCZOS3_FAST) && scaleSD && scaleUp && scaleFps)
      method = VS_SCALINGMETHOD_LANCZOS3_FAST;
    else
      method = VS_SCALINGMETHOD_LINEAR;
  }

  return method;
}

#ifdef HAVE_DVBRIDGE
ESCALINGMETHOD CLinuxRendererGLES::AutoUpscalingOverride() const
{
  using namespace KODI::VIDEO::UPSCALER;
  const auto rule = RuleMethod(m_sourceWidth, m_sourceHeight);
  if (Get(KODI_DEFAULT) == VS_SCALINGMETHOD_AUTO ||
      rule == VS_SCALINGMETHOD_AUTO ||
      (rule == KODI_DEFAULT && EffectiveScalingMethod() == VS_SCALINGMETHOD_AUTO))
    return ResolveScalingMethod(VS_SCALINGMETHOD_AUTO);
  return VS_SCALINGMETHOD_LINEAR;
}
#endif

void CLinuxRendererGLES::UpdateVideoFilter()
{
  CRect srcRect;
  CRect dstRect;
  CRect viewRect;
  GetVideoRect(srcRect, dstRect, viewRect);

  // TODO: ValidateRenderTarget runs before the display resolution is established
  // (the WHITELIST/resolution ADJUST happens ~500ms after the first RenderUpdate).
  // This causes UpdateVideoFilter to be called with a 0x0 viewport. The proper fix
  // is in CRenderManager to defer rendering until the resolution is ready.
  if (viewRect.Height() == 0 || viewRect.Width() == 0)
    return;

  // TODO: GL also checks nonLinStretchChanged and cmsChanged in the early exit
  // and the reload check below. Add when non-linear stretch and CMS are ported to GLES.
  auto requested = EffectiveScalingMethod();
#ifdef HAVE_DVBRIDGE
  if (!m_dvRequested && KODI::VIDEO::UPSCALER::Enlarges(
          srcRect.Width(), srcRect.Height(), dstRect.Width(), dstRect.Height()) &&
      !KODI::VIDEO::UPSCALER::UseKodiZoom(srcRect, dstRect))
  {
    using namespace KODI::VIDEO::UPSCALER;
    const auto rule = RuleMethod(m_sourceWidth, m_sourceHeight);
    const auto preferred = static_cast<ESCALINGMETHOD>(Select(rule.value_or(KODI_DEFAULT), requested));
    const auto override = static_cast<ESCALINGMETHOD>(
        KODI::VIDEO::UPSCALER::Get(requested));
    if (rule && !UsesShaderHooks(preferred) && (preferred == requested || Supports(preferred)))
      requested = preferred;
    else if (override == requested || Supports(override))
      requested = override;
  }
#endif
  if (m_scalingMethodGui == requested &&
      viewRect.Height() == m_lastViewRect.Height() && viewRect.Width() == m_lastViewRect.Width() &&
      srcRect.Height() == m_lastSourceRect.Height() && srcRect.Width() == m_lastSourceRect.Width())
  {
    return;
  }

  // Viewport-only change doesn't need shader reload -- only method changes do
  if (m_scalingMethodGui != requested)
    m_reloadShaders = true;

  const ESCALINGMETHOD previousMethod = m_scalingMethod;
  m_scalingMethodGui = requested;
  if (!Supports(requested))
  {
    if (m_warnedScalingMethod != requested)
    {
      CLog::Log(LOGWARNING,
                "CLinuxRendererGLES::UpdateVideoFilter - chosen scaling method {}, is not "
                "supported by renderer",
                requested);
      m_warnedScalingMethod = requested;
    }
    m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  }
  else
  {
    m_warnedScalingMethod = VS_SCALINGMETHOD_MAX;
    m_scalingMethod = ResolveScalingMethod(requested);
  }
  m_lastViewRect = viewRect;
  m_lastSourceRect = srcRect;

  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  m_fbo.fbo.Cleanup();

  VerifyGLState();

  if (m_scalingMethod != previousMethod)
    m_reloadShaders = true;

  switch (m_scalingMethod)
  {
  case VS_SCALINGMETHOD_NEAREST:
  case VS_SCALINGMETHOD_LINEAR:
  {
    // TODO: GL creates DefaultFilterShader here (or StretchFilterShader for
    // non-linear stretch). Add when non-linear stretch is ported to GLES.
    SetTextureFilter(m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR);
    m_renderQuality = RQ_SINGLEPASS;
    return;
  }
  case VS_SCALINGMETHOD_LANCZOS3_FAST:
  case VS_SCALINGMETHOD_SPLINE36_FAST:
  {
    // On GLES 3.1+, FAST scalers use a single-pass combined YUV+convolution shader
    // (YUV2RGBFilterShader with textureGather). On lower versions, fall through to
    // multi-pass FBO path. Matches GL 4.0+ single-pass / GL <4.0 multi-pass pattern.
    // On GLES, VAAPI maps to SHADER_NV12_RRG (GL maps it to SHADER_NV12).
    // Only patterns the filter shader implements may pass: >8-bit planar
    // (XBMC_YV12_HI) has no sampling block there and takes the multipass path.
    EShaderFormat fmt = GetShaderFormat();
    if (fmt == SHADER_NV12 || fmt == SHADER_NV12_RRG || fmt == SHADER_YV12)
    {
      uint32_t major, minor;
      m_renderSystem->GetRenderVersion(major, minor);
      if (major >= 3 && minor >= 1)
      {
        SetTextureFilter(GL_LINEAR);
        m_renderQuality = RQ_SINGLEPASS;
        return;
      }
    }

    [[fallthrough]];
  }

  case VS_SCALINGMETHOD_FSR1:
  case VS_SCALINGMETHOD_FSR1_RCAS:
  case VS_SCALINGMETHOD_LANCZOS2:
  case VS_SCALINGMETHOD_SPLINE36:
  case VS_SCALINGMETHOD_LANCZOS3:
  case VS_SCALINGMETHOD_CUBIC_B_SPLINE:
  case VS_SCALINGMETHOD_CUBIC_MITCHELL:
  case VS_SCALINGMETHOD_CUBIC_CATMULL:
  case VS_SCALINGMETHOD_CUBIC_0_075:
  case VS_SCALINGMETHOD_CUBIC_0_1:
  {
    if (m_renderMethod & RENDER_GLSL)
    {
      if (!m_fbo.fbo.Initialize())
      {
        CLog::Log(LOGERROR, "GLES: Error initializing FBO");
        break;
      }

      // m_intermediateFormat and m_intermediateType are set in the constructor from
      // hqscalerprecision setting. Try requested format first, fall back to GL_RGBA
      // if unsupported (e.g. GLES 2.0 context where GL_RGB10_A2 / GL_RGBA16F are
      // not available).
      if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                            m_intermediateFormat, m_intermediateType, GL_NEAREST))
      {
        if (m_intermediateFormat != GL_RGBA)
        {
          m_intermediateFormat = GL_RGBA;
          m_intermediateType = GL_UNSIGNED_BYTE;
          if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                                GL_RGBA))
          {
            CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
            break;
          }
        }
        else
        {
          CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
          break;
        }
      }
    }

    // TODO: GL also passes m_nonLinStretch, m_intermediateGammaCorrection.
    // Add when non-linear stretch and gamma correction are ported to GLES.
    if (m_scalingMethod == VS_SCALINGMETHOD_FSR1 || m_scalingMethod == VS_SCALINGMETHOD_FSR1_RCAS)
      m_pVideoFilterShader = new FSR1FilterShader();
    else
      m_pVideoFilterShader = new ConvolutionFilterShader(m_scalingMethod, m_useDithering);
    if (!m_pVideoFilterShader->CompileAndLink())
    {
      CLog::Log(LOGERROR, "GLES: Error compiling and linking video filter shader");
      break;
    }

    if (m_scalingMethod != VS_SCALINGMETHOD_FSR1 &&
        m_scalingMethod != VS_SCALINGMETHOD_FSR1_RCAS && m_useDithering && m_ditherTex)
    {
      bool ditherActive = true;
      unsigned int effectiveDitherDepth = m_ditherDepth;
      if (m_ditherDepth == 0)
      {
        GLint redBits = 0;
        glGetIntegerv(GL_RED_BITS, &redBits);
        // Use framebuffer depth on HDR displays; assume 8-bit on SDR displays
        // since the CRTC or display will truncate to 8-bit regardless of BO depth.
        if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
          effectiveDitherDepth = (redBits > 0) ? redBits : 8;
        else
          effectiveDitherDepth = 8;

        float scaleFactor = ScalingAboveThreshold();
        bool downscaling = scaleFactor > 0.0f && scaleFactor < 1.0f;
        ditherActive = (m_srcFullRange != m_fullRange) || m_srcColorBits > effectiveDitherDepth ||
                       m_toneMap || downscaling;
      }
      static_cast<ConvolutionFilterShader*>(m_pVideoFilterShader)
          ->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth, dither_size);
    }

    CLog::Log(LOGINFO, "GLES: FBO intermediate format {:#x}",
              static_cast<unsigned>(m_intermediateFormat));
    CLog::Log(LOGINFO, "GLES: Selecting multi pass rendering");
    SetTextureFilter(GL_LINEAR);
    m_renderQuality = RQ_MULTIPASS;
      return;
  }
  case VS_SCALINGMETHOD_FSRCNNX:
  case VS_SCALINGMETHOD_ANIME4K:
  case VS_SCALINGMETHOD_ANIME4K_HQ:
  case VS_SCALINGMETHOD_ARTCNN:
  case VS_SCALINGMETHOD_BICUBIC_SOFTWARE:
  case VS_SCALINGMETHOD_LANCZOS_SOFTWARE:
  case VS_SCALINGMETHOD_SINC_SOFTWARE:
  case VS_SCALINGMETHOD_SINC8:
  {
    CLog::Log(LOGERROR, "GLES: TODO: This scaler has not yet been implemented");
    break;
  }
  default:
    break;
  }

  CLog::Log(LOGERROR, "GLES: Falling back to bilinear due to failure to init scaler");
  m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
  if (m_pVideoFilterShader)
  {
    delete m_pVideoFilterShader;
    m_pVideoFilterShader = nullptr;
  }

  m_fbo.fbo.Cleanup();

  m_pVideoFilterShader = new DefaultFilterShader();
  if (!m_pVideoFilterShader->CompileAndLink())
  {
    CLog::Log(LOGERROR, "CLinuxRendererGLES::UpdateVideoFilter: Error compiling and linking "
                        "default video filter shader");
  }

  SetTextureFilter(GL_LINEAR);
  m_renderQuality = RQ_SINGLEPASS;
}

bool CLinuxRendererGLES::UsesSinglePassConvolution() const
{
  return m_renderQuality == RQ_SINGLEPASS &&
      (m_scalingMethod == VS_SCALINGMETHOD_LANCZOS3_FAST ||
       m_scalingMethod == VS_SCALINGMETHOD_SPLINE36_FAST);
}

void CLinuxRendererGLES::LoadShaders(int field)
{
  m_reloadShaders = false;

  if (!LoadShadersHook())
  {
    int requestedMethod = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_RENDERMETHOD);
    CLog::Log(LOGDEBUG, "GLES: Requested render method: {}", requestedMethod);

    ReleaseShaders();

    switch(requestedMethod)
    {
      case RENDER_METHOD_AUTO:
      case RENDER_METHOD_GLSL:
      {
        // Try GLSL shaders if supported and user requested auto or GLSL.
        if (glCreateProgram())
        {
          // Auto dithering (depth=0): decide per-video whether dithering is beneficial.
          // Shaders are always compiled with XBMC_DITHER when the setting is on.
          // The m_ditherEnabled uniform controls whether the shader applies dithering.
          bool ditherActive = true;
          unsigned int effectiveDitherDepth = m_ditherDepth;

          if (m_ditherDepth == 0 && m_ditherTex)
          {
            GLint redBits = 0;
            glGetIntegerv(GL_RED_BITS, &redBits);
            if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
              effectiveDitherDepth = (redBits > 0) ? redBits : 8;
            else
              effectiveDitherDepth = 8;

            float scaleFactor = ScalingAboveThreshold();
            bool downscaling = scaleFactor > 0.0f && scaleFactor < 1.0f;
            ditherActive = (m_srcFullRange != m_fullRange) ||
                           m_srcColorBits > effectiveDitherDepth || m_toneMap || downscaling;

            CLog::Log(LOGDEBUG,
                      "GLES: auto dither {} (depth={}, source={}bit, "
                      "rangeMismatch={}, toneMap={}, downscaling={})",
                      ditherActive ? "on" : "off", effectiveDitherDepth, m_srcColorBits,
                      m_srcFullRange != m_fullRange, m_toneMap, downscaling);
          }

          EShaderFormat shaderFormat = GetShaderFormat();
          const auto dstPrimaries =
              m_passthroughHDR ? m_srcPrimaries :
              m_shaderSDRBT2020 ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
          m_toneMapMethod = m_videoSettings.m_ToneMapMethod;

          // Try single-pass filter shader for FAST scalers on GLES 3.1+
          if (UsesSinglePassConvolution())
          {
            m_pYUVProgShader = new YUV2RGBFilterShader(
                shaderFormat, dstPrimaries,
                m_srcPrimaries, m_toneMap, m_toneMapMethod, m_scalingMethod, m_useDithering);
            // TODO: GL gates this on !m_cmsOn. Add when CMS is ported to GLES.
            m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);

            CLog::Log(LOGINFO, "GLES: Selecting YUV 2 RGB shader with filter");

            if (m_pYUVProgShader->CompileAndLink())
            {
              if (m_useDithering && m_ditherTex)
                m_pYUVProgShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                    dither_size);
              m_renderMethod = RENDER_GLSL;
              UpdateVideoFilter();
              break;
            }
            else
            {
              CLog::Log(LOGERROR, "GLES: Error enabling YUV2RGB GLSL shader");
              m_scalingMethod = VS_SCALINGMETHOD_LINEAR;
              delete m_pYUVProgShader;
              m_pYUVProgShader = nullptr;
            }
          }

          // Fall back to regular progressive shader
          m_pYUVProgShader = new YUV2RGBProgressiveShader(
              shaderFormat, dstPrimaries,
              m_srcPrimaries, m_toneMap, m_toneMapMethod, m_useDithering);
          m_pYUVProgShader->SetConvertFullColorRange(m_fullRange);

          CLog::Log(LOGINFO, "GLES: Selecting YUV 2 RGB shader");

          m_pYUVBobShader = new YUV2RGBBobShader(
              shaderFormat, dstPrimaries,
              m_srcPrimaries, m_toneMap, m_toneMapMethod, m_useDithering);
          m_pYUVBobShader->SetConvertFullColorRange(m_fullRange);

          if ((m_pYUVProgShader && m_pYUVProgShader->CompileAndLink())
              && (m_pYUVBobShader && m_pYUVBobShader->CompileAndLink()))
          {
            if (m_useDithering && m_ditherTex)
            {
              m_pYUVProgShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                  dither_size);
              m_pYUVBobShader->SetDitherUniforms(ditherActive, m_ditherTex, effectiveDitherDepth,
                                                 dither_size);
            }
            m_renderMethod = RENDER_GLSL;
            UpdateVideoFilter();
            break;
          }
          else
          {
            ReleaseShaders();
            CLog::Log(LOGERROR, "GLES: Error enabling YUV2RGB GLSL shader");
            m_renderMethod = -1;
            break;
          }
        }

        break;
      }
      default:
      {
        m_renderMethod = -1 ;
        CLog::Log(LOGERROR, "GLES: render method not supported");
      }
    }
  }
}

void CLinuxRendererGLES::ReleaseShaders()
{
#ifdef HAVE_DVBRIDGE
  m_nativeCurveShader.reset();
  m_nativeCurveCompiledDomain = 0;
  m_nativeCurveProgram = 0;
#endif
  if (m_pYUVProgShader)
  {
    delete m_pYUVProgShader;
    m_pYUVProgShader = nullptr;
  }

  if (m_pYUVBobShader)
  {
    delete m_pYUVBobShader;
    m_pYUVBobShader = nullptr;
  }
}

void CLinuxRendererGLES::UnInit()
{
  CLog::Log(LOGDEBUG, "LinuxRendererGLES: Cleaning up GLES resources");
  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  glFinish();

  bool outputStopped = false;
#ifdef HAVE_DVBRIDGE
  m_pendingHdrFbo.reset();
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    outputStopped = window->CancelDeferredOrdinaryVideo();
  m_p20Renderer.reset();
  m_nativeCurveDomain = 0;
  m_nativeToneCurve.reset();
  m_nativeDynamicPeak.reset();
  m_nativeDtmGpuTrace.reset();
  m_acceptedNativeToneCurve.reset();
  m_nativeCurveKey = m_acceptedNativeCurveKey = {};
  m_linkedNativeCurveKey = {};
  m_scaledCurveKey = {};
  m_scaledCurveRevision = m_scaledRedrawRevision = 0;
  m_shaderUpscaler = {};
  m_ruleShaderUpscaler = {};
  m_rcasShader.reset();
  m_rcasInput.Cleanup();
  if (m_dvRequested)
  {
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (window)
    {
      outputStopped = true;
      if (!window->StopDVBridgePlayback())
        CLog::Log(LOGDEBUG, "DVBridge: output cleanup deferred until scanout retires");
    }
    m_dvRequested = false;
  }
#endif

  // YUV textures
  for (int i = 0; i < MAX_RENDER_BUFFERS; ++i)
  {
    DeleteTexture(i);
  }

  if (m_bConfigured)
  {
    m_hdrFboActive = false;
#ifdef CB1_HAS_HDR10_AI
    outputStopped |= m_preserveHLGOutput;
#endif
    if (!outputStopped)
    {
      CServiceBroker::GetWinSystem()->SetGuiCompositing(false);
      CServiceBroker::GetWinSystem()->SetHDR(nullptr);
      CServiceBroker::GetWinSystem()->SetColorimetry(nullptr);
      CServiceBroker::GetWinSystem()->SetVideoOutput(nullptr);
    }
    m_passthroughHDR = false;
  }

  // cleanup framebuffer object if it was in use
  m_fbo.fbo.Cleanup();
  m_bValidated = false;
  m_bConfigured = false;
}

bool CLinuxRendererGLES::CreateTexture(int index)
{
  if (m_format == AV_PIX_FMT_NV12)
    return CreateNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    return CreatePackedYUVTexture(index);
  else
    return CreatePlanarYUVTexture(index);
}

void CLinuxRendererGLES::DeleteTexture(int index)
{
  ReleaseBuffer(index);

  if (m_format == AV_PIX_FMT_NV12)
    DeleteNV12Texture(index);
  else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    DeletePackedYUVTexture(index);
  else
    DeletePlanarYUVTexture(index);
}

bool CLinuxRendererGLES::UploadTexture(int index)
{
  if (!m_buffers[index].videoBuffer)
  {
    return false;
  }

  bool ret{true};

  if (!m_buffers[index].loaded)
  {
    YuvImage& dst = m_buffers[index].image;
    m_buffers[index].videoBuffer->GetPlanes(dst.plane);
    m_buffers[index].videoBuffer->GetStrides(dst.stride);

    if (m_format == AV_PIX_FMT_NV12)
    {
      ret = UploadNV12Texture(index);
    }
    else if (m_format == AV_PIX_FMT_YUYV422 || m_format == AV_PIX_FMT_UYVY422)
    {
      ret = UploadPackedYUVTexture(index);
    }
    else
    {
      // default to planar YUV texture handlers
      ret = UploadPlanarYUVTexture(index);
    }

    if (ret)
    {
      m_buffers[index].loaded = true;
    }
  }

  // recalculate on every render, not just on upload: ManageRenderArea() moves
  // m_sourceRect between the two eyes of a stereoscopic source
  if (ret)
  {
    CalculateTextureSourceRects(index, 3);
  }
#ifdef HAVE_DVBRIDGE
  if (auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
  {
    CDVBridgeGLES::Layer layer{};
    const bool usable=ret && BuildDVBridgeLayer(index,layer);
    const auto& buffer=m_buffers[index];
    const auto binding=buffer.doviSourcePicture && buffer.doviSourcePicture->doviSourceBinding.Valid() ?
        buffer.doviSourcePicture->doviSourceBinding : buffer.doviMetadata.Binding();
    window->ObserveDVImport(binding,DVBridgeGeometry(),usable);
  }
#endif
  return ret;
}

#ifdef HAVE_DVBRIDGE
bool CLinuxRendererGLES::BuildDVBridgeLayer(int index, CDVBridgeGLES::Layer& layer)
{
  auto& buffer=m_buffers[index];
  if (!buffer.doviSourcePicture || m_textureTarget!=GL_TEXTURE_2D || m_renderOrientation!=0)
    return false;
  const auto& source=*buffer.doviSourcePicture;
  if (DVBRIDGE::P20CompatibilityOnly(source))
    return false;
  const bool hdr10 = !source.doviSourceInfo.profile && source.doviSourceBinding.Valid() &&
      DVBRIDGE::IsHDR10Family(source.hdrType);
  const bool sdr = source.doviSourceBinding.Valid() && !source.doviSourceInfo.profile &&
      source.hdrType == StreamHdrType::HDR_TYPE_NONE &&
      CB1::ToneCurves::ResolveSDRSourceColor(source.color_space, source.color_primaries,
                                            source.color_transfer, m_sourceHeight <= 576).has_value();
  const bool plain = hdr10 || sdr;
  if (!plain && (!buffer.doviMetadata.Data() || buffer.doviPts==DVD_NOPTS_VALUE ||
      !std::isfinite(buffer.doviPts))) return false;
  if (m_sourceWidth<=0 || m_sourceWidth>3840 || m_sourceHeight<=0 || m_sourceHeight>2160)
    return false;
  switch (m_format)
  {
    case AV_PIX_FMT_YUV420P:
      if (sdr)
      {
        if (!buffer.cb1PlanarRed
#ifdef CB1_HAS_HDR10_AI
            && !m_planarRed8
#endif
            ) return false;
      }
#ifdef CB1_HAS_HDR10_AI
      else if (!hdr10 || !m_planarRed8 || !source.IsLimitedHLG8()) return false;
#else
      else return false;
#endif
      layer.layout=DVBRIDGE_YUV420P8;
      break;
    case AV_PIX_FMT_YUV420P10LE: layer.layout=DVBRIDGE_YUV420P10; break;
    case AV_PIX_FMT_YUV444P10LE: layer.layout=DVBRIDGE_YUV444P10; break;
    default: return false;
  }
  layer.width=m_sourceWidth; layer.height=m_sourceHeight;
  layer.scalingMethod=SelectScalingMethod();
  layer.autoScalingMethod=AutoUpscalingOverride();
  layer.pts=plain ? source.pts / DVD_TIME_BASE : buffer.doviPts;
  layer.binding=plain ? source.doviSourceBinding : buffer.doviMetadata.Binding();
  if (!std::isfinite(layer.pts) || (plain && (source.pts==DVD_NOPTS_VALUE ||
      source.doviSourcePts==AV_NOPTS_VALUE))) return false;
  if (plain)
  {
    layer.fullRange=source.color_range!=0;
    if (source.hasDisplayMetadata && source.displayMetadata.has_luminance)
    {
      layer.hdr.max_luma=av_q2d(source.displayMetadata.max_luminance);
      layer.hdr.min_luma=av_q2d(source.displayMetadata.min_luminance);
    }
    if (source.hasLightMetadata)
    { layer.hdr.max_cll=source.lightMetadata.MaxCLL; layer.hdr.max_fall=source.lightMetadata.MaxFALL; }
  }
  layer.lease=buffer.doviSourcePicture;
  layer.sourceInfo=buffer.doviSourcePicture->doviSourceInfo;
  layer.sourceSideData=buffer.doviSourcePicture->sourceSideData;
  layer.testImage = ReferenceTestImage(index);
  layer.sourceSerial=layer.sourceSideData ? layer.sourceSideData->Serial() : 0;
  const bool highDepth = layer.layout==DVBRIDGE_YUV420P10 || layer.layout==DVBRIDGE_YUV444P10;
  layer.generatedCurveSource = hdr10 && source.color_primaries==AVCOL_PRI_BT2020 &&
      source.color_space==AVCOL_SPC_BT2020_NCL && !source.color_range &&
      ((highDepth && (source.hdrType==StreamHdrType::HDR_TYPE_HDR10 ||
                      source.hdrType==StreamHdrType::HDR_TYPE_HDR10PLUS) &&
        source.color_transfer==AVCOL_TRC_SMPTE2084) ||
       ((highDepth || layer.layout==DVBRIDGE_YUV420P8) &&
        source.hdrType==StreamHdrType::HDR_TYPE_HLG && source.color_transfer==AVCOL_TRC_ARIB_STD_B67));
  layer.hdr10PlusSource = source.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS;
  layer.sdrInput = sdr;
  layer.sdrMatrix = source.color_space;
  layer.sdrPrimaries = source.color_primaries;
  layer.sdrTransfer = source.color_transfer;
  layer.hlg = source.hdrType == StreamHdrType::HDR_TYPE_HLG;
  layer.chromaLocation=buffer.doviSourcePicture->chroma_position;
  for (int p=0;p<3;++p)
  {
    const auto& plane=buffer.fields[FIELD_FULL][p];
    const bool subsampled = p && m_format != AV_PIX_FMT_YUV444P10LE;
    const unsigned width=subsampled ? (m_sourceWidth+1)/2 : m_sourceWidth;
    const unsigned height=subsampled ? (m_sourceHeight+1)/2 : m_sourceHeight;
    if (!plane.id || plane.texwidth!=width || plane.texheight!=height) return false;
    layer.planes[p]={plane.id,static_cast<int>(plane.texwidth),static_cast<int>(plane.texheight)};
  }
  return layer.binding.Valid();
}

#ifdef CB1_HAS_HDR10_AI
bool CLinuxRendererGLES::PrepareHDR10AIQueue(const std::deque<int>& queue, bool end, bool paused,
    uint64_t presentationDeadline)
{
  auto preparation = CaptureHDR10AIQueue(queue,end,paused,presentationDeadline);
  if (!preparation.execute) return preparation.ready;
  const auto outcome = preparation.execute();
  return preparation.publish(outcome) && outcome.ready;
}

HDR10AIQueuePreparation CLinuxRendererGLES::CaptureHDR10AIQueue(
    const std::deque<int>& queue, bool end, bool paused, uint64_t presentationDeadline)
{
  if (queue.empty() || !HDR10AIQueueEligible()) return {};
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window) { m_aiLookahead=false; return {}; }
  std::vector<CDVBridgeGLES::Layer> layers;
  // Copy ownership, not a reference to a slot that the decoder may replace.
  const auto head = m_buffers[queue.front()].doviSourcePicture;
  if (!head) return {};
  const auto horizon = head->pts / DVD_TIME_BASE + 1.0;
  const auto preferences = DVBRIDGE::FrameOutputSettings(head->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS, head->hdrType == StreamHdrType::HDR_TYPE_HLG);
  const auto guidedCircuit = head->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS
                                 ? CB1::ToneCurves::GeneratedDVCircuit(true, false, preferences.hdr10Source)
                                 : std::nullopt;
  const bool metadataOnly = window->HDR10AIMetadataOnly() &&
      !(guidedCircuit && CB1::ToneCurves::HasCurveChoice(*guidedCircuit, preferences));
  for (const auto idx : queue)
  {
    if (!HDR10AITextureReady(idx) && !UploadTexture(idx)) break;
    CDVBridgeGLES::Layer layer{};
    if (!BuildDVBridgeLayer(idx,layer)) break;
    layers.push_back(std::move(layer));
    if (metadataOnly) break;
    if (layers.back().pts >= horizon - 1e-9) break;
  }
  // Future imports must not replace the current picture's admission identity.
  if (!UploadTexture(queue.front())) return {false, {}, {}};
  const auto index = queue.front();
  const auto binding = head->doviSourceBinding;
  const bool buffered = !layers.empty() &&
      std::all_of(layers.begin(), layers.end(), [&](const auto& layer) {
        return layer.lease && layer.binding.Valid() && std::isfinite(layer.pts) &&
            layer.binding.stream == binding.stream && layer.binding.revision == binding.revision;
      }) && ((end && layers.size() == queue.size()) ||
             layers.back().pts >= layers.front().pts + 1.0 - 1e-9);
  end = end && buffered && layers.size() == queue.size();
  if (preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::Native ||
      preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::SDR)
  {
    // Preserve the original locked/native stop and readiness path.
    const bool ready = window->PrepareHDR10AIQueue(*head,layers,end,paused,presentationDeadline);
    m_aiLookahead = window->HDR10AILookaheadActive();
    m_aiOutputPending |= m_aiLookahead != m_dvRequested;
    if (ready && m_aiOutputPending)
    {
      if (!ConfigureVideoOutput(*head)) return {false, {}, {}};
      m_aiOutputPending = false;
    }
    return {ready, {}, {}};
  }
  return {false,
      [window,head,layers=std::move(layers),end,paused,presentationDeadline]() {
        const bool ready = window->PrepareHDR10AIQueue(*head,layers,end,paused,presentationDeadline);
        return HDR10AIQueuePreparation::Outcome{ready,window->HDR10AILookaheadActive()};
      },
      [this,index,binding,preferences](const HDR10AIQueuePreparation::Outcome& outcome) {
        const auto& current = m_buffers[index].doviSourcePicture;
        const auto settings = DVBRIDGE::FrameOutputSettings(current && current->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS, current && current->hdrType == StreamHdrType::HDR_TYPE_HLG);
        if (!current || !(current->doviSourceBinding == binding) ||
            settings.revision != preferences.revision || !settings.SameValues(preferences))
          return false;
        m_aiLookahead = outcome.lookahead;
        // Automatic fallback can change the resolved route without a mode switch.
        m_aiOutputPending |= m_aiLookahead != m_dvRequested;
        if (outcome.ready && m_aiOutputPending)
        {
          if (!ConfigureVideoOutput(*current)) return false;
          m_aiOutputPending = false;
        }
        return true;
      }, buffered && !metadataOnly};
}

bool CLinuxRendererGLES::HDR10AIFrameCommitted() const
{
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  return window && window->HDR10AIFrameCommitted();
}
#endif

bool CLinuxRendererGLES::RenderP20(int index)
{
  const auto& buffer = m_buffers[index];
  if (!buffer.doviSourcePicture || m_currentField != FIELD_FULL ||
      !buffer.doviMetadata.Data() || m_textureTarget != GL_TEXTURE_2D)
    return false;

  auto* window = CServiceBroker::GetWinSystem();
  auto& gfx = window->GetGfxContext();
  const auto mode = gfx.GetStereoMode();
  const auto view = gfx.GetStereoView();
  const bool split = mode == RenderStereoMode::SPLIT_HORIZONTAL ||
                     mode == RenderStereoMode::SPLIT_VERTICAL;
  const bool monoFallback = !split && mode != RenderStereoMode::MONO &&
                            mode != RenderStereoMode::OFF;
  if (monoFallback)
  {
    // GLES cannot mix eye channels. Preserve a correct left-eye picture as
    // Kodi switches modes, including when a stored mode isn't offered now.
    gfx.SetStereoMode(RenderStereoMode::MONO);
    if (view == RenderStereoView::RIGHT)
      return true;
  }

  const auto& stereo = buffer.doviSourcePicture->stereoMode;
  if (!stereo.empty() && stereo != "mono" && stereo != "left_right" && stereo != "right_left")
    return false;
  const bool packed = stereo == "left_right" || stereo == "right_left";
  const auto layout = m_format == AV_PIX_FMT_YUV420P10LE ?
      DVBRIDGE_YUV420P10 : DVBRIDGE_YUV444P10;
  dvbridge_gl_plane planes[3]{};
  for (unsigned i = 0; i < 3; ++i)
  {
    const auto& source = buffer.fields[FIELD_FULL][i];
    planes[i] = {source.id, static_cast<int>(source.texwidth), static_cast<int>(source.texheight)};
  }

  if (!m_p20Renderer)
    m_p20Renderer = std::make_unique<CP20GLESRenderer>();
  const auto draw = [&]() {
    CRect source, dest, windowRect;
    GetVideoRect(source, dest, windowRect);
    return m_p20Renderer->Render(layout, planes, m_sourceWidth, m_sourceHeight, packed,
                                source, gfx.StereoCorrection(dest), window->GetWidth(),
                                window->GetHeight(), m_passthroughHDR, !m_fullRange,
                                buffer.doviSourcePicture->chroma_position, buffer.doviMetadata);
  };
  if (view != RenderStereoView::OFF || (!split && !monoFallback &&
                                        mode != RenderStereoMode::MONO))
    return draw();

  // The HDR GUI compositor draws movie video after the GUI's two eye passes.
  // At that point Kodi has set its view back to OFF, but the HDMI raster still
  // has two eye slots (and may have an active-space gap between them).
  gfx.SetStereoView(RenderStereoView::LEFT);
  ManageRenderArea();
  bool rendered = draw();
  if (split && rendered)
  {
    gfx.SetStereoView(RenderStereoView::RIGHT);
    ManageRenderArea();
    rendered = draw();
  }
  gfx.SetStereoView(view);
  ManageRenderArea();
  return rendered;
}

bool CLinuxRendererGLES::RenderDVBridge(int index)
{
  auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  CDVBridgeGLES::Layer layer{};
  if (!window || !BuildDVBridgeLayer(index,layer)) return false;
  const auto& buffer=m_buffers[index];
  return window->RenderDVBridge(layer,buffer.doviEnhancement,buffer.doviEnhancementBinding,
      buffer.doviMetadata,DVBridgeGeometry());
}

dvbridge_geometry CLinuxRendererGLES::DVBridgeGeometry()
{
  auto* window = CServiceBroker::GetWinSystem();
  CRect source, dest, view;
  GetVideoRect(source, dest, view);
  const int width = window->GetWidth(), height = window->GetHeight();
  const auto& context = window->GetGfxContext();
  if (width <= 0 || height <= 0 || context.GetWidth() <= 0 || context.GetHeight() <= 0)
    return {};
  if (view.Width() > 0 && view.Height() > 0 && m_sourceWidth > 0 && m_sourceHeight > 0 &&
      KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::ToneCurvePreviewActive())
  {
    constexpr int editor = 12991, comparison = 12994;
    const auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
    if (windows.IsWindowActive(editor) && !windows.IsWindowActive(comparison))
    {
      // Fit the full width and crop vertically around the center of the pattern.
      const float pixelRatio = context.GetResInfo().fPixelRatio;
      const float scale = view.Width() * pixelRatio / static_cast<float>(m_sourceWidth);
      if (scale > 0)
      {
        const float sourceHeight = static_cast<float>(m_sourceHeight);
        const float fittedHeight = sourceHeight * scale;
        const float cropY = std::max(0.0f, (fittedHeight - view.Height()) / (2 * scale));
        const float padY = std::max(0.0f, (view.Height() - fittedHeight) / 2);
        source.SetRect(0, cropY, static_cast<float>(m_sourceWidth), sourceHeight - cropY);
        dest.SetRect(view.x1, view.y1 + padY, view.x2, view.y2 - padY);
      }
    }
  }
  const CRect original = dest;
  dest.Intersect(CRect(0, 0, context.GetWidth(), context.GetHeight()));
  if (dest.Width() <= 0 || dest.Height() <= 0 || original.Width() <= 0 || original.Height() <= 0)
    return {};
  // HDR10+ statistics still describe the complete decoded frame before viewport clipping.
  // Use Kodi's resolved rectangles. The global zoom may already describe the next frame.
  const bool fullSourceZoom = dest != original &&
                              (original.Width() > context.GetWidth() || original.Height() > context.GetHeight()) &&
                              source == CRect(0, 0, m_sourceWidth, m_sourceHeight);
  const float sourceX = source.Width() / original.Width();
  const float sourceY = source.Height() / original.Height();
  source.x1 += (dest.x1 - original.x1) * sourceX;
  source.x2 += (dest.x2 - original.x2) * sourceX;
  source.y1 += (dest.y1 - original.y1) * sourceY;
  source.y2 += (dest.y2 - original.y2) * sourceY;
  const float sx = float(width) / context.GetWidth();
  const float sy = float(height) / context.GetHeight();
  const float left = dest.x1 * sx, top = dest.y1 * sy;
  const float right = dest.x2 * sx, bottom = dest.y2 * sy;
  const int x = std::floor(left), y = std::floor(top);
  return {static_cast<int>(m_sourceWidth), static_cast<int>(m_sourceHeight),
          x, y, static_cast<int>(std::ceil(right)) - x,
          static_cast<int>(std::ceil(bottom)) - y, width, height,
          {source.x1, source.y1, source.x2, source.y2}, {left, top, right, bottom}, false, false, fullSourceZoom, {}};
}
#endif

#ifdef HAVE_DVBRIDGE
bool CLinuxRendererGLES::RenderShaderUpscaler(int index, int preset, bool rule, bool& rejected)
{
  auto& slots = rule ? m_ruleShaderUpscaler : m_shaderUpscaler;
  const auto& buf = m_buffers[index];
  using namespace KODI::VIDEO::UPSCALER;
  const bool external = UsesExternalHooks(preset);
  const bool compute = UsesComputeHooks(preset);
  const bool hdr = m_passthroughHDR;
  const bool pq = buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084;
  const bool hlg = buf.m_srcColTransfer == AVCOL_TRC_ARIB_STD_B67;
  const auto sourceColor = GetNativeSpatialSource(hdr, buf.m_srcBits, buf.m_srcColSpace,
                                                  buf.m_srcPrimaries, buf.m_srcColTransfer,
                                                  m_sourceWidth, m_sourceHeight);
  if (m_currentField != FIELD_FULL || m_renderOrientation || m_toneMap ||
      m_textureTarget != GL_TEXTURE_2D || !sourceColor ||
      EffectiveBrightness() != 50.f || EffectiveContrast() != 50.f ||
      glIsEnabled(GL_BLEND))
    return false;

  // The original limited-range model path remains direct; other domains
  // are adapted in floating storage before the spatial pass.
  const int externalSignal = ExternalSignal(hdr, pq, hlg, buf.m_srcFullRange, buf.m_srcBits);
  if (external && !ExternalSupportsSignal(preset, externalSignal))
    return false;

  CRect src, dst, view;
  GetVideoRect(src, dst, view);
  // All bundled CNN presets need enlargement on both axes.
  if ((!external && !CnnEnlargement(src.Width(), src.Height(), dst.Width(), dst.Height())) ||
      src.Width() <= 0 || src.Height() <= 0)
    return false;
  const auto format = GetShaderFormat();
  const bool planar10 = format == SHADER_YV12_10 && m_format == AV_PIX_FMT_YUV420P10LE;
  const auto sourceLayout = KODI::VIDEO::UPSCALER::ShaderSource(
      hdr, buf.m_srcBits, format == SHADER_YV12,
      format == SHADER_NV12 || format == SHADER_NV12_RRG, planar10,
      !hdr && buf.m_srcBits == 10 && HasShaderUpscalerP010(index));
  if (!sourceLayout.planes)
    return false;

  std::optional<ExternalRequest> request;
  GLint viewport[4];
  if (external)
  {
    glGetIntegerv(GL_VIEWPORT, viewport);
    if (viewport[0] || viewport[1])
      return false;
    const auto& luma = buf.fields[FIELD_FULL][0];
    request = ExternalRequest::Create(preset, externalSignal, luma.texwidth, luma.texheight,
        {src.x1, src.y1, src.x2, src.y2}, {dst.x1, dst.y1, dst.x2, dst.y2}, viewport[2], viewport[3],
        ExternalSkipsMinorUpscaling(preset));
    if (!request)
      return false;
  }
  auto& cache = slots[0];
  if (!ReuseShaderUpscaler(slots, preset, request ? std::optional{request->key} : std::nullopt))
  {
    cache = std::make_unique<ShaderUpscaler>();
    cache->ready = cache->Load(preset, request);
    if (!cache->ready)
      CLog::Log(LOGWARNING, "Unable to initialize video upscaler {}", preset);
  }
  if (!cache->ready)
    return false;

  auto& scaler = *cache;
  const pl_gpu gpu = scaler.gl->gpu;
  struct pl_frame image{};
  image.num_planes = sourceLayout.planes;
  image.repr.sys = sourceColor->system;
  image.repr.levels = buf.m_srcFullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
  image.color = sourceColor->color;
  if (sourceLayout.sampleDepth == 16)
  {
    image.repr.bits.sample_depth = sourceLayout.sampleDepth;
    image.repr.bits.color_depth = buf.m_srcBits;
    image.repr.bits.bit_shift = sourceLayout.bitShift;
  }
  image.crop = {src.x1, src.y1, src.x2, src.y2};
  for (int i = 0; i < image.num_planes; ++i)
  {
    const auto& plane = buf.fields[FIELD_FULL][i];
    pl_opengl_wrap_params params{};
    params.texture = plane.id;
    params.width = static_cast<int>(plane.texwidth);
    params.height = static_cast<int>(plane.texheight);
    const bool uv = i == 1 && image.num_planes == 2;
    params.iformat = sourceLayout.sampleDepth == 16 ? (uv ? GL_RG16_EXT : GL_R16_EXT)
                                                  : (uv ? GL_RG8 : GL_R8);
    image.planes[i].texture = plane.id ? pl_opengl_wrap(gpu, &params) : nullptr;
    image.planes[i].components = i == 1 && image.num_planes == 2 ? 2 : 1;
    image.planes[i].component_mapping[0] = i;
    image.planes[i].component_mapping[1] = i + 1;
  }
  pl_frame_set_chroma_location(&image, PL_CHROMA_LEFT);
  GLint framebuffer, redBits;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
  if (!external)
    glGetIntegerv(GL_VIEWPORT, viewport);
  glGetIntegerv(GL_RED_BITS, &redBits);
  const int width = viewport[2], height = viewport[3];
  pl_opengl_wrap_params targetParams{};
  targetParams.framebuffer = framebuffer;
  targetParams.width = width;
  targetParams.height = height;
  targetParams.iformat = redBits == 8 && NativeSpatialTarget8(hdr, hlg, buf.m_srcBits) ? GL_RGBA8 :
      redBits == 10 ? GL_RGB10_A2 : redBits == 16 ? GL_RGBA16F : 0;
  const pl_tex target = !viewport[0] && !viewport[1] && targetParams.iformat
      ? pl_opengl_wrap(gpu, &targetParams) : nullptr;
  struct pl_frame output{};
  output.num_planes = 1;
  output.planes[0].texture = target;
  output.planes[0].flipped = true;
  output.planes[0].components = 4;
  for (int i = 0; i < 4; ++i)
    output.planes[0].component_mapping[i] = i;
  output.repr = pl_color_repr_rgb;
  output.repr.levels = m_fullRange ? PL_COLOR_LEVELS_FULL : PL_COLOR_LEVELS_LIMITED;
  output.color = NativeSpatialOutput(*sourceColor, hdr,
                                     CServiceBroker::GetWinSystem()->UsesNativeSDRBT2020());
  output.crop = {dst.x1, dst.y1, dst.x2, dst.y2};
  const GLboolean scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
  GLint scissor[4];
  glGetIntegerv(GL_SCISSOR_BOX, scissor);
  const bool fullScissor = !scissorEnabled ||
      (scissor[0] == 0 && scissor[1] == 0 && scissor[2] == width && scissor[3] == height);

  bool rendered = false;
  std::optional<NativeCurveDraw> curveDraw;
  const bool sourceReady = std::all_of(image.planes, image.planes + image.num_planes,
                                      [](const auto& plane) { return plane.texture != nullptr; });
  if (sourceReady && target && fullScissor)
  {
    CB1::Processing::Config profile{};
    if (hdr && (buf.curveSource == StreamHdrType::HDR_TYPE_HDR10 ||
                buf.curveSource == StreamHdrType::HDR_TYPE_HLG))
      curveDraw = PrepareNativeCurve(buf, m_currentField, &profile);
    rejected = curveDraw && curveDraw->rejected;
    if (rejected)
    {
      pl_tex_destroy(gpu, &output.planes[0].texture);
      for (int i = 0; i < image.num_planes; ++i)
        pl_tex_destroy(gpu, &image.planes[i].texture);
      return false;
    }

    glDisable(GL_SCISSOR_TEST);
    auto params = pl_render_default_params;
    // Kodi owns the pixels outside the video rectangle, including the GUI and bars.
    params.border = PL_CLEAR_SKIP;
    params.hooks = scaler.hooks.data();
    params.num_hooks = static_cast<int>(scaler.hooks.size());
    params.upscaler = &pl_filter_bilinear;
    params.skip_caching_single_frame = true;
    pl_cb1_luminance_curve curve{};
    bool graded = curveDraw && curveDraw->pixelsChanged;
    if (graded)
    {
      curve.revision = profile.revision;
      curve.count = profile.num_points;
      curve.processing = &profile.processing;
      curve.hdr_mapping = profile.hdr_mapping;
      if (m_nativeDynamicPeak && curve.hdr_mapping.mode == PL_CB1_BASE_DYNAMIC_ADAPTIVE_HDR)
        curve.adaptive = m_nativeDynamicPeak->Adaptive().Curve();
      for (unsigned i = 0; i < curve.count; ++i)
      {
        curve.source[i] = profile.points[i].source_nits;
        curve.output[i] = profile.points[i].output_nits;
      }
    }

    bool drawn = false;
    const auto draw = [&]() {
      if (compute)
      {
        scaler.externalPasses.Reset();
        params.info_callback = ObserveExternalPasses;
        params.info_priv = &scaler.externalPasses;
      }
      struct pl_frame adapted{};
      const bool needsAdapter = external &&
          ExternalNeedsAdapter(hdr, hlg, buf.m_srcFullRange, buf.m_srcBits);
      const bool prepared = !needsAdapter ||
          AdaptExternalInput(gpu, scaler.renderer, scaler.adaptedInput, image, externalSignal, adapted);
      if (!prepared)
        return false;
      const auto& input = needsAdapter ? adapted : image;
      if (graded)
      {
        // Keep the native HDR carrier and let the profile own the luminance
        // mapping in the scaler's video output pass.
        auto profileInput = input;
        auto profileOutput = output;
        profileInput.color.hdr = profileOutput.color.hdr = {};
        profileInput.color.hdr.max_luma = profileOutput.color.hdr.max_luma = hlg ? 1000.0f : 10000.0f;
        auto gradeParams = params;
        gradeParams.peak_detect_params = nullptr;
        drawn = pl_render_image_cb1_curve(scaler.renderer, &profileInput, &profileOutput, &gradeParams, &curve);
      }
      else
        drawn = pl_render_image_rgb_headroom(scaler.renderer, &input, &output, &params);
      const auto errors = pl_renderer_get_errors(scaler.renderer);
      return drawn && !errors.errors && !errors.num_disabled_hooks &&
                 (!compute || scaler.externalPasses.AllExecuted());
    };
    const auto repeat = [&](uint64_t gradeRevision) {
      return scaler.redraw.Render(buf.shaderPicture, m_fps,
          CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS(), image.crop, output,
          framebuffer, draw, gradeRevision);
    };
    rendered = repeat(graded ? curveDraw->redrawRevision : 0);
    if (!rendered && graded)
    {
      RefuseNativeCurve(*curveDraw, buf, curveDraw->curveId);
      rejected = curveDraw->rejected;
      graded = false;
      if (!rejected)
      {
        pl_renderer_reset_errors(scaler.renderer, nullptr);
        rendered = repeat(0);
      }
    }
    if (rendered && external && !scaler.reported)
    {
      CLog::Log(LOGDEBUG, "External video upscaler {} executed for {}x{} to {}x{} (signal {})",
                preset, request->key.sourceWidth, request->key.sourceHeight,
                request->key.targetWidth, request->key.targetHeight, request->key.signal);
      scaler.reported = true;
    }
    if (!rendered && !rejected)
    {
      cache->ready = false;
      const auto errors = pl_renderer_get_errors(scaler.renderer);
      if (external)
        CLog::Log(LOGWARNING, "Video upscaler {} failed, using Kodi scaling "
                  "(drawn={}, errors={:#x}, disabled={}, passes={}/{}, source={}x{}, target={}x{}, "
                  "raster={}x{}, signal={})",
                  preset, drawn, static_cast<unsigned>(errors.errors), errors.num_disabled_hooks,
                  scaler.externalPasses.Seen(), scaler.externalPasses.Expected(),
                  request->key.sourceWidth, request->key.sourceHeight, request->key.targetWidth,
                  request->key.targetHeight, width, height, request->key.signal);
      else
        CLog::Log(LOGWARNING, "Video upscaler {} failed, using Kodi scaling", preset);
    }
  }
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glViewport(viewport[0], viewport[1], width, height);
  glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
  if (scissorEnabled)
    glEnable(GL_SCISSOR_TEST);
  if (rendered)
  {
    if (!curveDraw)
      curveDraw = PrepareUnsupportedNativeCurve(buf);
    if (curveDraw && !curveDraw->rejected)
    {
      StageNativeCurve(*curveDraw, buf);
      const bool studio = curveDraw->pixelsChanged && NativeStudioPeakRequested();
      if (curveDraw->pixelsChanged && (curveDraw->dynamicSample || studio))
      {
        // Sample the original video cheaply. The scene estimator must not see
        // the already mapped pixels or execute the shader upscaler a second time.
        SampleNativeStudioPeak(*curveDraw, buf, [&](const float*) {
          GLint replayFbo{}, replayViewport[4]{};
          glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &replayFbo);
          glGetIntegerv(GL_VIEWPORT, replayViewport);
          pl_opengl_wrap_params replayTarget{};
          replayTarget.framebuffer = replayFbo;
          replayTarget.width = replayViewport[2];
          replayTarget.height = replayViewport[3];
          replayTarget.iformat = targetParams.iformat == GL_RGBA8 ? GL_RGBA8 : GL_RGB10_A2;
          auto sample = output;
          sample.planes[0].texture = pl_opengl_wrap(gpu, &replayTarget);
          if (!sample.planes[0].texture)
            return false;
          sample.crop = {0, 0, static_cast<float>(replayViewport[2]),
                                 static_cast<float>(replayViewport[3])};
          auto params = pl_render_fast_params;
          params.peak_detect_params = nullptr;
          const bool ok = pl_render_image(scaler.renderer, &image, &sample, &params);
          pl_tex_destroy(gpu, &sample.planes[0].texture);
          return ok;
        }, studio);
      }
    }
    rejected = curveDraw && curveDraw->rejected;
  }
  pl_tex_destroy(gpu, &output.planes[0].texture);
  for (int i = 0; i < image.num_planes; ++i)
    pl_tex_destroy(gpu, &image.planes[i].texture);
  return rendered && !rejected;
}
#endif

bool CLinuxRendererGLES::Render(unsigned int flags, int index)
{
#ifdef HAVE_DVBRIDGE
  // Keep the last scanout during a seek instead of presenting the cleared backbuffer.
  if (const auto& picture = m_buffers[index].doviSourcePicture;
      picture && picture->doviSourceInfo.informationGeneration &&
      picture->doviSourceInfo.informationGeneration !=
          CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
  {
    if (CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenVideo())
      AbandonNativeCurveFrame();
    return false;
  }
#endif

  // obtain current field, if interlaced
  if( flags & RENDER_FLAG_TOP)
  {
    m_currentField = FIELD_TOP;
  }
  else if (flags & RENDER_FLAG_BOT)
  {
    m_currentField = FIELD_BOT;
  }
  else
  {
    m_currentField = FIELD_FULL;
  }

  // call texture load function
  if (!UploadTexture(index))
  {
    return false;
  }

#ifdef HAVE_DVBRIDGE
  const auto& sourcePicture = m_buffers[index].doviSourcePicture;
  auto* window = sourcePicture ? dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem()) : nullptr;
  if (sourcePicture)
  {
    const auto& picture = *sourcePicture;
#ifdef CB1_HAS_HDR10_AI
    // A retained native frame cannot start the new output before the AI queue grows.
    if (SoftwareHDR10AIBufferCount(picture, m_fps, m_renderOrientation) > m_softwareAIBuffers)
      return false;
#endif
    if (!window)
      return false;
    if (m_p20IPT && !DVBRIDGE::WantsNativeOutput(&picture))
    {
      // Quick Switch or import can select compatibility after Configure.
      // Keep the original IPT picture intact for a subsequent DV request.
      if (m_dvRequested && !ConfigureP20Output(picture))
        return false;
      VideoPicture signal{};
      signal.CopyRef(picture);
      P20Signal(signal, m_passthroughHDR);
      if (!window->PrepareRendererFrame(signal, m_dvRequested) || m_dvRequested)
        return false;
    }
    else if (!window->PrepareRendererFrame(picture, m_dvRequested))
      return false;
    // The ordinary output owner already prepared the signal. Use that result
    // for the first native draw instead of retaining the converted route's state.
    if (!m_dvRequested)
    {
      if (const auto hdr = window->PreparedOrdinaryHDR(); hdr && *hdr != m_passthroughHDR)
      {
        m_passthroughHDR = *hdr;
        m_reloadShaders = true;
      }
    }
    if (m_dvRequested && window->IsHdrComposite() && IsGuiLayer())
    {
      // The composite video pass must run after this frame's GUI and subtitles.
      m_pendingHdrFbo = true;
      return false;
    }
    if (!m_dvRequested && m_hdrFboActive && !window->IsHdrComposite())
    {
      // Do not present ordinary pixels above a GUI drawn for the former composite.
      window->DeferOrdinaryVideo(m_buffers[index].doviSourcePicture);
      m_pendingHdrFbo = false;
      return false;
    }
  }
  if (m_p20IPT && !m_dvRequested)
  {
    ResetNativePeakLookahead();
    const bool rendered = RenderP20(index);
    AfterRenderHook(index);
    if (rendered && window)
    {
      window->MarkDeferredOrdinaryVideoDrawn(*sourcePicture);
      DVBRIDGE::PlaybackNotification::RenderedOrdinary(
          m_buffers[index].videoBuffer ? m_buffers[index].videoBuffer->PlaybackGeneration() : 0);
    }
    return rendered;
  }
  if (m_dvRequested)
  {
    ResetNativePeakLookahead();
    m_reportedUpscaler = -2;
    const bool rendered = m_currentField == FIELD_FULL && RenderDVBridge(index);
    AfterRenderHook(index);
    if (rendered)
      DVBRIDGE::PlaybackNotification::RenderedNative(
          m_buffers[index].videoBuffer ? m_buffers[index].videoBuffer->PlaybackGeneration() : 0,
          m_buffers[index].doviMetadata.Binding());
    return rendered;
  }
#endif
#ifdef HAVE_DVBRIDGE
  int upscaler = -1;
  const bool kodiZoom = KODI::VIDEO::UPSCALER::UseKodiZoom(m_sourceRect, m_destRect);
  const int preset = kodiZoom ? EffectiveScalingMethod()
                              : KODI::VIDEO::UPSCALER::Get(KODI::VIDEO::UPSCALER::KODI_DEFAULT);
  const auto ruleMethod = kodiZoom ? std::nullopt
                                   : KODI::VIDEO::UPSCALER::RuleMethod(m_sourceWidth, m_sourceHeight);
  bool rejected = false;
  const int applied = KODI::VIDEO::UPSCALER::DrawPreferredShader(preset, ruleMethod,
      EffectiveScalingMethod(),
      [&](int method) { return Supports(static_cast<ESCALINGMETHOD>(method)); },
      [&](int method, bool rule) { return !rejected && RenderShaderUpscaler(index, method, rule, rejected); });
  if (rejected)
  {
    AfterRenderHook(index);
    return false;
  }
  if (applied != KODI::VIDEO::UPSCALER::KODI_DEFAULT)
    upscaler = applied;
  else
#endif
  if (RenderHook(index))
  {
#ifdef HAVE_DVBRIDGE
    if (auto draw = PrepareUnsupportedNativeCurve(m_buffers[index]))
    {
      if (draw->rejected) { AfterRenderHook(index); return false; }
      StageNativeCurve(*draw, m_buffers[index], false);
    }
#endif
  }
  else if (m_renderMethod & RENDER_GLSL)
  {
    UpdateVideoFilter();
    switch(m_renderQuality)
    {
    case RQ_LOW:
    case RQ_SINGLEPASS:
    {
      if (!RenderSinglePass(index, m_currentField))
      {
        AfterRenderHook(index);
        return false;
      }
      VerifyGLState();
      break;
    }
    case RQ_MULTIPASS:
    {
      CheckVideoParameters(index);
#ifdef HAVE_DVBRIDGE
      const auto& buffer = m_buffers[index];
      // HDR10+ native curve admission still owns its exact-pixel transport.
      auto draw = buffer.curveSource != StreamHdrType::HDR_TYPE_HDR10PLUS
          ? PrepareNativeCurve(buffer, m_currentField, nullptr, true)
          : PrepareUnsupportedNativeCurve(buffer);
      if (draw && draw->rejected) { AfterRenderHook(index); return false; }
      const bool firstPass = RenderToFBO(index, m_currentField, draw ? &*draw : nullptr);
#else
      const bool firstPass = RenderToFBO(index, m_currentField);
#endif
      if (!firstPass || !RenderFromFBO())
      {
#ifdef HAVE_DVBRIDGE
        if (draw)
          AbandonNativeCurveFrame();
#endif
        AfterRenderHook(index);
        return false;
      }
#ifdef HAVE_DVBRIDGE
      if (draw)
      {
        StageNativeCurve(*draw, buffer);
        SampleNativeYuvPeak(*draw, buffer);
      }
#endif
      VerifyGLState();
      break;
    }
    default:
      break;
    }
#ifdef HAVE_DVBRIDGE
    if (KODI::VIDEO::UPSCALER::Enlarges(m_sourceRect.Width(), m_sourceRect.Height(),
                                       m_destRect.Width(), m_destRect.Height()))
      upscaler = m_currentField != FIELD_FULL && m_renderQuality != RQ_MULTIPASS &&
                 m_scalingMethod != VS_SCALINGMETHOD_NEAREST
                     ? VS_SCALINGMETHOD_LINEAR : m_scalingMethod;
#endif
  }
  else
  {
    return false;
  }

  AfterRenderHook(index);
#ifdef HAVE_DVBRIDGE
  const auto generation =
      m_buffers[index].videoBuffer ? m_buffers[index].videoBuffer->PlaybackGeneration() : 0;
  const auto informationGeneration = m_buffers[index].informationGeneration;
  if (informationGeneration != m_reportedUpscalerGeneration || m_reportedUpscaler != upscaler)
  {
    CServiceBroker::GetDataCacheCore().SetVideoUpscaler(upscaler, informationGeneration);
    m_reportedUpscalerGeneration = informationGeneration;
    m_reportedUpscaler = upscaler;
  }
  if (window && sourcePicture)
    window->MarkDeferredOrdinaryVideoDrawn(*sourcePicture);
  DVBRIDGE::PlaybackNotification::RenderedOrdinary(
      generation);
#ifdef CB1_HAS_HDR10_AI
  if (m_passthroughHDR)
  {
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (window && window->HDR10HandoffPending())
    {
      const auto& buffer = m_buffers[index];
      VideoPicture signal{};
      signal.hdrType = buffer.hdrType;
      signal.color_transfer = buffer.m_srcColTransfer;
      signal.color_space = buffer.m_srcColSpace;
      signal.color_primaries = buffer.m_srcPrimaries;
      signal.color_range = buffer.m_srcFullRange;
      signal.colorBits = buffer.m_srcBits;
      signal.hasDisplayMetadata = buffer.hasDisplayMetadata;
      signal.displayMetadata = buffer.displayMetadata;
      signal.hasLightMetadata = buffer.hasHDR10LightMetadata;
      signal.lightMetadata = buffer.lightMetadata;
      window->StageHDR10Handoff(signal);
    }
  }
#endif
#endif
  return true;
}

#ifdef HAVE_DVBRIDGE
void CLinuxRendererGLES::RefuseNativeCurve(NativeCurveDraw& draw, const CPictureBuffer& buffer,
                                          uint64_t requested, bool canPresentNone)
{
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  const bool studio = DVBRIDGE::StudioDraftMatches(
      buffer.informationGeneration,draw.selectionRevision,draw.selectionRevision);
  if ((!requested && !studio) || !window)
    return;
  if (DVBRIDGE::AwaitingCurveSwitch(draw.selectionRevision) &&
      (!canPresentNone || (!DVBRIDGE::CurveSwitchMatches(buffer.informationGeneration, draw.selectionRevision, 0, 0) &&
      !DVBRIDGE::PermitInheritedCurveRefusal(buffer.informationGeneration, draw.selectionRevision, requested))))
    draw.rejected = window->RejectNativeToneCurve(buffer.informationGeneration, draw.selectionRevision);
  const auto key = std::make_tuple(buffer.informationGeneration, draw.selectionRevision, requested);
  if (!studio && !draw.rejected && key != m_nativeCurveRefusal)
  {
    CLog::Log(LOGWARNING, "CB1 native tone curve unavailable for this renderer or output");
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,
                                         strings.Get(42625), strings.Get(42627));
    m_nativeCurveRefusal = key;
  }
  draw.curveId = draw.profileRevision = 0;
  draw.name.clear();
  draw.pixelsChanged = false;
  draw.resourceRevision = 0;
  draw.lut = nullptr;
  m_nativeCurveDomain = 0;
}

namespace
{
std::optional<CB1::ToneCurves::CurveCircuit> NativeCircuitForFrame(
    StreamHdrType type, const DVBRIDGE::OutputPreferences& preferences)
{
  using CB1::ToneCurves::CurveCircuit;
  if (type == StreamHdrType::HDR_TYPE_DOLBYVISION && preferences.output == DVBRIDGE::OutputMode::Disabled)
    return CurveCircuit::DvKodiDefault;
  if (type==StreamHdrType::HDR_TYPE_HDR10PLUS &&
      preferences.hdr10PlusSource==DVBRIDGE::HDR10SourceMode::HDR10PlusPassthrough)
    return CurveCircuit::Hdr10PlusNative;
  if (type == StreamHdrType::HDR_TYPE_HDR10PLUS && preferences.hdr10PlusSource == DVBRIDGE::HDR10SourceMode::Native)
    return CurveCircuit::Hdr10PlusKodiDefault;
  if (type == StreamHdrType::HDR_TYPE_HLG && preferences.hlgSource == DVBRIDGE::HLGSourceMode::Native)
    return CurveCircuit::HlgNative;
  if (type == StreamHdrType::HDR_TYPE_HDR10 && preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::Native)
    return CurveCircuit::Hdr10Native;
  if (type == StreamHdrType::HDR_TYPE_NONE && preferences.sdrSource == DVBRIDGE::SDRSourceMode::Native)
    return CurveCircuit::SdrDefault;
  return {};
}

NativeCurveDomain DomainForNativeCircuit(CB1::ToneCurves::CurveCircuit circuit)
{
  using CB1::ToneCurves::CurveCircuit;
  if (circuit == CurveCircuit::HlgNative)
    return NativeCurveDomain::Hlg2020;
  return circuit == CurveCircuit::SdrDefault ? NativeCurveDomain::Sdr709 : NativeCurveDomain::Pq2020;
}
}

bool CLinuxRendererGLES::EnsureNativeCurveShader(int domain)
{
  const auto filter = UsesSinglePassConvolution() ? m_scalingMethod : VS_SCALINGMETHOD_MAX;
  if (m_nativeCurveCompiledDomain == domain && m_nativeCurveCompiledFilter == filter)
    return m_nativeCurveShader != nullptr;
  m_nativeCurveShader.reset();
  m_nativeCurveCompiledDomain = domain;
  m_nativeCurveCompiledFilter = filter;
  m_nativeCurveProgram = 0;
  if (!m_pYUVProgShader)
    return false;
  const auto dstPrimaries = static_cast<NativeCurveDomain>(domain) == NativeCurveDomain::Sdr709 ?
      AVCOL_PRI_BT709 : AVCOL_PRI_BT2020;
  std::unique_ptr<Shaders::GLES::BaseYUV2RGBGLSLShader> corrected;
  if (filter != VS_SCALINGMETHOD_MAX)
    corrected = std::make_unique<YUV2RGBFilterShader>(
        GetShaderFormat(), dstPrimaries, m_srcPrimaries, false, m_toneMapMethod,
        filter, m_useDithering, static_cast<NativeCurveDomain>(domain));
  else
    corrected = std::make_unique<YUV2RGBProgressiveShader>(
        GetShaderFormat(), dstPrimaries, m_srcPrimaries, false, m_toneMapMethod,
        m_useDithering, static_cast<NativeCurveDomain>(domain));
  corrected->SetConvertFullColorRange(m_fullRange);
  corrected->CopyDitherUniformsFrom(*m_pYUVProgShader);
  if (!corrected->CompileAndLink())
    return false;
  m_nativeCurveShader = std::move(corrected);
  return true;
}
std::optional<CLinuxRendererGLES::NativeCurveDraw> CLinuxRendererGLES::PrepareUnsupportedNativeCurve(
    const CPictureBuffer& buffer)
{
  ResetNativePeakLookahead();
  using namespace CB1::ToneCurves;
  if (!buffer.informationGeneration || !buffer.sourceSerial ||
      (buffer.curveSource != StreamHdrType::HDR_TYPE_HDR10 && buffer.curveSource != StreamHdrType::HDR_TYPE_HLG &&
       buffer.curveSource != StreamHdrType::HDR_TYPE_DOLBYVISION && buffer.curveSource != StreamHdrType::HDR_TYPE_HDR10PLUS &&
       buffer.curveSource != StreamHdrType::HDR_TYPE_NONE))
    return {};
  const auto rawSDR=buffer.curveSource==StreamHdrType::HDR_TYPE_NONE ?
      DVBRIDGE::NativeSDRFramePreferences(static_cast<size_t>(CurveCircuit::SdrDefault)) : std::nullopt;
  const auto preferences=rawSDR ? *rawSDR : DVBRIDGE::FrameOutputSettings();
  const auto native = NativeCircuitForFrame(buffer.curveSource, preferences);
  if (!native)
    return {};
  NativeCurveDraw draw{};
  draw.circuit = *native;
  draw.selectionRevision = preferences.revision;
  draw.masteringNits = preferences.fixedTonePeak.AnalyzerReference(
      buffer.curveSource == StreamHdrType::HDR_TYPE_NONE);
  if (draw.circuit == CurveCircuit::Hdr10PlusNative &&
      !KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::HDR10PlusCurveLab())
  {
    // A read-only receipt is needed before Studio can request its first capture.
    // Never admit a profile or alter the original HDR10+ signal.
    if (DVBRIDGE::AwaitingCurveSwitch(draw.selectionRevision))
      return {};
    return draw;
  }
  if (preferences.processingTweaks != ProcessingTweaksActive())
  {
    draw.rejected = true;
    return draw;
  }
  RefuseNativeCurve(draw, buffer, preferences.curveChoices[static_cast<size_t>(draw.circuit)]);
  return draw;
}

void CLinuxRendererGLES::AbandonNativeCurveFrame()
{
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    window->AbandonNativeToneCurveFrame();
}

bool CLinuxRendererGLES::NativeStudioPeakRequested() const
{
  const auto capture = CServiceBroker::GetCaptureService();
  return m_nativeCurveAlpha == 1.0f && capture && capture->TakeStudioPeakRequest();
}

void CLinuxRendererGLES::SampleNativeStudioPeak(const NativeCurveDraw& draw,
                                               const CPictureBuffer& buffer,
                                               const std::function<bool(const float*)>& replay,
                                               bool studio, bool analyzer)
{
  using namespace CB1::ToneCurves;
  using KODI::UTILS::Eotf;
  using KODI::UTILS::Colorimetry;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window || (!replay && (glIsEnabled(GL_BLEND) || glIsEnabled(GL_DEPTH_TEST) ||
                               glIsEnabled(GL_STENCIL_TEST))))
    return;

  // Sample only fully covered video pixels, not letterbox or previously drawn UI.
  GLint view[4]{};
  glGetIntegerv(GL_VIEWPORT, view);
  float x[4], y[4], z{};
  for (unsigned i = 0; i < 4; ++i)
  {
    if (!CMatrixGL::Project(m_rotatedDestCoords[i].x, m_rotatedDestCoords[i].y, 0,
                            glMatrixModview.Get(), glMatrixProject.Get(), view,
                            &x[i], &y[i], &z) || !std::isfinite(x[i]) || !std::isfinite(y[i]))
      return;
  }
  const auto [left, right] = std::minmax_element(std::begin(x), std::end(x));
  const auto [bottom, top] = std::minmax_element(std::begin(y), std::end(y));
  for (unsigned i = 0; i < 4; ++i)
    if ((std::abs(x[i] - *left) > 0.01f && std::abs(x[i] - *right) > 0.01f) ||
        (std::abs(y[i] - *bottom) > 0.01f && std::abs(y[i] - *top) > 0.01f))
      return;
  int x1 = std::max({0, view[0], static_cast<int>(std::floor(*left + 0.5f))});
  int x2 = std::min({static_cast<int>(window->GetWidth()), view[0] + view[2],
                     static_cast<int>(std::ceil(*right - 0.5f))});
  int y1 = std::max({0, view[1], static_cast<int>(std::floor(*bottom + 0.5f))});
  int y2 = std::min({static_cast<int>(window->GetHeight()), view[1] + view[3],
                     static_cast<int>(std::ceil(*top - 0.5f))});
  if (glIsEnabled(GL_SCISSOR_TEST))
  {
    GLint scissor[4]{};
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    x1 = std::max(x1, scissor[0]); x2 = std::min(x2, scissor[0] + scissor[2]);
    y1 = std::max(y1, scissor[1]); y2 = std::min(y2, scissor[1] + scissor[3]);
  }
  const int region[] = {x1, y1, x2 - x1, y2 - y1};
  const auto eotf = window->GetEotf();
  const auto colorimetry = window->GetColorimetry();
  const bool wide = (draw.pixelsChanged && (eotf == Eotf::PQ || eotf == Eotf::HLG)) ||
                    colorimetry == Colorimetry::BT2020_RGB ||
                    colorimetry == Colorimetry::BT2020_YCC ||
                    colorimetry == Colorimetry::BT2020_CYCC;
  const auto domain = eotf == Eotf::PQ ? NativeCurveDomain::Pq2020 :
                      eotf == Eotf::HLG ? NativeCurveDomain::Hlg2020 : NativeCurveDomain::Sdr709;
  const bool sdrGamutConversion = domain == NativeCurveDomain::Sdr709 &&
      (window->UsesNativeSDRBT2020() ||
       (window->IsNativeSDRVideo() && buffer.m_srcPrimaries == AVCOL_PRI_BT2020 && !m_toneMap));
  const auto [span, black] = KODI::WINDOWING::GBM::SDROutputRange(
      !m_fullRange, window->GetOutputBitDepth());
  const NativePeakSignal signal{domain, wide, black, span, draw.masteringNits};
  if (analyzer)
  {
    const bool sameTransfer = !draw.pixelsChanged && !m_toneMap &&
        ((domain == NativeCurveDomain::Pq2020 && buffer.m_srcColTransfer == AVCOL_TRC_SMPTE2084) ||
         (domain == NativeCurveDomain::Hlg2020 && buffer.m_srcColTransfer == AVCOL_TRC_ARIB_STD_B67) ||
         (domain == NativeCurveDomain::Sdr709 && buffer.curveSource == StreamHdrType::HDR_TYPE_NONE &&
          !sdrGamutConversion));
    window->StageNativeAnalyzer({buffer.informationGeneration,buffer.informationGeneration,
                                 draw.selectionRevision,draw.curveId,draw.profileRevision},
                                {buffer.sourceSerial,buffer.hdr10PlusCurvePts / DVD_TIME_BASE,
                                 -1,-1,draw.dynamicPeak[0] > 0 ? draw.dynamicPeak[0] : -1},
                                region,signal,sameTransfer);
    return;
  }
  const float input = ReadNativeStudioPeak(region, signal, replay, m_nativeDynamicPeak.get(),
      studio, {buffer.sourceSerial, buffer.hdr10PlusCurvePts});
  if (!studio)
    return;
  // A corrected draw is already in the film framebuffer. Its input replay
  // excludes the profile, while this bounded read measures its actual output.
  const bool isolated = !glIsEnabled(GL_BLEND) && !glIsEnabled(GL_DEPTH_TEST) &&
                        !glIsEnabled(GL_STENCIL_TEST);
  const float output = !replay ? input : isolated ? ReadNativeStudioPeak(region, signal) : -1.0f;
  window->StageNativeStudioPeak({buffer.informationGeneration, buffer.informationGeneration,
      buffer.sourceSerial, draw.selectionRevision, draw.curveId, draw.profileRevision}, input, output,
      draw.dynamicPeak);
}

void CLinuxRendererGLES::StageNativeCurve(const NativeCurveDraw& draw, const CPictureBuffer& buffer,
                                         bool sample)
{
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
  {
    window->StageNativeToneCurve(buffer.informationGeneration, buffer.sourceSerial,
        draw.selectionRevision, draw.curveId, draw.profileRevision, draw.name, draw.circuit,
        draw.pixelsChanged, draw.available, draw.resourceRevision);
    if (sample && KODI::RENDERING::CAPTURE::VideoAnalyzer().Active())
      SampleNativeStudioPeak(draw, buffer, {}, false, true);
    if (sample && !draw.pixelsChanged && NativeStudioPeakRequested())
      SampleNativeStudioPeak(draw, buffer);
  }
}
void CLinuxRendererGLES::ResetNativePeakLookahead()
{
  if (m_nativeDynamicPeak && m_nativeDynamicPeak->UsesLookahead())
    m_nativeDynamicPeak.reset();
}

std::optional<CLinuxRendererGLES::NativeCurveDraw> CLinuxRendererGLES::PrepareNativeCurve(
    const CPictureBuffer& buffer, int field, CB1::Processing::Config* scaledProfile,
    bool multipass)
{
  using namespace CB1::ToneCurves;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  m_nativeCurveDomain = 0;
  if (!window || !buffer.informationGeneration || !buffer.sourceSerial)
  {
    ResetNativePeakLookahead();
    return {};
  }
  const auto rawSDR=buffer.curveSource==StreamHdrType::HDR_TYPE_NONE ?
      DVBRIDGE::NativeSDRFramePreferences(static_cast<size_t>(CurveCircuit::SdrDefault)) : std::nullopt;
  const auto preferences=rawSDR ? *rawSDR : DVBRIDGE::FrameOutputSettings();
  const auto native = NativeCircuitForFrame(buffer.curveSource, preferences);
  if (!native)
  {
    ResetNativePeakLookahead();
    return {};
  }
  const auto circuit = *native;
  if (circuit != CurveCircuit::Hdr10Native)
    ResetNativePeakLookahead();
  const auto format = DomainForNativeCircuit(circuit);
  NativeCurveDraw draw{};
  draw.circuit = circuit;
  draw.selectionRevision = preferences.revision;
  draw.masteringNits = preferences.fixedTonePeak.AnalyzerReference(
      buffer.curveSource == StreamHdrType::HDR_TYPE_NONE);
  if (draw.circuit == CurveCircuit::Hdr10PlusNative &&
      !KODI::WINDOWING::GBM::CWinSystemGbmGLESContext::HDR10PlusCurveLab())
  {
    // A read-only receipt is needed before Studio can request its first capture.
    // Never admit a profile or alter the original HDR10+ signal.
    if (DVBRIDGE::AwaitingCurveSwitch(draw.selectionRevision))
      return {};
    return draw;
  }
  if (preferences.processingTweaks != ProcessingTweaksActive())
  {
    draw.rejected = true;
    return draw;
  }
  const uint64_t requested = preferences.curveChoices[static_cast<size_t>(circuit)];
  const auto geometry = DVBridgeGeometry();
  const bool nativeUpscaling = geometry.source_width > 0 && geometry.source_height > 0 &&
      geometry.width >= geometry.source_width && geometry.height >= geometry.source_height &&
      int64_t{geometry.width} * geometry.source_height == int64_t{geometry.height} * geometry.source_width &&
      geometry.crop[0] == 0 &&
      geometry.crop[1] == 0 && geometry.crop[2] == geometry.source_width &&
      geometry.crop[3] == geometry.source_height &&
      geometry.placement[2] - geometry.placement[0] == geometry.width &&
      geometry.placement[3] - geometry.placement[1] == geometry.height &&
      std::floor(geometry.placement[0]) == geometry.placement[0] &&
      std::floor(geometry.placement[1]) == geometry.placement[1];
  const int domain = static_cast<int>(format);
  const bool hdr = format != NativeCurveDomain::Sdr709;
  const bool hlg = format == NativeCurveDomain::Hlg2020;
  const bool signal = hdr ?
      m_passthroughHDR && window->GetEotf() == (hlg ? KODI::UTILS::Eotf::HLG : KODI::UTILS::Eotf::PQ) &&
          window->GetOutputBitDepth() >= 10 && buffer.m_srcPrimaries == AVCOL_PRI_BT2020 &&
          buffer.m_srcColSpace == AVCOL_SPC_BT2020_NCL &&
          buffer.m_srcColTransfer == (hlg ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_SMPTE2084) :
      !m_passthroughHDR && !window->UsesNativeSDRBT2020() && !m_shaderSDRBT2020 &&
          buffer.m_srcPrimaries == AVCOL_PRI_BT709 && buffer.m_srcColSpace == AVCOL_SPC_BT709 &&
          buffer.m_srcColTransfer == AVCOL_TRC_BT709;
  draw.available = window->ToneCurveGPUAvailable() &&
      field == FIELD_FULL && !m_toneMap && !m_renderOrientation && nativeUpscaling && signal &&
      EffectiveBrightness() == 50 && EffectiveContrast() == 50 &&
      (scaledProfile || multipass || UsesSinglePassConvolution() ||
       m_scalingMethod == VS_SCALINGMETHOD_NEAREST || m_scalingMethod == VS_SCALINGMETHOD_LINEAR);
  if (circuit==CurveCircuit::Hdr10PlusNative)
  {
    const bool exact=draw.available && !m_useDithering && geometry.width==geometry.source_width &&
        geometry.height==geometry.source_height && geometry.placement[0]==0 && geometry.placement[1]==0 &&
        geometry.target_width==geometry.width && geometry.target_height==geometry.height;
    const int reason=window->NativePlusAdmission(buffer.hdr10PlusCurveSource,draw.selectionRevision,
                                                buffer.hdr10PlusCurvePts,exact);
    draw.available=!reason;
    if (requested && reason)
      window->BlockHDR10PlusCurve(buffer.informationGeneration,draw.selectionRevision,reason);
    if (requested && window->HDR10PlusCurveBlocked(buffer.informationGeneration,draw.selectionRevision))
    {
      if (DVBRIDGE::AwaitingCurveSwitch(draw.selectionRevision))
        draw.rejected=window->RejectNativeToneCurve(buffer.informationGeneration,draw.selectionRevision);
      return draw;
    }
  }
  if (IsKodiDefaultPQ(circuit))
  {
    draw.available &= buffer.staticPQBase;
    // The ordinary first picture establishes its committed signal and dynamic-packet ownership.
    if (draw.available && !window->NativeKodiPQReady(buffer.informationGeneration, circuit))
    {
      draw.available = false;
      if (!DVBRIDGE::AwaitingCurveSwitch(draw.selectionRevision))
        return draw;
    }
  }
  if (!HasCurveChoice(circuit, preferences))
  {
    m_nativeDynamicPeak.reset();
    return draw;
  }
  if (!draw.available)
  {
    ResetNativePeakLookahead();
    RefuseNativeCurve(draw, buffer, requested);
    return draw;
  }
  CB1::Processing::Config config{};
  config.source_hdr = config.output_hdr10 = hdr;
  config.target_nits = hlg ? 1000.0f : hdr ? 10000.0f : 100.0f;
  config.sdr_white_nits = hdr ? 203.0f : 100.0f;
  config.sdr_gamma = 2.4f;
  config.gamut = hdr ? DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709;
  auto resolved = RunningCurves::Get().ConfiguredCurve(circuit, config, preferences, draw.name);
  if (!resolved)
  {
    ResetNativePeakLookahead();
    RefuseNativeCurve(draw, buffer, requested);
    return draw;
  }
  auto base = resolved->hdr_mapping;
  if (pl_cb1_dynamic_mapping(base.mode) && hdr && !hlg && buffer.hasDisplayMetadata &&
      buffer.displayMetadata.has_luminance)
  {
    const auto peak = av_q2d(buffer.displayMetadata.max_luminance);
    if (peak > 0 && peak <= 10000)
      base.dynamic.fallback_peak = peak;
  }
  if (pl_cb1_dynamic_mapping(base.mode) && (base.dynamic.strength || base.dynamic.limit_highlights))
  {
    if (!m_nativeDynamicPeak)
      m_nativeDynamicPeak = std::make_unique<NativeDynamicPeak>();
    const bool lookaheadEligible = circuit == CurveCircuit::Hdr10Native &&
        !scaledProfile && !multipass && !UsesSinglePassConvolution() &&
        m_fps >= 23.9f && m_fps <= 24.1f && buffer.curveSource == StreamHdrType::HDR_TYPE_HDR10 &&
        !buffer.doviMetadata.Size() && SupportsNativePeakLookahead() &&
        window->GetDrm() && window->GetDrm()->IsAmdGpu();
    draw.lookahead = UsePeakLookahead(resolved->lookAhead, lookaheadEligible, PeakLookaheadDepth());
    base.source_peak = m_nativeDynamicPeak->Begin(buffer.informationGeneration, resolved->revision,
        {buffer.sourceSerial, buffer.hdr10PlusCurvePts}, base.dynamic.adaptation_speed,
        draw.lookahead);
    draw.dynamicSample = m_nativeDynamicPeak->WantsSample();
    if (base.mode == PL_CB1_BASE_DYNAMIC_LIBPLACEBO || pl_cb1_dynamic_expansion_mapping(base.mode))
      base.dynamic.scene_average = m_nativeDynamicPeak->AverageNits();
    if (base.mode == PL_CB1_BASE_DYNAMIC_ADAPTIVE_HDR)
      m_nativeDynamicPeak->Adaptive().Advance(base, buffer.hdr10PlusCurvePts / DVD_TIME_BASE);
  }
  else
    m_nativeDynamicPeak.reset();
  if (pl_cb1_dynamic_mapping(base.mode))
    draw.dynamicPeak = {m_nativeDynamicPeak && m_nativeDynamicPeak->Unavailable() ? -1 : base.source_peak,
        base.dynamic.fallback_peak, m_nativeDynamicPeak ? m_nativeDynamicPeak->AverageNits() : 0};
  const auto peakKey = std::hash<float>{}(base.source_peak) ^
      (std::hash<float>{}(base.dynamic.fallback_peak) << 1) ^
      (std::hash<float>{}(base.dynamic.scene_average) << 2);
  const NativeCurveKey key{circuit, resolved->profile_id, resolved->profile_revision,
                           resolved->revision, peakKey,
                           m_nativeDynamicPeak ? m_nativeDynamicPeak->Adaptive().Revision() : 0};
  if (scaledProfile)
  {
    draw.curveId = resolved->profile_id;
    draw.profileRevision = resolved->profile_revision;
    draw.pixelsChanged = resolved->num_points || pl_cb1_processing_active(&resolved->processing) ||
        pl_cb1_hdr_mapping_active(base);
    if (draw.pixelsChanged && window->NativeHDR10PlusTransport())
    {
      // Wait until an ordinary frame clears the previous source's dynamic packet.
      draw.available = false;
      RefuseNativeCurve(draw, buffer, requested);
      return draw;
    }
    if (m_scaledCurveKey != key)
    {
      // Scene changes invalidate the cached pixels without committing a new profile.
      const bool sameProfile = std::get<0>(m_scaledCurveKey) == circuit &&
          std::get<1>(m_scaledCurveKey) == resolved->profile_id &&
          std::get<2>(m_scaledCurveKey) == resolved->profile_revision &&
          std::get<3>(m_scaledCurveKey) == resolved->revision;
      m_scaledRedrawRevision = DVBRIDGE::NextRevision();
      if (!sameProfile)
        m_scaledCurveRevision = m_scaledRedrawRevision;
      m_scaledCurveKey = key;
    }
    draw.resourceRevision = m_scaledCurveRevision;
    draw.redrawRevision = m_scaledRedrawRevision;
    resolved->hdr_mapping = base;
    *scaledProfile = std::move(*resolved);
    return draw;
  }
  if (m_nativeToneCurve)
  {
    if (window->NativeToneCurveWasAccepted(buffer.informationGeneration, std::get<0>(m_nativeCurveKey),
        std::get<1>(m_nativeCurveKey), std::get<2>(m_nativeCurveKey),
        m_nativeToneCurve->ResourceRevision()))
    {
      m_acceptedNativeToneCurve = std::move(m_nativeToneCurve);
      m_acceptedNativeCurveKey = m_nativeCurveKey;
      m_nativeCurveKey = {};
    }
  }

  if (m_acceptedNativeToneCurve && key == m_acceptedNativeCurveKey)
    draw.lut = m_acceptedNativeToneCurve.get();
  else
  {
    if (!m_nativeToneCurve || key != m_nativeCurveKey)
    {
      pl_cb1_luminance_curve profile{};
      profile.revision = resolved->profile_revision;
      profile.count = resolved->num_points;
      profile.processing = &resolved->processing;
      if (m_nativeDynamicPeak && base.mode == PL_CB1_BASE_DYNAMIC_ADAPTIVE_HDR)
        profile.adaptive = m_nativeDynamicPeak->Adaptive().Curve();
      for (unsigned i = 0; i < profile.count; ++i)
      {
        profile.source[i] = resolved->points[i].source_nits;
        profile.output[i] = resolved->points[i].output_nits;
      }
      // Scene updates only replace the video LUT contents. Keep the accepted
      // profile transaction and normal async presentation for the same profile.
      const auto* accepted = m_acceptedNativeToneCurve.get();
      const uint64_t revision = pl_cb1_dynamic_mapping(base.mode) && accepted &&
          std::get<0>(m_acceptedNativeCurveKey) == circuit &&
          std::get<1>(m_acceptedNativeCurveKey) == resolved->profile_id &&
          std::get<2>(m_acceptedNativeCurveKey) == resolved->profile_revision &&
          std::get<3>(m_acceptedNativeCurveKey) == resolved->revision
          ? accepted->ResourceRevision() : DVBRIDGE::NextRevision();
      auto candidate = std::make_unique<NativeToneCurve>(revision);
      if (!candidate->Prepare(format, profile, base))
      {
        draw.available = false;
        RefuseNativeCurve(draw, buffer, requested);
        return draw;
      }
      m_nativeToneCurve = std::move(candidate);
      m_nativeCurveKey = key;
    }
    draw.lut = m_nativeToneCurve.get();
  }
  draw.curveId = resolved->profile_id;
  draw.profileRevision = resolved->profile_revision;
  draw.configRevision = resolved->revision;
  draw.pixelsChanged = !draw.lut->Neutral();
  draw.resourceRevision = draw.lut->ResourceRevision();
  if (draw.pixelsChanged && circuit!=CurveCircuit::Hdr10PlusNative && window->NativeHDR10PlusTransport())
  {
    // An ordinary frame must clear the old VSIF before corrected pixels can reach scanout.
    draw.available = false;
    RefuseNativeCurve(draw, buffer, requested);
    return draw;
  }
  if (draw.pixelsChanged)
    m_nativeCurveDomain = domain;
  return draw;
}
#endif

#ifdef HAVE_DVBRIDGE
bool CLinuxRendererGLES::SelectNativeCurveShader(
    NativeCurveDraw& draw, const CPictureBuffer& buffer,
    Shaders::GLES::BaseYUV2RGBGLSLShader*& shader, float alpha)
{
  if (!draw.pixelsChanged)
    return true;

  const NativeShaderKey key{draw.circuit, draw.curveId, draw.profileRevision,
                            draw.configRevision, draw.resourceRevision};
  const unsigned program = EnsureNativeCurveShader(m_nativeCurveDomain)
      ? m_nativeCurveShader->ProgramHandle() : 0;
  const int limitedBits = m_fullRange ? 0 : CServiceBroker::GetWinSystem()->GetOutputBitDepth();
  if (!program || ((program != m_nativeCurveProgram || m_nativeCurveLimitedBits != limitedBits ||
                    m_linkedNativeCurveKey != key) &&
                   !draw.lut->Link(program, !m_fullRange, limitedBits)))
  {
    draw.available = false;
    RefuseNativeCurve(draw, buffer, draw.curveId);
    return !draw.rejected;
  }
  m_nativeCurveProgram = program;
  m_nativeCurveLimitedBits = limitedBits;
  m_linkedNativeCurveKey = key;
  shader = m_nativeCurveShader.get();
  shader->SetAlpha(alpha);
  shader->SetConvertFullColorRange(m_fullRange);
  return true;
}
#endif

bool CLinuxRendererGLES::RenderSinglePass(int index, int field)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

#ifdef HAVE_DVBRIDGE
  struct EndVideoGpuTrace
  {
    CB1::ToneCurves::NativeDtmGpuTrace* trace{};
    ~EndVideoGpuTrace() { if (trace) trace->End(); }
  } gpuTrace;
  if (CB1::ToneCurves::TracePeakLookahead() && buf.sourceSerial &&
      m_renderSystem->IsExtSupported("GL_EXT_disjoint_timer_query"))
  {
    if (!m_nativeDtmGpuTrace)
      m_nativeDtmGpuTrace = std::make_unique<CB1::ToneCurves::NativeDtmGpuTrace>();
    if (m_nativeDtmGpuTrace->Begin(buf.informationGeneration, buf.sourceSerial))
      gpuTrace.trace = m_nativeDtmGpuTrace.get();
  }
#endif

  CheckVideoParameters(index);
#ifdef HAVE_DVBRIDGE
  auto curveDraw = PrepareNativeCurve(buf, field);
  if (curveDraw && curveDraw->rejected)
    return false;
#endif

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(field);
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  Shaders::GLES::BaseYUV2RGBGLSLShader* pYUVShader;
  if (field != FIELD_FULL)
  {
    pYUVShader = m_pYUVBobShader;
  }
  else
  {
    pYUVShader = m_pYUVProgShader;
  }
#ifdef HAVE_DVBRIDGE
  if (curveDraw && !SelectNativeCurveShader(*curveDraw, buf, pYUVShader, m_nativeCurveAlpha))
    return false;
#endif
  if (!pYUVShader)
  {
#ifdef HAVE_DVBRIDGE
    if (curveDraw)
      AbandonNativeCurveFrame();
#endif
    return false;
  }
  pYUVShader->SetBlack(EffectiveBrightness() * 0.01f - 0.5f);
  pYUVShader->SetContrast(EffectiveContrast() * 0.02f);
  pYUVShader->SetWidth(planes[0].texwidth);
  pYUVShader->SetHeight(planes[0].texheight);
  pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                 buf.hasLightMetadata, buf.lightMetadata);
  pYUVShader->SetToneMapParam(m_videoSettings.m_ToneMapParam);

  if (field == FIELD_TOP)
  {
    pYUVShader->SetField(1);
  }
  else if(field == FIELD_BOT)
  {
    pYUVShader->SetField(0);
  }

  pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
  if (!pYUVShader->Enable())
  {
#ifdef HAVE_DVBRIDGE
    if (curveDraw)
    {
      if (curveDraw->curveId)
        RefuseNativeCurve(*curveDraw, buf, curveDraw->curveId);
      AbandonNativeCurveFrame();
    }
#endif
    return false;
  }
#ifdef HAVE_DVBRIDGE
  if (curveDraw && curveDraw->pixelsChanged)
    curveDraw->lut->Bind();
#endif

  GLubyte idx[4] = {0, 1, 3, 2}; // determines order of triangle strip
  GLfloat m_vert[4][3];
  GLfloat m_tex[3][4][2];

  GLint vertLoc = pYUVShader->GetVertexLoc();
  GLint Yloc = pYUVShader->GetYcoordLoc();
  GLint Uloc = pYUVShader->GetUcoordLoc();
  GLint Vloc = pYUVShader->GetVcoordLoc();

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, 0, m_vert);
  glVertexAttribPointer(Yloc, 2, GL_FLOAT, 0, 0, m_tex[0]);
  glVertexAttribPointer(Uloc, 2, GL_FLOAT, 0, 0, m_tex[1]);
  glVertexAttribPointer(Vloc, 2, GL_FLOAT, 0, 0, m_tex[2]);

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(Yloc);
  glEnableVertexAttribArray(Uloc);
  glEnableVertexAttribArray(Vloc);

  // Setup vertex position values
  for(int i = 0; i < 4; i++)
  {
    m_vert[i][0] = m_rotatedDestCoords[i].x;
    m_vert[i][1] = m_rotatedDestCoords[i].y;
    m_vert[i][2] = 0.0f;// set z to 0
  }

  // Setup texture coordinates
  for (int i = 0; i < 3; i++)
  {
    m_tex[i][0][0] = m_tex[i][3][0] = planes[i].rect.x1;
    m_tex[i][0][1] = m_tex[i][1][1] = planes[i].rect.y1;
    m_tex[i][1][0] = m_tex[i][2][0] = planes[i].rect.x2;
    m_tex[i][2][1] = m_tex[i][3][1] = planes[i].rect.y2;
  }

#ifdef HAVE_DVBRIDGE
  // Fuse only a one-to-one progressive video draw. Every composited,
  // transformed or filtered picture keeps the regular RGBA16 target.
  bool packed = false;
  if (m_hdrFboActive && field == FIELD_FULL && m_textureTarget == GL_TEXTURE_2D &&
      m_fullRange && m_passthroughHDR && !UsesSinglePassConvolution() &&
      buf.hdrType == StreamHdrType::HDR_TYPE_HDR10 && buf.m_srcBits == 10 &&
      pYUVShader == m_pYUVProgShader && pYUVShader->PlainNV12() &&
      (!curveDraw || !curveDraw->pixelsChanged) && planes[1].id == planes[2].id &&
      planes[0].rect == CRect(0, 0, 1, 1) && planes[1].rect == planes[0].rect &&
      planes[2].rect == planes[0].rect && planes[0].texwidth == 2 * planes[1].texwidth &&
      planes[0].texheight == 2 * planes[1].texheight)
  {
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    const int width = planes[0].texwidth;
    const int height = planes[0].texheight;
    if (window && m_vert[0][0] == 0 && m_vert[0][1] == 0 && m_vert[1][0] == width &&
        m_vert[1][1] == 0 && m_vert[2][0] == width && m_vert[2][1] == height &&
        m_vert[3][0] == 0 && m_vert[3][1] == height)
    {
      float center{};
      auto matrix = pYUVShader->CenteredMatrix(center);
      packed = window->DrawNativeHDR10Pair(width, height, matrix.ToRaw(), center);
    }
  }
  if (!packed)
#endif
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
#ifdef HAVE_DVBRIDGE
  const bool curveDrawAccepted = !curveDraw || glGetError() == GL_NO_ERROR;
  if (curveDraw && curveDraw->pixelsChanged)
    curveDraw->lut->Unbind();
#endif

  VerifyGLState();

  pYUVShader->Disable();
  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  glDisableVertexAttribArray(Vloc);

  VerifyGLState();
#ifdef HAVE_DVBRIDGE
  if (curveDraw)
  {
    if (!curveDrawAccepted)
    {
      if (curveDraw->curveId)
        RefuseNativeCurve(*curveDraw, buf, curveDraw->curveId);
      AbandonNativeCurveFrame();
      return false;
    }
    if (curveDraw->pixelsChanged && curveDraw->circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative)
    {
      auto* win=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
      if (!win || !win->CaptureNativePlus(buf.hdr10PlusCurveSource,curveDraw->selectionRevision,
              curveDraw->curveId,curveDraw->profileRevision,buf.hdr10PlusCurvePts,!m_fullRange))
      {
        if (win) win->BlockHDR10PlusCurve(buf.informationGeneration,curveDraw->selectionRevision,42661);
        AbandonNativeCurveFrame();
        return false;
      }
    }
    StageNativeCurve(*curveDraw, buf);
    SampleNativeYuvPeak(*curveDraw, buf);
  }
#endif
  return true;
}

#ifdef HAVE_DVBRIDGE
void CLinuxRendererGLES::SampleNativeYuvPeak(const NativeCurveDraw& draw, const CPictureBuffer& buf)
{
  using namespace CB1::ToneCurves;
  const bool studio = draw.pixelsChanged && NativeStudioPeakRequested();
  if (draw.dynamicSample && draw.lookahead && m_nativePeakLookaheadSlot >= 0 &&
      m_nativeDynamicPeak->WantsLookaheadSample())
  {
    const int slot = m_nativePeakLookaheadSlot;
    const auto& queued = m_buffers[slot];
    const PeakFrame current{buf.sourceSerial, buf.hdr10PlusCurvePts};
    const PeakFrame future{queued.sourceSerial, queued.hdr10PlusCurvePts};
    if (FuturePeakFrame(current, future) && queued.informationGeneration == buf.informationGeneration &&
        queued.curveSource == buf.curveSource && !queued.doviMetadata.Size() &&
        queued.m_srcColSpace == buf.m_srcColSpace && queued.m_srcPrimaries == buf.m_srcPrimaries &&
        queued.m_srcColTransfer == buf.m_srcColTransfer && queued.m_srcBits == buf.m_srcBits &&
        queued.m_srcTextureBits == buf.m_srcTextureBits &&
        queued.m_srcFullRange == buf.m_srcFullRange && !m_nativeDynamicPeak->HasSample(future) &&
        UploadNativePeakTexture(slot))
    {
      ReplayNativeYuvPeak(draw, queued, false);
      AfterRenderHook(slot);
    }
  }
  if (studio || (draw.dynamicSample && m_nativeDynamicPeak->WantsCausalSample()))
    ReplayNativeYuvPeak(draw, buf, studio);
}

void CLinuxRendererGLES::ReplayNativeYuvPeak(const NativeCurveDraw& draw,
                                            const CPictureBuffer& buf,
                                            bool studio)
{
  const auto& planes = buf.fields[FIELD_FULL];
  // Read the original YUV image before the profile and before spatial filtering.
  SampleNativeStudioPeak(draw, buf, [&](const float* projection)
  {
    auto* base = m_pYUVProgShader;
    if (!base)
      return false;
    base->SetBlack(EffectiveBrightness() * 0.01f - 0.5f);
    base->SetContrast(EffectiveContrast() * 0.02f);
    base->SetWidth(planes[0].texwidth);
    base->SetHeight(planes[0].texheight);
    base->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
    base->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                             buf.hasLightMetadata, buf.lightMetadata);
    base->SetToneMapParam(m_videoSettings.m_ToneMapParam);
    base->SetAlpha(1.0f);
    base->SetConvertFullColorRange(m_fullRange);
    base->SetMatrices(projection, glMatrixModview.Get());

    GLint oldVao{}, oldArray{}, oldDither{};
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &oldVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &oldArray);
    glActiveTexture(GL_TEXTURE4);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &oldDither);
    GLint previous[3]{};
    for (unsigned t = 0; t < 3; ++t)
    {
      glActiveTexture(GL_TEXTURE0 + t);
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous[t]);
      glBindTexture(GL_TEXTURE_2D, planes[t].id);
    }
    glActiveTexture(GL_TEXTURE0);
    GLuint vao{}, vbo{};
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    bool ok = vao && vbo && glGetError() == GL_NO_ERROR && base->Enable();
    if (ok)
    {
      struct Vertex
      {
        GLfloat position[3];
        GLfloat tex[3][2];
      };
      Vertex vertices[4];
      constexpr unsigned xSide[4]{0, 1, 0, 1}, ySide[4]{0, 0, 1, 1};
      constexpr unsigned corner[4]{0, 1, 3, 2};
      for (unsigned v = 0; v < 4; ++v)
      {
        const auto& dest = m_rotatedDestCoords[corner[v]];
        vertices[v].position[0] = dest.x;
        vertices[v].position[1] = dest.y;
        vertices[v].position[2] = 0;
        for (unsigned t = 0; t < 3; ++t)
        {
          vertices[v].tex[t][0] = xSide[v] ? planes[t].rect.x2 : planes[t].rect.x1;
          vertices[v].tex[t][1] = ySide[v] ? planes[t].rect.y2 : planes[t].rect.y1;
        }
      }
      glBindVertexArray(vao);
      glBindBuffer(GL_ARRAY_BUFFER, vbo);
      glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
      const GLint attributes[] = {base->GetVertexLoc(), base->GetYcoordLoc(),
                                   base->GetUcoordLoc(), base->GetVcoordLoc()};
      glVertexAttribPointer(attributes[0], 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
      for (unsigned t = 0; t < 3; ++t)
        if (attributes[t + 1] >= 0)
          glVertexAttribPointer(attributes[t + 1], 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
              reinterpret_cast<void*>(offsetof(Vertex, tex) + t * 2 * sizeof(GLfloat)));
      for (const GLint a : attributes)
        if (a >= 0)
          glEnableVertexAttribArray(a);
      // Dither follows the profile stage, not its input.
      glUniform1f(glGetUniformLocation(base->ProgramHandle(), "m_ditherEnabled"), 0.0f);
      glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
      ok = glGetError() == GL_NO_ERROR;
      base->Disable();
    }
    base->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
    glBindVertexArray(oldVao);
    glBindBuffer(GL_ARRAY_BUFFER, oldArray);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &vbo);
    glActiveTexture(GL_TEXTURE4);
    glBindTexture(GL_TEXTURE_2D, oldDither);
    for (unsigned t = 0; t < 3; ++t)
    {
      glActiveTexture(GL_TEXTURE0 + t);
      glBindTexture(GL_TEXTURE_2D, previous[t]);
    }
    glActiveTexture(GL_TEXTURE0);
    return ok;
  }, studio);
}
#endif

bool CLinuxRendererGLES::RenderToFBO(int index, int field, NativeCurveDraw* draw)
{
  CPictureBuffer &buf = m_buffers[index];
  CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[field];

  if (m_reloadShaders)
  {
    m_reloadShaders = false;
    LoadShaders(m_currentField);
  }

  //! @todo Believed dead: every FBO invalidation clears m_bValidated, and
  //! ValidateRenderTarget resets the filter cache so UpdateVideoFilter
  //! recreates the FBO before any multipass render. Kept as a failsafe
  //! against unenumerated invalidation paths.
  if (!m_fbo.fbo.IsValid())
  {
    CLog::Log(LOGWARNING, "GLES: multipass FBO invalid at render time, recreating");

    if (!m_fbo.fbo.Initialize())
    {
      CLog::Log(LOGERROR, "GLES: Error initializing FBO");
      return false;
    }

    // Recreate with the format/type UpdateVideoFilter settled on, so the
    // intermediate FBO keeps the bit depth configured by hqscalerprecision.
    if (!m_fbo.fbo.CreateAndBindToTexture(GL_TEXTURE_2D, m_sourceWidth, m_sourceHeight,
                                          m_intermediateFormat, m_intermediateType, GL_NEAREST))
    {
      CLog::Log(LOGERROR, "GLES: Error creating texture and binding to FBO");
      return false;
    }
  }

  // Y
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(m_textureTarget, planes[0].id);
  VerifyGLState();

  // U
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(m_textureTarget, planes[1].id);
  VerifyGLState();

  // V
  glActiveTexture(GL_TEXTURE2);
  glBindTexture(m_textureTarget, planes[2].id);
  VerifyGLState();

  glActiveTexture(GL_TEXTURE0);
  VerifyGLState();

  Shaders::GLES::BaseYUV2RGBGLSLShader* pYUVShader = m_pYUVProgShader;
  // make sure the yuv shader is loaded and ready to go
  if (!pYUVShader || (!pYUVShader->OK()))
  {
    CLog::Log(LOGERROR, "GLES: YUV shader not active, cannot do multipass render");
    return false;
  }

#ifdef HAVE_DVBRIDGE
  if (draw && !SelectNativeCurveShader(*draw, buf, pYUVShader, 1.0f))
    return false;
#endif

  if (!m_fbo.fbo.BeginRender())
    return false;
  VerifyGLState();

  pYUVShader->SetBlack(EffectiveBrightness() * 0.01f - 0.5f);
  pYUVShader->SetContrast(EffectiveContrast() * 0.02f);
  pYUVShader->SetWidth(planes[0].texwidth);
  pYUVShader->SetHeight(planes[0].texheight);
  pYUVShader->SetColParams(buf.m_srcColSpace, buf.m_srcBits, !buf.m_srcFullRange, buf.m_srcTextureBits);
  pYUVShader->SetDisplayMetadata(buf.hasDisplayMetadata, buf.displayMetadata,
                                 buf.hasLightMetadata, buf.lightMetadata);
  pYUVShader->SetToneMapParam(m_videoSettings.m_ToneMapParam);

  if (field == FIELD_TOP)
  {
    pYUVShader->SetField(1);
  }
  else if(field == FIELD_BOT)
  {
    pYUVShader->SetField(0);
  }

  VerifyGLState();

  glMatrixModview.Push();
  glMatrixModview->LoadIdentity();
  glMatrixModview.Load();

  glMatrixProject.Push();
  glMatrixProject->LoadIdentity();
  glMatrixProject->Ortho2D(0, m_sourceWidth, 0, m_sourceHeight);
  glMatrixProject.Load();

  pYUVShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());

  CRect viewport;
  m_renderSystem->GetViewPort(viewport);
  glViewport(0, 0, m_sourceWidth, m_sourceHeight);
  glScissor(0, 0, m_sourceWidth, m_sourceHeight);

  const bool shaderEnabled = pYUVShader->Enable();
  if (!shaderEnabled)
  {
    CLog::Log(LOGERROR, "GLES: Error enabling YUV shader");
  }

  m_fbo.width  = planes[0].rect.x2 - planes[0].rect.x1;
  m_fbo.height = planes[0].rect.y2 - planes[0].rect.y1;

  if (m_textureTarget == GL_TEXTURE_2D)
  {
    m_fbo.width  *= planes[0].texwidth;
    m_fbo.height *= planes[0].texheight;
  }

  m_fbo.width  *= planes[0].pixpertex_x;
  m_fbo.height *= planes[0].pixpertex_y;

  // 1st Pass to video frame size
  GLubyte idx[4] = {0, 1, 3, 2}; // determines order of triangle strip
  GLfloat vert[4][3];
  GLfloat tex[3][4][2];

  GLint vertLoc = pYUVShader->GetVertexLoc();
  GLint Yloc = pYUVShader->GetYcoordLoc();
  GLint Uloc = pYUVShader->GetUcoordLoc();
  GLint Vloc = pYUVShader->GetVcoordLoc();

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, 0, vert);
  glVertexAttribPointer(Yloc, 2, GL_FLOAT, 0, 0, tex[0]);
  glVertexAttribPointer(Uloc, 2, GL_FLOAT, 0, 0, tex[1]);
  glVertexAttribPointer(Vloc, 2, GL_FLOAT, 0, 0, tex[2]);

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(Yloc);
  glEnableVertexAttribArray(Uloc);
  glEnableVertexAttribArray(Vloc);

  // Setup vertex position values
  // Set vertex coordinates
  vert[0][0] = vert[3][0] = 0.0f;
  vert[0][1] = vert[1][1] = 0.0f;
  vert[1][0] = vert[2][0] = m_fbo.width;
  vert[2][1] = vert[3][1] = m_fbo.height;
  vert[0][2] = vert[1][2] = vert[2][2] = vert[3][2] = 0.0f;

  // Setup texture coordinates
  for (int i = 0; i < 3; i++)
  {
    tex[i][0][0] = tex[i][3][0] = planes[i].rect.x1;
    tex[i][0][1] = tex[i][1][1] = planes[i].rect.y1;
    tex[i][1][0] = tex[i][2][0] = planes[i].rect.x2;
    tex[i][2][1] = tex[i][3][1] = planes[i].rect.y2;
  }

  if (shaderEnabled)
  {
#ifdef HAVE_DVBRIDGE
    if (draw && draw->pixelsChanged)
      draw->lut->Bind();
#endif
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
  }
  const bool drawn = shaderEnabled && glGetError() == GL_NO_ERROR;
#ifdef HAVE_DVBRIDGE
  if (shaderEnabled && draw && draw->pixelsChanged)
    draw->lut->Unbind();
#endif

  VerifyGLState();

  pYUVShader->Disable();

  glMatrixModview.PopLoad();
  glMatrixProject.PopLoad();

  VerifyGLState();

  glDisableVertexAttribArray(vertLoc);
  glDisableVertexAttribArray(Yloc);
  glDisableVertexAttribArray(Uloc);
  glDisableVertexAttribArray(Vloc);

  m_renderSystem->SetViewPort(viewport);

  m_fbo.fbo.EndRender();
#ifdef HAVE_DVBRIDGE
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()))
    window->BindNativePascalHDRFramebuffer();
#endif

  VerifyGLState();
  return drawn;
}

#ifdef HAVE_DVBRIDGE
bool CLinuxRendererGLES::RunRCAS()
{
  const int width = static_cast<int>(std::lround(m_destRect.Width()));
  const int height = static_cast<int>(std::lround(m_destRect.Height()));
  if (!m_rcasInput.IsBound() || m_rcasWidth != width || m_rcasHeight != height)
  {
    GLint draw, read;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    m_rcasInput.Cleanup();
    const bool allocated = m_rcasInput.Initialize() &&
        m_rcasInput.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, GL_RGBA16F,
                                           GL_HALF_FLOAT, GL_NEAREST);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    if (!allocated)
      return false;
    m_rcasWidth = width;
    m_rcasHeight = height;
  }
  if (!m_rcasShader)
  {
    auto shader = std::make_unique<FSR1FilterShader>(true);
    if (!shader->CompileAndLink())
      return false;
    m_rcasShader = std::move(shader);
  }

  GLint draw, read, viewport[4];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_VIEWPORT, viewport);
  if (!m_rcasInput.BeginRender())
    return false;
  const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
  glDisable(GL_SCISSOR_TEST);
  glViewport(0, 0, width, height);
  glActiveTexture(GL_TEXTURE0);
  m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, GL_NEAREST);
  auto* easu = static_cast<FSR1FilterShader*>(m_pVideoFilterShader);
  easu->SetSourceTexture(0);
  easu->SetWidth(m_sourceWidth);
  easu->SetHeight(m_sourceHeight);
  easu->SetInputSize(m_fbo.width, m_fbo.height);
  easu->SetAlpha(1.f);
  constexpr GLfloat identity[16] = {1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
  easu->SetMatrices(identity, identity);
  const bool ready = easu->Enable();
  if (ready)
  {
    const GLfloat vert[] = {-1,-1,1,-1,-1,1,1,1};
    const GLfloat u = m_fbo.width / m_sourceWidth;
    const GLfloat v = m_fbo.height / m_sourceHeight;
    const GLfloat tex[] = {0,0,u,0,0,v,u,v};
    const GLint position = easu->GetVertexLoc();
    const GLint coord = easu->GetcoordLoc();
    glVertexAttribPointer(position, 2, GL_FLOAT, 0, 0, vert);
    glVertexAttribPointer(coord, 2, GL_FLOAT, 0, 0, tex);
    glEnableVertexAttribArray(position);
    glEnableVertexAttribArray(coord);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray(position);
    glDisableVertexAttribArray(coord);
    easu->Disable();
  }
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  return ready;
}
#endif

bool CLinuxRendererGLES::RenderFromFBO()
{
  auto* filterShader = m_pVideoFilterShader;
  bool sharpened = false;
#ifdef HAVE_DVBRIDGE
  sharpened = m_scalingMethod == VS_SCALINGMETHOD_FSR1_RCAS && RunRCAS();
  if (sharpened)
    filterShader = m_rcasShader.get();
  else if (m_scalingMethod == VS_SCALINGMETHOD_FSR1_RCAS)
    m_scalingMethod = VS_SCALINGMETHOD_FSR1;
#endif
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_fbo.fbo.Texture());
  VerifyGLState();

  // Use regular normalized texture coordinates

  // 2nd Pass to screen size with optional video filter

  if (filterShader)
  {
    GLint filter;
    if (!filterShader->GetTextureFilter(filter))
    {
      filter = m_scalingMethod == VS_SCALINGMETHOD_NEAREST ? GL_NEAREST : GL_LINEAR;
    }

#ifdef HAVE_DVBRIDGE
    if (sharpened)
      m_rcasInput.SetFiltering(GL_TEXTURE_2D, filter);
    else
#endif
      m_fbo.fbo.SetFiltering(GL_TEXTURE_2D, filter);
    filterShader->SetSourceTexture(0);
    int sampleWidth = m_sourceWidth, sampleHeight = m_sourceHeight;
#ifdef HAVE_DVBRIDGE
    if (sharpened)
    {
      sampleWidth = m_rcasWidth;
      sampleHeight = m_rcasHeight;
    }
#endif
    filterShader->SetWidth(sampleWidth);
    filterShader->SetHeight(sampleHeight);
    if (m_scalingMethod == VS_SCALINGMETHOD_FSR1)
      static_cast<FSR1FilterShader*>(filterShader)->SetInputSize(m_fbo.width, m_fbo.height);
    filterShader->SetAlpha(1.0f);
    filterShader->SetMatrices(glMatrixProject.Get(), glMatrixModview.Get());
    if (!filterShader->Enable())
    {
      glBindTexture(GL_TEXTURE_2D, 0);
      return false;
    }
  }
  else
  {
    glBindTexture(GL_TEXTURE_2D, 0);
    return false;
  }

  VerifyGLState();

  float imgwidth = sharpened ? 1.f : m_fbo.width / m_sourceWidth;
  float imgheight = sharpened ? 1.f : m_fbo.height / m_sourceHeight;

  GLubyte idx[4] = {0, 1, 3, 2}; // determines order of triangle strip
  GLfloat vert[4][3];
  GLfloat tex[4][2];

  GLint vertLoc = filterShader->GetVertexLoc();
  GLint loc = filterShader->GetcoordLoc();

  glVertexAttribPointer(vertLoc, 3, GL_FLOAT, 0, 0, vert);
  glVertexAttribPointer(loc, 2, GL_FLOAT, 0, 0, tex);

  glEnableVertexAttribArray(vertLoc);
  glEnableVertexAttribArray(loc);

  // Setup vertex position values
  for(int i = 0; i < 4; i++)
  {
    vert[i][0] = m_rotatedDestCoords[i].x;
    vert[i][1] = m_rotatedDestCoords[i].y;
    vert[i][2] = 0.0f; // set z to 0
  }

  // Setup texture coordinates
  tex[0][0] = tex[3][0] = 0.0f;
  tex[0][1] = tex[1][1] = 0.0f;
  tex[1][0] = tex[2][0] = imgwidth;
  tex[2][1] = tex[3][1] = imgheight;

  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
  const bool drawn = glGetError() == GL_NO_ERROR;

  glDisableVertexAttribArray(loc);
  glDisableVertexAttribArray(vertLoc);

  VerifyGLState();

  if (filterShader)
  {
    filterShader->Disable();
  }

  VerifyGLState();

  glBindTexture(GL_TEXTURE_2D, 0);
  VerifyGLState();
  return drawn;
}

//********************************************************************************************************/
// YUV texture creation, deletion, copying + clearing
//********************************************************************************************************/
bool CLinuxRendererGLES::UploadPlanarYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  bool useRedTextures = im->bpp == 2 || buf.cb1PlanarRed;
#ifdef CB1_HAS_HDR10_AI
  useRedTextures |= m_planarRed8;
#endif
  if (useRedTextures)
  {
    LoadPlane(buf.fields[FIELD_FULL][0], GL_RED, im->width, im->height, im->stride[0], im->bpp,
              im->plane[0]);

    LoadPlane(buf.fields[FIELD_FULL][1], GL_RED, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[1], im->bpp, im->plane[1]);

    LoadPlane(buf.fields[FIELD_FULL][2], GL_RED, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[2], im->bpp, im->plane[2]);
  }
  else
  {
    LoadPlane(buf.fields[FIELD_FULL][0], GL_LUMINANCE, im->width, im->height, im->stride[0],
              im->bpp, im->plane[0]);
    LoadPlane(buf.fields[FIELD_FULL][1], GL_LUMINANCE, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[1], im->bpp, im->plane[1]);
    LoadPlane(buf.fields[FIELD_FULL][2], GL_ALPHA, im->width >> im->cshift_x,
              im->height >> im->cshift_y, im->stride[2], im->bpp, im->plane[2]);
  }

  VerifyGLState();

  return true;
}

void CLinuxRendererGLES::DeletePlanarYUVTexture(int index)
{
  YuvImage &im = m_buffers[index].image;

  if (m_buffers[index].fields[FIELD_FULL][0].id == 0)
  {
    return;
  }

  // finish up all textures, and delete them
  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < YuvImage::MAX_PLANES; p++)
    {
      if (m_buffers[index].fields[f][p].id)
      {
        if (glIsTexture(m_buffers[index].fields[f][p].id))
        {
          glDeleteTextures(1, &m_buffers[index].fields[f][p].id);
        }

        m_buffers[index].fields[f][p].id = 0;
      }
    }
  }

  for(int p = 0; p < YuvImage::MAX_PLANES; p++)
  {
    im.plane[p] = nullptr;
  }
}

bool CLinuxRendererGLES::CreatePlanarYUVTexture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  unsigned p;
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  DeletePlanarYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;

  // Chroma subsampling derived from libavutil's pixdesc API. Works for any
  // planar YUV pix_fmt (4:2:0 / 4:2:2 / 4:4:4) without per-format checks.
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(m_format);
  im.cshift_x = desc ? desc->log2_chroma_w : 1;
  im.cshift_y = desc ? desc->log2_chroma_h : 1;

  buf.m_srcTextureBits = desc ? desc->comp[0].depth : 8;
  im.bpp = (buf.m_srcTextureBits > 8) ? 2 : 1;

#ifdef HAVE_DVBRIDGE
  unsigned int major = 0, minor = 0;
  m_renderSystem->GetRenderVersion(major,minor);
  buf.cb1PlanarRed = im.bpp == 1 && major >= 3 && im.cshift_x == 1 && im.cshift_y == 1 &&
      dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
          CServiceBroker::GetWinSystem()) != nullptr;
#endif

  im.stride[0] = im.bpp * im.width;
  im.stride[1] = im.bpp * (im.width >> im.cshift_x);
  im.stride[2] = im.bpp * (im.width >> im.cshift_x);

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = im.stride[1] * (im.height >> im.cshift_y);
  im.planesize[2] = im.stride[2] * (im.height >> im.cshift_y);

  for (int i = 0; i < 3; i++)
  {
    im.plane[i] = nullptr; // will be set in UploadTexture()
  }

  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(p = 0; p < YuvImage::MAX_PLANES; p++)
    {
      if (!glIsTexture(m_buffers[index].fields[f][p].id))
      {
        glGenTextures(1, &m_buffers[index].fields[f][p].id);
        VerifyGLState();
      }
    }
  }

  bool redPlanes = buf.cb1PlanarRed;
#ifdef CB1_HAS_HDR10_AI
  redPlanes |= m_planarRed8;
#endif

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT ; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = m_buffers[index].fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[2].texheight = planes[0].texheight >> im.cshift_y;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 3; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
      {
        continue;
      }

      glBindTexture(m_textureTarget, plane.id);

      if (im.bpp == 2)
      {
#if defined(GL_R16_EXT)
        glTexImage2D(m_textureTarget, 0, GL_R16_EXT, plane.texwidth, plane.texheight, 0, GL_RED,
                     GL_UNSIGNED_SHORT, nullptr);
#else
        CLog::Log(LOGERROR, "GLES: GL_R16_EXT undefined; cannot render >8-bit YUV");
        return false;
#endif
      }
      else if (redPlanes)
      {
        glTexImage2D(m_textureTarget, 0, GL_R8, plane.texwidth, plane.texheight, 0, GL_RED,
                     GL_UNSIGNED_BYTE, nullptr);
        // Kodi's legacy shaders read U from green and V from alpha. Keep
        // red available for the engine's single-channel plane imports.
        if (p != 0)
          glTexParameteri(m_textureTarget, p == 1 ? GL_TEXTURE_SWIZZLE_G : GL_TEXTURE_SWIZZLE_A,
                          GL_RED);
      }
      else
      {
        GLint format;
        if (p == 2) // V plane needs an alpha texture
          format = GL_ALPHA;
        else
          format = GL_LUMINANCE;

        glTexImage2D(m_textureTarget, 0, format, plane.texwidth, plane.texheight, 0, format,
                     GL_UNSIGNED_BYTE, nullptr);
      }

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }
  return true;
}

//********************************************************************************************************
// NV12 Texture loading, creation and deletion
//********************************************************************************************************
bool CLinuxRendererGLES::UploadNV12Texture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  bool deinterlacing;
  if (m_currentField == FIELD_FULL)
  {
    deinterlacing = false;
  }
  else
  {
    deinterlacing = true;
  }

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, im->bpp);

  if (deinterlacing)
  {
    // Load Odd Y field
    LoadPlane(buf.fields[FIELD_TOP][0] , GL_LUMINANCE,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0]);

    // Load Even Y field
    LoadPlane(buf.fields[FIELD_BOT][0], GL_LUMINANCE,
              im->width, im->height >> 1,
              im->stride[0]*2, im->bpp, im->plane[0] + im->stride[0]) ;

    // Load Odd UV Fields
    LoadPlane(buf.fields[FIELD_TOP][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1]);

    // Load Even UV Fields
    LoadPlane(buf.fields[FIELD_BOT][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> (im->cshift_y + 1),
              im->stride[1]*2, im->bpp, im->plane[1] + im->stride[1]);

  }
  else
  {
    // Load Y plane
    LoadPlane(buf. fields[FIELD_FULL][0], GL_LUMINANCE,
              im->width, im->height,
              im->stride[0], im->bpp, im->plane[0]);

    // Load UV plane
    LoadPlane(buf.fields[FIELD_FULL][1], GL_LUMINANCE_ALPHA,
              im->width >> im->cshift_x, im->height >> im->cshift_y,
              im->stride[1], im->bpp, im->plane[1]);
  }

  VerifyGLState();

  return true;
}

bool CLinuxRendererGLES::CreateNV12Texture(int index)
{
  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;

  // Delete any old texture
  DeleteNV12Texture(index);

  im.height = m_sourceHeight;
  im.width  = m_sourceWidth;
  im.cshift_x = 1;
  im.cshift_y = 1;
  im.bpp = 1;

  im.stride[0] = im.width;
  im.stride[1] = im.width;
  im.stride[2] = 0;

  im.plane[0] = nullptr;
  im.plane[1] = nullptr;
  im.plane[2] = nullptr;

  // Y plane
  im.planesize[0] = im.stride[0] * im.height;
  // packed UV plane
  im.planesize[1] = im.stride[1] * im.height / 2;
  // third plane is not used
  im.planesize[2] = 0;

  for (int i = 0; i < 2; i++)
  {
    im.plane[i] = nullptr; // will be set in UploadTexture()
  }

  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < 2; p++)
    {
      if (!glIsTexture(buf.fields[f][p].id))
      {
        glGenTextures(1, &buf.fields[f][p].id);
        VerifyGLState();
      }
    }

    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane (&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth  = im.width;
    planes[0].texheight = im.height >> fieldshift;

    planes[1].texwidth  = planes[0].texwidth  >> im.cshift_x;
    planes[1].texheight = planes[0].texheight >> im.cshift_y;
    planes[2].texwidth  = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 1;
      planes[p].pixpertex_y = 1;
    }

    for(int p = 0; p < 2; p++)
    {
      CYuvPlane &plane = planes[p];
      if (plane.texwidth * plane.texheight == 0)
      {
        continue;
      }

      glBindTexture(m_textureTarget, plane.id);

      if (p == 1)
      {
        glTexImage2D(m_textureTarget, 0, GL_LUMINANCE_ALPHA, plane.texwidth, plane.texheight, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, nullptr);
      }
      else
      {
        glTexImage2D(m_textureTarget, 0, GL_LUMINANCE, plane.texwidth, plane.texheight, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, nullptr);
      }

      glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      VerifyGLState();
    }
  }

  return true;
}

void CLinuxRendererGLES::DeleteNV12Texture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage &im = buf.image;

  if (buf.fields[FIELD_FULL][0].id == 0)
  {
    return;
  }

  // finish up all textures, and delete them
  for(int f = 0; f < MAX_FIELDS; f++)
  {
    for(int p = 0; p < 2; p++)
    {
      if (buf.fields[f][p].id)
      {
        if (glIsTexture(buf.fields[f][p].id))
        {
          glDeleteTextures(1, &buf.fields[f][p].id);
        }

        buf.fields[f][p].id = 0;
      }
    }

    buf.fields[f][2].id = 0;
  }

  for(int p = 0; p < 2; p++)
  {
    im.plane[p] = nullptr;
  }
}

//********************************************************************************************************
// YUV422 packed Texture creation, deletion, copying + clearing
//********************************************************************************************************
bool CLinuxRendererGLES::UploadPackedYUVTexture(int source)
{
  CPictureBuffer& buf = m_buffers[source];
  YuvImage* im = &buf.image;

  VerifyGLState();

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  // Load YUYV plane
  LoadPlane(buf.fields[FIELD_FULL][0], GL_BGRA_EXT, im->width / 2, im->height, im->stride[0],
            im->bpp, im->plane[0]);

  VerifyGLState();

  return true;
}

void CLinuxRendererGLES::DeletePackedYUVTexture(int index)
{
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  if (buf.fields[FIELD_FULL][0].id == 0)
    return;

  // finish up all textures, and delete them
  for (int f = 0; f < MAX_FIELDS; f++)
  {
    if (buf.fields[f][0].id)
    {
      if (glIsTexture(buf.fields[f][0].id))
      {
        glDeleteTextures(1, &buf.fields[f][0].id);
      }
      buf.fields[f][0].id = 0;
    }
    buf.fields[f][1].id = 0;
    buf.fields[f][2].id = 0;
  }

  im.plane[0] = nullptr;
}

bool CLinuxRendererGLES::CreatePackedYUVTexture(int index)
{
  if (!CGLExtensions::IsExtensionSupported(CGLExtensions::EXT_texture_format_BGRA8888))
  {
    CLog::Log(LOGERROR, "CLinuxRendererGLES::CreatePackedYUVTexture - "
                        "GL_EXT_texture_format_BGRA8888 not supported");
    return false;
  }

  // since we also want the field textures, pitch must be texture aligned
  CPictureBuffer& buf = m_buffers[index];
  YuvImage& im = buf.image;

  // Delete any old texture
  DeletePackedYUVTexture(index);

  im.height = m_sourceHeight;
  im.width = m_sourceWidth;
  im.cshift_x = 0;
  im.cshift_y = 0;
  im.bpp = 1;

  im.stride[0] = im.width * 2;
  im.stride[1] = 0;
  im.stride[2] = 0;

  im.planesize[0] = im.stride[0] * im.height;
  im.planesize[1] = 0;
  im.planesize[2] = 0;

  im.plane[0] = nullptr; // will be set in UploadTexture()
  im.plane[1] = nullptr;
  im.plane[2] = nullptr;

  for (int f = 0; f < MAX_FIELDS; f++)
  {
    if (!glIsTexture(buf.fields[f][0].id))
    {
      glGenTextures(1, &buf.fields[f][0].id);
      VerifyGLState();
    }
    buf.fields[f][1].id = buf.fields[f][0].id;
    buf.fields[f][2].id = buf.fields[f][1].id;
  }

  // YUV
  for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
  {
    int fieldshift = (f == FIELD_FULL) ? 0 : 1;
    CYuvPlane(&planes)[YuvImage::MAX_PLANES] = buf.fields[f];

    planes[0].texwidth = im.width / 2;
    planes[0].texheight = im.height >> fieldshift;
    planes[1].texwidth = planes[0].texwidth;
    planes[1].texheight = planes[0].texheight;
    planes[2].texwidth = planes[1].texwidth;
    planes[2].texheight = planes[1].texheight;

    for (int p = 0; p < 3; p++)
    {
      planes[p].pixpertex_x = 2;
      planes[p].pixpertex_y = 1;
    }

    CYuvPlane& plane = planes[0];
    if (plane.texwidth * plane.texheight == 0)
      continue;

    glBindTexture(m_textureTarget, plane.id);

    glTexImage2D(m_textureTarget, 0, GL_RGBA, plane.texwidth, plane.texheight, 0, GL_BGRA_EXT,
                 GL_UNSIGNED_BYTE, NULL);

    glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(m_textureTarget, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    VerifyGLState();
  }

  return true;
}

//********************************************************************************************************
// SurfaceTexture creation, deletion, copying + clearing
//********************************************************************************************************
void CLinuxRendererGLES::SetTextureFilter(GLenum method)
{
  for (int i = 0; i < m_NumYUVBuffers; i++)
  {
    CPictureBuffer& buf = m_buffers[i];

    for (int f = FIELD_FULL; f <= FIELD_BOT; f++)
    {
      for (int p = 0; p < 3; p++)
      {
        if(glIsTexture(buf.fields[f][p].id))
        {
          glBindTexture(m_textureTarget, buf.fields[f][p].id);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MIN_FILTER, method);
          glTexParameteri(m_textureTarget, GL_TEXTURE_MAG_FILTER, method);
          VerifyGLState();
        }
      }
    }
  }
}

bool CLinuxRendererGLES::Supports(ERENDERFEATURE feature) const
{
  if (feature == RENDERFEATURE_GAMMA ||
      feature == RENDERFEATURE_NOISE ||
      feature == RENDERFEATURE_SHARPNESS ||
      feature == RENDERFEATURE_NONLINSTRETCH)
  {
    return false;
  }

  if (feature == RENDERFEATURE_STRETCH ||
      feature == RENDERFEATURE_ZOOM ||
      feature == RENDERFEATURE_VERTICAL_SHIFT ||
      feature == RENDERFEATURE_PIXEL_RATIO ||
      feature == RENDERFEATURE_POSTPROCESS ||
      feature == RENDERFEATURE_ROTATION ||
      feature == RENDERFEATURE_BRIGHTNESS ||
      feature == RENDERFEATURE_CONTRAST ||
      feature == RENDERFEATURE_TONEMAP)
  {
    return true;
  }

  return false;
}

bool CLinuxRendererGLES::SupportsMultiPassRendering()
{
  return true;
}

float CLinuxRendererGLES::ScalingAboveThreshold() const
{
  // Empty until ManageRenderArea has run, then the per-eye crop of a stereo source
  CRect source = m_sourceRect.IsEmpty() ? CRect(0, 0, m_sourceWidth, m_sourceHeight) : m_sourceRect;
  float scaleX = m_destRect.Width() / source.Width();
  float scaleY = m_destRect.Height() / source.Height();
  float scaleFactor = (scaleX + scaleY) / 2.0f;
  float scalePercent = fabs(1.0f - scaleFactor) * 100;
  int minScale = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_VIDEOPLAYER_HQSCALERS);

  if (scalePercent < minScale)
    return 0.0f;

  // < 1.0 = downscale, > 1.0 = upscale
  return scaleFactor;
}

bool CLinuxRendererGLES::Supports(ESCALINGMETHOD method) const
{
  // nearest neighbor doesn't work on YUY2 and UYVY
  if (method == VS_SCALINGMETHOD_NEAREST && m_format != AV_PIX_FMT_YUYV422 &&
      m_format != AV_PIX_FMT_UYVY422)
  {
    return true;
  }

  if (method == VS_SCALINGMETHOD_LINEAR || method == VS_SCALINGMETHOD_AUTO)
  {
    return true;
  }

#ifdef HAVE_DVBRIDGE
  if (KODI::VIDEO::UPSCALER::UsesFSR1(method))
    return (m_renderMethod & RENDER_GLSL) && !m_renderOrientation &&
           m_currentField == FIELD_FULL &&
           KODI::VIDEO::UPSCALER::Enlarges(m_sourceRect.Width(), m_sourceRect.Height(),
                                         m_destRect.Width(), m_destRect.Height());
#endif

  if (method == VS_SCALINGMETHOD_CUBIC_B_SPLINE ||
      method == VS_SCALINGMETHOD_CUBIC_MITCHELL ||
      method == VS_SCALINGMETHOD_CUBIC_CATMULL ||
      method == VS_SCALINGMETHOD_CUBIC_0_075 ||
      method == VS_SCALINGMETHOD_CUBIC_0_1 ||
      method == VS_SCALINGMETHOD_LANCZOS2 ||
      method == VS_SCALINGMETHOD_SPLINE36_FAST ||
      method == VS_SCALINGMETHOD_LANCZOS3_FAST ||
      method == VS_SCALINGMETHOD_SPLINE36 ||
      method == VS_SCALINGMETHOD_LANCZOS3)
  {
    // if scaling is below level, avoid hq scaling
    if (ScalingAboveThreshold() == 0.0f)
      return false;

    if (m_renderMethod & RENDER_GLSL)
    {
      return true;
    }
  }

  return false;
}

CRenderInfo CLinuxRendererGLES::GetRenderInfo()
{
  CRenderInfo info;
#ifdef CB1_HAS_HDR10_AI
  info.max_buffer_size = m_softwareAIBuffers;
#else
  info.max_buffer_size = NUM_BUFFERS;
#endif

  return info;
}

bool CLinuxRendererGLES::IsGuiLayer()
{
  return !m_hdrFboActive && !CServiceBroker::GetWinSystem()->UsesNativeSDRBT2020();
}

#ifdef HAVE_DVBRIDGE
void CLinuxRendererGLES::UpdateVideoRenderLayer()
{
  if (!m_pendingHdrFbo && (!m_hdrFboActive || m_dvRequested))
    return;
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (!window)
    return;
  if (m_pendingHdrFbo)
  {
    const auto& picture = m_buffers[m_iYUVRenderBuffer].doviSourcePicture;
    if (!picture || (picture->doviSourceInfo.informationGeneration &&
                     picture->doviSourceInfo.informationGeneration !=
                         CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration()))
      m_pendingHdrFbo.reset();
  }
  // A refused or cancelled ordinary handoff must not preserve the old late pass.
  const bool target = m_pendingHdrFbo.value_or(
      m_hdrFboActive && (m_dvRequested || window->IsHdrComposite()));
  if (m_hdrFboActive == target)
    return;
  m_hdrFboActive = target;
  window->InvalidateGuiComposite();
}
#endif

void CLinuxRendererGLES::CheckVideoParameters(int index)
{
  const CPictureBuffer& buf = m_buffers[index];
  const ETONEMAPMETHOD& toneMapMethod = m_videoSettings.m_ToneMapMethod;
  const bool wide = CServiceBroker::GetWinSystem()->UsesNativeSDRBT2020();
  if (wide != m_shaderSDRBT2020)
  {
    m_shaderSDRBT2020 = wide;
    m_reloadShaders = true;
  }

  if (buf.m_srcPrimaries != m_srcPrimaries)
  {
    m_srcPrimaries = buf.m_srcPrimaries;
    m_reloadShaders = true;
  }

  bool toneMap = false;
  const bool streamIsHDRPQ =
      (buf.m_srcColTransfer == AVCOL_TRC_SMPTE2084 && buf.m_srcPrimaries == AVCOL_PRI_BT2020);

  if (streamIsHDRPQ && !m_passthroughHDR && toneMapMethod != VS_TONEMAPMETHOD_OFF)
  {
    toneMap = true;
  }

  if (toneMap != m_toneMap || toneMapMethod != m_toneMapMethod)
  {
    m_reloadShaders = true;

    //! @todo HACK for #28468; clean up properly in Piers beta 2
    if (toneMap != m_toneMap)
    {
      VideoPicture tmp{};
      tmp.color_space = toneMap ? AVCOL_SPC_BT709 : buf.m_srcColSpace;
      tmp.color_transfer = toneMap ? AVCOL_TRC_BT709 : buf.m_srcColTransfer;
      tmp.color_primaries = toneMap ? AVCOL_PRI_BT709 : buf.m_srcPrimaries;
      tmp.iWidth = m_sourceWidth;
      tmp.iHeight = m_sourceHeight;
      // Keep Adaptive on the format already selected for this source depth.
      tmp.colorBits = buf.m_srcBits;
      CServiceBroker::GetWinSystem()->SetColorimetry(&tmp, true);
    }

    m_toneMap = toneMap;
    m_toneMapMethod = toneMapMethod;
  }
}
