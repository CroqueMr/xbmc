/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbmGLESContext.h"
#ifdef HAVE_DVBRIDGE
#include "MenuSubtitle.h"
#endif
#include "SDROutputGamut.h"
#include "ServiceBroker.h"
#include "utils/DVBridgeDiagnosticLog.h"
#include "cores/DataCacheCore.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "cores/VideoSourceSideData.h"
#include "cores/VideoPlayer/DVDCodecs/Video/HDR10SourceType.h"
#include "cores/VideoPlayer/DVDCodecs/Video/SDRSourceType.h"
#ifdef CB1_HAS_HDR10_AI
#include "cores/VideoPlayer/VideoRenderers/GeneratedCurveAdmission.h"
#endif
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackNotification.h"
#endif

#include "OptionalsReg.h"
#include "ServiceBroker.h"
#include "cores/RetroPlayer/process/gbm/RPProcessInfoGbm.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererDMAOpenGLES.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererFBO.h"
#include "cores/RetroPlayer/rendering/VideoRenderers/RPRendererOpenGLES.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecDRMPRIME.h"
#include "cores/VideoPlayer/Process/gbm/ProcessInfoGBM.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererDRMPRIME.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/RendererDRMPRIMEGLES.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGLES.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/gles/GuiCompositeShaderGLES.h"
#include "rendering/gles/ScreenshotSurfaceGLES.h"

extern "C"
{
#include <libavutil/pixfmt.h>
#ifdef HAVE_DVBRIDGE
#include "dvbridge_placebo.h"
#include "cb1_hdr10plus.h"
#include "cb1_hdr10plus_analysis.h"
#include "cb1_hdr10_expert.h"
#endif
}
#include "utils/BufferObjectFactory.h"
#include "utils/DMAHeapBufferObject.h"
#include "utils/DumbBufferObject.h"
#include "utils/GBMBufferObject.h"
#include "utils/UDMABufferObject.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"
#include "windowing/GraphicContext.h"
#include "drm/DRMAtomic.h"
#include "settings/DisplaySettings.h"

#include <mutex>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <ctime>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <bit>
#include <cstring>
#include <unistd.h>
#ifdef HAVE_DVBRIDGE
#include "DVBridgeCapture.h"
#include "rendering/capture/CaptureTypes.h"
#include <fstream>
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/IDirtyRegionSolver.h"
#include "rendering/capture/CaptureService.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/CB1ToneCurveRuntime.h"
#include "cores/VideoPlayer/CB1ToneCurveChoices.h"
#include <tuple>
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVStreamTelemetry.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#endif

#include <gbm.h>

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

#ifdef HAVE_DVBRIDGE
#ifdef CB1_HAS_HDR10_AI
bool CWinSystemGbmGLESContext::GeneratedFirstDraw() const
{
  return m_generatedOwner && !m_generatedPhysical &&
         DVBRIDGE::AwaitingCurveSwitch(m_generatedOwner->revision) &&
         m_generatedOwner->generation ==
             CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration();
}

bool CWinSystemGbmGLESContext::GeneratedSegmentClock() const
{
  if (!m_generatedOwner || !m_generatedPhysical ||
      !CB1AsyncAvailable() || !DVBRIDGE::GeneratedProbationAsync(*m_generatedOwner, m_generatedQualified))
    return false;

  const float refresh = m_DRM->GetCurrentMode().fRefreshRate;
  const float fps = CServiceBroker::GetDataCacheCore().GetVideoFps();
  return refresh >= 10.0f && std::abs(fps - refresh) < 0.001f * refresh;
}
#endif

float CWinSystemGbmGLESContext::GetDisplayLatency()
{
#ifdef CB1_HAS_HDR10_AI
  // A drained segment restarts with a synchronous page and no queued successor.
  if (GeneratedSegmentClock())
  {
    if (!CB1AsyncPlayback())
      return 0.0f;
    return (GeneratedPageQueued() ? 2000.0f : 1000.0f) / m_DRM->GetCurrentMode().fRefreshRate;
  }
#endif
  // Native policy changes commit synchronously without changing the configured queue depth.
  // An open GUI does the same to a picture converted to HDR10.
  const auto mode = m_dvSelection.policy.mode;
  const bool authored = CB1AsyncAvailable() && !m_dvBridge->Advanced() &&
      (m_hdrConversion ? mode == DVBRIDGE_MODE_HDR10_BASIC
                       : mode == DVBRIDGE_MODE_STANDARD || dvbridge_mode_native_reference(mode));
  const auto context = authored ? m_dvBridge->GetContext() : nullptr;
  if (CB1AsyncPlayback() || (context && context->AsyncPreparationConfigured()))
  {
    const float refresh = m_DRM->GetCurrentMode().fRefreshRate;
    const float fps = CServiceBroker::GetDataCacheCore().GetVideoFps();
    if (refresh >= 10.0f)
    {
      const float sourceInterval =
          1000.0f / (std::isfinite(fps) && fps >= 10.0f ? std::min(fps, refresh) : refresh);
      // CPU packing keeps one ready successor in addition to the normal preparation lead.
      return 1000.0f / refresh + sourceInterval * (m_dvBridge->PlayerLedCpuReserve() ? 2.0f : 1.0f);
    }
  }
  return CWinSystemGbmEGLContext::GetDisplayLatency();
}

bool CWinSystemGbmGLESContext::CB1AdaptiveScanout() const
{
  return m_dvState.Captured() && m_dvSelection.policy.mode == DVBRIDGE_MODE_ENHANCED_DV &&
      m_dvContext && m_dvContext->AsyncPreparationConfigured();
}

std::optional<double> CWinSystemGbmGLESContext::CB1PresentationAge() const
{
  if (!CB1AsyncPlayback()) return std::nullopt;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const uint64_t completed = drm ? drm->CB1PresentationTime() : 0;
  const double refresh = m_DRM->GetCurrentMode().fRefreshRate;
  timespec now{};
  if (!completed || !std::isfinite(refresh) || refresh < 10 ||
      clock_gettime(CLOCK_MONOTONIC, &now) != 0)
    return std::nullopt;
  const double nowNs = static_cast<double>(now.tv_sec) * 1e9 + now.tv_nsec;
  const double age = (nowNs - completed) / 1000;
  const double period = 1e6 / refresh;
  const double fps = CServiceBroker::GetDataCacheCore().GetVideoFps();
  const double sourcePeriod = std::isfinite(fps) && fps >= 10 ?
      std::max(period, 1e6 / fps) : period;
  // Keep one proven completion as the CPU crosses its estimated vblank timestamp.
  if (age < -period || age > 1.25 * sourcePeriod) return std::nullopt;
  return age;
}

std::optional<std::pair<double, uint64_t>> CWinSystemGbmGLESContext::CB1PresentedPicture() const
{
  if (!CB1AsyncPlayback()) return std::nullopt;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->CB1PresentationTime()) return std::nullopt;
  return std::make_pair(drm->CB1PresentationPts(), drm->CB1PresentationTime());
}
#endif

CWinSystemGbmGLESContext::CWinSystemGbmGLESContext()
  : CWinSystemGbmEGLContext(EGL_PLATFORM_GBM_MESA, "EGL_MESA_platform_gbm")
{
}

void CWinSystemGbmGLESContext::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "gbm");
}

CWinSystemGbmGLESContext::~CWinSystemGbmGLESContext()
{
#ifdef HAVE_DVBRIDGE
  if (m_dvBridge) m_dvBridge->Cancel();
  m_dvBridge.reset();
  if (m_dvContext && m_dvContext->GL())
  {
    m_nativeDVRetirement = std::move(m_dvContext);
    m_nativeDVProperties = std::make_shared<std::pair<CDVBridgeState, CDVBridgeState>>(
        std::move(m_dvState), std::move(m_cb1ConnectorState));
  }
#endif
}

std::unique_ptr<CWinSystemBase> CWinSystemGbmGLESContext::CreateWinSystem()
{
  return std::make_unique<CWinSystemGbmGLESContext>();
}

bool CWinSystemGbmGLESContext::InitWindowSystem()
{
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  CDVDFactoryCodec::ClearHWAccels();
  CLinuxRendererGLES::Register();
  RETRO::CRPProcessInfoGbm::Register();
  RETRO::CRPProcessInfoGbm::RegisterRendererFactory(new RETRO::CRendererFactoryDMAOpenGLES);
  RETRO::CRPProcessInfoGbm::RegisterRendererFactory(new RETRO::CRendererFactoryOpenGLES);
  RETRO::CRPProcessInfoGbm::RegisterRendererFactory(new RETRO::CRendererFactoryFBO);

  // GLES 3.0 required for 10-bit texture format support (GL_RGB10_A2, GL_R16UI, etc.)
  // Fall back to GLES 2.0 for devices that don't support GLES 3.0 (e.g. lima driver)
  if (!CWinSystemGbmEGLContext::InitWindowSystemEGL(EGL_OPENGL_ES3_BIT, EGL_OPENGL_ES_API))
  {
    if (!CWinSystemGbmEGLContext::InitWindowSystemEGL(EGL_OPENGL_ES2_BIT, EGL_OPENGL_ES_API))
    {
      return false;
    }
  }

  bool general, deepColor;
  m_vaapiProxy.reset(GBM::VaapiProxyCreate(m_DRM->GetRenderNodeFileDescriptor()));
  GBM::VaapiProxyConfig(m_vaapiProxy.get(), m_eglContext.GetEGLDisplay());
  GBM::VAAPIRegisterRenderGLES(m_vaapiProxy.get(), general, deepColor);

  if (general)
  {
    GBM::VAAPIRegister(m_vaapiProxy.get(), deepColor);
  }

  CRendererDRMPRIMEGLES::Register();
  CRendererDRMPRIME::Register();
  CDVDVideoCodecDRMPRIME::Register();
  VIDEOPLAYER::CProcessInfoGBM::Register();

  CScreenshotSurfaceGLES::Register();

  CBufferObjectFactory::ClearBufferObjects();
  CDumbBufferObject::Register();
#if defined(HAS_GBM_BO_MAP)
  CGBMBufferObject::Register();
#endif
#if defined(HAVE_LINUX_MEMFD) && defined(HAVE_LINUX_UDMABUF)
  CUDMABufferObject::Register();
#endif
#if defined(HAVE_LINUX_DMA_HEAP)
  CDMAHeapBufferObject::Register();
#endif

  return true;
}

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbmGLESContext::PrepareNvidiaModeRestore(const RESOLUTION_INFO& res)
{
  if (m_dvState.CapturedBackend() != CDVBridgeState::Backend::NVIDIA) return true;
  // Retire GPU work before changing timing; Kodi rolls back a refused request.
  if (!RetireDVContext())
  {
    if (!m_dvContext || m_dvContext->Quarantined()) return false;
    glFinish();
    m_dvModeSwitchDeferred = false;
    if (!RetireDVContext()) return false;
  }
  const auto previous = m_DRM->GetCurrentMode();
  if (m_DRM->SetMode(res) && m_DRM->SetVideoMode(res,nullptr) && EndDVBridge())
    return true;
  m_DRM->SetMode(previous);
  m_DRM->SetVideoMode(previous,nullptr);
  return false;
}

bool CWinSystemGbmGLESContext::ConsumeDVModeSwitchDeferral()
{
  const bool deferred = m_dvModeSwitchDeferred;
  m_dvModeSwitchDeferred = false;
  return deferred && !m_dvRollbackFailed;
}
#endif

bool CWinSystemGbmGLESContext::SetFullScreen(bool fullScreen,
                                             RESOLUTION_INFO& res,
                                             bool blankOtherDisplays)
{
#ifdef HAVE_DVBRIDGE
  if (!LeaveGuiOutputForModeset())
    return false;
  m_nativeKodiPQ = {};
  if (m_modeHold.Holding() == CModeChangeHold::Kind::STOP && HoldCB1Mode(res))
  {
    m_modeHold.ModeChange();
    CRenderSystemGLES::ResetRenderSystem(res.iWidth,res.iHeight);
    return true;
  }
  m_modeHold.Cancel();
  m_modeAnnouncement.Dropped();
  if (!PrepareNvidiaModeRestore(res)) return false;
  if (!EndDVBridge())
    return false;
  m_dvBridge.reset();
  if (!RetireDVContext()) return false;
  const int opening = DVBRIDGE::guiModeChangeResolution.value_or(
      DVBRIDGE::modeChangeResolution.load());
  using HDRSignal = DVBRIDGE::NativeHDRSignal;
  const auto hdr = DVBRIDGE::guiModeChangeResolution ? HDRSignal::None
                                                   : DVBRIDGE::modeChangeNativeHDR.load();
  bool outputUsable = false;
  if (hdr == HDRSignal::None)
    outputUsable = SupportsDVOutputMode();
  else if (IsHDRDisplay() && CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                                 SETTING_WINSYSTEM_IS_HDR_DISPLAY))
  {
    const auto capabilities = GetDisplayHDRCapabilities();
    outputUsable = (hdr != HDRSignal::HDR10 && capabilities.SupportsHLG()) ||
                   (hdr != HDRSignal::HLG && capabilities.SupportsHDR10());
  }
  CLog::Log(LOGINFO,"CB1 HDMI startup: intent={} output_usable={}", opening, outputUsable);
  if (opening >= 0 && outputUsable)
  {
    const auto& requested=CDisplaySettings::GetInstance().GetResolutionInfo(static_cast<RESOLUTION>(opening));
    if (requested.strId == res.strId && requested.iWidth == res.iWidth &&
        requested.iHeight == res.iHeight && requested.dwFlags == res.dwFlags && HoldCB1Mode(res))
    {
      const bool ordinaryPicture = hdr != HDRSignal::None;
      if (ordinaryPicture)
        m_videoSourceSideData.reset();
      m_modeHold.Start(DVBRIDGE::DiagnosticNowMs(), ordinaryPicture);
      CRenderSystemGLES::ResetRenderSystem(res.iWidth,res.iHeight);
      return true;
    }
  }
#endif
  if (res.iWidth != m_nWidth || res.iHeight != m_nHeight)
  {
    CLog::Log(LOGDEBUG, "CWinSystemGbmGLESContext::{} - resolution changed, creating a new window",
              __FUNCTION__);
    if (!CreateNewWindow("", fullScreen, res)) return false;
  }

  if (!m_eglContext.TrySwapBuffers())
  {
    CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
    throw std::runtime_error("eglSwapBuffers failed");
  }

  const bool switched = CWinSystemGbm::SetFullScreen(fullScreen, res, blankOtherDisplays);
  const auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if ((res.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) &&
      (!switched || (atomic && !atomic->IsSelectedModeCommitted())))
  {
    GetGfxContext().SetStereoMode(RenderStereoMode::MONO);
    CLog::Log(LOGERROR, "3D output mode rejected; selecting mono playback");
    return false;
  }
  if (!switched)
    return false;
  CRenderSystemGLES::ResetRenderSystem(res.iWidth, res.iHeight);

#ifdef HAVE_DVBRIDGE
  // Same-size refresh switches do not recreate the window. Recompute current
  // transport facts only after the selected mode has an accepted real receipt.
  if (switched && atomic && atomic->IsSelectedModeCommitted())
    RefreshDVOutputCapabilities();
#endif

  return true;
}

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbmGLESContext::CB1ModeCanJoin(const RESOLUTION_INFO& res) const
{
  const auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* crtc=drm ? drm->GetCrtc() : nullptr;
  const auto current=drm ? drm->GetCurrentMode() : RESOLUTION_INFO{};
  return drm && crtc && !drm->HasPendingCB1Page() && drm->IsSelectedModeCommitted() &&
      crtc->GetPropertyValue("ACTIVE").value_or(0) &&
      res.iWidth == m_nWidth && res.iHeight == m_nHeight &&
      !(res.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)) &&
      GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
      std::abs(current.fRefreshRate-res.fRefreshRate) > 0.001f;
}

bool CWinSystemGbmGLESContext::HoldCB1Mode(RESOLUTION_INFO& res)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const bool eligible = CB1ModeCanJoin(res);
  if (!eligible || m_dispReset)
    DVBRIDGE::DiagnosticLog(LOGINFO,
        "CB1 HDMI transition: join_refused eligible={} reset_pending={} page_pending={} committed={} selected_refresh={:.3f} requested_refresh={:.3f}",
        eligible, m_dispReset, drm && drm->HasPendingCB1Page(),
        drm && drm->IsSelectedModeCommitted(),
        m_DRM ? m_DRM->GetCurrentMode().fRefreshRate : 0.0f, res.fRefreshRate);
  if (!eligible || m_dispReset || !m_DRM->SetMode(res) ||
      !m_DRM->SetVideoMode(res,nullptr)) return false;
  // Admission sees the staged timing. Output telemetry still requires a commit.
  {
    auto status = GetLldvConnectorStatus(true);
    std::lock_guard lock(m_dvCapabilityMutex);
    m_dvLldvStatus = std::move(status);
  }
  m_modeAnnouncement.Held();
  DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 HDMI transition: mode_selected={}x{}@{:.3f} commit=deferred",
      res.iScreenWidth,res.iScreenHeight,res.fRefreshRate);
  return true;
}

bool CWinSystemGbmGLESContext::HoldCB1Stop()
{
  if (!m_dvState.Captured() && !m_hdrConversion) return false;
  const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
  if (settings->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) == ADJUST_REFRESHRATE_ON_START)
    return false;
  auto resolution=CDisplaySettings::GetInstance().GetCurrentResolution();
  if (resolution < RES_DESKTOP) resolution=RES_DESKTOP;
  const auto target=CDisplaySettings::GetInstance().GetResolutionInfo(resolution);
  if (!CB1ModeCanJoin(target)) return false;
  m_modeHold.Stop(DVBRIDGE::DiagnosticNowMs());
  return true;
}

void CWinSystemGbmGLESContext::AnnounceCB1Mode(bool transport)
{
  if (!m_modeAnnouncement.Before(transport)) return;
  glFinish();
  OnLostDevice();
}

void CWinSystemGbmGLESContext::CompleteCB1Mode(bool accepted, bool transport)
{
  const bool announced = m_modeAnnouncement.Pending() == CHeldModeAnnouncement::Step::TOLD;
  m_modeAnnouncement.After(accepted,transport);
  if (accepted && announced)
    m_dispResetTimer.Set(std::chrono::milliseconds(
        std::max(0,CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt("videoscreen.delayrefreshchange"))*100));
  if (accepted && m_modeHold.Holding() == CModeChangeHold::Kind::START)
    m_modeHold.Configured();
}

bool CWinSystemGbmGLESContext::Hide()
{
  m_modeHold.Cancel(); AnnounceCB1Mode(false);
  const bool result=CWinSystemGbm::Hide();
  const auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CompleteCB1Mode(drm && drm->LastPageAccepted(),false);
  return result;
}

bool CWinSystemGbmGLESContext::Show(bool raise)
{
  m_modeHold.Cancel(); AnnounceCB1Mode(false);
  const bool result=CWinSystemGbm::Show(raise);
  const auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  CompleteCB1Mode(drm && drm->LastPageAccepted(),false);
  return result;
}

bool CWinSystemGbmGLESContext::BeginRender()
{
  m_videoFrameRendered = false;
  m_nativePairReady = false;
  TickGuiOutput();
  m_nativeStudioPeak.reset();
  m_nativeCurveDraw.reset();
  m_nativeSourceStaged = false;
  m_nativeCurveFrameAbandoned = false;
#ifdef CB1_HAS_HDR10_AI
  m_hdr10HandoffPicture.reset();
#endif
  // A prepared picture already includes its GUI; wait before drawing it again.
  if (m_cb1FramePending && m_dvFrame)
  {
    if (CServiceBroker::GetGUI()->GetWindowManager().HasDirtyRegions())
      m_guiCacheValid = false;
    PresentFrame(false, true);
    return false;
  }
  BeginDeferredOrdinaryVideo();
  PrepareGuiOutput(true);
  if (!CRenderSystemGLES::BeginRender())
    return false;
  BindNativePascalHDRFramebuffer();
  return true;
}
#endif

void CWinSystemGbmGLESContext::PresentRender(bool rendered, bool videoLayer)
{
  if (!m_bRenderCreated)
    return;

  PresentFrame(rendered, videoLayer);
#ifdef HAVE_DVBRIDGE
  TraceHDMI(true);
  RefreshHDR10LinkDepth();
  RefreshNativeDVCapability();
  if (RefreshVideoSink(!m_dvStopPending && !m_dvOrdinaryFrame && !m_dvState.Captured(),
                       PendingDVStartupEdid(), m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed))
    RefreshDVOutputCapabilities();
#endif
  if (m_dispReset && m_dispResetTimer.IsTimePast()
#ifdef HAVE_DVBRIDGE
      && m_modeAnnouncement.Pending() == CHeldModeAnnouncement::Step::NONE
      && !HasPendingDVOutputSurface()
#endif
      )
  {
    CLog::Log(LOGDEBUG, "CWinSystemGbmGLESContext::{} - Sending display reset to all clients",
              __FUNCTION__);
    m_dispReset = false;
    std::unique_lock lock(m_resourceSection);

    for (auto resource : m_resources)
      resource->OnResetDisplay();
  }
}

namespace
{
KODI::MESSAGING::ThreadMessageCallback saveLldvDefault{
    [](void*) {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      {
        std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
        const auto preference = DVBRIDGE::confirmedLldvDefault;
        DVBRIDGE::confirmedLldvDefault.reset();
        if (!preference || !settings->SetInt("dvbridge.lldvformatvalue", *preference))
          return;
      }
      settings->Save();
    },
    nullptr};

#ifdef CB1_HAS_HDR10_AI
uint64_t GeneratedNow()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
#endif

// Record only the physical receipt for a current generated, corrected selection.
void RecordGeneratedCurvePresented(uint64_t generation, uint64_t revision)
{
  using namespace DVBRIDGE;
  std::lock_guard lock(OutputSettingsMutex());
  if (revision == frameOutputRevision &&
      generation == CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
    generatedCurvePresentedRevision = revision;
}

// Only a gate refusal before the first corrected flip may suppress an inherited curve.
// The persisted assignment is not modified; explicit switches use FinishCurveSwitch.
bool RefuseInheritedGeneratedCurve(size_t slot, uint64_t generation, uint64_t revision, uint64_t id,
                                 DVBRIDGE::HDR10SourceMode mode, bool plus, bool hlg)
{
  using namespace DVBRIDGE;
  std::lock_guard lock(OutputSettingsMutex());
  if (!id || slot >= CURVE_CIRCUIT_COUNT || revision != frameOutputRevision ||
      generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
      generatedCurvePresentedRevision == revision || !activeOutputSelectors || pendingCurveSwitch ||
      activeOutputSelectors->curveChoices[slot] != id)
    return false;
  const auto& active=*activeOutputSelectors;
  if (hlg ? (mode != HDR10SourceMode::ReferenceDV || active.hlgSource != HLGSourceMode::ReferenceDV) :
            (plus ? active.hdr10PlusSource : active.hdr10Source) != mode)
    return false;
  activeOutputSelectors->curveChoices[slot] = 0;
  frameOutputRevision = 0;
  return true;
}

bool FinishOutputCurveSwitch(uint64_t generation, uint64_t revision, bool presented,
                             DVBRIDGE::CurveRecipe recipe = DVBRIDGE::CurveRecipe::Unspecified)
{
  bool saveDefault = false;
  if (!DVBRIDGE::AwaitingCurveSwitch(revision) ||
      generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
      !DVBRIDGE::FinishCurveSwitch(generation, revision, presented, &saveDefault, recipe))
    return false;
  if (saveDefault)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &saveLldvDefault);
  if (!presented)
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,
                                         "Tone mapping", "Curve could not be applied");
  return true;
}
} // namespace

#ifdef HAVE_DVBRIDGE
static double CurveSdrGamma(float gamma)
{
  if (gamma == 2.2f) return 2.2;
  if (gamma == 2.4f) return 2.4;
  return std::clamp<double>(gamma, 1.8, 2.8);
}

bool CWinSystemGbmGLESContext::HDR10PlusCurveLab()
{
  return CB1::ToneCurves::HDR10PlusCurveLabEnabled();
}

int CWinSystemGbmGLESContext::HDR10PlusCurveReason(int version)
{
  if (!HDR10PlusCurveLab() || !ToneCurveGPUAvailable()) return 42660;
  if (!GetDisplayInfo() || GetDisplayInfo()->HDR10PlusVersion()<std::max(0,version)) return 41336;
  auto* port=m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!port || !port->VideoEpoch() || !port->SupportsHDR10PlusOutput() ||
      !port->SupportsProperty("CB1_HDR10PLUS_STATUS") || !port->ReadPropertyValue("CB1_HDR10PLUS_STATUS") ||
      !port->SupportsProperty("CB1_OUTPUT_BPC"))
    return 41335;
  if (GetEotf()!=KODI::UTILS::Eotf::PQ || GetOutputBitDepth()<10 ||
      port->ReadPropertyValue("CB1_OUTPUT_BPC").value_or(0)<10) return 41334;
  return 0;
}

bool CWinSystemGbmGLESContext::HDR10PlusCurveBlocked(uint64_t generation,uint64_t selection) const
{
  if (generation!=m_plusBlockedGeneration) return false;
  if (m_plusBlockedSelection==selection || !DVBRIDGE::AwaitingCurveSwitch(selection)) return true;
  std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
  const auto& pending=DVBRIDGE::pendingCurveSwitch;
  return !pending || pending->revision!=selection || !pending->curveId || pending->allowInheritedCurveRefusal;
}

void CWinSystemGbmGLESContext::BlockHDR10PlusCurve(uint64_t generation,uint64_t selection,int reason)
{
  if (m_plusBlockedGeneration==generation && m_plusBlockedSelection==selection && m_plusBlockedReason==reason)
    return;
  m_plusBlockedGeneration=generation;
  m_plusBlockedSelection=selection;
  m_plusBlockedReason=reason;
  const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  if (!DVBRIDGE::AwaitingCurveSwitch(selection))
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,strings.Get(42625),strings.Get(reason));
  CLog::Log(LOGWARNING,"HDR10+ curve refused for playback generation {}, selection {}, reason {}",
            generation,selection,reason);
}

int CWinSystemGbmGLESContext::NativePlusAdmission(const std::shared_ptr<const VideoSourceSideData>& source,
                                                 uint64_t selection,double pts,bool geometry)
{
  if (!source || !source->Generation() || !source->Serial() || pts==DVD_NOPTS_VALUE || !std::isfinite(pts))
    return 42661;
  const auto* meta=source->HDR10Plus();
  if (!meta || meta->application_version>1 || meta->num_windows!=1 ||
      meta->params[0].tone_mapping_flag || meta->params[0].color_saturation_mapping_flag ||
      meta->targeted_system_display_actual_peak_luminance_flag ||
      meta->mastering_display_actual_peak_luminance_flag ||
      meta->targeted_system_display_maximum_luminance.num!=0) return 42662;
  std::array<uint8_t,31> original{};
  if (cb1_hdr10plus_vsif(original.data(),meta,false,true)!=CB1_HDR10PLUS_OK) return 42662;
#ifdef CB1_HAS_HDR10_AI
  if (m_hdr10HandoffPending) return 42661;
#endif
  if (!geometry || m_pascalHDRMode!=PascalHDRMode::None || m_dvState.Captured() || m_dvActivating ||
      m_hdrConversion || m_dvStopPending || m_dvOrdinaryFrame) return 42661;
  return HDR10PlusCurveReason(meta->application_version);
}

bool CWinSystemGbmGLESContext::CaptureNativePlus(const std::shared_ptr<const VideoSourceSideData>& source,
    uint64_t selection,uint64_t curve,uint64_t profile,double pts,bool limited)
{
  if (NativePlusAdmission(source,selection,pts,true)) return false;
  GLint read=0,draw=0,r=0,g=0,b=0,samples=0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
  glGetIntegerv(GL_RED_BITS,&r);glGetIntegerv(GL_GREEN_BITS,&g);glGetIntegerv(GL_BLUE_BITS,&b);
  glGetIntegerv(GL_SAMPLES,&samples);
  if (draw || samples || r!=10 || g!=10 || b!=10 || glGetError()!=GL_NO_ERROR) return false;
  if (!m_plusAnalysis)
  {
    if (!m_dvContext) m_dvContext=std::make_shared<CDVBridgeGLES::Context>();
    if (!m_dvContext->Initialize(false)) return false;
    m_plusAnalysis=cb1_hdr10plus_analysis_create(m_dvContext->Log(),m_dvContext->GL()->gpu);
    if (!m_plusAnalysis) return false;
  }
  auto& tap=m_plusTap;
  // GL submission orders the previous read of scratch before the next blit.
  cb1_hdr10plus_analysis_reset(m_plusAnalysis);
  tap={};
  GLint tex=0;glGetIntegerv(GL_TEXTURE_BINDING_2D,&tex);
  const GLboolean scissor=glIsEnabled(GL_SCISSOR_TEST);
  const bool resize=m_plusWidth!=m_nWidth || m_plusHeight!=m_nHeight || !m_plusScratch.IsValid();
  bool ok=true;
  if (resize)
  {
    m_plusWidth=m_plusHeight=0;
    m_plusScratch.Cleanup();
    ok=m_plusScratch.Initialize() && m_plusScratch.CreateAndBindToTexture(GL_TEXTURE_2D,m_nWidth,m_nHeight,
            GL_RGB10_A2,GL_UNSIGNED_INT_2_10_10_10_REV,GL_NEAREST);
    if (ok) {m_plusWidth=m_nWidth;m_plusHeight=m_nHeight;}
  }
  if (ok && (ok=m_plusScratch.BeginRender()))
  {
    glDisable(GL_SCISSOR_TEST);glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
    glBlitFramebuffer(0,0,m_nWidth,m_nHeight,0,0,m_nWidth,m_nHeight,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    if (scissor) glEnable(GL_SCISSOR_TEST);
  }
  glBindFramebuffer(GL_READ_FRAMEBUFFER,read);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
  glBindTexture(GL_TEXTURE_2D,tex);
  if (!ok || glGetError()!=GL_NO_ERROR) return false;
  auto* connector=m_DRM->GetConnector();
  tap.source=source;tap.pts=pts;tap.selection=selection;tap.curve=curve;tap.profile=profile;
  tap.port=connector->GetId();tap.edid=connector->VideoEpoch();
  tap.identity={source->Generation(),source->Serial(),++m_plusDraw};
  return cb1_hdr10plus_analysis_submit_rgb10(m_plusAnalysis,m_plusScratch.Texture(),m_nWidth,m_nHeight,
            limited,tap.identity,0)==CB1_HDR10PLUS_ANALYSIS_PENDING;
}

bool CWinSystemGbmGLESContext::NativePlusReady()
{
  if (!m_nativeCurveDraw || m_nativeCurveDraw->circuit!=CB1::ToneCurves::CurveCircuit::Hdr10PlusNative ||
      !m_nativeCurveDraw->pixelsChanged) return true;
  const auto& f=*m_nativeCurveDraw;
  auto& tap=m_plusTap;
  const auto* port=m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!tap.source || tap.source!=m_videoSourceSideData || tap.identity.stream!=f.generation ||
      tap.identity.picture!=f.serial || tap.pts!=m_nativeSourcePts || tap.identity.revision!=f.drawSerial ||
      tap.selection!=f.selectionRevision || tap.curve!=f.curveId ||
      tap.profile!=f.profileRevision || !port || port->GetId()!=tap.port ||
      port->VideoEpoch()!=tap.edid ||
      NativePlusAdmission(tap.source,tap.selection,tap.pts,true)) return false;
  if(tap.packet)return true;
  cb1_hdr10plus_statistics stats{};
  const auto status=cb1_hdr10plus_analysis_poll_wait(m_plusAnalysis,tap.identity,&stats,2000000);
  if (status==CB1_HDR10PLUS_ANALYSIS_PENDING)
  {
    if (m_plusMissGeneration!=f.generation || m_plusMissSelection!=f.selectionRevision)
    {m_plusMissGeneration=f.generation;m_plusMissSelection=f.selectionRevision;m_plusMisses=0;}
    m_plusWaiting=++m_plusMisses<3;
    return false;
  }
  m_plusMisses=0;
  if (status!=CB1_HDR10PLUS_ANALYSIS_READY) return false;
  AVDynamicHDRPlus meta{};
  const auto version=tap.source->HDR10Plus()->application_version;
  // HDMI application 1 has scene-level fields. Native input provides no independently
  // authenticated boundaries for the corrected scene; encode their unknown sentinels.
  stats.luminance_valid=false;
  if (!cb1_hdr10plus_describe_for_version(&meta,&stats,992,version))return false;
  meta.targeted_system_display_maximum_luminance={0,1};
  const bool overlay=CServiceBroker::GetGUI()->GetWindowManager().HasVisibleControls() ||
      CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->HasVisibleOverlay();
  std::array<uint8_t,31> bytes{};
  if(cb1_hdr10plus_vsif(bytes.data(),&meta,overlay,true)!=CB1_HDR10PLUS_OK)return false;
  tap.packet=bytes;
  return true;
}

void CWinSystemGbmGLESContext::ReleaseNativePlus()
{
  cb1_hdr10plus_analysis_destroy(&m_plusAnalysis);
  m_plusScratch.Cleanup();
  m_plusWidth=m_plusHeight=0;
  m_plusUIReason=42661;
  m_plusTap={};
}
void CWinSystemGbmGLESContext::StageNativeToneCurve(uint64_t generation, uint64_t serial,
    uint64_t selectionRevision, uint64_t curveId, uint64_t profileRevision, const std::string& name,
    CB1::ToneCurves::CurveCircuit circuit, bool pixelsChanged, bool curveAvailable, uint64_t resourceRevision)
{
  m_nativeStudioPeak.reset();
  m_nativeCurveDraw = NativeCurveFrame{generation, serial, selectionRevision, curveId,
                                       profileRevision, name, circuit, pixelsChanged, curveAvailable};
  if (pixelsChanged && circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative)
    m_nativeCurveDraw->drawSerial=m_plusDraw;
  m_nativeSourceStaged = false; // RenderManager must identify this completed draw.
  m_nativeCurveDraw->resourceRevision = resourceRevision;
}

bool CWinSystemGbmGLESContext::NativeToneCurveWasAccepted(uint64_t generation,
    CB1::ToneCurves::CurveCircuit circuit, uint64_t id, uint64_t profileRevision, uint64_t resourceRevision) const
{
  return m_nativeCurveAccepted && m_nativeCurveAccepted->generation == generation &&
         m_nativeCurveAccepted->circuit == circuit && m_nativeCurveAccepted->curveId == id &&
         m_nativeCurveAccepted->profileRevision == profileRevision &&
         (!resourceRevision || m_nativeCurveAccepted->resourceRevision == resourceRevision);
}

bool CWinSystemGbmGLESContext::RejectNativeToneCurve(uint64_t generation, uint64_t selectionRevision)
{
  if (!FinishOutputCurveSwitch(generation, selectionRevision, false))
    return false;
  AbandonNativeToneCurveFrame();
  return true;
}

bool CWinSystemGbmGLESContext::NativeCurveFrameCurrent() const
{
  const auto& frame = *m_nativeCurveDraw;
  const auto revision = DVBRIDGE::curveSwitchReceipt.load(std::memory_order_relaxed);
  if (!m_nativeSourceStaged || !m_videoSourceSideData || !frame.generation || !frame.serial ||
      !frame.selectionRevision || (!frame.curveId && (frame.profileRevision || frame.pixelsChanged) &&
       !DVBRIDGE::StudioDraftMatches(frame.generation,frame.selectionRevision,frame.profileRevision)) ||
      (frame.curveId && !frame.profileRevision) ||
      frame.generation != m_videoSourceSideData->Generation() ||
      frame.serial != m_videoSourceSideData->Serial() ||
      frame.generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
      (revision && frame.selectionRevision != revision) ||
      !DVBRIDGE::CurveSwitchMatches(frame.generation, frame.selectionRevision,
                                    frame.curveId, frame.profileRevision))
    return false;
  return true;
}

bool CWinSystemGbmGLESContext::NativeHDR10PlusTransport() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  return drm && drm->HasHDR10PlusTransport();
}

bool CWinSystemGbmGLESContext::NativeKodiPQReady(uint64_t generation,
    CB1::ToneCurves::CurveCircuit circuit) const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* connector = drm ? drm->GetConnector() : nullptr;
  return connector && drm->StaticHDR10PlusIdle() && m_nativeKodiPQ.generation == generation && m_nativeKodiPQ.circuit == circuit &&
         !m_nativeKodiPQ.reason && m_nativeKodiPQ.connector == *connector->GetConnectorId() &&
         m_nativeKodiPQ.edid == connector->VideoEpoch() &&
         GetEotf() == KODI::UTILS::Eotf::PQ && GetOutputBitDepth() >= 10 &&
         !m_dvOrdinaryFrame && !m_dvState.Captured() && !m_hdrConversion && !m_dvActivating;
}

int CWinSystemGbmGLESContext::ReadNativeKodiPQReason() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected() || !NativePQBlobCommitted(*connector))
    return 42638;
  const auto clear = drm->GetHDR10PlusClear();
  if (clear == CDRMAtomic::HDR10PlusClear::Unconfirmed ||
      (clear == CDRMAtomic::HDR10PlusClear::Atomic &&
       connector->GetType() != "HDMI-A" && connector->GetType() != "HDMI-B"))
    return 42640;
  for (const char* name : {"DVBRIDGE_DV_STANDARD_LAB", "CB1_LLDV_FORMAT", "CB1_NATIVE_LLDV_ACTIVE"})
    if (connector->SupportsProperty(name) && connector->ReadPropertyValue(name) != 0)
      return 42640;
  if (GetOutputBitDepth() < 10 ||
      (connector->SupportsProperty("CB1_OUTPUT_BPC") &&
       connector->ReadPropertyValue("CB1_OUTPUT_BPC").value_or(0) < 10))
    return 42641;
  return 0;
}

void CWinSystemGbmGLESContext::RecordNativeKodiPQ(NativeCurveFrame& frame)
{
  using CB1::ToneCurves::CurveCircuit;
  if (!CB1::ToneCurves::IsKodiDefaultPQ(frame.circuit)) return;
  const bool dolby = frame.circuit == CurveCircuit::DvKodiDefault;
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!m_videoSourceSideData->StaticPQBase(dolby))
    frame.reason = 42639;
  else if (!connector || GetEotf() != KODI::UTILS::Eotf::PQ || GetOutputBitDepth() < 10)
    frame.reason = 42638;
  else if (m_dvOrdinaryFrame || m_dvState.Captured() || m_hdrConversion || m_dvActivating)
    frame.reason = 42640;
  else
  {
    const uint32_t id = *connector->GetConnectorId();
    const auto edid = connector->VideoEpoch();
    const auto now = std::chrono::steady_clock::now();
    if (!frame.profileRevision && (m_nativeKodiPQ.generation != frame.generation ||
        m_nativeKodiPQ.circuit != frame.circuit || m_nativeKodiPQ.connector != id ||
        m_nativeKodiPQ.edid != edid || now >= m_nativeKodiPQ.nextRead))
      m_nativeKodiPQ = {frame.generation, frame.circuit, id, edid, ReadNativeKodiPQReason(),
                         now + std::chrono::seconds(1)};
    frame.reason = m_nativeKodiPQ.reason;
    frame.curveAvailable &= !frame.reason;
    return;
  }
  frame.curveAvailable = false;
  m_nativeKodiPQ = {};
}

bool CWinSystemGbmGLESContext::NativeCurveSignalMatches() const
{
  using CB1::ToneCurves::CurveCircuit;
  const auto& frame = *m_nativeCurveDraw;
  if (frame.profileRevision && !frame.curveAvailable)
    return false;
  const auto signal = GetEotf();
  if (CB1::ToneCurves::IsKodiDefaultPQ(frame.circuit))
    return !frame.profileRevision || (m_videoSourceSideData->StaticPQBase(frame.circuit == CurveCircuit::DvKodiDefault) &&
                              NativeKodiPQReady(frame.generation, frame.circuit));
  if (frame.circuit==CurveCircuit::Hdr10PlusNative)
    return !frame.pixelsChanged || (m_plusTap.packet && signal==KODI::UTILS::Eotf::PQ);
  if (frame.circuit == CurveCircuit::SdrDefault)
    return signal == KODI::UTILS::Eotf::TRADITIONAL_SDR;
  if (frame.circuit == CurveCircuit::HlgNative)
    return signal == KODI::UTILS::Eotf::HLG ||
           (!frame.profileRevision && !frame.curveAvailable && signal == KODI::UTILS::Eotf::TRADITIONAL_SDR);
  if (frame.circuit != CurveCircuit::Hdr10Native)
    return false;
  // Kodi can present an HDR10 source in SDR when the display cannot accept PQ.
  return signal == KODI::UTILS::Eotf::PQ ||
         (!frame.profileRevision && signal == KODI::UTILS::Eotf::TRADITIONAL_SDR);
}

bool CWinSystemGbmGLESContext::CanPresentNativeCurve()
{
  if (!m_nativeCurveDraw || m_dvStopPending)
    return true;
  if (!NativeCurveFrameCurrent())
  {
    const auto& draw = *m_nativeCurveDraw;
    if (draw.circuit == CB1::ToneCurves::CurveCircuit::Hdr10PlusNative &&
        !HDR10PlusCurveLab() && !draw.pixelsChanged && !draw.profileRevision)
    {
      // A stale read-only observation must not veto an ordinary movie frame.
      m_nativeCurveDraw.reset();
      m_nativeStudioPeak.reset();
      return true;
    }
    return false;
  }
  const auto& frame = *m_nativeCurveDraw;
  if (frame.profileRevision && CB1::ToneCurves::IsKodiDefaultPQ(frame.circuit) &&
      (!NativeToneCurveWasAccepted(frame.generation, frame.circuit, frame.curveId, frame.profileRevision) ||
       std::chrono::steady_clock::now() >= m_nativeKodiPQ.nextRead))
  {
    const int reason = ReadNativeKodiPQReason();
    if (!reason)
      m_nativeKodiPQ.nextRead = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    else
    {
      m_nativeKodiPQ = {};
      CompleteNativeCurveFrame(false);
      return false;
    }
  }
  m_plusWaiting=false;
  if (!NativePlusReady())
  {
    if (m_plusWaiting) return false;
    BlockHDR10PlusCurve(frame.generation,frame.selectionRevision,42661);
    CompleteNativeCurveFrame(false);
    return false;
  }
  if (NativeCurveSignalMatches())
    return true;
  CompleteNativeCurveFrame(false);
  return false;
}

bool CWinSystemGbmGLESContext::LeavingCorrectedKodiPQ() const
{
  return !m_nativeCurveDraw && m_nativeSourceStaged && m_videoSourceSideData &&
         m_videoSourceSideData->Generation() == CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() &&
         m_nativeCurveAccepted && m_nativeCurveAccepted->pixelsChanged &&
         CB1::ToneCurves::IsKodiDefaultPQ(m_nativeCurveAccepted->circuit);
}

bool CWinSystemGbmGLESContext::SubmitNativeCurveRestore(CDRMAtomic& drm,
                                                       const std::function<bool()>& submit)
{
  if (m_dvStopPending || GetEotf() != KODI::UTILS::Eotf::PQ ||
      ((!m_nativeCurveDraw || !CB1::ToneCurves::IsNativePQ(m_nativeCurveDraw->circuit)) &&
       !LeavingCorrectedKodiPQ()))
    return submit();
  NativeCurveHDR candidate;
  if (!PrepareNativeCurveHDR(*m_videoSourceSideData, m_nativeCurveDraw && m_nativeCurveDraw->pixelsChanged, candidate))
  {
    drm.FlipPageTransactional(nullptr, true);
    return false;
  }
  if (!candidate.id) return submit();
  if (!drm.StageFrameHDRMetadata(candidate.id)) return false;
  const auto previous = m_queuedHdrMetadata;
  m_queuedHdrMetadata = candidate.id; // NVIDIA may requeue properties after restarting its head.
  const bool accepted = submit();
  m_queuedHdrMetadata = previous;
  if (accepted)
    AcceptNativeCurveHDR(candidate);
  return accepted;
}

bool CWinSystemGbmGLESContext::CompleteNativeCurveFrame(bool accepted)
{
  if (!m_nativeCurveDraw && accepted && m_nativeSourceStaged && m_nativeCurveAccepted &&
      CB1::ToneCurves::IsKodiDefaultPQ(m_nativeCurveAccepted->circuit))
  {
    m_nativeCurveAccepted.reset();
    m_nativeKodiPQ = {};
  }
  if (!m_nativeCurveDraw || !NativeCurveFrameCurrent() || (accepted && !NativeCurveSignalMatches()))
    return false;
  auto& frame = *m_nativeCurveDraw;
  if (CB1::ToneCurves::TracePeakLookahead())
    CLog::Log(LOGINFO, "CB1 DTM presentation: gen={} serial={} accepted={}",
              frame.generation, frame.serial, accepted);
  if (accepted)
  {
    RecordNativeKodiPQ(frame);
    if (frame.circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative && !frame.pixelsChanged)
      frame.reason=HDR10PlusCurveBlocked(frame.generation,frame.selectionRevision) ? m_plusBlockedReason : m_plusUIReason.load();
  }
  if (KODI::RENDERING::CAPTURE::VideoAnalyzer().Active())
    m_nativeAnalyzer.Presented({frame.generation,frame.generation,frame.selectionRevision,
                                frame.curveId,frame.profileRevision},frame.serial,accepted);
  const bool finished = FinishOutputCurveSwitch(frame.generation, frame.selectionRevision, accepted);
  if (accepted)
  {
    if (m_studioCapturePending)
      m_studioCaptureAccepted = true;
    m_nativeCurveAccepted = std::move(frame);
  }
  m_nativeCurveDraw.reset();
  return finished;
}
#endif

void CWinSystemGbmGLESContext::PublishVideoSource(
    bool accepted, const std::shared_ptr<const VideoSourceSideData>& source)
{
  if (accepted && source)
    CServiceBroker::GetDataCacheCore().SetVideoSourceSideData(source->Generation(), source);
}

void CWinSystemGbmGLESContext::PresentFrame(bool rendered, bool videoLayer)
{
#ifdef HAVE_DVBRIDGE
  m_managedStudio.Poll();
  // A refused render may already have drawn or cleared the EGL backbuffer.
  if (m_nativeCurveFrameAbandoned)
    return;
  if (m_dvFrame || m_hdrConversion || m_dvOrdinaryFrame || m_dvActivating || m_dvState.Captured() ||
      (m_nativeCurveDraw && m_nativeCurveDraw->circuit != m_nativeKodiPQ.circuit))
    m_nativeKodiPQ = {};

  // Keep the last scanout during a flush and cancel only unsubmitted output.
  if ((m_cb1FramePending || m_dvFrame) && m_dvBridge)
  {
    const auto generation = m_dvBridge->PendingSourceGeneration();
    if (generation && generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
      DiscardDVBridgeFrame();
  }
#endif

  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      drm && drm->IsSDRRestorePending())
    CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
#ifdef HAVE_DVBRIDGE
  // Failures from the CPU packing worker return through normal output recovery.
  if (m_dvBridge && !m_dvBridge->PlayerLedCpuHealthy())
  {
    m_dvActivating = true;
    RejectDVOutputSurface();
    return;
  }
#ifdef CB1_HAS_HDR10_AI
  if (m_pilotSource && !DVBRIDGE::GetDeferredGuidedCurve()) m_pilotSource.reset();
  if (m_dvContext && m_dvContext->HasGuidedPilot())
    m_dvContext->PollGuidedPilot(GuidedPilotPlaying());
  else if (const auto request=DVBRIDGE::GetDeferredGuidedCurve(); request && !GuidedPilotPlaying())
    DVBRIDGE::FinishDeferredGuidedCurve(request->token,false);
#endif
  // Yield to the pending scanout instead of repeatedly redrawing the GUI.
  if (!CompleteDVBridgePage(8))
  {
#ifdef CB1_HAS_HDR10_AI
    // A software timeout cannot release a buffer still owned by KMS.
    if (m_generatedOwner) PollGeneratedCadence();
#endif
    return;
  }
#ifdef CB1_HAS_HDR10_AI
  if (m_generatedOwner && !PollGeneratedCadence()) return;
#endif
  // Once the first output owns the mode, its real flip (or restoration) ends
  // the hold. The ordinary deadline must not turn prepared output into failure.
  const bool startupHold = m_modeHold.Holding() == CModeChangeHold::Kind::START;
  // Only the first actual picture may carry ordinary video timing with its
  // output properties. The GUI can render while the first picture is pending.
  const bool ordinaryPicture =
      m_modeHold.AwaitsOrdinaryPicture() && rendered && m_videoSourceSideData;
  if (startupHold && !ordinaryPicture && !m_dvFrame &&
      !(m_dvState.Captured() || m_hdrConversion) &&
      !m_modeHold.Commits(DVBRIDGE::DiagnosticNowMs()))
  {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return;
  }
  // An ordinary restoration must present before stop can stage its successor.
  if (m_dvStopPending && !m_dvOrdinaryFrame)
  {
    if (!StopDVBridgePlayback()) return;
    if (m_dvOrdinaryFrame)
    {
      CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
      return;
    }
  }
  if (m_dvEndPending)
  {
    if (!EndDVBridge()) return;
    CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
    return;
  }
  if (!PollRejectedDVSurface()) return;
  if (m_failedHDR10SetupRestore || m_dvRecoveryPending)
  {
    if (m_failedHDR10SetupRestore && !HasPendingDVOutputSurface() && !EndDVBridge()) return;
    if (m_dvRecoveryPending && !RecoverDVActivation()) return;
    CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
    return;
  }
  if (m_dvOrdinaryFrame)
  {
    if (m_deferredOrdinaryPicture)
    {
      const auto generation = m_deferredOrdinaryPicture->doviSourceInfo.informationGeneration;
      if (generation && generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
      {
        CancelDeferredOrdinaryVideo();
        return;
      }
    }
    if (m_deferredOrdinaryPicture && m_deferredOrdinaryDraw != OrdinaryDraw::Drawn)
    {
      // A disappearing windowed video control may leave only the GUI to restore.
      if (m_deferredOrdinaryDraw == OrdinaryDraw::Awaiting &&
          !GetGfxContext().IsFullScreenVideo() && rendered)
        CancelDeferredOrdinaryVideo();
      return;
    }
    if (!rendered) return;
    if (!CanPresentNativeCurve()) return;
    const bool pascal = NativePacked422() || m_pascalHDRMode == PascalHDRMode::Native;
    auto carrier = BlitNativePascalHDRFrame();
    const bool traceStopRestore = m_dvStopPending && DVBRIDGE::BetaExtensiveDiagnosticsEnabled();
    if (traceStopRestore)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=ordinary-home-frame");
    if (pascal ? !carrier : !m_eglContext.TrySwapBuffers()) return;
    if (m_dvStopPending && !PrepareOrdinaryDVOutput(nullptr)) return;
    auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    // Rejection discards the atomic request. Reassemble the complete native
    // intent for both live handoffs and stops before every real attempt.
    if (!drm || (m_dvState.Captured() && !m_dvState.Stage(*drm,true)) ||
        (m_hdrDeepColorPrevious && !drm->RestoreHDR10Guard(*m_hdrDeepColorPrevious)) ||
        !StageCB1ConnectorPreferences(true) || !RequeueOutputProperties() ||
        (carrier && !NativePacked422() && !StageNativePascalHDR10()) ||
        !StageNativeHDR10(true)) return;
    auto& surface = m_GBM->GetDevice().GetSurface();
    auto* bo = carrier ? surface.AdoptTransactionalBuffer(carrier.get(), carrier)
                       : surface.LockTransactionalBuffer();
    AnnounceCB1Mode(false);
    if (carrier) StageNativeHDR10Plus();
    const bool nvidiaRestore = !carrier &&
        m_dvState.CapturedBackend() == CDVBridgeState::Backend::NVIDIA;
    const bool submitted = SubmitNativeCurveRestore(*drm, [&] {
      return nvidiaRestore ? FlipDVBridgePage(m_dvState,true,false,true,bo) :
                             drm->FlipPageTransactional(bo,true);
    });
    CompleteCB1Mode(submitted,false);
    surface.CompleteTransactionalBuffer(submitted);
    if (carrier && submitted) (NativePacked422() ? m_packedHDR : m_pascalHDRScanout)->Presented();
    if (submitted) CompleteNativeHDR10(true);
    if (!submitted)
    {
      if (!m_dvStopPending) CompleteNativeCurveFrame(false);
      DVBRIDGE::PlaybackNotification::OrdinaryOutputAccepted(false);
      if (!m_dvStopPending) RejectDVOutputSurface();
      return;
    }
    if (!CompleteDVOutputSurface(true)) return;
    if (!m_dvStopPending) CompleteNativeCurveFrame(true);
    if (!m_dvStopPending)
      m_hdmiTrace.Presented();
    PublishVideoSource(true, m_videoSourceSideData);
#ifdef HAVE_DVBRIDGE
    if (m_videoSourceSideData)
      ConfirmCapture({m_videoSourceSideData, m_nativeTestImage.lock()});
#endif
    surface.EndTransactionalMode();
    m_dvState.Restored(); m_hdrDeepColorPrevious.reset();
    CompleteCB1ConnectorRestore();
    m_dvOrdinaryFrame = false;
    m_deferredOrdinaryPicture.reset();
    m_deferredOrdinaryDraw = OrdinaryDraw::Deferred;
    m_dvStopPending = false;
    if (traceStopRestore)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=ordinary-home-restored");
    m_hdr10Session.reset(); m_hdr10BasicSignal.reset(); m_hdr10Signal.reset();
    m_hdr10SessionStream=0;
    if (m_dvBridge) m_dvBridge->Reset();
    DVBRIDGE::StreamTelemetry::ClearOutput();
    if (m_dvSelection.reason != DVBRIDGE::OutputReason::ProcessingPending)
      DVBRIDGE::PlaybackNotification::OrdinaryOutputAccepted(true);
    return;
  }
  if (PresentPlayerLedFrame()) return;
  if (m_hdrConversion)
  {
    if (!m_dvFrame)
    {
      // A repeated picture does not submit a page flip to pace the render loop.
      if (!m_cb1SourcePreparing)
        KODI::TIME::Sleep(10ms);
      return;
    }
    const auto failWideSDR = [this]() {
      m_convertedSDRYuv422 = false;
      CLog::Log(LOGWARNING, "CB1 SDR: BT.2020 HDMI output rejected; rendering BT.709 instead");
      m_sdrBT2020Rejected = true;
      m_dvActivating = m_dvSuperseded = true;
    };
    const auto sdrFormat = m_sdrConversion ?
        SDRHDMIOutputFormat(m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020) : 0;
    const auto sdrDepth = SDRHDMIExactDepth(sdrFormat);
    const bool sdrYcbcr = SDRHDMIYcbcr(sdrFormat);
    const auto nativeGuard = NativeSDRHDMIFormatGuard(sdrFormat);
    if (!StageCB1ConnectorPreferences(false))
    {
      if (RejectSDRHDMIFormat(sdrFormat) ||
          (m_dvSelection.ExpandsSDRToHDR10() && m_dvSelection.hdr10Reference42212) ||
          RejectHDR10Reference42212(m_dvSelection.hdr10Reference42212, m_dvSelection.hdr10Reference44412))
      {
        if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
          drm->DiscardPendingColorRequest();
        m_dvActivating = true;
        m_dvSuperseded = !m_dvSelection.ExpandsSDRToHDR10();
        RejectDVOutputSurface();
        DiscardDVBridgeFrame();
        return;
      }
      if (m_sdrConversion && m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 &&
          SDRBT2020DeepColorSupported())
      {
        if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
          drm->DiscardPendingColorRequest();
        failWideSDR();
        RejectDVOutputSurface();
        DiscardDVBridgeFrame();
      }
      return;
    }
    bool presented = false;
    CDVBridgeGLES::Submission submitted;
    const auto* output = m_sdrConversion && m_dvBridge ? m_dvBridge->HDR10Output() : nullptr;
    const auto gamut = output && output->container.primaries == PL_COLOR_PRIM_BT_2020 ?
        DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709;
    bool transportChange = output &&
        m_DRM->GetConnector()->GetPropertyValue(SDR_HDMI_FORMAT).value_or(0) != nativeGuard;
    if (output && SDRBT2020DeepColorSupported())
    {
      const auto* connector = m_DRM->GetConnector();
      const bool wide = gamut == DVBRIDGE_GAMUT_BT2020;
      const auto maximum = sdrDepth ? std::optional<uint64_t>{sdrDepth} :
                           wide ? SDRBT2020MaxBpc() : std::nullopt;
      const uint64_t guard = sdrFormat ? SDRHDMIAMDGuard(sdrFormat) : wide ? 1 : 0;
      const auto format = m_DRM->HasQuirk(QUIRK_AMD_HDR10_HDMI_AUTO_FORMAT) ?
          connector->GetPropertyEnumValue(
              "color format", sdrFormat ? SDRHDMIColorFormatName(sdrFormat) :
                              m_convertedSDRYuv422 ? "YUV 4:2:2" : "RGB") :
          std::nullopt;
      transportChange |= (format && connector->GetPropertyValue("color format") != format) ||
                        connector->GetPropertyValue(SDR_BT2020_DEEP_COLOR) !=
                            std::optional<uint64_t>{guard} ||
                        (maximum && connector->GetPropertyValue("max bpc") != maximum);
    }
    if (transportChange)
      m_DRM->RequestModeset();
    const bool signalChange = output && (m_sdrSignal != gamut || transportChange);
    bool signalRejected = false;
    bool retryExpansion = false;
    const bool packed422 = !m_sdrConversion && m_dvSelection.hdr10Reference42212 == 8;
    if (m_dvFrame && m_dvBridge && m_dvBridge->ResolveHDR10(UseLimitedColor(), packed422))
    {
      submitted = m_dvBridge->CaptureSubmission();
      m_managedStudio.Begin(*this, *m_dvBridge, submitted.sequence);
      submitted.sourceSideData = m_videoSourceSideData;
      submitted.capture = {m_preparedCapture.source, std::move(m_preparedCapture.picture)};
      auto* scanout = m_dvSelection.hdr10Reference44412 ? m_reference444.get() :
          m_pascalHDRMode == PascalHDRMode::Conversion ? m_pascalHDRScanout.get() : nullptr;
      const bool separate = m_dvSelection.hdr10Reference44412 || m_pascalHDRMode == PascalHDRMode::Conversion;
      const bool guardedCurve = m_dvSelection.curve && !m_sdrConversion;
      const bool authoredHDR10 = !m_sdrConversion && m_dvBridge->HasPreparedToneCurve();
      const bool asynchronous = !guardedCurve && !submitted.requireHDR10Plus && !signalChange && !separate &&
          !DVBRIDGE::AwaitingCurveSwitch(submitted.selectionRevision) &&
                                CreateCB1GPUFence(submitted);
      if (!separate && !asynchronous && (signalChange || !m_dvBridge->Advanced())) glFinish();
      auto carrier = scanout ? scanout->Blit() : nullptr;
      if (separate ? static_cast<bool>(carrier) : m_eglContext.TrySwapBuffers())
      {
        auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
        auto& surface = m_GBM->GetDevice().GetSurface();
        auto* bo = carrier ? surface.AdoptTransactionalBuffer(carrier.get(), carrier) :
                             surface.LockTransactionalBuffer();
        bool signalReady = true;
        if (drm && bo && signalChange)
        {
          VideoPicture signal;
          const bool wide = gamut == DVBRIDGE_GAMUT_BT2020;
          signal.color_transfer = AVCOL_TRC_BT709;
          signal.color_primaries = wide ? AVCOL_PRI_BT2020 : AVCOL_PRI_BT709;
          signal.color_space = wide ? AVCOL_SPC_BT2020_NCL : AVCOL_SPC_BT709;
          signal.colorBits = GetOutputBitDepth();
          SetHDR(nullptr);
          // Set after clearing HDR so the SDR commit retains the selected tag.
          SetColorimetryForOutput(&signal, false, sdrFormat ? std::optional{sdrYcbcr} :
                                 m_convertedSDRYuv422 ? std::optional{true} : std::nullopt);
          const auto* connector = drm->GetConnector();
          signalReady = !wide || (connector && m_queuedColorspace &&
              m_queuedColorspace == connector->GetPropertyEnumValue(
                  "Colorspace", (sdrYcbcr || m_convertedSDRYuv422) ? "BT2020_YCC" : "BT2020_RGB"));
        }
        bool valid = drm && bo && signalReady;
        const unsigned hdrGuard = HdrReferenceGuard(m_dvSelection.hdr10Reference42212,
                                                     m_dvSelection.hdr10Reference44412);
        bool exactHDR10Guard = false;
        if (submitted.requireHDR10Plus)
        {
          auto* connector = drm ? drm->GetConnector() : nullptr;
          valid = valid && connector && submitted.hdr10plus && m_hdr10plusCurvePort && m_hdr10plusCurveEdid &&
              connector->GetId() == m_hdr10plusCurvePort &&
              connector->VideoEpoch() == m_hdr10plusCurveEdid &&
              m_hdr10plusCurveBinding == m_preparedSource &&
              submitted.identity.stream == m_preparedSource.stream && submitted.identity.picture == m_preparedSource.picture &&
              submitted.hdr10plusSourcePts == m_preparedSourcePts;
        }
        if (valid && !m_sdrConversion)
        {
          auto* connector = drm->GetConnector();
          const auto* property = connector ? connector->HDR10Property(hdrGuard) : nullptr;
          const bool hasGuard = property && connector->SupportsProperty(property);
          const bool guarded = hasGuard && drm->AddProperty(connector, property, hdrGuard);
          exactHDR10Guard = guarded && m_dvSelection.hdr10Reference42212;
          if (exactHDR10Guard && (m_dvSelection.hdr10Reference42210 ||
                                  connector->GetPropertyId("CB1_HDR10_422")))
            drm->RequireNativeHDR10CTAMode();
          // The packed RGB8 drawable carries 12-bit YCbCr only with the exact KMS guard.
          valid = guardedCurve || authoredHDR10 ?
              CB1::ToneCurves::ConfirmCurveHDR10(GetOutputBitDepth(),guarded,packed422)
                               : hasGuard ? guarded : FloatOutputUsable();
        }
        if (drm) drm->StageHDR10Plus(submitted.hdr10plus, submitted.informationGeneration, submitted.requireHDR10Plus);
        AnnounceCB1Mode(true);
        const bool nvidiaRestore = m_dvState.CapturedBackend() == CDVBridgeState::Backend::NVIDIA;
        if (drm) drm->SetCB1PresentationPts(m_preparedRenderPts);
        presented = drm && (nvidiaRestore ? (valid && FlipDVBridgePage(m_dvState,true,false,true,bo,
                                m_sdrConversion ? 0u : (exactHDR10Guard ? hdrGuard : 1u))) :
                            drm->FlipPageTransactional(valid ? bo : nullptr, false, asynchronous));
        // Try a different wire format only after this activation's atomic
        // mode test failed. A decoder error or a transient flip is unrelated.
        if (valid && !presented && m_dvActivating && m_dvSelection.ExpandsSDRToHDR10() &&
            drm->DVActivationFailures() > m_dvAttemptFailures && drm->DVActivationModeTestRejected())
        {
          const unsigned next = m_dvSelection.NextExpansionDepth(
              HDR10Reference42212Depth(), HDR10Reference42210Depth());
          if (next)
          {
            const auto key = SDRBT2020OutputKey();
            std::lock_guard lock(m_dvCapabilityMutex);
            m_expansionOutput = key;
            m_expansionDepth = next;
            retryExpansion = true;
          }
        }
        if (valid && !presented && !nvidiaRestore && !m_sdrConversion &&
            drm->StableDPHDR10Rejected())
          m_dvActivating = true;
        if (presented)
        {
          if (exactHDR10Guard && !drm->LastCommitFellBack())
          {
            submitted.hdr10LinkBits = m_dvSelection.hdr10Reference42210 ? 10 : 12;
            m_packedHDR10TenBit = m_dvSelection.hdr10Reference42210 && hdrGuard == 2;
          }
          TrackCB1VideoPage(drm->HasPendingCB1Page());
        }
        CompleteCB1Mode(presented,true);
        if (signalChange && bo)
        {
          if (presented) m_sdrSignal = gamut;
          else signalRejected = sdrFormat || gamut == DVBRIDGE_GAMUT_BT2020;
        }
        submitted.hdr10plusAccepted = presented && drm && drm->HDR10PlusActive() &&
            (!submitted.requireHDR10Plus || !drm->LastCommitFellBack());
        if (!drm || !drm->HasPendingCB1Page()) surface.CompleteTransactionalBuffer(presented);
        if (carrier && presented) scanout->Presented();
      }
      else if (asynchronous || separate)
        std::dynamic_pointer_cast<CDRMAtomic>(m_DRM)->FlipPageTransactional(nullptr);
    }
    const bool confirmed = m_dvBridge && m_dvBridge->Presented(presented,submitted,m_cb1PageSource.Valid());
    if (submitted.requireHDR10Plus && confirmed) m_plusBlockedGeneration=0;
    if (submitted.requireHDR10Plus && !confirmed)
    {
      BlockHDR10PlusCurve(submitted.informationGeneration,submitted.selectionRevision,42661);
      presented=false;
    }
    if (confirmed)
    {
      if (m_studioCapturePending)
        m_studioCaptureAccepted = true;
      if (m_dvSelection.curve && !submitted.hdr10plusCreativeRefused)
        CB1::ToneCurves::RunningCurves::Get().Presented(
            CB1::ToneCurves::RunningCurves::Get().PreviewFile(), submitted.identity.revision);
      m_hdmiTrace.Presented();
      PublishVideoSource(true, submitted.sourceSideData);
      PublishSubmittedSource(submitted);
      m_previousSourceStream = m_preparedSource.stream;
      m_previousSourcePts = m_preparedSourcePts;
      DVBRIDGE::PlaybackNotification::NativeOutputAccepted(DVBRIDGE::StreamTelemetry::Read().output);
      const auto* plane=m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
      DVBRIDGE::StreamTelemetry::NativeFormat(
          {submitted.identity.stream,submitted.identity.picture,submitted.identity.revision},
          plane ? plane->GetFormat() : 0,m_nWidth,m_nHeight,m_DRM->GetCurrentMode().fRefreshRate);
      DVBRIDGE::StreamTelemetry::PublishNativeInfo(submitted.informationGeneration, m_studioCapturePending);
      FinishOutputCurveSwitch(submitted.informationGeneration, submitted.selectionRevision, !submitted.hdr10plusCreativeRefused, submitted.recipe);
    }
    {
      const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      m_managedStudio.Presented(submitted.sequence, confirmed, drm && drm->HasPendingCB1Page());
    }
    if (presented)
    {
      if (m_dvSelection.hdr10Reference42212 && HasPendingDVOutputSurface())
        CLog::Log(LOGINFO, "CB1 HDR10 Reference: HDMI {} {}-bit accepted",
                  m_dvSelection.hdr10Reference44412 ? "4:4:4" : "4:2:2",
                  m_dvSelection.hdr10Reference42210 ? 10 : 12);
      CompleteDVOutputSurface(true);
      m_dvActivating = false;
      if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM)) drm->SetDVActivationPending(false);
      m_dvState.Restored();
    }
    else
    {
      if (retryExpansion)
        m_dvSuperseded = true;
      if (!m_dvSelection.ExpandsSDRToHDR10() && m_dvSelection.hdr10Reference42212 &&
          (HasPendingDVOutputSurface() || m_dvActivating) &&
          RejectHDR10Reference42212(true, m_dvSelection.hdr10Reference44412))
        m_dvActivating = m_dvSuperseded = true;
      if (signalRejected)
      {
        if (RejectSDRHDMIFormat(sdrFormat))
          m_dvActivating = m_dvSuperseded = true;
        else
          failWideSDR(); // Retire the rejected gamut without failing the SDR circuit.
      }
      auto& curves = CB1::ToneCurves::RunningCurves::Get();
      const bool rejectedCurve = !retryExpansion && m_dvBridge &&
          FinishOutputCurveSwitch(m_dvBridge->PendingSourceGeneration(),
                                  m_dvBridge->PendingSelectionRevision(), false);
      const bool retainedPreview = !retryExpansion && m_dvSelection.curve &&
          curves.RefusePreviewRevision(curves.PreviewFile(), m_dvSelection.curve->revision);
      if (signalRejected || HasPendingDVOutputSurface() || m_dvActivating ||
          (!rejectedCurve && !retainedPreview))
        RejectDVOutputSurface();
    }
    m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = false;
    return;
  }
  if (m_dvState.Captured())
  {
    if (!m_dvFrame)
    {
      // Pace an idle loop while the previous buffer is still scanning out.
      // Keep polling immediately when a new picture is already in preparation.
      if (!m_cb1FramePending)
        KODI::TIME::Sleep(10ms);
      return;
    }
    bool presented = false;
    CDVBridgeGLES::Submission submitted;
    // EGL's window framebuffer has a bottom-left GL origin, while transport
    // metadata is indexed from the top-left of the HDMI raster.
#ifdef CB1_HAS_HDR10_AI
    std::optional<GeneratedPage> page;
#endif
    if (m_dvFrame && m_dvBridge && m_dvBridge->Pack(0, m_nWidth, m_nHeight, true))
    {
      submitted = m_dvBridge->CaptureSubmission();
      submitted.sourceSideData = m_videoSourceSideData;
      submitted.capture = {m_preparedCapture.source, std::move(m_preparedCapture.picture)};
#ifdef CB1_HAS_HDR10_AI
      const bool measuring = m_dvBridge->GeneratedAdmissionPending();
      const auto selection=m_dvBridge->GeneratedPage(submitted);
      const bool expectedCandidate=m_generatedOwner && m_generatedOwner->revision==submitted.selectionRevision;
      if ((expectedCandidate && !selection) || (selection &&
          (selection->generation!=CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
           DVBRIDGE::FrameOutputSettings(selection->circuit==static_cast<size_t>(
               CB1::ToneCurves::CurveCircuit::Hdr10PlusToDv),false).revision!=selection->revision)))
      {
        if (expectedCandidate) FinishGeneratedCadence(false,"stale-prepared-frame");
        m_dvBridge->Cancel();
        m_cb1FramePending=m_cb1SourcePreparing=m_dvFrame=false;
        return;
      }
      bool probationAsync=false;
      if (selection)
      {
        const auto& gate=m_dvContext->GeneratedAdmission();
        const uint64_t lead=gate.intervals ? gate.intervals-1 : 0;
        const bool terminal=m_generatedEnd>=submitted.identity.picture;
        page=GeneratedPage{*selection,submitted.identity.picture,submitted.identity.revision,
            m_dvContext->HDR10AI().LastSubmitted(),
            terminal ? std::min(lead,m_generatedEnd-submitted.identity.picture) : lead,terminal,{}};
        if (m_generatedOwner && *m_generatedOwner == *selection)
          page->release = m_generatedCadence.TakeRelease(m_preparedRenderPts);
        if (m_pilotSource && m_pilotSource->binding.picture==submitted.identity.picture &&
            m_pilotSource->binding.stream==selection->stream && m_pilotSource->binding.revision==selection->sourceRevision &&
            m_pilotSource->sourceInfo.informationGeneration==selection->generation)
          page->pilotSource=std::move(m_pilotSource);
        m_pilotSource.reset();
        probationAsync=m_generatedPhysical && m_generatedOwner &&
            *selection==*m_generatedOwner && DVBRIDGE::GeneratedProbationAsync(*selection);
      }
#else
      constexpr bool measuring = false, probationAsync = false;
#endif
      if (!measuring)
        m_managedStudio.Begin(*this, *m_dvBridge, submitted.sequence);
      const bool asynchronous = !measuring &&
          (!DVBRIDGE::AwaitingCurveSwitch(submitted.selectionRevision) || probationAsync) &&
          CreateCB1GPUFence(submitted);
      if (!asynchronous && !m_dvBridge->Advanced()) glFinish();
      auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      if (m_eglContext.TrySwapBuffers())
      {
        gbm_bo* measuredBuffer = nullptr;
#ifdef CB1_HAS_HDR10_AI
        if (measuring)
        {
          auto& surface = m_GBM->GetDevice().GetSurface();
          measuredBuffer = surface.LockTransactionalBuffer();
          auto* plane=drm ? (drm->GetGuiPlane() ? drm->GetGuiPlane() : drm->GetVideoPlane()) : nullptr;
          const bool timingCapable=!expectedCandidate || (m_eglFence && drm && plane &&
              drm->GetCrtc() && drm->GetCrtc()->SupportsProperty("OUT_FENCE_PTR") &&
              plane->SupportsProperty("IN_FENCE_FD"));
          if (measuredBuffer && (!timingCapable || !m_dvBridge->FinishGeneratedAdmission(true)))
          {
            if (page && m_generatedOwner && page->selection==*m_generatedOwner)
              FinishGeneratedCadence(false,"first-pack");
            surface.CompleteTransactionalBuffer(false);
            m_dvBridge->Cancel();
            m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = false;
            return;
          }
        }
#endif
        const bool link = !m_hdrDeepColorPrevious ||
                          (drm && drm->RestoreHDR10Guard(*m_hdrDeepColorPrevious));
        if (link && (!measuring || measuredBuffer))
        {
          const bool plain = !asynchronous && !m_dvActivating && !drm->HasPendingRequest();
          AnnounceCB1Mode(true);
          const auto started = std::chrono::steady_clock::now();
          drm->SetCB1PresentationPts(m_preparedRenderPts);
#ifdef CB1_HAS_HDR10_AI
          drm->SetGeneratedTimingRequest(page && page->selection.profile && m_generatedOwner &&
              page->selection==*m_generatedOwner);
#endif
          presented = FlipDVBridgePage(m_dvState, false, asynchronous, false, measuredBuffer);
#ifdef CB1_HAS_HDR10_AI
          drm->SetGeneratedTimingRequest(false);
#endif
          if (presented && (m_dvActivating || m_tvLedEdidRecovery.NeedsFirstFrame()) &&
              m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV)
            m_tvLedEdidRecovery.FirstPresented(
                {submitted.identity.stream, submitted.selectionRevision,
                 submitted.informationGeneration},
                DVBRIDGE::DiagnosticNowMs());
          if (presented) TrackCB1VideoPage(drm->HasPendingCB1Page());
          CompleteCB1Mode(presented,true);
          if (presented)
          {
            if (m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV &&
                dvbridge_mode_native_reference(m_dvSelection.policy.mode))
            {
              m_lastMasterConnector = drm->GetConnector()->GetId();
              m_lastMasterPresentationMs = DVBRIDGE::DiagnosticNowMs();
            }
            const double elapsed = std::chrono::duration<double,std::milli>(
                std::chrono::steady_clock::now()-started).count();
            const auto verdict = m_presentStall.Presented(plain,elapsed);
            if (verdict != CDVPresentStall::Verdict::NONE)
              DVBRIDGE::DiagnosticLog(LOGWARNING,
                  "CB1 HDMI presentation: completed_commit_ms={:.1f} action={}",elapsed,
                  verdict == CDVPresentStall::Verdict::GIVE_UP ? "restore-ordinary" : "observe");
            if (verdict == CDVPresentStall::Verdict::GIVE_UP)
            {
              // The commit was accepted: retain its buffer until ordinary restoration.
              drm->FailDVActivation(ETIMEDOUT);
              m_dvRejectedRoute = DVBRIDGE::OutputRoute::NativeDV;
              m_dvRecoveryPending = true;
              m_dvBridge->Cancel();
              if (!m_dvContext->FenceLastUse()) m_dvRollbackFailed = true;
              std::lock_guard lock(m_dvCapabilityMutex);
              m_dvFallbackActive = true;
            }
          }
        }
        else if (measuredBuffer) m_GBM->GetDevice().GetSurface().CompleteTransactionalBuffer(false);
        else if (asynchronous) drm->FlipPageTransactional(nullptr);
      }
      else if (asynchronous) drm->FlipPageTransactional(nullptr);
    }
    const bool studioConfirmed = m_dvBridge && m_dvBridge->Presented(presented,submitted,m_cb1PageSource.Valid());
    if (studioConfirmed)
    {
      if (m_studioCapturePending)
        m_studioCaptureAccepted = true;
      m_hdmiTrace.Presented();
      PublishVideoSource(true, submitted.sourceSideData);
      PublishSubmittedSource(submitted);
      m_previousSourceStream = m_preparedSource.stream;
      m_previousSourcePts = m_preparedSourcePts;
      DVBRIDGE::PlaybackNotification::NativeOutputAccepted(DVBRIDGE::StreamTelemetry::Read().output);
      const auto* plane=m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
      DVBRIDGE::StreamTelemetry::NativeFormat(
          {submitted.identity.stream,submitted.identity.picture,submitted.identity.revision},
          plane ? plane->GetFormat() : 0,m_nWidth,m_nHeight,m_DRM->GetCurrentMode().fRefreshRate);
      DVBRIDGE::StreamTelemetry::PublishNativeInfo(submitted.informationGeneration, m_studioCapturePending);
#ifdef CB1_HAS_HDR10_AI
      if (page)
      {
        auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
        if (drm && drm->HasPendingCB1Page())
          m_generatedPage=page;
        else
          CompleteGeneratedPage(*page,{});
      }
      else if (m_dvBridge->GeneratedCurvePresented(submitted))
        RecordGeneratedCurvePresented(submitted.informationGeneration,submitted.selectionRevision);
#endif
#ifdef CB1_HAS_HDR10_AI
      // The candidate transaction publishes itself only after the final KMS receipt.
      if (!page || (!m_generatedOwner && !DVBRIDGE::GeneratedRecoveryPending(
          submitted.informationGeneration,submitted.selectionRevision)))
#endif
        FinishOutputCurveSwitch(submitted.informationGeneration, submitted.selectionRevision, true, submitted.recipe);
    }
    {
      const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      m_managedStudio.Presented(submitted.sequence, studioConfirmed, drm && drm->HasPendingCB1Page());
    }
    if (presented)
    {
      CompleteDVOutputSurface(true);
      m_dvActivating = false;
      if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM)) drm->SetDVActivationPending(false);
      m_hdrDeepColorPrevious.reset();
    }
    else
    {
      bool generatedTransport = false;
#ifdef CB1_HAS_HDR10_AI
      // A presentation failure is not a cadence verdict. Preserve the native DRM recovery path.
      generatedTransport = m_generatedOwner.has_value() || (m_dvBridge &&
          DVBRIDGE::GeneratedRecoveryPending(m_dvBridge->PendingSourceGeneration(),
                                             m_dvBridge->PendingSelectionRevision()));
      if (generatedTransport)
      {
        m_generatedOwner.reset();
        m_generatedPhysical = m_generatedQualified = false;
      }
#endif
      const bool rejectedCurve = m_dvBridge && FinishOutputCurveSwitch(m_dvBridge->PendingSourceGeneration(),
                                  m_dvBridge->PendingSelectionRevision(), false);
      if (generatedTransport || !rejectedCurve || HasPendingDVOutputSurface() || m_dvActivating)
        RejectDVOutputSurface();
    }
    m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = false;
    return;
  }
#endif

#ifdef HAVE_DVBRIDGE
  if (PresentGuiOutput(rendered, videoLayer))
    return;
#endif

  if (rendered || videoLayer)
  {
#ifdef CB1_HAS_HDR10_AI
    if (m_hdr10HandoffPending &&
        (!rendered || !m_hdr10HandoffPicture || m_hdr10HandoffFailures >= 3))
      return; // Keep the outgoing framebuffer while only the GUI is ready.
#endif
    bool async = !videoLayer && m_eglFence;
    std::shared_ptr<gbm_bo> carrier;
#ifdef HAVE_DVBRIDGE
    if (!m_nativeCurveDraw && m_nativeCurveAccepted && m_nativeCurveAccepted->pixelsChanged &&
        m_nativeCurveAccepted->circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative && m_videoSourceSideData &&
        m_nativeCurveAccepted->generation==CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() &&
        CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsPlayingVideo())
      return; // Await the movie draw for this buffer before staging its packet.
    if ((m_nativeCurveDraw && !rendered) || !CanPresentNativeCurve())
      return;
    if (!m_nativeCurveDraw && m_nativeCurveAccepted && m_nativeCurveAccepted->pixelsChanged &&
        !m_nativeSourceStaged && GetEotf() == KODI::UTILS::Eotf::PQ && m_queuedHdrMetadata)
    {
      // Configure can stage the next movie's source packet ahead of its first video draw.
      const auto* connector = m_DRM->GetConnector();
      if (connector && connector->GetPropertyValue("HDR_OUTPUT_METADATA") != *m_queuedHdrMetadata)
        return;
    }
    const bool curveTransition = m_nativeCurveDraw &&
        (DVBRIDGE::AwaitingCurveSwitch(m_nativeCurveDraw->selectionRevision) ||
         ((m_nativeCurveDraw->profileRevision || (m_nativeCurveAccepted && m_nativeCurveAccepted->profileRevision)) &&
         (!m_nativeCurveAccepted || m_nativeCurveAccepted->generation != m_nativeCurveDraw->generation ||
          m_nativeCurveAccepted->selectionRevision != m_nativeCurveDraw->selectionRevision ||
          m_nativeCurveAccepted->curveId != m_nativeCurveDraw->curveId ||
          m_nativeCurveAccepted->profileRevision != m_nativeCurveDraw->profileRevision ||
          m_nativeCurveAccepted->resourceRevision != m_nativeCurveDraw->resourceRevision ||
          m_nativeCurveAccepted->pixelsChanged != m_nativeCurveDraw->pixelsChanged)));
    if (curveTransition) async = false;
    const bool pascal = NativePacked422() || m_pascalHDRMode == PascalHDRMode::Native;
    if (pascal)
    {
      if (!rendered || !m_videoSourceSideData) return;
      carrier = BlitNativePascalHDRFrame();
      if (!carrier || (!NativePacked422() && !StageNativePascalHDR10())) return;
      async = false;
    }
#endif
#ifdef CB1_HAS_HDR10_AI
    async = async && !m_hdr10HandoffPending;
#endif
    if (rendered && !carrier)
    {
      if (GetGfxContext().GetStereoMode() == RenderStereoMode::SPLIT_HORIZONTAL)
      {
        const auto mode = m_DRM->GetCurrentMode();
        if (mode.iBlanking > 0 && mode.iScreenHeight == m_nHeight)
        {
          // The two eye passes leave HDMI active space untouched.
          GLint scissor[4];
          GLfloat clearColor[4];
          glGetIntegerv(GL_SCISSOR_BOX, scissor);
          glGetFloatv(GL_COLOR_CLEAR_VALUE, clearColor);
          const bool scissorEnabled = glIsEnabled(GL_SCISSOR_TEST);
          if (!scissorEnabled)
            glEnable(GL_SCISSOR_TEST);
          glScissor(0, (m_nHeight - mode.iBlanking) / 2, m_nWidth, mode.iBlanking);
          glClearColor(0, 0, 0, 1);
          glClear(GL_COLOR_BUFFER_BIT);
          glClearColor(clearColor[0], clearColor[1], clearColor[2], clearColor[3]);
          glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
          if (!scissorEnabled)
            glDisable(GL_SCISSOR_TEST);
        }
      }

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
      if (async)
      {
        int fd = m_DRM->TakeOutFenceFd();
        if (fd != -1)
        {
          m_eglFence->CreateKMSFence(fd);
          m_eglFence->WaitSyncGPU();
        }

        m_eglFence->CreateGPUFence();
      }
#endif

      if (!m_eglContext.TrySwapBuffers())
      {
        CEGLUtils::Log(LOGERROR, "eglSwapBuffers failed");
        throw std::runtime_error("eglSwapBuffers failed");
      }

#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
      if (async)
      {
        int fd = m_eglFence->FlushFence();
        m_DRM->SetInFenceFd(fd);

        m_eglFence->WaitSyncCPU();
      }
#endif
    }

#ifdef HAVE_DVBRIDGE
    AnnounceCB1Mode(false);
    const int nativeHDR10PlusFallback = StageNativeHDR10Plus();
#endif
#ifdef CB1_HAS_HDR10_AI
    if (m_hdr10HandoffPending)
    {
      const bool accepted = PresentHDR10Handoff(*m_hdr10HandoffPicture,
                                                m_nativeCurveDraw && m_nativeCurveDraw->pixelsChanged);
      const bool finishedCurve = CompleteNativeCurveFrame(accepted);
      CompleteCB1Mode(accepted, false);
      if (accepted)
      {
        m_hdr10HandoffPending = false;
        m_hdmiTrace.Presented();
        PublishVideoSource(true, m_videoSourceSideData);
#ifdef HAVE_DVBRIDGE
        if (m_videoSourceSideData)
          ConfirmCapture({m_videoSourceSideData, m_nativeTestImage.lock()});
#endif
      }
      else if (finishedCurve)
        m_hdr10HandoffFailures = 0; // Redraw with the previous accepted curve.
      else if (++m_hdr10HandoffFailures == 3)
      {
        CLog::Log(LOGERROR, "HDR10 handoff rejected, stopping playback");
        CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_STOP);
      }
      CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
      return;
    }
#endif
#ifdef HAVE_DVBRIDGE
    NativeCurveHDR curveHDR;
    const bool changedPQ = m_nativeCurveDraw &&
        (CB1::ToneCurves::IsNativePQ(m_nativeCurveDraw->circuit) ||
         m_nativeCurveDraw->circuit == CB1::ToneCurves::CurveCircuit::Hdr10PlusNative) &&
        (m_nativeCurveDraw->pixelsChanged || (m_nativeCurveAccepted && m_nativeCurveAccepted->pixelsChanged));
    if (GetEotf() == KODI::UTILS::Eotf::PQ && (changedPQ || LeavingCorrectedKodiPQ()) &&
        !PrepareNativeCurveHDR(*m_videoSourceSideData, m_nativeCurveDraw && m_nativeCurveDraw->pixelsChanged, curveHDR))
    {
      CompleteNativeCurveFrame(false);
      return;
    }
    const bool plusGrade=m_nativeCurveDraw && m_nativeCurveDraw->pixelsChanged &&
        m_nativeCurveDraw->circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative;
    const bool replacingPlus=m_nativeCurveAccepted && m_nativeCurveAccepted->pixelsChanged &&
        m_nativeCurveAccepted->circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative;
    const bool ordinaryVideo = rendered && !videoLayer && m_videoFrameRendered;
    bool accepted = CWinSystemGbm::FlipPage(rendered, videoLayer, async, carrier,
                                            plusGrade || replacingPlus || curveTransition || curveHDR.id,curveHDR.id);
    if (plusGrade)
    {
      const auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      accepted=accepted && drm && drm->HDR10PlusActive() && !drm->LastCommitFellBack();
      if (accepted) m_plusBlockedGeneration=0;
      if (!accepted)
        BlockHDR10PlusCurve(m_nativeCurveDraw->generation,m_nativeCurveDraw->selectionRevision,42661);
    }
    if (accepted && !m_DRM->LastCommitFellBack())
      AcceptNativeCurveHDR(curveHDR);
    CompleteNativeCurveFrame(accepted && !m_DRM->LastCommitFellBack());
#else
    const bool accepted = CWinSystemGbm::FlipPage(rendered, videoLayer, async, carrier);
#endif
#ifdef HAVE_DVBRIDGE
    RecordVideoFlip(ordinaryVideo && accepted, m_cb1RenderPts);
    if (carrier && accepted) (NativePacked422() ? m_packedHDR : m_pascalHDRScanout)->Presented();
    if (auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
      CompleteCB1Mode(accepted,false);
#endif
    if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    {
      PublishVideoSource(accepted, m_videoSourceSideData);
#ifdef HAVE_DVBRIDGE
      if (accepted && m_videoSourceSideData)
        ConfirmCapture({m_videoSourceSideData, m_nativeTestImage.lock()});
#endif
      CheckFloatOutput(drm->LastPageAccepted());
    }
#ifdef HAVE_DVBRIDGE
    if (auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    {
      const bool committed = accepted && !drm->LastCommitFellBack();
      if (m_dvSelection.reason != DVBRIDGE::OutputReason::ProcessingPending)
        DVBRIDGE::PlaybackNotification::OrdinaryOutputAccepted(committed);
      if (committed &&
          CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->IsPlayingVideo())
      {
        auto& cache=CServiceBroker::GetDataCacheCore();
        static uint64_t previousGeneration{};
        static std::chrono::steady_clock::time_point next;
        const auto generation=cache.GetVideoProcessingGeneration();
        const auto now=std::chrono::steady_clock::now();
        const auto previous = cache.GetVideoProcessingInfo();
        const int fallback = !drm->HDR10PlusActive() && GetEotf() == KODI::UTILS::Eotf::PQ
                                 ? nativeHDR10PlusFallback : 0;
        const auto outputType = drm->HDR10PlusActive() ? VideoOutputType::HDR10Plus :
            GetEotf() == KODI::UTILS::Eotf::PQ ? VideoOutputType::HDR10 :
            GetEotf() == KODI::UTILS::Eotf::HLG ? VideoOutputType::HLG : VideoOutputType::SDR;
        const int gamut = outputType == VideoOutputType::SDR && IsNativeSDRVideo()
                              ? (NativeSDRBT2020Committed() ? DVBRIDGE_GAMUT_BT2020
                                                             : DVBRIDGE_GAMUT_BT709)
                              : 0;
        const auto* curve = m_nativeCurveAccepted && m_nativeCurveAccepted->generation == generation &&
            (CB1::ToneCurves::IsKodiDefaultPQ(m_nativeCurveAccepted->circuit) ||
             (m_nativeCurveAccepted->circuit == CB1::ToneCurves::CurveCircuit::Hdr10PlusNative &&
              (outputType == VideoOutputType::HDR10Plus ||
               (!HDR10PlusCurveLab() && !m_nativeCurveAccepted->profileRevision &&
                !m_nativeCurveAccepted->pixelsChanged &&
                (outputType == VideoOutputType::HDR10 || outputType == VideoOutputType::SDR)))) ||
             (m_nativeCurveAccepted->circuit == CB1::ToneCurves::CurveCircuit::SdrDefault &&
              outputType == VideoOutputType::SDR) ||
             (m_nativeCurveAccepted->circuit == CB1::ToneCurves::CurveCircuit::HlgNative &&
              (outputType == VideoOutputType::HLG ||
               (outputType == VideoOutputType::SDR && !m_nativeCurveAccepted->profileRevision &&
                !m_nativeCurveAccepted->curveAvailable))) ||
             (m_nativeCurveAccepted->circuit == CB1::ToneCurves::CurveCircuit::Hdr10Native &&
              (outputType == VideoOutputType::HDR10 ||
               (outputType == VideoOutputType::SDR && !m_nativeCurveAccepted->profileRevision &&
                !m_nativeCurveAccepted->curveAvailable)))) ? &*m_nativeCurveAccepted : nullptr;
        if (m_studioCapturePending || generation!=previousGeneration || now>=next || previous.output.flags ||
            previous.output.nativeCurveCircuit != (curve ? static_cast<int>(curve->circuit) : -1) ||
            previous.output.nativeCurveReason != (curve ? curve->reason : 0) ||
            previous.output.toneCurveId != (curve ? curve->curveId : 0) ||
            previous.output.toneCurveRevision != (curve ? curve->profileRevision : 0) ||
            previous.output.selectionRevision != (curve ? curve->selectionRevision : 0) ||
            previous.output.nativeCurveGeometry != (curve ? std::optional{curve->curveAvailable} : std::nullopt) ||
            previous.nativeHDR10PlusFallbackLabel != fallback ||
            previous.outputType != outputType || previous.output.gamut != gamut)
        {
          auto info=DVBRIDGE::NativeProcessingInfo(DVBRIDGE::StreamTelemetry::Read());
          info.output = {};
          info.output.gamut = gamut;
          if (curve)
          {
            if (curve->circuit == CB1::ToneCurves::CurveCircuit::DvKodiDefault)
              info.output.renderingCircuit = 40814;
            else if (curve->circuit == CB1::ToneCurves::CurveCircuit::Hdr10PlusKodiDefault)
              info.output.renderingCircuit = 40866;
            if (curve->circuit == CB1::ToneCurves::CurveCircuit::SdrDefault)
              info.output.renderingCircuit = 42656;
            info.output.nativeCurveCircuit = static_cast<int>(curve->circuit);
            info.output.nativeCurveReason = curve->reason;
            info.output.nativeCurveGeometry = curve->curveAvailable;
            info.output.stream = curve->generation;
            info.output.picture = curve->serial;
            info.output.revision = curve->selectionRevision;
            info.output.selectionRevision = curve->selectionRevision;
            info.output.toneCurve = curve->name;
            info.output.toneCurveId = curve->curveId;
            info.output.toneCurveRevision = curve->profileRevision;
          }
          info.outputType = outputType;
          info.nativeHDR10PlusFallbackLabel = fallback;
          if (info.profile == 20 && m_dvSelection.route == DVBRIDGE::OutputRoute::Vanilla)
            info.p20FallbackLabel = CDVPlaybackInfo::ReasonLabel(m_dvSelection.reason);
          if (cache.SetVideoProcessingInfo(info.informationGeneration,info))
          {
            previousGeneration=generation;
            next=now+std::chrono::milliseconds(500);
          }
        }
      }
    }
#endif
  }
  else
  {
    KODI::TIME::Sleep(10ms);
  }


}

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbmGLESContext::HasPendingCB1VideoPresentation() const
{
  const auto* drm = dynamic_cast<const CDRMAtomic*>(m_DRM.get());
  const auto& pageSource = m_playerLedPage ? m_playerLedPage->decoded : m_cb1PageSource;
  // A refresh that only recomposes the last source does not advance playback.
  return m_deferredOrdinaryPicture || ((m_dvFrame || m_cb1SourcePreparing) && m_preparedSource.Valid() &&
          m_preparedSource != m_cb1DisplayedSource) ||
         (drm && drm->HasPendingCB1Page() && pageSource.Valid() &&
          pageSource != m_cb1DisplayedSource) ||
         (m_dvBridge && m_dvBridge->PlayerLedCpuHasNewPicture(m_cb1DisplayedSource));
}

void CWinSystemGbmGLESContext::RejectPlayerLedSwitch(uint64_t generation, uint64_t revision)
{
  if (FinishOutputCurveSwitch(generation, revision, false))
    m_dvResumePlayerLed = m_confirmedPlayerLedTransport &&
        DVBRIDGE::FrameOutputSettings().output == DVBRIDGE::OutputMode::PlayerLed;
}

bool CWinSystemGbmGLESContext::RecoverPlayerLedSwitch()
{
  if (!std::exchange(m_dvResumePlayerLed, false) || m_dvStopPending ||
      !m_confirmedPlayerLedTransport || !m_dvState.Captured() || !m_dvBridge ||
      !m_dvBridge->PlayerLed())
    return false;

  const auto preferences = DVBRIDGE::FrameOutputSettings();
  const auto transport = DVBRIDGE::SelectLldvTransport(GetLldvConnectorStatus(), preferences.lldvFormat);
  if (preferences.output != DVBRIDGE::OutputMode::PlayerLed || transport != *m_confirmedPlayerLedTransport)
    return false;

  // The next frame is packed for the previous format. When the failed candidate
  // reached scanout, that frame also replaces its buffer and connector properties.
  // Keep the DV connector session through this recovery, including the prior surface
  // when its atomic request was the last accepted one.
  m_dvRecoveryPending = m_dvSuperseded = m_dvActivating = false;
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    drm->SetDVActivationPending(false);
  return true;
}

bool CWinSystemGbmGLESContext::ValidatePlayerLedSwitch(const VideoPicture& picture)
{
  const auto preferences = DVBRIDGE::FrameOutputSettings();
  if (!DVBRIDGE::AwaitingCurveSwitch(preferences.revision) ||
      SelectedDVOutput(&picture).policy.mode != DVBRIDGE_MODE_PLAYER_LED)
    return true;
  const auto status = GetLldvConnectorStatus();
  const auto transport = DVBRIDGE::SelectLldvTransport(status, preferences.lldvFormat);
  if (transport.connectorId &&
      DVBRIDGE::LldvSwitchMatches(preferences.revision, status.connectorId, status.edidGeneration,
                                   DVBRIDGE::LldvTransportBit(transport)))
    return true;

  RejectPlayerLedSwitch(CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration(),
                        preferences.revision);
  RejectDVOutputSurface();
  if (!m_dvRecoveryPending)
    m_dvResumePlayerLed = false;
  return false;
}

bool CWinSystemGbmGLESContext::PresentPlayerLedFrame()
{
  if (m_dvSelection.route != DVBRIDGE::OutputRoute::PlayerLed || !m_dvState.Captured())
    return false;
  if (!m_dvBridge || (!m_dvFrame && !m_dvBridge->PlayerLedCpuPending())) return true;
  const auto selectionRevision = m_dvBridge->PendingSelectionRevision();
  const auto generation = m_dvBridge->PendingSourceGeneration();
  const auto status = GetLldvConnectorStatus();
  const auto transport = DVBRIDGE::SelectLldvTransport(status, m_dvSelection.lldvFormat);
  if (!transport.connectorId ||
      !DVBRIDGE::LldvSwitchMatches(selectionRevision, status.connectorId, status.edidGeneration,
                                   DVBRIDGE::LldvTransportBit(transport)) ||
      status.edidGeneration != m_dvSelection.lldvEdidGeneration ||
      status.display.status != DVBRIDGE::LldvEdidStatus::Ready)
  {
    RejectPlayerLedSwitch(generation, selectionRevision);
    DiscardDVBridgeFrame();
    m_dvSuperseded = m_dvActivating = true;
    RejectDVOutputSurface();
    return true;
  }
  if (m_dvBridge->PlayerLedCpuPending())
  {
    // A seek invalidates the native source generation before decoding can resume.
    if (!m_dvBridge->PlayerLedCpuCurrent(CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration()))
      DiscardDVBridgeFrame();
    else
      PresentPlayerLedCpu(transport);
    return true;
  }
  bool accepted = false;
  CDVBridgeGLES::Submission submission;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (drm && transport.connectorId && transport.edidGeneration == m_dvSelection.lldvEdidGeneration &&
      transport.rgbScanoutBits == m_dvSelection.lldvRgbScanoutBits &&
      m_dvBridge->PackPlayerLed(transport))
  {
    submission = m_dvBridge->CaptureSubmission();
    m_managedStudio.Begin(*this, *m_dvBridge, submission.sequence);
    submission.sourceSideData = m_videoSourceSideData;
    submission.capture = {m_preparedCapture.source, std::move(m_preparedCapture.picture)};
    // Format changes always commit synchronously. Once the link is stable,
    // use the same acquire/retire fences as the other CB1 circuits.
    const bool asynchronous = !DVBRIDGE::AwaitingCurveSwitch(selectionRevision) &&
        status.timingCommitted && status.active == transport.format &&
        status.activeForced == transport.forced && status.activeRgbScanoutBits == transport.rgbScanoutBits &&
        status.activeExperimentalPacked12 == transport.experimentalPacked12 &&
        !drm->HasPendingRequest() &&
        CreateCB1GPUFence(submission);
    if (m_eglContext.TrySwapBuffers())
    {
      AnnounceCB1Mode(true);
      drm->SetCB1PresentationPts(m_preparedRenderPts);
      accepted = FlipPlayerLedPage(m_dvState, transport, asynchronous);
      if (!accepted) RefreshPlayerLedRejection(transport);
      CompleteCB1Mode(accepted, true);
    }
    else if (asynchronous)
      drm->FlipPageTransactional(nullptr);
  }
  auto frame = m_dvBridge->SubmitPlayerLed(accepted, submission);
  m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = false;
  if (accepted)
    CompleteDVOutputSurface(true); // Even a failed readback must retain its scanout.
  if (frame && drm && drm->HasPendingCB1Page())
  {
    m_playerLedPage = std::move(frame);
    m_playerLedPagePts = m_preparedSourcePts;
  }
  else if (!frame || !FinishPlayerLedFrame(*frame, m_preparedSourcePts))
  {
    m_managedStudio.Finish(false);
    if (!frame)
      RejectPlayerLedSwitch(generation, selectionRevision);
    m_dvActivating = true;
    RejectDVOutputSurface();
  }
  else if (m_studioCapturePending)
  {
    // The current synchronous frame was confirmed, not a delayed CPU/page receipt.
    DVBRIDGE::StreamTelemetry::PublishNativeInfo(frame->submission.informationGeneration, true);
    m_studioCaptureAccepted = true;
  }
  return true;
}

void CWinSystemGbmGLESContext::PresentPlayerLedCpu(const DVBRIDGE::LldvTransport& transport)
{
  auto output = m_dvBridge->TakePlayerLedCpu();
  if (!output) return;
  if (output->frame.source.informationGeneration !=
      CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
  {
    close(output->acquire);
    DiscardDVBridgeFrame();
    return;
  }
  const auto& requested = output->frame.transport;
  if (requested.edidGeneration != transport.edidGeneration && transport.connectorId)
  {
    if (output->acquire >= 0) close(output->acquire);
    RejectPlayerLedSwitch(output->frame.submission.informationGeneration,
                        output->frame.submission.selectionRevision);
    DiscardDVBridgeFrame();
    return;
  }
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  bool accepted = false;
  if (drm && transport.connectorId && transport == requested &&
      DVBRIDGE::LldvSwitchMatches(output->frame.submission.selectionRevision,
                                  transport.connectorId, transport.edidGeneration,
                                  DVBRIDGE::LldvTransportBit(transport)))
  {
    const int prior = drm->TakeOutFenceFd();
    if (prior >= 0) close(prior);
    drm->SetInFenceFd(output->acquire);
    AnnounceCB1Mode(true);
    drm->SetCB1PresentationPts(output->renderPts);
    accepted = FlipPlayerLedPage(m_dvState, transport, true, output->buffer, std::move(output->lease));
    if (!accepted) RefreshPlayerLedRejection(transport);
    CompleteCB1Mode(accepted, true);
  }
  else if (output->acquire >= 0)
    close(output->acquire);

  if (accepted)
  {
    CompleteDVOutputSurface(true);
    if (drm->HasPendingCB1Page())
    {
      m_playerLedPage = std::move(output->frame);
      m_playerLedPagePts = output->pts;
      return;
    }
    if (FinishPlayerLedFrame(output->frame, output->pts)) return;
  }
  else
    RejectPlayerLedSwitch(output->frame.submission.informationGeneration,
                        output->frame.submission.selectionRevision);
  m_dvActivating = true;
  RejectDVOutputSurface();
}

void CWinSystemGbmGLESContext::RefreshPlayerLedRejection(const DVBRIDGE::LldvTransport& transport)
{
  auto status = GetLldvConnectorStatus(true);
  if (status.connectorId != transport.connectorId || status.edidGeneration != transport.edidGeneration ||
      !(status.currentRejected & DVBRIDGE::LldvTransportBit(transport)))
    return;

  // Retire this carrier before Auto prepares another format on the same mode.
  if (DVBRIDGE::SelectLldvTransport(status, m_dvSelection.lldvFormat).connectorId)
    m_dvSuperseded = true;
  else if ((transport.forced || transport.experimentalPacked12) &&
           m_dvState.CapturedBackend() == CDVBridgeState::Backend::NVIDIA &&
           m_dvActivating && !m_dvStopPending && m_dvActivationStream &&
           m_previousSourceStream != m_dvActivationStream && m_dvActivationPolicy &&
           m_dvBridge && m_dvBridge->AuthoredPlayerLed())
  {
    // At startup a rejected experimental carrier has no previous picture to
    // restore. Retire it through the normal rollback before preparing HDR10.
    const auto caps = GetDVOutputCapabilities(nullptr);
    if (caps.hdr10 && !caps.HDR10DepthLimited() &&
        DVBRIDGE::UsePlayerLedStartupFallback(m_dvActivationPolicy))
      m_dvSuperseded = true;
  }
  std::lock_guard lock(m_dvCapabilityMutex);
  m_dvLldvStatus = std::move(status);
}

void CWinSystemGbmGLESContext::ConfirmCapture(const CaptureReceipt& capture)
{
  if (!capture.picture && !m_captureActive)
    return;
  auto& cache = CServiceBroker::GetDataCacheCore();
  if (capture.source)
    m_captureActive = cache.SetPresentedTestImage(capture.source, capture.picture);
  else
  {
    cache.ClearPresentedTestImage();
    m_captureActive = false;
  }
}

void CWinSystemGbmGLESContext::PublishSubmittedSource(const CDVBridgeGLES::Submission& submission)
{
  if (m_cb1PageSource.Valid())
    m_pageCapture = submission.capture;
  else
    ConfirmCapture(submission.capture);
}

void CWinSystemGbmGLESContext::TrackCB1VideoPage(bool pending)
{
  if (pending)
    m_cb1PageSource = m_preparedSource;
  else
    m_cb1DisplayedSource = m_preparedSource;
}

bool CWinSystemGbmGLESContext::CompleteDVBridgePage(int timeoutMs)
{
  if (!CWinSystemGbm::CompleteDVBridgePage(timeoutMs))
  {
    auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    m_dvModeSwitchDeferred = drm && drm->CanWaitForCB1Page();
    return false;
  }
  if (m_dvBridge)
    m_dvBridge->ConfirmStudioAnalyzerPage();
  if (m_cb1PageSource.Valid())
  {
    m_cb1DisplayedSource = m_cb1PageSource;
    m_cb1PageSource = {};
    if (m_pageCapture)
    {
      ConfirmCapture(*m_pageCapture);
      m_pageCapture.reset();
    }
  }
#ifdef CB1_HAS_HDR10_AI
  if (m_generatedPage)
  {
    const auto page=*m_generatedPage;
    m_generatedPage.reset();
    auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    if (drm) CompleteGeneratedPage(page,drm->TakeGeneratedTiming());
  }
#endif
  m_managedStudio.CompletePage();
  if (!m_playerLedPage) return true;
  auto frame = std::move(*m_playerLedPage);
  m_playerLedPage.reset();
  if (FinishPlayerLedFrame(frame, m_playerLedPagePts)) return true;
  m_managedStudio.Finish(false);
  m_dvActivating = true;
  RejectDVOutputSurface();
  return false;
}

bool CWinSystemGbmGLESContext::FinishPlayerLedFrame(
    const CDVBridgeGLES::PlayerLedFrame& frame, double pts)
{
  const auto& submission = frame.submission;
  const auto status = GetLldvConnectorStatus();
  if (!DVBRIDGE::LldvSwitchMatches(submission.selectionRevision, status.connectorId,
                                  status.edidGeneration, DVBRIDGE::LldvTransportBit(frame.transport)) ||
      frame.transport.edidGeneration != status.edidGeneration ||
      frame.transport.connectorId != status.connectorId)
  {
    RejectPlayerLedSwitch(submission.informationGeneration, submission.selectionRevision);
    m_dvSuperseded = true;
    return false;
  }
  if (!m_dvBridge || status.activeExperimentalPacked12 != frame.transport.experimentalPacked12 ||
      !m_dvBridge->ConfirmPlayerLed(frame, status))
  {
    RejectPlayerLedSwitch(submission.informationGeneration, submission.selectionRevision);
    return false;
  }
  m_confirmedPlayerLedTransport = frame.transport;
  m_dvResumePlayerLed = false;
  m_cb1DisplayedSource = frame.decoded;
  m_hdmiTrace.Presented();
  PublishVideoSource(true, submission.sourceSideData);
  ConfirmCapture(submission.capture);
  m_previousSourceStream = submission.identity.stream;
  m_previousSourcePts = pts;
  DVBRIDGE::PlaybackNotification::NativeOutputAccepted(DVBRIDGE::StreamTelemetry::Read().output);
  const auto* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  DVBRIDGE::StreamTelemetry::NativeFormat(
      {submission.identity.stream, submission.identity.picture, submission.identity.revision},
      plane ? plane->GetFormat() : 0, m_nWidth, m_nHeight, m_DRM->GetCurrentMode().fRefreshRate);
  DVBRIDGE::StreamTelemetry::PublishNativeInfo(submission.informationGeneration);
  FinishOutputCurveSwitch(submission.informationGeneration, submission.selectionRevision, true);
  m_dvActivating = false;
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM)) drm->SetDVActivationPending(false);
  m_hdrDeepColorPrevious.reset();
  m_managedStudio.Presented(submission.sequence, true);
  return true;
}

int CWinSystemGbmGLESContext::StageNativeHDR10Plus()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm) return 0;
  std::optional<std::array<uint8_t, CB1_HDR10PLUS_VSIF_BYTES>> packet;
  const auto& source = m_videoSourceSideData;
  const uint64_t generation = CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration();
  if (m_nativeCurveDraw && m_nativeCurveDraw->circuit==CB1::ToneCurves::CurveCircuit::Hdr10PlusNative &&
      m_nativeCurveDraw->pixelsChanged)
  {
    drm->StageHDR10Plus(m_plusTap.packet,generation,true);
    return 0;
  }
  const bool passthrough =
      DVBRIDGE::hdr10PlusPlaybackMode.load() == DVBRIDGE::HDR10SourceMode::HDR10PlusPassthrough;
  // A GUI repaint may refresh an existing VSIF; only original video pixels can start one.
  const bool sourcePixels = m_nativeCurveDraw ? !m_nativeCurveDraw->pixelsChanged :
      m_nativeSourceStaged || drm->HDR10PlusActive();
  const auto* metadata = passthrough && sourcePixels && source && source->Generation() == generation ?
      source->HDR10Plus() : nullptr;
  if (metadata) m_nativeKodiPQ = {};
  if (passthrough && HDR10PlusCurveLab()) m_plusUIReason=HDR10PlusCurveReason(metadata?metadata->application_version:0);
  const char* reason = "no-source-metadata";
  int fallback = 0;
  if (metadata)
  {
    const auto* display = GetDisplayInfo();
    if (GetEotf() != KODI::UTILS::Eotf::PQ)
      reason = "output-not-pq";
    else if (GetOutputBitDepth() < 10)
    {
      reason = "output-buffer-below-10-bit";
      fallback = 41334;
    }
    else if (!drm->GetConnector() || !drm->GetConnector()->SupportsHDR10PlusOutput())
    {
      reason = "driver-unsupported";
      fallback = 41335;
    }
    else if (!display || display->HDR10PlusVersion() < metadata->application_version)
    {
      reason = "display-unsupported";
      fallback = 41336;
    }
    else
    {
      const bool overlay = CServiceBroker::GetGUI()->GetWindowManager().HasVisibleControls() ||
          CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()->HasVisibleOverlay();
      std::array<uint8_t, CB1_HDR10PLUS_VSIF_BYTES> bytes{};
      const auto status = cb1_hdr10plus_vsif(bytes.data(), metadata, overlay, true);
      reason = status == CB1_HDR10PLUS_OK ? "staged" :
          status == CB1_HDR10PLUS_INVALID ? "invalid-metadata" : "unrepresentable-metadata";
      fallback = status == CB1_HDR10PLUS_OK ? 41337 : 41338;
      if (status == CB1_HDR10PLUS_OK) packet = bytes;
    }
  }
  drm->StageHDR10Plus(std::move(packet), generation);
  if (m_hdr10plusReason != reason)
  {
    if (!metadata || DVBRIDGE::DiagnosticLog(LOGINFO,
        "HDR10+ output: {} app_version={} country={:#x} windows={} target={}/{} actual_peak={} mastering_peak={} saturation={} tone_mapping={} anchors={} percentiles={} slot5={}/{} slot10={}/{} generation={}",
        reason,metadata->application_version,metadata->itu_t_t35_country_code,metadata->num_windows,
        metadata->targeted_system_display_maximum_luminance.num,metadata->targeted_system_display_maximum_luminance.den,
        metadata->targeted_system_display_actual_peak_luminance_flag,metadata->mastering_display_actual_peak_luminance_flag,
        metadata->params[0].color_saturation_mapping_flag,metadata->params[0].tone_mapping_flag,
        metadata->params[0].num_bezier_curve_anchors,metadata->params[0].num_distribution_maxrgb_percentiles,
        metadata->params[0].distribution_maxrgb[1].percentile.num,metadata->params[0].distribution_maxrgb[1].percentile.den,
        metadata->params[0].distribution_maxrgb[2].percentile.num,metadata->params[0].distribution_maxrgb[2].percentile.den,generation))
    {
      m_hdr10plusReason = reason;
      if (metadata && (m_hdr10plusReason == "invalid-metadata" ||
                       m_hdr10plusReason == "unrepresentable-metadata"))
      {
        const auto& p = metadata->params[0];
        const auto rational = [](AVRational v) {
          return std::to_string(v.num) + "/" + std::to_string(v.den);
        };
        std::string distribution, anchors;
        for (size_t i = 0; i < std::min<size_t>(p.num_distribution_maxrgb_percentiles,
                                               std::size(p.distribution_maxrgb)); ++i)
          distribution += (i ? "," : "") + std::to_string(p.distribution_maxrgb[i].percentage) +
              ":" + rational(p.distribution_maxrgb[i].percentile);
        for (size_t i = 0; i < std::min<size_t>(p.num_bezier_curve_anchors,
                                               std::size(p.bezier_curve_anchors)); ++i)
          anchors += (i ? "," : "") + rational(p.bezier_curve_anchors[i]);
        DVBRIDGE::DiagnosticLog(LOGINFO,
            "HDR10+ statistics: distribution=[{}] maxscl=[{},{},{}] average={} bright={}",
            distribution, rational(p.maxscl[0]), rational(p.maxscl[1]), rational(p.maxscl[2]),
            rational(p.average_maxrgb), rational(p.fraction_bright_pixels));
        DVBRIDGE::DiagnosticLog(LOGINFO, "HDR10+ curve: knee={},{} anchors=[{}]",
            rational(p.knee_point_x), rational(p.knee_point_y), anchors);
      }
    }
  }
  return fallback;
}
#endif

bool CWinSystemGbmGLESContext::SupportsP20Compatibility() const
{
#ifdef HAVE_DVBRIDGE
  unsigned major = 0, minor = 0;
  GetRenderVersion(major, minor);
  return major >= 3 && IsExtSupported("GL_EXT_texture_norm16") &&
         (major > 3 || minor >= 2 || IsExtSupported("GL_EXT_copy_image") ||
          IsExtSupported("GL_OES_copy_image"));
#else
  return false;
#endif
}

bool CWinSystemGbmGLESContext::SetGuiCompositing(int colorTransfer)
{
  float gamma = 2.4f;
#ifdef HAVE_DVBRIDGE
  if (colorTransfer && m_sdrConversion)
  {
    double peak = 0, targetGamma = 0, black = 0;
    if (!dvbridge_sdr_target(&m_dvSelection.policy.sdr, &peak, &targetGamma, &black)) return false;
    gamma = static_cast<float>(targetGamma);
  }
#endif
  return ConfigureGuiCompositing(colorTransfer, gamma);
}

bool CWinSystemGbmGLESContext::ConfigureGuiCompositing(int colorTransfer, float gamma)
{
  if (colorTransfer == AVCOL_TRC_GAMMA22 && m_guiColorTransfer == colorTransfer &&
      m_guiCompositing && m_compositeShader && m_guiSDRGamma == gamma)
    return true;

  m_guiCacheValid = false;
  m_guiColorTransfer = colorTransfer;
  m_guiCompositing = (colorTransfer != 0);

  if (m_guiCompositing)
  {
    if (!m_compositeShader)
    {
      std::string defines;
      m_compositeShaderLimited = UseLimitedColor()
#ifdef HAVE_DVBRIDGE
          && !m_dvState.Captured() && !m_hdrConversion
#endif
          ;
      if (m_compositeShaderLimited)
        defines += "#define KODI_LIMITED_RANGE 1\n";
      m_compositeShader = std::make_unique<CGuiCompositeShaderGLES>(defines);
      if (!m_compositeShader->CompileAndLink())
      {
        CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to compile GUI composite shader");
        m_compositeShader.reset();
        m_guiCompositing = false;
        return false;
      }
    }

    if (!m_compositeShader->CreateLUTs(colorTransfer, gamma))
    {
      CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to create LUTs");
      m_compositeShader.reset();
      m_guiCompositing = false;
      return false;
    }
    const bool nativeSDR = colorTransfer == AVCOL_TRC_BT2020_10;
    m_compositeShader->SetSDRBT2020(nativeSDR, nativeSDR);
    m_guiSDRGamma = gamma;
  }
  else
  {
#ifdef HAVE_DVBRIDGE
    m_dvPQSubtitleFbo.Cleanup();
    m_dvMenuSubtitleFbo.Cleanup();
    m_dvPQSubtitleWidth = m_dvPQSubtitleHeight = 0;
    m_dvPQSubtitleDraws = 0;
    m_dvPQGuiMergeAttempted = m_dvPQGuiComposed = false;
    m_dvPQSubtitleRendering = m_dvPQSubtitleCleared = m_dvNativeGui = false;
#endif
    m_guiFbo.Cleanup();
    m_guiFboWidth = 0;
    m_guiFboHeight = 0;
    m_compositeShader.reset();
  }

  return m_guiCompositing;
}

#ifdef HAVE_DVBRIDGE
void CWinSystemGbmGLESContext::InvalidateGuiComposite()
{
  m_guiCacheValid = false;
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
}
#endif

bool CWinSystemGbmGLESContext::CanReuseGuiComposite() const
{
#ifdef HAVE_DVBRIDGE
  const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  const int dirtyAlgorithm = advanced->m_guiAlgorithmDirtyRegions;
  // A live redraw clears the entire GUI FBO; partial-scissor damage cannot repopulate it.
  if (advanced->m_guiVisualizeDirtyRegions ||
      (dirtyAlgorithm != DIRTYREGION_SOLVER_FILL_VIEWPORT_ALWAYS &&
       dirtyAlgorithm != DIRTYREGION_SOLVER_FILL_VIEWPORT_ON_CHANGE))
    return false;
  if (!(m_dvState.Captured() || m_hdrConversion) || !GetGfxContext().IsFullScreenVideo() ||
      !m_guiCompositing || !m_guiCacheValid ||
      !m_guiFbo.IsValid() || !m_guiFbo.IsBound() || !m_compositeShader ||
      m_guiFboWidth != m_nWidth || m_guiFboHeight != m_nHeight ||
      m_dvOverlays || m_dvSubtitleDraws || m_dvPQSubtitleDraws)
    return false;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->HasVisibleOverlay()) return false;
  const auto capture = CServiceBroker::GetCaptureService();
  return !capture || (capture->TakeActive(KODI::RENDERING::CAPTURE::CaptureContent::COMPOSITE).empty() &&
                      capture->TakeActive(KODI::RENDERING::CAPTURE::CaptureContent::VIDEO).empty());
#else
  return false;
#endif
}

namespace
{
bool SplitStereo(CGraphicContext& context)
{
  const auto mode = context.GetStereoMode();
  return mode == RenderStereoMode::SPLIT_HORIZONTAL || mode == RenderStereoMode::SPLIT_VERTICAL;
}

void ClearComposite(CGraphicContext& context)
{
  const bool scopedScissor = SplitStereo(context) && glIsEnabled(GL_SCISSOR_TEST);
  if (scopedScissor)
    glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  if (scopedScissor)
    glEnable(GL_SCISSOR_TEST);
}
} // namespace

bool CWinSystemGbmGLESContext::BeginGuiComposite(bool guiWillRender)
{
#ifdef HAVE_DVBRIDGE
  if (guiWillRender && (m_dvContext || m_dvState.Captured() || m_hdrConversion))
  {
    // AI priming can run before DV output or GUI compositing is active.
    // Restore Kodi's logical GUI state before either drawing path.
    CRect viewport;
    CRenderSystemGLES::GetViewPort(viewport);
    GLint before[4]{}, framebuffer{};
    const auto now = DVBRIDGE::DiagnosticNowMs();
    const bool report = DVBRIDGE::DiagnosticsEnabled() && m_dvGuiDiagnostic.Due(now);
    if (report)
    {
      // Bound GL queries even when the common diagnostic budget is exhausted.
      m_dvGuiDiagnostic.Emitted(now);
      glGetIntegerv(GL_VIEWPORT, before);
      glGetIntegerv(GL_FRAMEBUFFER_BINDING, &framebuffer);
    }
    CRenderSystemGLES::SetViewPort(viewport);
    if (report)
    {
      GLint after[4]{};
      glGetIntegerv(GL_VIEWPORT, after);
      DVBRIDGE::DiagnosticLog(LOGINFO,
          "CB1 GUI viewport: before={},{},{},{} after={},{},{},{} framebuffer={} fbo={}x{} window={}x{} dv={} hdr_conversion={}",
          before[0], before[1], before[2], before[3], after[0], after[1], after[2], after[3],
          framebuffer, m_guiFboWidth, m_guiFboHeight, m_nWidth, m_nHeight,
          m_dvState.Captured(), m_hdrConversion);
    }
  }
#endif
  if (guiWillRender)
  {
    // Video rendering and output recovery can leave the GL scissor disabled.
    const auto& context = GetGfxContext();
    glEnable(GL_SCISSOR_TEST);
    CRenderSystemGLES::SetScissors(context.StereoCorrection(context.GetScissors()));
  }
  if (!m_guiCompositing)
    return false;

  // the range is a compile time define, rebuild the shader when it changes
  const bool limited = UseLimitedColor()
#ifdef HAVE_DVBRIDGE
      && !m_dvState.Captured() && !m_hdrConversion
#endif
      ;
  if (m_compositeShader && m_compositeShaderLimited != limited)
  {
    m_compositeShader.reset();
    if (!SetGuiCompositing(m_guiColorTransfer))
      return false;
    // a skipped GUI walk would leave the GUI plane with the old range
    if (!guiWillRender)
      CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
  }

  m_guiWillRender = guiWillRender;

  int width = m_nWidth;
  int height = m_nHeight;

  // create or recreate FBO if size changed
  if (!m_guiFbo.IsValid() || m_guiFboWidth != width || m_guiFboHeight != height)
  {
    m_guiFbo.Cleanup();

    if (!m_guiFbo.Initialize())
    {
      CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to initialize GUI FBO");
      return false;
    }

    if (!m_guiFbo.CreateAndBindToTexture(GL_TEXTURE_2D, width, height, GL_RGBA))
    {
      CLog::Log(LOGERROR, "CWinSystemGbmGLESContext: failed to create GUI FBO texture {}x{}", width,
                height);
      m_guiFbo.Cleanup();
      return false;
    }

    if (GetEnabledFrontToBackRendering() && !m_guiFbo.AttachDepthBuffer(width, height))
    {
      CLog::Log(LOGERROR,
                "CWinSystemGbmGLESContext: failed to attach depth buffer to GUI FBO {}x{}", width,
                height);
      m_guiFbo.Cleanup();
      return false;
    }

    m_guiFboWidth = width;
    m_guiFboHeight = height;
    m_guiCacheValid = false;
    m_guiFboClean = false; // fresh FBO is undefined, force a clear
    CLog::Log(LOGDEBUG, "CWinSystemGbmGLESContext: created GUI FBO {}x{}", width, height);
  }

#ifdef HAVE_DVBRIDGE
  if ((m_dvState.Captured() || m_hdrConversion) && std::getenv("CB1_PRESENTATION_AUDIT"))
  {
    static unsigned redraws = 0, cached = 0;
    ++(guiWillRender ? redraws : cached);
    if ((redraws + cached) % 120 == 0)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 GUI cache: redraws={} cached={}", redraws, cached);
  }
#endif
  // Reuse only GUI content; RenderEx still prepares the current movie picture.
  if (!guiWillRender)
  {
    m_GUIElementCount = m_guiCachedElementCount;
    return true;
  }

#ifdef HAVE_DVBRIDGE
  m_dvPQGuiMergeAttempted = m_dvPQGuiComposed = false;
  m_dvSubtitleBounds = {};
  ++m_dvGUIContentGeneration;
  m_dvSubtitleDraws = 0;
  m_dvSubtitleContent = 0;
  m_dvPQSubtitleDraws = 0;
  m_dvPQSubtitleCleared = false;
  // The one prepared next picture already owns its packed subtitle composition.
  if (!m_cb1FramePending || !m_dvFrame)
    m_dvNativeGui = false;
#endif

  if (!m_guiFbo.BeginRender())
    return false;


  // Clear only when the FBO holds stale content; idle frames are already clean.
  if (!m_guiFboClean)
  {
    ClearComposite(GetGfxContext());
    m_guiFboClean = true;
  }
#ifdef HAVE_DVBRIDGE
  if (HasDVBridgeScreenshot() && (!m_dvPQSubtitleFbo.IsValid() ||
      m_dvPQSubtitleWidth != width || m_dvPQSubtitleHeight != height) && BeginDVPQSubtitle())
    EndDVPQSubtitle();
#endif

  return true;
}

void CWinSystemGbmGLESContext::EndGuiComposite()
{
  if (m_guiWillRender)
  {
    m_guiFbo.EndRender();
#ifdef HAVE_DVBRIDGE
    BindNativePascalHDRFramebuffer();
#endif
    m_guiCachedElementCount = GetGUIElementCount();
    m_guiCacheValid = true;
  }

#ifdef HAVE_DVBRIDGE
  // CB1 overwrites the full scanout raster, including exact black borders.
  if (m_dvState.Captured() || m_hdrConversion) return;
#endif

  // When the GUI render is skipped this frame, Flip(hasRendered=false, ...)
  // will skip eglSwapBuffers and the back-buffer contents never reach the
  // screen. Clearing it is pure waste. Gate on D2P because single-plane
  // never reaches !m_guiWillRender (the dirty-driven skip is gated on
  // IsRenderingVideoLayer()), so this is the only path that triggers.
  const bool isD2P = m_DRM && m_DRM->GetVideoPlane() != nullptr && m_DRM->GetGuiPlane() != nullptr;
  if (isD2P && !m_guiWillRender)
    return;

  // Clear the backbuffer before video renders. In the FBO compositing path,
  // video renders in the RenderEx pass with clear=false, so DrawBlackBars is
  // never called. Without this clear, letterbox areas retain stale content
  // from the swap chain when the display resolution doesn't change between
  // GUI and video playback.
  ClearComposite(GetGfxContext());
}

// CompositeGui is the last GL operation in the frame (called just before EndRender).
// GL state (blend mode, active texture, vertex arrays) is not restored afterward;
// the next frame's rendering sets its own state.
void CWinSystemGbmGLESContext::CompositeGui()
{
  if (!m_guiFbo.IsValid() || !m_guiFbo.IsBound() || !m_compositeShader)
    return;

  // Only update m_guiFboClean when GUI render fired this frame; otherwise the
  // FBO is in the same state as the previous frame and the flag stays as-is.
  // m_guiFboClean meaning depends on context:
  //   single-plane: "FBO is empty/clean" (no composite work needed)
  //   D2P:          "FBO is empty/clean AND back buffer cache is invalid"
  bool hasPQSubtitles = false;
#ifdef HAVE_DVBRIDGE
  hasPQSubtitles = !m_sdrConversion && HasDVBridgeScreenshot() && m_dvPQSubtitleDraws != 0;
  const bool behindMenu = m_dvMenuSubtitleFbo.IsValid() &&
                          m_dvMenuSubtitleGeneration == m_dvGUIContentGeneration;
  if (!behindMenu && m_dvMenuSubtitleFbo.IsValid() && !hasPQSubtitles)
    m_dvMenuSubtitleFbo.Cleanup();
#endif
  if (m_guiWillRender)
  {
    const bool guiEmpty = (GetGUIElementCount() ==
#ifdef HAVE_DVBRIDGE
                          (hasPQSubtitles ? m_dvPQSubtitleDraws : 0u)
#else
                          0u
#endif
    );
    m_guiFboClean = guiEmpty;
#ifdef HAVE_DVBRIDGE
    if (behindMenu && hasPQSubtitles &&
        GetGUIElementCount() == m_dvPQSubtitleDraws + m_dvMenuSubtitleDraws)
      m_guiFboClean = true;
#endif
    if (guiEmpty && !hasPQSubtitles)
      return;
  }
  else if (m_guiFboClean && !hasPQSubtitles)
  {
    return;
  }

#ifdef HAVE_DVBRIDGE
  if (m_dvNativeGui)
    return;
#endif

  // D2P with no new render: the cached PQ frame is already in the GUI plane
  // back buffer from the prior composite. Skip the shader pass entirely; Flip
  // will skip eglSwapBuffers too (hasRendered==false because Render was not
  // called), and the display HW keeps scanning out the cached frame while the
  // video plane updates independently via atomic commit.
  if (!m_guiWillRender && m_DRM && m_DRM->GetVideoPlane() != nullptr &&
      m_DRM->GetGuiPlane() != nullptr)
    return;

  if (m_guiColorTransfer == AVCOL_TRC_BT2020_10)
  {
    const auto [scale, black] = SDROutputRange(UseLimitedColor(), GetOutputBitDepth());
    m_compositeShader->SetOutputRange(scale, black);
  }

#ifdef HAVE_DVBRIDGE
  GLint previousFramebuffer = 0;
  GLint previousViewport[4]{};
  const bool dvComposite = m_dvState.Captured() || m_hdrConversion;
  bool directHDR10 = false;
  const bool playerLed = m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed &&
      m_dvBridge && m_dvBridge->PlayerLed();
  if (dvComposite)
  {
    if (!m_dvFrame || !m_dvBridge)
      return;
    unsigned target = 0, bits = 0;
    directHDR10 = m_hdrConversion && m_dvBridge->GetHDR10OutputTarget(target, bits);
    if (!directHDR10 && !(target = m_dvBridge->GetPQFramebuffer()))
    {
      m_dvFrame = false;
      return;
    }
    if (directHDR10 && UseLimitedColor())
    {
      const float maximum = (1u << bits) - 1;
      m_compositeShader->SetOutputRange((219u << (bits - 8)) / maximum,
                                      (16u << (bits - 8)) / maximum);
    }
    if (m_sdrConversion)
    {
      const auto* output = m_dvBridge->HDR10Output();
      m_compositeShader->SetSDRBT2020(output && output->container.primaries == PL_COLOR_PRIM_BT_2020);
    }
    else if (UsesPremultipliedGui())
      m_compositeShader->SetSDRBT2020(false, true);
    if (playerLed)
    {
      const auto& tv = m_dvSelection.policy.tv;
      const auto gamut = cb1_display_primaries(&m_dvSelection.policy);
      const auto matrix = [gamut](pl_color_primaries source) {
        const auto mapping = pl_get_color_mapping_matrix(pl_raw_primaries_get(source),
            &gamut, PL_INTENT_RELATIVE_COLORIMETRIC);
        std::array<float,9> columns{};
        for (int c=0;c<3;++c)
          for (int r=0;r<3;++r)
            columns[c*3+r]=mapping.m[r][c];
        return columns;
      };
      m_compositeShader->SetPlayerLed(static_cast<float>(tv.peak_nits),
          matrix(PL_COLOR_PRIM_BT_709), matrix(PL_COLOR_PRIM_BT_2020));
    }
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glGetIntegerv(GL_VIEWPORT, previousViewport);
    glBindFramebuffer(GL_FRAMEBUFFER, target);
    glViewport(0, 0, m_nWidth, m_nHeight);
  }
#endif

  // The shader draws the complete GUI FBO, not the last eye's viewport.
  const bool split = SplitStereo(GetGfxContext());
  GLint stereoViewport[4]{};
  const bool restoreScissor = split && glIsEnabled(GL_SCISSOR_TEST);
  if (split)
  {
    glGetIntegerv(GL_VIEWPORT, stereoViewport);
    glViewport(0, 0, m_nWidth, m_nHeight);
    glDisable(GL_SCISSOR_TEST);
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m_guiFbo.Texture());

  glEnable(GL_BLEND);

  // In D2P, the GUI plane is composited against a separate video plane by
  // the display HW. The default glBlendFunc also blends the alpha channel,
  // leaving the GUI plane buffer with src.a^2; the hardware composite then
  // reads that squared alpha and translucent GUI pixels render at the
  // wrong opacity. Replace the stored alpha so the hardware sees src.a.
  if (m_DRM->GetVideoPlane() && m_DRM->GetGuiPlane())
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
  else
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

  // set up orthographic projection (screen coords, Y-down)
  float w = static_cast<float>(m_guiFboWidth);
  float h = static_cast<float>(m_guiFboHeight);

  // BEGIN GUI target projection (also exercised by the GPU orientation regression).
  GLfloat proj[16] = {2.0f / w, 0, 0, 0, 0, -2.0f / h, 0, 0, 0, 0, -1, 0, -1.0f, 1.0f, 0, 1};
#ifdef HAVE_DVBRIDGE
  if (dvComposite && !directHDR10)
  {
    // libplacebo's PQ texture stores logical top at row zero. The final HDMI
    // packing pass reverses it for EGL scanout. Compose the GUI in that same
    // logical orientation, not in the ordinary window framebuffer orientation.
    proj[5] = -proj[5];
    proj[13] = -proj[13];
  }
#endif
  // END GUI target projection

  m_compositeShader->SetProjection(proj);
  GLint posLoc = m_compositeShader->GetPosLoc();
  GLint texLoc = m_compositeShader->GetTexLoc();

  GLfloat vert[4][2] = {{0, 0}, {w, 0}, {w, h}, {0, h}};
  GLfloat tex[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
  GLubyte idx[4] = {0, 1, 3, 2};

  glVertexAttribPointer(posLoc, 2, GL_FLOAT, GL_FALSE, 0, vert);
  glVertexAttribPointer(texLoc, 2, GL_FLOAT, GL_FALSE, 0, tex);
  glEnableVertexAttribArray(posLoc);
  glEnableVertexAttribArray(texLoc);

  // PQ subtitles keep their original luminance and premultiplied alpha.
#ifdef HAVE_DVBRIDGE
  if (dvComposite && behindMenu)
  {
    glBindTexture(GL_TEXTURE_2D, m_dvMenuSubtitleFbo.Texture());
    m_compositeShader->SetInputPQ(false);
    m_compositeShader->Enable();
    const bool nativeSize = m_guiFboWidth == m_nWidth && m_guiFboHeight == m_nHeight &&
                            GetGfxContext().GetStereoMode() == RenderStereoMode::OFF;
    DrawMenuSubtitle(nativeSize ? m_dvMenuSubtitleBounds : CRect{}, m_nWidth, m_nHeight,
                     directHDR10, idx);
    m_compositeShader->Disable();
  }
  if (hasPQSubtitles)
  {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_dvPQSubtitleFbo.Texture());
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    m_compositeShader->SetInputPQ(true);
    m_compositeShader->Enable();
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
    m_compositeShader->Disable();
  }
#endif
  if (!m_guiFboClean
#ifdef HAVE_DVBRIDGE
      && !(hasPQSubtitles && m_dvPQGuiComposed)
#endif
  )
  {
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_guiFbo.Texture());
    if (m_DRM->GetVideoPlane() && m_DRM->GetGuiPlane())
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    else
      glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    m_compositeShader->SetInputPQ(false);
    m_compositeShader->Enable();
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, idx);
    m_compositeShader->Disable();
  }
  m_compositeShader->SetInputPQ(false);
  m_compositeShader->SetOutputRange(1.0f, 0.0f);
  m_compositeShader->SetPlayerLed();
#ifdef HAVE_DVBRIDGE
  if (dvComposite)
    m_compositeShader->SetSDRBT2020(false);
#endif

  glDisableVertexAttribArray(posLoc);
  glDisableVertexAttribArray(texLoc);
  if (split)
  {
    glViewport(stereoViewport[0], stereoViewport[1], stereoViewport[2], stereoViewport[3]);
    if (restoreScissor)
      glEnable(GL_SCISSOR_TEST);
  }

#ifdef HAVE_DVBRIDGE
  if (dvComposite)
  {
    glBindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    glViewport(previousViewport[0], previousViewport[1], previousViewport[2], previousViewport[3]);
    // A delayed handoff owns this finished surface, including its GUI.
    m_dvNativeGui = directHDR10 || playerLed;
  }
#endif
}

#ifdef HAVE_DVBRIDGE
namespace
{
bool NativeDVEligible(bool source, bool software, bool interlaced, bool stereo)
{
  if (!source || software)
    return false;
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  const auto mode = DVBRIDGE::playbackMode.load();
  const bool available = window && mode != DVBRIDGE::OutputMode::Disabled &&
      window->CanRetainDVSource();
  return DVBRIDGE::Eligible(available, available, source, software, interlaced, stereo);
}
} // namespace

bool DVBRIDGE::RetainsDVSource(const CDVDStreamInfo& stream)
{
  if (!(stream.codecOptions & CODEC_FORCE_SOFTWARE))
  {
    StreamTelemetry::Begin(stream.dovi.dv_profile, stream.dovi.dv_level,
        stream.dovi.dv_version_major, stream.dovi.dv_version_minor,
        stream.dovi.bl_present_flag, stream.dovi.el_present_flag, stream.dovi.rpu_present_flag);
    StreamTelemetry::StaticMetadata(stream.masteringMetadata.get(), stream.contentLightMetadata.get());
  }
  const bool eligible = NativeDVEligible(DolbyStream(stream),
      (stream.codecOptions & CODEC_FORCE_SOFTWARE) != 0,
      stream.interlaced, StereoStream(stream));
  if (eligible) DVBRIDGE::DiagnosticCandidate();
  if (stream.dovi.dv_profile && DiagnosticsEnabled())
    DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge stream candidate: profile={} level={} compatibility={} native_eligible={} software={} interlaced={} stereo={} mode={} (selection probe, not active output)",
        stream.dovi.dv_profile, stream.dovi.dv_level, stream.dovi.dv_bl_signal_compatibility_id, eligible,
        (stream.codecOptions & CODEC_FORCE_SOFTWARE) != 0, stream.interlaced,
        StereoStream(stream),
        static_cast<int>(playbackMode.load()));
  return eligible;
}

bool DVBRIDGE::WantsNativeOutput(const CDVDStreamInfo& stream)
{
  return NativeDVEligible(DolbyStream(stream),
      (stream.codecOptions & CODEC_FORCE_SOFTWARE) != 0,
      stream.interlaced, StereoStream(stream));
}

bool CWinSystemGbmGLESContext::ToneCurvePreviewActive()
{
  return !CB1::ToneCurves::RunningCurves::Get().PreviewFile().empty();
}

bool DVBRIDGE::WantsNativeOutput(const VideoPicture* picture)
{
  auto* window = dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
  if (!window || (picture && P20CompatibilityOnly(*picture))) return false;
  const auto selected = window->SelectedDVOutput(picture);
  if (selected.route != OutputRoute::Vanilla) return true;
  if (picture && picture->doviSourceInfo.profile == 20 &&
      selected.reason != OutputReason::ProcessingPending)
    return false;
  if (picture && window->ToneCurvePreviewActive())
    return true; // The editor owns its test source until it reports a refusal.
  if (selected.reason != OutputReason::ProcessingPending &&
      selected.reason != OutputReason::NoGPUProcessing &&
      selected.reason != OutputReason::NoDVTransport &&
      selected.reason != OutputReason::NoHDR10Transport &&
      selected.reason != OutputReason::NoPlayerLedTransport) return false;
  auto caps = window->GetDVOutputCapabilities(picture, true);
  // Keep source/cadence intent before the GUI thread selects the required mode.
  // Cached current-mode facts and activation remain strict.
  if (SelectOutput(FrameOutputSettings(), caps).route != OutputRoute::Vanilla) return true;
  // The SDR expansion switch also needs cadence intent before the first decoded import.
  if (picture && caps.isSDR && !caps.processingKnown && picture->doviSourceBinding.Valid())
  {
    auto available=window->GetDVOutputCapabilities(nullptr,true);
    available.isSDR=true;
    available.sourceKnown=true;
    return SelectSDRExpansionOutput(FrameOutputSettings(),available).route != OutputRoute::Vanilla;
  }
  // Decoder configuration precedes GL import; unknown import must not erase DV cadence intent.
  return picture && caps.isDV && !caps.processingKnown &&
      (picture->doviSourceBinding.Valid() || picture->doviMetadata.Binding().Valid()) &&
      NativeDVEligible(true, false, (picture->iFlags & DVP_FLAG_INTERLACED) != 0,
                       !picture->stereoMode.empty());
}

bool CWinSystemGbmGLESContext::DVBridgeRequested(const VideoPicture* picture)
{
  return DVBRIDGE::WantsNativeOutput(picture);
}

int CWinSystemGbmGLESContext::VideoOutputBitDepth(const VideoPicture* picture) const
{
  const auto selection = SelectedDVOutput(picture);
  if (selection.route == DVBRIDGE::OutputRoute::PlayerLed)
    return selection.lldvRgbScanoutBits;
  return selection.route == DVBRIDGE::OutputRoute::NativeDV ? 8 :
      selection.route == DVBRIDGE::OutputRoute::HDR10 ? (selection.hdr10Reference42212 ? selection.hdr10Reference42212 : 10) :
      selection.route == DVBRIDGE::OutputRoute::SDR ?
          SDRScanoutDepth(selection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 &&
                          !m_sdrBT2020Rejected && GetSDRBT2020Support() == SDRBT2020Support::Available) :
      CWinSystemGbmEGLContext::VideoOutputBitDepth(picture);
}

bool CWinSystemGbmGLESContext::CreateNewWindow(const std::string& name, bool fullScreen,
                                             RESOLUTION_INFO& res)
{
  if (!CWinSystemGbmEGLContext::CreateNewWindow(name, fullScreen, res)) return false;
  RefreshDVOutputCapabilities();
  return true;
}

void CWinSystemGbmGLESContext::BeginDVStartupEdidWait()
{
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const uint64_t now = DVBRIDGE::DiagnosticNowMs();
  constexpr uint64_t startupWindowMs = 1500;
  if (connector && m_lastMasterConnector == connector->GetId() &&
      !GetDisplayInfo() && now - m_lastMasterPresentationMs < startupWindowMs)
  {
    if (!PendingDVStartupEdid())
    {
      m_dvStartupEdidUntil = now + startupWindowMs;
      m_lldvEdidRefresh.Set(100ms);
      CLog::Log(LOGDEBUG, "CB1 DV startup: waiting for HDMI EDID on connector {}", connector->GetId());
    }
  }
  else
    m_dvStartupEdidUntil = 0;
}

bool CWinSystemGbmGLESContext::PendingDVStartupEdid() const
{
  return DVBRIDGE::DiagnosticNowMs() < m_dvStartupEdidUntil.load();
}

CTVLedEdidRecovery::Owner CWinSystemGbmGLESContext::TVLedEdidOwner(const VideoPicture& picture) const
{
  const auto binding = picture.doviSourceBinding.Valid() ?
      picture.doviSourceBinding : picture.doviMetadata.Binding();
  return {binding.stream, DVBRIDGE::FrameOutputSettings().revision,
          picture.doviSourceInfo.informationGeneration};
}

CTVLedEdidRecovery::Result CWinSystemGbmGLESContext::PollTVLedEdid()
{
  // Native HDMI keeps the link it has while the mode settles, see CDRMConnector::GetEDID().
  if (auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
      connector && connector->GetType() == "DP" &&
      m_tvLedEdidRecovery.TakeProbe(DVBRIDGE::DiagnosticNowMs()) &&
      connector->ReprobeIfDisconnected())
    m_lldvEdidRefresh.Set(0ms);
  if (m_tvLedEdidRecovery.Polling(DVBRIDGE::DiagnosticNowMs()) &&
      m_lldvEdidRefresh.IsTimePast())
  {
    if (RefreshDisplayInfoForVideo())
      RefreshDVOutputCapabilities();
    m_lldvEdidRefresh.Set(100ms);
  }
  return InspectTVLedEdid();
}

bool CWinSystemGbmGLESContext::WaitForCommittedTVLedEdid(const VideoPicture& picture)
{
  using Recovery = CTVLedEdidRecovery;
  const auto owner = TVLedEdidOwner(picture);
  const bool authoredDV = picture.doviSourceInfo.profile ||
                          picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
  if (m_tvLedEdidRecovery.Active(Recovery::Cause::Handoff))
  {
    if (!authoredDV || DVBRIDGE::P20CompatibilityOnly(picture) ||
        DVBRIDGE::TransportForMode(DVBRIDGE::FrameOutputSettings().output) !=
            DVBRIDGE::OutputTransport::TVLed)
      m_tvLedEdidRecovery.Finish();
    else if (m_tvLedEdidRecovery.DeferStaleHandoff(
                 owner, CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration(),
                 DVBRIDGE::DiagnosticNowMs()))
      return true;
  }
  if (!m_tvLedEdidRecovery.Matches(owner) || DVBRIDGE::P20CompatibilityOnly(picture))
  {
    if (m_tvLedEdidRecovery.Active(Recovery::Cause::Committed) ||
        m_tvLedEdidRecovery.Active(Recovery::Cause::Handoff) ||
        m_tvLedEdidRecovery.PauseRecovery())
      m_tvLedEdidRecovery.Finish();
  }
  if (DVBRIDGE::P20CompatibilityOnly(picture))
    return false;

  if (TVLedEdidAbsent() && authoredDV &&
      owner.generation == CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() &&
      DVBRIDGE::TransportForMode(DVBRIDGE::FrameOutputSettings().output) ==
          DVBRIDGE::OutputTransport::TVLed &&
      m_tvLedEdidRecovery.BeginHandoff(owner, DVBRIDGE::DiagnosticNowMs()))
  {
    m_lldvEdidRefresh.Set(0ms);
    CLog::Log(LOGINFO, "CB1 TV-led recovery: EDID absent before TV-led admission");
  }

  if (!m_tvLedEdidRecovery.Matches(owner))
    return false;
  const bool handoff = m_tvLedEdidRecovery.Active(Recovery::Cause::Handoff);
  if (!handoff && (m_tvLedEdidRecovery.PauseRecovery() ||
                   (authoredDV && TVLedEdidUnavailable())))
  {
    if (!authoredDV || !m_dvState.Captured() ||
        m_dvSelection.route != DVBRIDGE::OutputRoute::NativeDV ||
        owner.generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
    {
      if (m_tvLedEdidRecovery.PauseRecovery())
        m_tvLedEdidRecovery.Finish();
      return false;
    }
    const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    const bool paused = player && player->IsPausedPlayback();
    if (m_tvLedEdidRecovery.UpdatePause(owner, paused, DVBRIDGE::DiagnosticNowMs()))
    {
      m_lldvEdidRefresh.Set(0ms);
      CLog::Log(LOGINFO, "CB1 TV-led recovery: EDID absent on {}", paused ? "pause" : "resume");
    }
  }
  const bool wake = m_tvLedEdidRecovery.PauseRecovery();
  if (!handoff && !wake && !m_tvLedEdidRecovery.Active(Recovery::Cause::Committed))
  {
    if (!TVLedEdidAbsent() || !m_dvState.Captured() ||
        m_dvSelection.route != DVBRIDGE::OutputRoute::NativeDV ||
        !m_tvLedEdidRecovery.Begin(Recovery::Cause::Committed, owner, DVBRIDGE::DiagnosticNowMs()))
      return false;
    m_lldvEdidRefresh.Set(0ms);
    CLog::Log(LOGINFO, "CB1 TV-led recovery: EDID absent after activation");
  }

  const auto result = PollTVLedEdid();
  if (owner != TVLedEdidOwner(picture) ||
      owner.generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
  {
    if (handoff && result != Recovery::Result::Failed)
      return true; // The seek superseded this picture during the EDID read.
    m_tvLedEdidRecovery.Finish();
    return false;
  }
  if (result == Recovery::Result::Waiting)
    return true;

  m_tvLedEdidRecovery.Finish();
  CLog::Log(LOGINFO, "CB1 TV-led recovery: {} {}",
            handoff ? "next admission" : wake ? "paused output" : "committed output",
            result == Recovery::Result::Ready ? "resumed" : "unavailable");
  // The hotplug may have been read in this frame, after the capabilities were.
  // Without them the picture that waited would find no Dolby Vision output.
  if (result == Recovery::Result::Ready)
    RefreshDVOutputCapabilities();
  if (handoff)
    m_tvLedEdidRecovery = {};
  if (result == Recovery::Result::Failed && !handoff &&
      !(wake ? TVLedEdidUnavailable() : TVLedEdidAbsent()))
  {
    // A changed sink must go through a fresh admission with its own transport.
    m_tvLedEdidRecovery = {};
    m_dvEndPending = true;
    m_dvConfiguredOutput.reset();
    return true;
  }
  return false;
}
static bool AcceptsBaseToneCurve(const VideoPicture& picture,
                                 const DVBRIDGE::OutputCapabilities& caps)
{
  return !caps.isDV && !caps.isHLG && !caps.hdr10PlusSource &&
      !picture.doviSourceInfo.profile &&
      (picture.hdrType == StreamHdrType::HDR_TYPE_NONE ||
       picture.hdrType == StreamHdrType::HDR_TYPE_HDR10);
}

static_assert(static_cast<int>(DVBRIDGE::HDR10SourceMode::CurveSDR) == CB1::ToneCurves::CUSTOM_SDR);
static_assert(static_cast<int>(DVBRIDGE::HDR10SourceMode::CurveHDR10) == CB1::ToneCurves::CUSTOM_HDR10);
static_assert(static_cast<int>(DVBRIDGE::HLGSourceMode::CurveSDR) == CB1::ToneCurves::CUSTOM_SDR);
static_assert(static_cast<int>(DVBRIDGE::HLGSourceMode::CurveHDR10) == CB1::ToneCurves::CUSTOM_HDR10);

bool CWinSystemGbmGLESContext::ToneCurvePreviewOutputReady()
{
  // Let the idle GUI commit the ordinary output before a test source reads
  // or attempts to replace the old owner's drawable.
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  return !m_dvRollbackFailed && !DeferRendererForOutputRestore() &&
      !HasPendingDVBridgeRestore() && !HasPendingDVOutputSurface() &&
      !m_dvOrdinaryFrame && !m_dvEndPending && !m_dvOutputRetiring &&
      !m_dvRecoveryPending && !m_dvShutdownFence &&
      (!drm || (!drm->IsSDRRestorePending() && !drm->HasPendingCB1Page()));
}

bool CWinSystemGbmGLESContext::ToneCurveAvailable(bool hdr) const
{
  if (!m_toneCurveGPU.load()) return false;
  if (!hdr) return SupportsSDRConversion();
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  return settings && settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY) &&
      connector && connector->IsConnected() &&
      connector->SupportsProperty("HDR_OUTPUT_METADATA") &&
      connector->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR") &&
      (connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB") ||
       connector->GetPropertyEnumValue("Colorspace", "BT2020_YCC")) &&
      GetDisplayHDRCapabilities().SupportsHDR10() && m_hdr10MaxBpc >= 10;
}


void CWinSystemGbmGLESContext::RefreshDVOutputCapabilities()
{
  const auto lldvStatus = GetLldvConnectorStatus(true);
  const auto previous = [&] {
    std::lock_guard lock(m_dvCapabilityMutex);
    auto prior = m_dvLldvStatus;
    if (lldvStatus.connectorId != prior.connectorId ||
        lldvStatus.edidGeneration != prior.edidGeneration)
      m_dvOutputTimings.clear();
    m_dvLldvStatus = lldvStatus;
    return prior;
  }();
  if (eglGetCurrentContext() == EGL_NO_CONTEXT ||
      eglGetCurrentContext() != m_eglContext.GetEGLContext()) return;
  RefreshHDR10LinkDepth();
  const auto* renderer = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
  std::string gpuName = renderer ? renderer : "";
  StringUtils::ToLower(gpuName);
  m_toneCurveGPU.store(m_renderableType == EGL_OPENGL_ES3_BIT && !gpuName.empty() &&
      !gpuName.starts_with("llvmpipe") &&
      gpuName.find("softpipe") == std::string::npos &&
      gpuName.find("swrast") == std::string::npos &&
      gpuName.find("swiftshader") == std::string::npos);
  auto caps = GetDVOutputCapabilities(nullptr);
  caps.sdrExpansion={};
  caps.nativeDV = SupportsNativeDVOutput();
  caps.hdr10 = SupportsHDR10Conversion();
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto* display = GetDisplayInfo();
  caps.hdr10plus = connector && connector->SupportsHDR10PlusOutput() &&
      display && display->HDR10PlusVersion() >= 0;
  bool referenceCurveGPU = false;
  if (m_renderableType != EGL_OPENGL_ES3_BIT)
  {
    caps.processingKnown = true;
    for (auto& mode : caps.processing) mode = {false, DVBRIDGE::OutputReason::NoGPUProcessing};
    for (auto& mode : caps.hdr10Processing) mode = {false, DVBRIDGE::OutputReason::NoGPUProcessing};
  }
  else if (m_dvBridge && m_dvBridge->HasRenderer())
  {
    referenceCurveGPU = m_dvBridge->SupportsReferenceCurve();
    caps.processingKnown = true;
    for (unsigned mode = 1; mode < caps.processing.size(); ++mode)
    {
      const bool usable=m_dvBridge->SupportsMode(static_cast<dvbridge_mode>(mode));
      caps.processing[mode] = {usable, usable ? DVBRIDGE::OutputReason::None :
          DVBRIDGE::OutputReason::NoGPUProcessing};
      const bool ai=mode == DVBRIDGE_MODE_SDR ? usable :
          m_dvBridge->SupportsHDR10AI(static_cast<dvbridge_mode>(mode));
      caps.hdr10Processing[mode] = {ai,ai ? DVBRIDGE::OutputReason::None : DVBRIDGE::OutputReason::NoGPUProcessing};
    }
#ifdef CB1_HAS_HDR10_AI
    for (unsigned dv=0; dv<2; ++dv)
    {
      const bool usable=m_dvBridge->SupportsSDRExpansion(dv != 0);
      caps.sdrExpansion[dv]={usable,usable ? DVBRIDGE::OutputReason::None : DVBRIDGE::OutputReason::NoGPUProcessing};
    }
#endif
  }
  else
  {
    CDVBridgeGLES::Context probe;
    auto* context = m_dvContext ? m_dvContext.get() : &probe;
    if (context->Initialize(false))
    {
      if (auto* renderer = context->Attach())
      {
        const bool common = pl_opengl_has_ext(context->GL(), "GL_EXT_float_blend") &&
            pl_opengl_has_ext(context->GL(), "GL_OES_texture_float_linear");
        referenceCurveGPU = common && dvbridge_renderer_supports_reference_curve(renderer);
        caps.processingKnown = true;
        for (unsigned mode = 1; mode < caps.processing.size(); ++mode)
        {
          const bool usable=common && dvbridge_renderer_supports_mode(renderer, static_cast<dvbridge_mode>(mode));
          caps.processing[mode] = {usable, usable ? DVBRIDGE::OutputReason::None :
              DVBRIDGE::OutputReason::NoGPUProcessing};
          const bool ai=mode == DVBRIDGE_MODE_SDR ? usable :
              common && dvbridge_renderer_supports_hdr10_ai(renderer,static_cast<dvbridge_mode>(mode));
          caps.hdr10Processing[mode] = {ai,ai ? DVBRIDGE::OutputReason::None : DVBRIDGE::OutputReason::NoGPUProcessing};
        }
#ifdef CB1_HAS_HDR10_AI
        for (unsigned dv=0; dv<2; ++dv)
        {
          const bool usable=common && dvbridge_renderer_supports_sdr_expansion(renderer,dv != 0);
          caps.sdrExpansion[dv]={usable,usable ? DVBRIDGE::OutputReason::None : DVBRIDGE::OutputReason::NoGPUProcessing};
        }
#endif
        context->Detach(renderer);
      }
    }
  }
  const bool availableNativeDV = SupportsNativeDVOutput(false);
  const bool availableHDR10 = SupportsHDR10Conversion(false);
  const auto manual422 = ReadManualHDR10Formats();
  auto timings = GetDVOutputTimings();
  std::lock_guard lock(m_dvCapabilityMutex);
  if (lldvStatus.edidGeneration != previous.edidGeneration ||
      lldvStatus.connectorId != previous.connectorId ||
      lldvStatus.driverFormats != previous.driverFormats ||
      lldvStatus.forced42210 != previous.forced42210)
  {
    const auto& display = lldvStatus.display;
    CLog::Log(LOGINFO, "CB1 LLDV: connector={} edid_generation={} edid_bytes={}/{} dolby_block={} "
        "version={} length={} target={} gamut_adjusted={} compatibility={} peak={:.3f} black={:.6f} "
        "read_rgb_xy={:.6f},{:.6f}/{:.6f},{:.6f}/{:.6f},{:.6f} "
        "used_rgb_xy={:.6f},{:.6f}/{:.6f},{:.6f}/{:.6f},{:.6f} "
        "driver_formats={:#x} forced_422_10={} timing_current={} timing_available={}",
        lldvStatus.connectorId, lldvStatus.edidGeneration, display.received, display.expected,
        dvbridge_edid_reason(display.sink.status), display.sink.version, display.sink.length,
        DVBRIDGE::LldvEdidReason(display.status), display.GamutAdjusted(),
        DVBRIDGE::LldvCompatibilityReason(lldvStatus, 0),
        display.peak, display.black, display.reported[0], display.reported[1], display.reported[2],
        display.reported[3], display.reported[4], display.reported[5], display.primaries[0],
        display.primaries[1], display.primaries[2], display.primaries[3], display.primaries[4],
        display.primaries[5], lldvStatus.driverFormats, lldvStatus.forced42210,
        lldvStatus.currentTiming, lldvStatus.availableTiming);
  }
  m_referenceCurveGPU.store(referenceCurveGPU);
  m_dvCapabilities = caps;
  ++m_nativeSDRCapabilityRevision;
  m_dvAvailableNativeDV = availableNativeDV;
  m_dvAvailableHDR10 = availableHDR10;
  m_manualHDR10Formats = manual422;
  m_dvOutputTimings = std::move(timings);
  if (PendingDVStartupEdid() &&
      ((GetDisplayInfo() && lldvStatus.display.received >= lldvStatus.display.expected) ||
       (connector && connector->GetId() != m_lastMasterConnector)))
  {
    m_dvStartupEdidUntil = 0;
    CLog::Log(LOGDEBUG, "CB1 DV startup: HDMI capabilities refreshed");
  }

  if (DVBRIDGE::DiagnosticsEnabled())
  {
    try
    {
      const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
      const auto* displayInfo = GetDisplayInfo();
      const bool inventory = connector && connector->HasPropertyInventory();
      const DVBRIDGE::DiagnosticProperty dv(inventory,
          inventory ? connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB") : std::nullopt);
      DVBRIDGE::DiagnosticLog(LOGINFO,
          "DVBridge capabilities: origin=initial-or-mode-refresh connector={} connection_generation=unknown graphics_generation={} edid_status={} edid_version={} dv_property={} dv_value={} native_dv={} available_native_dv={} hdr10={} link_type=unknown",
          connector ? connector->GetId() : 0,caps.generation,
          displayInfo ? dvbridge_edid_reason(displayInfo->GetDolbyVisionCaps().status) : "unknown",
          displayInfo ? std::to_string(displayInfo->GetDolbyVisionCaps().version) : "unavailable",
          dv.Presence(),dv.Value(),caps.nativeDV,availableNativeDV,caps.hdr10);
    }
    catch (...) {}
  }
}

bool CWinSystemGbmGLESContext::SupportsDVOutputTiming(const RESOLUTION_INFO& mode) const
{
  if (mode.dwFlags & D3DPRESENTFLAG_MODEMASK)
    return false;

  const auto* end = mode.strId.data() + mode.strId.size();
  int index = -1;
  const auto parsed = std::from_chars(mode.strId.data(), end, index);
  if (parsed.ec != std::errc{} || parsed.ptr != end || index < 0)
    return false;

  // The connector's mode indices can change before Kodi rebuilds its resolution catalogue.
  std::lock_guard lock(m_dvCapabilityMutex);
  return std::ranges::any_of(m_dvOutputTimings, [&](const DVOutputTiming& timing) {
    return timing.index == index && timing.width == mode.iScreenWidth &&
           timing.height == mode.iScreenHeight && std::abs(timing.refresh - mode.fRefreshRate) < 0.01;
  });
}

RESOLUTION CWinSystemGbmGLESContext::ChooseDVCompatibleResolution(RESOLUTION chosen) const
{
  const auto& display = CDisplaySettings::GetInstance();
  const auto original = display.GetResolutionInfoCopy(chosen);
  const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (SupportsDVOutputTiming(original) || CResolutionUtils::HasWhitelist() ||
      !advanced->m_videoAdjustRefreshOverrides.empty())
    return chosen;
  std::vector<RESOLUTION> candidates;
  GetGfxContext().GetAllowedResolutions(candidates);
  RESOLUTION best = chosen;
  int bestArea = 0;
  for (const RESOLUTION candidate : candidates)
  {
    const auto mode = display.GetResolutionInfoCopy(candidate);
    if (std::abs(mode.fRefreshRate - original.fRefreshRate) < 0.01f &&
        SupportsDVOutputTiming(mode))
    {
      const int area = mode.iScreenWidth * mode.iScreenHeight;
      if (area > bestArea)
      {
        best = candidate;
        bestArea = area;
      }
    }
  }
  if (best != chosen)
    CLog::Log(LOGDEBUG, "CB1 compatible output timing: selected {} (original mode {})",
              display.GetResolutionInfoCopy(best).strMode, original.strMode);
  return best;
}

bool CWinSystemGbmGLESContext::CanRetainDVSource() const
{
  const auto preferences = DVBRIDGE::FrameOutputSettings();
  if (preferences.output == DVBRIDGE::OutputMode::Disabled) return false;
  const auto caps = GetDVOutputCapabilities(nullptr, true);
  if (preferences.hdr10TransportFallback)
    return caps.hdr10 && !caps.HDR10DepthLimited() &&
        (!caps.processingKnown || caps.processing[DVBRIDGE_MODE_HDR10_BASIC].usable);
  if (preferences.output == DVBRIDGE::OutputMode::SDR)
    return SupportsSDRConversion() && (!caps.processingKnown || caps.processing[DVBRIDGE_MODE_SDR].usable);
  if (preferences.output == DVBRIDGE::OutputMode::PlayerLed)
    return caps.playerLed && (!caps.processingKnown || caps.processing[DVBRIDGE_MODE_PLAYER_LED].usable);
  if (!caps.nativeDV && !caps.hdr10) return false;
  if (!caps.processingKnown) return true;
  const auto mode = preferences.Policy().mode;
  return caps.processing[mode].usable &&
      (preferences.output == DVBRIDGE::OutputMode::HDR10 ? caps.hdr10 : caps.nativeDV);
}

bool CWinSystemGbmGLESContext::LldvSupportsPlaybackTiming(double fps, bool requireCurrentMode) const
{
  std::lock_guard lock(m_dvCapabilityMutex);
  return !DVBRIDGE::LldvFrameRateTooHigh(fps) &&
      (!m_dvLldvStatus.cta93FractionalOnly ||
       ((!requireCurrentMode || m_dvLldvStatus.currentTiming) &&
        std::abs(fps - 24000.0 / 1001) < 0.01));
}

std::optional<RESOLUTION> CWinSystemGbmGLESContext::PlayerLedResolution(double fps, bool atStartup, const VideoPicture* picture) const
{
  const auto preferences = DVBRIDGE::FrameOutputSettings();
  if (!DVBRIDGE::WantsPlayerLedResolution(preferences,picture) ||
      !std::isfinite(fps) || !LldvSupportsPlaybackTiming(fps) ||
      !GetDVOutputCapabilities(nullptr, preferences, true).playerLed)
    return {};
  constexpr std::array rates{24000.0 / 1001, 24.0, 25.0, 30000.0 / 1001,
                             DVBRIDGE::LLDV_MAX_FRAME_RATE};
  const auto rate = std::find_if(rates.begin(), rates.end(),
                                [fps](double rate) { return std::abs(fps - rate) < 0.01; });
  if (rate == rates.end())
    return {};
  const double wanted = *rate;

  const auto& settings = CDisplaySettings::GetInstance();
  std::optional<RESOLUTION> rejected;
  for (size_t index = RES_DESKTOP; index < settings.ResolutionInfoSize(); ++index)
  {
    const auto mode = settings.GetResolutionInfoCopy(static_cast<RESOLUTION>(index));
    if (mode.iWidth == 3840 && mode.iHeight == 2160 &&
        mode.iScreenWidth == 3840 && mode.iScreenHeight == 2160 &&
        std::abs(mode.fRefreshRate - wanted) < 0.01 &&
        !(mode.dwFlags & (D3DPRESENTFLAG_MODEMASK)))
    {
      const auto target = static_cast<RESOLUTION>(index);
      const int reason = PlayerLedResolutionReason(target, preferences.lldvFormat);
      if (!reason) return target;
      if (atStartup && !rejected && reason == DVBRIDGE::LLDV_DRIVER_REJECTED_LABEL)
        rejected = target;
    }
  }
  return rejected;
}

int CWinSystemGbmGLESContext::PlayerLedResolutionReason(RESOLUTION resolution, int preference) const
{
  const auto id = CDisplaySettings::GetInstance().GetResolutionInfoCopy(resolution).strId;
  int modeIndex = -1;
  const auto end = id.data() + id.size();
  const auto parsed = std::from_chars(id.data(), end, modeIndex);
  const bool validIndex = parsed.ec == std::errc{} && parsed.ptr == end && modeIndex >= 0;

  std::lock_guard lock(m_dvCapabilityMutex);
  if (resolution == RES_INVALID)
    return DVBRIDGE::LldvUnavailableLabel(m_dvLldvStatus, preference, false);

  const auto& modes = m_dvLldvStatus.modeRejections;
  const auto mode = validIndex ? std::ranges::find(modes, modeIndex, &std::pair<int, unsigned>::first)
                               : modes.end();
  auto target = m_dvLldvStatus;
  target.currentTiming = mode != modes.end();
  target.currentRejected = target.currentTiming ? mode->second : 0;
  return DVBRIDGE::LldvUnavailableLabel(target, preference, false);
}

std::optional<RESOLUTION> CWinSystemGbmGLESContext::PlayerLedStartupHDR10Resolution(
    RESOLUTION resolution, int preference, bool sourceRateTooHigh) const
{
  if (!sourceRateTooHigh)
  {
    constexpr int timingUnavailable = 41212;
    const int reason = PlayerLedResolutionReason(resolution, preference);
    if (reason != DVBRIDGE::LLDV_DRIVER_REJECTED_LABEL && reason != timingUnavailable)
      return std::nullopt;
  }

  const bool allowModeSwitch = resolution != RES_INVALID;
  const auto target = allowModeSwitch ? ChooseDVCompatibleResolution(resolution) : RES_INVALID;
  if (allowModeSwitch &&
      !SupportsDVOutputTiming(CDisplaySettings::GetInstance().GetResolutionInfoCopy(target)))
    return std::nullopt;

  const auto caps = GetDVOutputCapabilities(nullptr, allowModeSwitch);
  if (!caps.hdr10 || caps.HDR10DepthLimited())
    return std::nullopt;
  return target;
}

bool CWinSystemGbmGLESContext::CompleteDVModeSwitch(const VideoPicture& picture)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const bool supported = m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed ?
      GetLldvConnectorStatus().currentTiming : m_dvSelection.route == DVBRIDGE::OutputRoute::SDR ?
      SupportsSDRConversion() : SupportsDVOutputMode();
  if (supported && drm && (drm->IsSelectedModeCommitted() ||
      m_modeHold.Holding() == CModeChangeHold::Kind::START)) return true;
  // An advertised mode can still fail its real modeset. Reuse the existing
  // per-source activation failure latch; never wait or retry every frame.
  ResetDVActivation(&picture);
  std::lock_guard lock(m_dvCapabilityMutex);
  m_dvNativeFailed = m_dvHDR10Failed = m_dvSDRFailed = m_dvPlayerLedFailed = m_dvFallbackActive = true;
  m_dvActivationReason = DVBRIDGE::OutputReason::ActivationFailed;
  m_dvFailedStream = m_dvActivationStream;
  m_dvFailedPolicy = m_dvActivationPolicy;
  return false;
}

void CWinSystemGbmGLESContext::ObserveDVImport(DVBRIDGE::SourceBinding binding,
                                              dvbridge_geometry geometry, bool usable)
{
  std::lock_guard lock(m_dvCapabilityMutex);
  if (eglGetCurrentContext() != m_eglContext.GetEGLContext()) binding = {};
  m_dvImportBinding = binding;
  m_dvImportGeometry = geometry;
  m_dvImportUsable = usable;
  m_dvImportGeneration = m_dvCapabilities.generation;
  if (binding.Valid() && (binding.stream != m_dvFatalBinding.stream ||
                          binding.revision != m_dvFatalBinding.revision))
  {
    m_dvFatalBinding = binding;
    m_dvFatalReason = DVBRIDGE::OutputReason::None;
    m_dvFatalPolicy=0;
    m_dvFatalConsumed = false;
  }
}

DVBRIDGE::OutputCapabilities CWinSystemGbmGLESContext::GetDVOutputCapabilities(
    const VideoPicture* picture, bool allowModeSwitch) const
{
  return GetDVOutputCapabilities(picture, DVBRIDGE::FrameOutputSettings(), allowModeSwitch);
}

DVBRIDGE::OutputCapabilities CWinSystemGbmGLESContext::GetDVOutputCapabilities(
    const VideoPicture* picture, const DVBRIDGE::OutputPreferences& preferences, bool allowModeSwitch) const
{
  std::lock_guard lock(m_dvCapabilityMutex);
  auto caps = m_dvCapabilities;
  caps.hdr10MaxBpc = m_hdr10MaxBpc.load();
  // The desktop may be at 8 bpc. The 12-bit carrier requests its own verified connector depth.
  if (preferences.hdr10Reference44412 && preferences.output == DVBRIDGE::OutputMode::HDR10 &&
      preferences.method == 1 && (!picture || picture->doviSourceInfo.profile) && m_hdr10Y44412Capable)
    caps.hdr10MaxBpc = 12;
  const auto lldvTransport = DVBRIDGE::SelectLldvTransport(m_dvLldvStatus,
      preferences.lldvFormat, allowModeSwitch);
  caps.playerLed = lldvTransport.connectorId != 0;
  caps.lldvDisplay = m_dvLldvStatus.display;
  caps.lldvEdidGeneration = m_dvLldvStatus.edidGeneration;
  caps.lldvRgbScanoutBits = lldvTransport.rgbScanoutBits;
  caps.lldvUnavailableLabel = DVBRIDGE::LldvUnavailableLabel(m_dvLldvStatus,
      preferences.lldvFormat, allowModeSwitch);
  if (!caps.playerLed && DVBRIDGE::LldvCanChooseFormat(m_dvLldvStatus, allowModeSwitch))
    caps.lldvUnavailableLabel = DVBRIDGE::LLDV_CHOOSE_FORMAT_LABEL;
  if (allowModeSwitch)
  {
    caps.nativeDV = m_dvAvailableNativeDV;
    caps.hdr10 = m_dvAvailableHDR10;
  }
  caps.hdr10Manual422 = !caps.hdr10 && m_manualHDR10Formats.Accepts(
      preferences.hdr10Reference42210, preferences.hdr10Reference42212, allowModeSwitch);
  if (caps.hdr10Manual422 && preferences.output == DVBRIDGE::OutputMode::HDR10 &&
      preferences.method == 1 && !preferences.hdr10TransportFallback &&
      (!picture || picture->doviSourceInfo.profile))
    caps.hdr10 = true;
  if (!picture) return caps;
  caps.sourceKnown = true;
  caps.sourceBT2020 = picture->color_primaries == AVCOL_PRI_BT2020;
  caps.hdr10AIMemoryLimited = picture->hdr10AIMemoryLimited;
  caps.stereoSource = !picture->stereoMode.empty();
  caps.isSDR = DVBRIDGE::IsSDRExpansionSource(*picture);
  if (caps.isSDR && picture->stereoMode == "mono") caps.stereoSource = false;
  caps.isDV = picture->doviSourceInfo.profile || picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION;
  caps.isHLG = !caps.isDV && picture->hdrType == StreamHdrType::HDR_TYPE_HLG;
  caps.isHDR10 = !caps.isDV && !caps.isHLG && DVBRIDGE::IsHDR10Family(picture->hdrType);
  caps.hdr10PlusSource = !caps.isDV && picture->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS;
  caps.isHDR10Plus = caps.hdr10PlusSource && picture->sourceSideData &&
      picture->sourceSideData->Generation() == picture->doviSourceInfo.informationGeneration &&
      picture->sourceSideData->Serial() && picture->sourceSideData->HDR10Plus();
  if (picture->doviSourceInfo.profile == 20)
  {
    const auto stereo = GetGfxContext().GetStereoMode();
    caps.stereoSource = !DVBRIDGE::P20SingleView(picture->stereoMode) ||
        (stereo != RenderStereoMode::OFF && stereo != RenderStereoMode::MONO);
    // A choice made after opening MV-HEVC must obey the same LLDV rate limit.
    if (DVBRIDGE::LldvFrameRateTooHigh(picture->doviSourceInfo.frameRate))
    {
      caps.playerLed = false;
      caps.lldvUnavailableLabel = 41212;
    }
  }
  if (DVBRIDGE::P20CompatibilityOnly(*picture) ||
      (picture->doviSourceInfo.profile == 20 && caps.stereoSource))
  {
    // P20 reconstruction draws to Kodi's drawable and never enters the
    // bridge's import/scanout queue. The display's ordinary HDR remains usable.
    caps.processingKnown = true;
    caps.nativeDV = caps.playerLed = false;
    const DVBRIDGE::ModeAdmission unavailable{false, DVBRIDGE::OutputReason::SourceIneligible};
    caps.processing.fill(unavailable);
    caps.hdr10Processing.fill(unavailable);
    caps.sdrExpansion.fill(unavailable);
    return caps;
  }
  if (caps.stereoSource) return caps;
  if (caps.isSDR)
  {
#ifdef CB1_HAS_HDR10_AI
    if (!picture->doviSourceBinding.Valid() || picture->doviSourcePts == AV_NOPTS_VALUE)
    {
      for (auto& mode : caps.sdrExpansion)
        mode = {false, DVBRIDGE::OutputReason::SourceIneligible};
      caps.processing[DVBRIDGE_MODE_PLAYER_LED] = {false, DVBRIDGE::OutputReason::SourceIneligible};
    }
    else if (!m_dvImportBinding.Valid() || m_dvImportBinding != picture->doviSourceBinding ||
        m_dvImportGeneration != caps.generation)
      caps.processingKnown = false;
    else if (!m_dvImportUsable || picture->doviSourcePts == AV_NOPTS_VALUE)
    {
      for (auto& mode : caps.sdrExpansion)
        mode = {false, DVBRIDGE::OutputReason::SourceIneligible};
      caps.processing[DVBRIDGE_MODE_PLAYER_LED] = {false, DVBRIDGE::OutputReason::SourceIneligible};
    }
#else
    for (auto& mode : caps.sdrExpansion)
      mode = {false, DVBRIDGE::OutputReason::NoGPUProcessing};
#endif
    return caps;
  }
  if (caps.isHDR10 || caps.isHLG)
  {
#ifdef CB1_HAS_HDR10_AI
    const auto playerLed = caps.processing[DVBRIDGE_MODE_PLAYER_LED];
    caps.processing=caps.hdr10Processing;
    caps.processing[DVBRIDGE_MODE_PLAYER_LED] = playerLed;
    const bool valid = m_dvImportUsable && m_dvImportBinding.Valid() &&
        m_dvImportBinding == picture->doviSourceBinding &&
        m_dvImportGeneration == caps.generation &&
        picture->doviSourcePts != AV_NOPTS_VALUE &&
        !(picture->iFlags & DVP_FLAG_INTERLACED) && picture->stereoMode.empty();
    caps.isHDR10Plus = caps.isHDR10Plus && valid && DVBRIDGE::HDR10PlusDVWholeSource(
        m_dvImportGeometry.crop, m_dvImportGeometry.source_width, m_dvImportGeometry.source_height,
        m_dvImportGeometry.full_source_zoom);
    for (auto& mode : caps.processing)
      if (!valid) mode = {false,DVBRIDGE::OutputReason::SourceIneligible};
#endif
    return caps;
  }
  if (!caps.isDV) return caps;
  const auto binding = picture->doviSourceBinding.Valid() ?
      picture->doviSourceBinding : picture->doviMetadata.Binding();
  if (!m_dvImportBinding.Valid() || m_dvImportBinding != binding ||
      m_dvImportGeneration != caps.generation)
  {
    caps.processingKnown = false;
    return caps;
  }
  const auto& metadata = picture->doviMetadata;
  auto importGeometry=m_dvImportGeometry;
  const bool paired = picture->doviEnhancement && picture->doviEnhancementBinding.Valid() &&
      picture->doviEnhancementBinding == metadata.Binding() &&
      picture->doviEnhancement->pts == picture->doviSourcePts;
  dvbridge_color color{};
  unsigned margins[4];
  const bool valid = m_dvImportUsable && metadata.Binding().Valid() &&
      picture->doviSourcePts != AV_NOPTS_VALUE && !(picture->iFlags & DVP_FLAG_INTERLACED) &&
      picture->stereoMode.empty() &&
      dvbridge_frame_area(margins, metadata.Data(), metadata.Size(), importGeometry) &&
      dvbridge_map_color(&color, metadata.Data(), metadata.Size(), paired);
  dvbridge_hdr10_session session{};
  const bool basic = valid && dvbridge_hdr10_session_init(&session, metadata.Data(), metadata.Size());
  for (unsigned mode = 1; mode < caps.processing.size(); ++mode)
  {
    if (!valid)
      caps.processing[mode] = {false, DVBRIDGE::OutputReason::SourceIneligible};
    else if (mode == DVBRIDGE_MODE_HDR10_BASIC && !basic)
      caps.processing[mode] = {false, DVBRIDGE::OutputReason::SourceIneligible};
    else if ((dvbridge_mode_native_reference(mode) || mode == DVBRIDGE_MODE_PLAYER_LED) && caps.processing[mode].usable)
    {
      pl_cb1_dovi_reference raw{};
      if(cb1_master_reference_map(&raw,metadata.Data(),metadata.Size(),paired)!=CB1_MASTER_READY ||
         (dvbridge_mode_native_reference(mode) && !cb1_master_reference_transport(metadata.Data(),metadata.Size())))
        caps.processing[mode]={false,DVBRIDGE::OutputReason::SourceIneligible};
      const auto masterChroma = picture->chroma_position == AVCHROMA_LOC_UNSPECIFIED ?
          (picture->doviSourceInfo.profile == 7 ? AVCHROMA_LOC_TOPLEFT : AVCHROMA_LOC_LEFT) : picture->chroma_position;
      const auto enhancementChroma = picture->doviEnhancement &&
          picture->doviEnhancement->chroma_location == AVCHROMA_LOC_UNSPECIFIED ?
          AVCHROMA_LOC_TOPLEFT : picture->doviEnhancement ? picture->doviEnhancement->chroma_location : AVCHROMA_LOC_UNSPECIFIED;
      const bool masterPhase = (masterChroma == AVCHROMA_LOC_LEFT ||
          masterChroma == AVCHROMA_LOC_TOPLEFT) &&
          (!raw.residual || masterChroma == enhancementChroma);
      if(!masterPhase) caps.processing[mode]={false,DVBRIDGE::OutputReason::SourceIneligible};
    }
    else if ((mode == DVBRIDGE_MODE_HDR10_EXPERT || mode == DVBRIDGE_MODE_ENHANCED_DV) && caps.processing[mode].usable && preferences.ProfileValid(static_cast<dvbridge_mode>(mode)))
    {
      auto policy = preferences.Policy();
      policy.mode = static_cast<dvbridge_mode>(mode);
      if (mode != DVBRIDGE_MODE_ENHANCED_DV)
        policy.adaptive = DVBRIDGE_ADAPTIVE_A;
      policy.tv = mode==DVBRIDGE_MODE_HDR10_EXPERT ?
          dvbridge_tv_profile{preferences.expertPeak,DVBRIDGE_PANEL_OLED,
              static_cast<dvbridge_gamut>(preferences.expertGamut)} :
          dvbridge_tv_profile{preferences.peak,static_cast<dvbridge_panel>(preferences.panel),
              static_cast<dvbridge_gamut>(preferences.gamut)};
      policy.expert_black_nits=mode==DVBRIDGE_MODE_HDR10_EXPERT?preferences.expertBlack:0;
      pl_color_space nominal{};
      dvbridge_hdr10_metadata signal{};
      if (!dvbridge_reference_map(&color, &nominal, &signal, &policy,
                                 metadata.Data(), metadata.Size(), paired))
        caps.processing[mode] = {false, DVBRIDGE::OutputReason::SourceIneligible};
    }
  }
  return caps;
}

DVBRIDGE::OutputSelection CWinSystemGbmGLESContext::SelectedDVOutput(const VideoPicture* picture) const
{
  const auto preferences = DVBRIDGE::FrameOutputSettings(picture && picture->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS,
      picture && !picture->doviSourceInfo.profile && picture->hdrType == StreamHdrType::HDR_TYPE_HLG);
  auto caps = GetDVOutputCapabilities(picture, preferences);
  return SelectedDVOutput(picture, preferences, caps);
}

DVBRIDGE::OutputSelection CWinSystemGbmGLESContext::SelectedDVOutput(const VideoPicture* picture,
    const DVBRIDGE::OutputPreferences& preferences, DVBRIDGE::OutputCapabilities& caps) const
{
  if (picture && picture->doviSourceInfo.profile == 20 &&
      (caps.stereoSource || DVBRIDGE::P20CompatibilityOnly(*picture)))
    return {};
  const auto binding = picture ? (picture->doviSourceBinding.Valid() ?
      picture->doviSourceBinding : picture->doviMetadata.Binding()) : DVBRIDGE::SourceBinding{};
  auto reason = DVBRIDGE::OutputReason::None;
  unsigned expansionDepth = 0;
  std::pair<uint64_t, std::string> expansionOutput;
  bool curveHDRFailed = false, curveSDRFailed = false, curveImportRejected = false;
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    curveImportRejected = binding.Valid() && binding == m_dvImportBinding &&
        m_dvImportGeneration == m_dvCapabilities.generation && !m_dvImportUsable;
    if (binding.stream == m_dvActivationStream && preferences.revision == m_dvActivationPolicy)
    {
      if (m_expansionDepth)
      {
        expansionDepth = m_expansionDepth;
        expansionOutput = m_expansionOutput;
      }
      curveHDRFailed = m_dvHDR10Failed;
      curveSDRFailed = m_dvSDRFailed;
      caps.nativeDV &= !m_dvNativeFailed;
      caps.hdr10 &= !m_dvHDR10Failed;
      if (m_dvPlayerLedFailed) caps.processing[DVBRIDGE_MODE_PLAYER_LED] =
          {false, DVBRIDGE::OutputReason::ActivationFailed};
      if (m_dvSDRFailed) caps.processing[DVBRIDGE_MODE_SDR] =
          {false, DVBRIDGE::OutputReason::ActivationFailed};
      reason = m_dvActivationReason;
    }
  }
  if (picture && AcceptsBaseToneCurve(*picture, caps))
  {
    using namespace CB1::ToneCurves;
    const bool sdr = picture->hdrType == StreamHdrType::HDR_TYPE_NONE;
    const auto file = RunningCurves::Get().PreviewFile();
    const int preview = RunningCurves::Get().PreviewMode(!sdr, file);
    const auto sourceMode = preferences.hdr10Source;
    const bool sdrProfile = !preview && sdr &&
        preferences.sdrSource == DVBRIDGE::SDRSourceMode::Native &&
        HasCurveChoice(CurveCircuit::SdrDefault, preferences);
    const int selected = preview ? preview : sdrProfile ? CUSTOM_SDR :
        sdr ? int(preferences.sdrSource) : static_cast<int>(sourceMode);
    const bool existingSDR = !preview && !sdr && sourceMode == DVBRIDGE::HDR10SourceMode::SDR;
    const bool excluded = caps.stereoSource || (picture->iFlags & DVP_FLAG_INTERLACED);
    const bool hdrOutput = ToneCurveAvailable(true);
    const auto chosen = SelectCurveRoute(selected, !sdr, excluded,
        m_toneCurveGPU.load(), hdrOutput, ToneCurveAvailable(false), existingSDR);
    // The old principal mapping control is a profile operation in libplacebo.
    // Keep that backend available when explicitly requested by an HDR10 Native profile.
    std::string curveName;
    auto principal = !preview && !sdr && !excluded && hdrOutput &&
        sourceMode == DVBRIDGE::HDR10SourceMode::Native &&
        HasCurveChoice(CurveCircuit::Hdr10Native, preferences) ?
        RunningCurves::Get().ConfiguredCurve(CurveCircuit::Hdr10Native,
            BaseCurveConfig(true, true, preferences), preferences, curveName, true) : std::nullopt;
    if (principal || chosen.output != Output::Native)
    {
      const bool hdr = principal || chosen.output == Output::HDR10;
      auto config = principal ? std::move(*principal) :
          CurveConfig(chosen.sourceHdr, hdr, preferences, file, &curveName,
                      picture->color_primaries == AVCOL_PRI_BT2020);
      // Conversion presets use the established HDR-to-SDR owner. That path
      // already handles the native source metadata and updates the SDR target
      // together with the picture and its processing profile.
      if ((!sdrProfile || dvbridge_curve_active(&config)) &&
          (!existingSDR || (dvbridge_curve_active(&config) && !config.conversion_preset)))
      {
        if (curveImportRejected)
          return {DVBRIDGE::OutputRoute::Vanilla, {}, DVBRIDGE::OutputReason::SourceIneligible};
        if (hdr ? curveHDRFailed : curveSDRFailed)
          return {DVBRIDGE::OutputRoute::Vanilla, {}, DVBRIDGE::OutputReason::ActivationFailed};
        // The decoded source is checked at import. Do not let the absence of
        // a first import make EGL stage the source's native format instead.
        DVBRIDGE::OutputSelection output;
        output.route = hdr ? DVBRIDGE::OutputRoute::HDR10 : DVBRIDGE::OutputRoute::SDR;
        output.policy = preferences.HDR10PolicyFor(DVBRIDGE::HDR10SourceMode::SDR);
        if (hdr)
        {
          output.policy.mode = DVBRIDGE_MODE_HDR10_EXPERT;
          output.policy.tv = {config.target_nits, DVBRIDGE_PANEL_OLED,
                              config.gamut ? config.gamut : DVBRIDGE_GAMUT_BT2020};
          output.policy.expert_black_nits = config.black_nits;
        }
        if (!dvbridge_curve_controls_validate(&config))
          return {DVBRIDGE::OutputRoute::Vanilla, {}, DVBRIDGE::OutputReason::SDRTargetInvalid};
        if (!hdr)
        {
          const double gamma = CurveSdrGamma(config.sdr_gamma);
          if (config.gamut == DVBRIDGE_GAMUT_BT2020 &&
              (m_sdrBT2020Rejected || GetSDRBT2020Support() != SDRBT2020Support::Available))
            return {DVBRIDGE::OutputRoute::Vanilla, {}, DVBRIDGE::OutputReason::SDRTargetInvalid};
          output.policy.sdr = {DVBRIDGE_SDR_CUSTOM, config.target_nits, gamma, config.black_nits,
                               config.gamut ? config.gamut : output.policy.sdr.gamut};
        }
        output.curve = config;
        if (expansionDepth && output.ExpandsSDRToHDR10() && expansionOutput == SDRBT2020OutputKey())
        {
          output.hdr10Reference42212 = expansionDepth == 12 ? HDR10Reference42212Depth() :
                                                             HDR10Reference42210Depth();
          output.hdr10Reference42210 = expansionDepth == 10 && output.hdr10Reference42212;
        }
        output.curveName = std::move(curveName);
        return output;
      }
    }
    const auto refusedConfig = chosen.reason != Refusal::None && existingSDR ?
        CurveConfig(true, false, preferences, file) : CB1::Processing::Config{};
    if (chosen.reason != Refusal::None &&
        (!existingSDR || (dvbridge_curve_active(&refusedConfig) && !refusedConfig.conversion_preset)))
      return {DVBRIDGE::OutputRoute::Vanilla, {}, chosen.reason == Refusal::GPU ?
          DVBRIDGE::OutputReason::NoGPUProcessing : chosen.reason == Refusal::HDR ?
          DVBRIDGE::OutputReason::NoHDR10Transport : DVBRIDGE::OutputReason::SourceIneligible};
  }
  auto result = DVBRIDGE::SelectOutput(preferences, caps);
#ifdef CB1_HAS_HDR10_AI
  if ((caps.isHDR10 || caps.isHLG) && result.route == DVBRIDGE::OutputRoute::NativeDV)
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    const bool current=binding.stream==m_aiActivation.stream &&
        binding.revision==m_aiActivation.revision && preferences.revision==m_aiPolicy;
    if (!current || !m_aiReady || m_aiFallback)
      result = {DVBRIDGE::OutputRoute::Vanilla, result.policy,
          current && m_aiFallback ? DVBRIDGE::OutputReason::ActivationFailed :
                                    DVBRIDGE::OutputReason::ProcessingPending};
  }
#endif
  if (reason != DVBRIDGE::OutputReason::None) result.reason = reason;
  if (caps.isDV && result.route == DVBRIDGE::OutputRoute::HDR10 &&
      result.policy.mode == DVBRIDGE_MODE_HDR10_EXPERT)
  {
    if (preferences.hdr10Reference44412)
    {
      // The exact 12-bit reference pairs are stored losslessly in two RGB8 texels.
      result.hdr10Reference42212 = 8;
      result.hdr10Reference44412 = true;
    }
    else if (preferences.hdr10Reference42210)
    {
      result.hdr10Reference42212 = HDR10Reference42210Depth();
      result.hdr10Reference42210 = result.hdr10Reference42212 != 0;
    }
    else if (preferences.hdr10Reference42212)
      result.hdr10Reference42212 = HDR10Reference42212Depth();
  }
  return result;
}

#ifdef CB1_HAS_HDR10_AI
#ifndef CB1_L1L3_BUNDLE_DIR
#define CB1_L1L3_BUNDLE_DIR "/usr/share/cb1/l1l3"
#endif
bool CWinSystemGbmGLESContext::CanRetainHDR10Output(const VideoPicture& picture) const
{
  return !picture.doviSourceInfo.profile &&
      picture.stereoMode.empty() && picture.colorBits >= 10 &&
      picture.colorBits == static_cast<unsigned>(GetOutputBitDepth()) &&
      !DVBridgeRequested(&picture) && !m_dvBridge && !HasPendingDVOutputSurface() &&
      !m_dvOrdinaryFrame && !HasPendingDVBridgeRestore() && CanKeepHDR10Signal(picture);
}

void CWinSystemGbmGLESContext::BeginHDR10Handoff()
{
  m_hdr10HandoffPicture.reset();
  m_hdr10HandoffFailures = 0;
  m_hdr10HandoffPending = true;
}

void CWinSystemGbmGLESContext::StageHDR10Handoff(const VideoPicture& picture)
{
  if (!m_hdr10HandoffPicture)
    m_hdr10HandoffPicture = std::make_unique<VideoPicture>();
  m_hdr10HandoffPicture->SetParams(picture);
}

bool CWinSystemGbmGLESContext::RetainNativeDVOutput(const VideoPicture& picture)
{
  if (!picture.doviSourceInfo.profile || !picture.doviSourceBinding.Valid() ||
      !picture.stereoMode.empty() || !m_dvBridge || !m_previousSourceStream ||
      !m_dvState.Captured() || m_dvSelection.route != DVBRIDGE::OutputRoute::NativeDV ||
      !m_dvConfiguredOutput || m_dvOutputRetiring || m_dvStopPending || m_dvEndPending ||
      m_dvActivating || m_dvRecoveryPending || m_dvRejectedSurface || m_dvRollbackFailed ||
      m_dvOrdinaryFrame || m_dvShutdownFence || HasPendingDVOutputSurface())
    return false;

  const auto preferences = DVBRIDGE::FrameOutputSettings();
  if (preferences.output != DVBRIDGE::OutputMode::MasterReference ||
      !dvbridge_mode_native_reference(m_dvSelection.policy.mode) ||
      m_dvSelection.policy.revision != preferences.revision || !SupportsDVOutputMode())
    return false;

  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->IsSelectedModeCommitted())
    return false;

  // Only retain the accepted scanout. The successor imports and admits its own BL/EL/RPU.
  m_dvBridge->Reset();
  m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = m_dvNativeGui = false;
  m_dvConfiguredOutput.reset();
  return true;
}

bool CWinSystemGbmGLESContext::RetainHDR10DVOutput(const VideoPicture& picture)
{
  // Source format and policy can change independently of the current scanout.
  const bool plus = picture.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS;
  if ((!plus && picture.hdrType != StreamHdrType::HDR_TYPE_HDR10) || picture.doviSourceInfo.profile ||
      !picture.stereoMode.empty() || !picture.doviSourceBinding.Valid() ||
      !m_dvState.Captured() || m_dvSelection.route != DVBRIDGE::OutputRoute::NativeDV ||
      m_dvStopPending || m_dvEndPending || m_dvActivating || m_dvRecoveryPending ||
      m_dvOrdinaryFrame || HasPendingDVOutputSurface() || !HDR10AIFrameCommitted())
    return false;
  const auto preferences = DVBRIDGE::FrameOutputSettings(plus);
  const auto mode = preferences.hdr10Source;
  const bool compatible = plus ? mode == DVBRIDGE::HDR10SourceMode::HDR10PlusDV :
      mode == DVBRIDGE::HDR10SourceMode::ReferenceDV || mode == DVBRIDGE::HDR10SourceMode::EnhancedDV;
  if (!compatible || !m_dvContext->HDR10AI().Current(m_aiActivation, preferences))
    return false;

  // Keep the accepted framebuffer and connector state, while resetting
  // source-dependent renderer history before admitting the next clip.
  m_dvBridge->Reset();
  m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = m_dvNativeGui = false;
  return true;
}

bool CWinSystemGbmGLESContext::HDR10AILookaheadActive() const
{
  std::lock_guard lock(m_dvCapabilityMutex);
  return m_aiActive;
}

bool CWinSystemGbmGLESContext::FinishGeneratedCadence(bool admitted, const char* reason)
{
  if (!m_generatedOwner) return false;
  const auto owner=*m_generatedOwner;
  const auto verdict=DVBRIDGE::FinishGeneratedProbation(owner,admitted);
  if (!admitted || verdict==DVBRIDGE::GeneratedVerdict::Stale)
  {
    m_generatedOwner.reset();
    m_generatedPhysical=false;
  }
  if (verdict==DVBRIDGE::GeneratedVerdict::Stale) return false;
  if (verdict==DVBRIDGE::GeneratedVerdict::Failed)
  {
    CLog::Log(LOGERROR,"CB1 generated cadence recovery failed: selection={} generation={} stream={} reason={}",
              owner.revision,owner.generation,owner.stream,reason);
    std::lock_guard lock(m_dvCapabilityMutex);
    m_aiReady=m_aiActive=false;
    m_aiFallback=true;
    RecordDVPlaybackFailure(DVBRIDGE::OutputReason::ActivationFailed,owner.revision);
    return true;
  }
  m_generatedQualified=admitted;
  CLog::Log(admitted ? LOGINFO : LOGWARNING,
      "CB1 generated cadence {}: selection={} generation={} stream={} profile={} paired={} min_margin_ns={} reason={}",
      admitted ? "admitted" : "refused",owner.revision,owner.generation,owner.stream,owner.profile,
      m_generatedCadence.pairs,m_generatedCadence.minimum==std::numeric_limits<int64_t>::max() ?
          0 : m_generatedCadence.minimum,reason);
  if (!admitted)
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    m_aiActive=true;
    m_aiReady=m_aiFallback=false;
    m_aiSelectionPolicy=0;
  }
  return true;
}

bool CWinSystemGbmGLESContext::PollGeneratedCadence()
{
  if (!m_generatedOwner || m_dvRollbackFailed || m_dvRecoveryPending ||
      (m_dvContext && m_dvContext->Quarantined())) return true;
  const auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (drm && drm->HasPendingCB1Page() && !drm->CanWaitForCB1Page()) return true;
  const auto owner=*m_generatedOwner;
  const bool plus=owner.circuit==static_cast<size_t>(CB1::ToneCurves::CurveCircuit::Hdr10PlusToDv);
  if (owner.generation!=CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
      owner.revision!=DVBRIDGE::FrameOutputSettings(plus,false).revision)
  {
    m_generatedOwner.reset();
    m_generatedPhysical=false;
    return true;
  }
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || !player->IsPlayingVideo()) return true;
  const auto now=GeneratedNow();
  if (player->IsPausedPlayback() || player->IsCaching() || m_dispReset || player->GetPlaySpeed()!=1)
  {
    m_generatedCadence.Pause(now);
    return true;
  }
  m_generatedCadence.Resume(now);
  if (m_generatedCadence.Tick(now)==CB1::GeneratedDVCadence::Event::Refuse)
  {
    FinishGeneratedCadence(false,m_generatedCadence.reason);
    if (!drm || !drm->HasPendingCB1Page())
    {
      if (m_dvBridge) m_dvBridge->Cancel();
      m_cb1FramePending=m_cb1SourcePreparing=m_dvFrame=false;
    }
    return false;
  }
  return true;
}

bool CWinSystemGbmGLESContext::GuidedPilotPlaying() const
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlayingVideo() && !player->IsPausedPlayback() &&
         !player->IsCaching() && !m_dispReset && player->GetPlaySpeed()==1 &&
         !m_dvRollbackFailed && !m_dvRecoveryPending && !m_dvStopPending && !m_dvEndPending;
}

void CWinSystemGbmGLESContext::CompleteGeneratedPage(const GeneratedPage& page, CB1::CadenceTiming timing)
{
  using namespace DVBRIDGE;
  const auto& owner=page.selection;
  if (owner.generation!=CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
    return;
  const auto action=RecordGeneratedPage(owner);
  if (action==GeneratedPageAction::Observed && !owner.profile &&
      owner.circuit==static_cast<size_t>(CB1::ToneCurves::CurveCircuit::Hdr10PlusToDv) &&
      m_dvContext && DVBRIDGE::GetDeferredGuidedCurve())
  {
    if (GuidedPilotPlaying())
      m_dvContext->GuidedPilotPage(owner,page.picture,DVBRIDGE::MasterFramePeriodNs(
          CServiceBroker::GetDataCacheCore().GetVideoFps()),page.pilotSource ? &*page.pilotSource : nullptr,
          CB1_L1L3_BUNDLE_DIR);
    else if (const auto request=DVBRIDGE::GetDeferredGuidedCurve())
      DVBRIDGE::FinishDeferredGuidedCurve(request->token,false);
  }
  if (action==GeneratedPageAction::Restored)
    CLog::Log(LOGINFO,"CB1 generated cadence restored: selection={} generation={} stream={} profile={}",
              owner.revision,owner.generation,owner.stream,owner.profile);
  if (!m_generatedOwner || *m_generatedOwner!=owner) return;
  if (action==GeneratedPageAction::Ignored || action==GeneratedPageAction::Restored) return;
  const auto now=GeneratedNow();
  if (!m_generatedPhysical)
  {
    m_generatedPhysical=true;
    m_generatedModel=page.model;
    m_generatedCadence.Begin(now,m_generatedCadence.period);
    CLog::Log(LOGINFO,"CB1 generated cadence provisional: selection={} generation={} stream={} profile={}",
              owner.revision,owner.generation,owner.stream,owner.profile);
    return;
  }
  if (page.model!=m_generatedModel)
  {
    FinishGeneratedCadence(false,"model-revision");
    return;
  }
  const auto result=m_generatedCadence.Observe(page.picture,page.frontier,page.requiredLead,timing,now,
                                              page.terminal,page.release);
  if (result==CB1::GeneratedDVCadence::Event::Refuse)
    FinishGeneratedCadence(false,m_generatedCadence.reason);
  else if (result==CB1::GeneratedDVCadence::Event::Admit && !m_generatedQualified)
    FinishGeneratedCadence(true,"consecutive-pages");
}

bool CWinSystemGbmGLESContext::RejectGeneratedDVCurve(const VideoPicture& picture,
    const DVBRIDGE::OutputPreferences& preferences,const char* stage)
{
  const bool plus=picture.hdrType==StreamHdrType::HDR_TYPE_HDR10PLUS;
  const bool hlg=picture.hdrType==StreamHdrType::HDR_TYPE_HLG;
  const auto generation=picture.doviSourceInfo.informationGeneration;
  const auto circuit=CB1::ToneCurves::GeneratedDVCircuit(plus,hlg,preferences.hdr10Source);
  if ((!plus && !hlg && picture.hdrType!=StreamHdrType::HDR_TYPE_HDR10) || picture.doviSourceInfo.profile ||
      !circuit || !generation || generation!=CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() ||
      m_dvRollbackFailed || m_dvRecoveryPending || (m_dvContext && m_dvContext->Quarantined()))
    return false;
  if (DVBRIDGE::GeneratedRecoveryPending(generation,preferences.revision) &&
      DVBRIDGE::FinishCurveSwitch(generation,preferences.revision,false))
  {
    CLog::Log(LOGERROR,"CB1 generated cadence recovery failed: selection={} generation={} reason={}",
              preferences.revision,generation,stage);
    std::lock_guard lock(m_dvCapabilityMutex);
    m_aiReady=m_aiActive=false;
    m_aiFallback=true;
    RecordDVPlaybackFailure(DVBRIDGE::OutputReason::ActivationFailed,preferences.revision);
    return true;
  }
  if (!FinishOutputCurveSwitch(generation,preferences.revision,false))
  {
    const auto slot=static_cast<size_t>(*circuit);
    if (!m_dvContext || !m_dvContext->GeneratedCurveUnpresented(generation,preferences.revision) ||
        !RefuseInheritedGeneratedCurve(slot,generation,preferences.revision,preferences.curveChoices[slot],
                                               preferences.hdr10Source,plus,hlg))
      return false;
    const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,strings.Get(42625),strings.Get(42627));
  }
  DVBRIDGE::DiagnosticLog(LOGWARNING,
      "CB1 generated DV curve rejected: stage={} generation={} policy={}",
      stage,picture.doviSourceInfo.informationGeneration,preferences.revision);
  std::lock_guard lock(m_dvCapabilityMutex);
  m_aiActive=true;
  m_aiReady=m_aiFallback=false;
  m_aiSelectionPolicy=0;
  if (m_dvFatalPolicy==preferences.revision && m_dvFatalReason!=DVBRIDGE::OutputReason::RestoreFailed &&
      !m_dvFatalConsumed)
    m_dvFatalReason=DVBRIDGE::OutputReason::None;
  return true;
}

bool CWinSystemGbmGLESContext::PrepareHDR10AIQueue(const VideoPicture& picture,
    std::span<const CDVBridgeGLES::Layer> queue, bool end, bool paused,
    uint64_t presentationDeadline)
{
  const auto preferences = DVBRIDGE::FrameOutputSettings(picture.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS,
      !picture.doviSourceInfo.profile && picture.hdrType == StreamHdrType::HDR_TYPE_HLG);
  // The TV may be gone for a moment only, as in PrepareDVOutputFrame(). Read what it can do after.
  if (WaitForCommittedTVLedEdid(picture)) return false;
  const auto caps = GetDVOutputCapabilities(&picture, preferences);
  const auto binding = picture.doviSourceBinding;
  const int mode = static_cast<int>(caps.isHLG ? preferences.HLGMode() :
                                   preferences.HDR10Mode(caps.hdr10PlusSource));
  const bool custom = mode == CB1::ToneCurves::CUSTOM_SDR ||
      mode == CB1::ToneCurves::CUSTOM_HDR10 ||
      CB1::ToneCurves::RunningCurves::Get().PreviewMode(
          true,CB1::ToneCurves::RunningCurves::Get().PreviewFile());
  const auto requested=custom ? DVBRIDGE::OutputSelection{} :
      DVBRIDGE::SelectOutput(preferences,caps);
  if ((!caps.isHDR10 && !caps.isHLG) || requested.route!=DVBRIDGE::OutputRoute::NativeDV)
  {
    const bool failed=caps.sourceKnown && !caps.stereoSource && (caps.isHDR10 || caps.isHLG) &&
        preferences.hdr10Source!=DVBRIDGE::HDR10SourceMode::Native &&
        requested.reason!=DVBRIDGE::OutputReason::None &&
        requested.reason!=DVBRIDGE::OutputReason::ProcessingPending &&
        requested.reason!=DVBRIDGE::OutputReason::InsufficientAIMemory;
    if ((failed || requested.reason==DVBRIDGE::OutputReason::InsufficientAIMemory) &&
        RejectGeneratedDVCurve(picture,preferences,"queue-admission")) return false;
    {
      std::lock_guard lock(m_dvCapabilityMutex);
      m_aiActive=m_aiReady=false;
      if (failed) RecordDVPlaybackFailure(requested.reason,preferences.revision);
      if (!failed)
      {
        m_aiActivation={};
        m_aiPolicy=0;
        m_aiFallback=false;
      }
    }
    const bool ready=!m_dvContext || m_dvContext->StopHDR10AI();
    const bool pending=requested.reason==DVBRIDGE::OutputReason::ProcessingPending;
    if (ready)
    {
      std::lock_guard lock(m_dvCapabilityMutex);
      m_aiSelectionPolicy=pending ? 0 : preferences.revision;
    }
    return ready && !failed && !pending;
  }
  // The ordinary commit retires the prior renderer before AI can prime it again.
  if (m_dvOrdinaryFrame || m_dvEndPending || m_dvStopPending) return false;
  if (queue.empty() || !(queue.front().binding == binding)) return false;
  if (m_generatedPage && m_generatedEnd && binding.picture > m_generatedEnd) return false;
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    if (binding.stream != m_aiActivation.stream ||
        binding.revision != m_aiActivation.revision || preferences.revision != m_aiPolicy)
    {
      m_aiActivation = binding;
      m_aiPolicy = preferences.revision;
      m_aiReady = m_aiFallback = false;
    }
    m_aiActive=!m_aiFallback;
    if (m_aiFallback) return false;
  }
  if (!m_dvContext) m_dvContext = std::make_shared<CDVBridgeGLES::Context>();
  auto decision = HDR10AISource::Decision::Native;
  cb1_ai_result prediction{};
  if (m_dvContext->Initialize(false))
  {
    // Kodi's display-reset delay is not time spent waiting for an AI prediction.
    paused |= (picture.hdrType == StreamHdrType::HDR_TYPE_HDR10 || caps.isHLG) && m_dispReset;
    decision = m_dvContext->PrepareHDR10AIQueue(queue, preferences,
        CB1_L1L3_BUNDLE_DIR, DVBRIDGE::DiagnosticNowMs(), end, &prediction, paused,
        presentationDeadline,m_dvImportGeometry);
  }
  else m_dvContext->HDR10AI().RecordStatus("analysis-context",CB1_AI_INCOMPATIBLE);
  if (m_dvContext && m_dvContext->GeneratedAdmission().cadence)
  {
    const auto* curve=m_dvContext->ActiveHDR10AICurve();
    const auto circuit=CB1::ToneCurves::GeneratedDVCircuit(caps.hdr10PlusSource,caps.isHLG,preferences.hdr10Source);
    if (curve && circuit && !cb1_hdr10_ai_curve_identity(curve))
    {
      const DVBRIDGE::GeneratedCurveSelection owner{picture.doviSourceInfo.informationGeneration,
          preferences.revision,binding.stream,binding.revision,static_cast<size_t>(*circuit),
          curve->profile_id,curve->profile_revision};
      // Only a fully drained segment permits a new model under the same selection.
      const bool newSegment = m_generatedOwner && owner == *m_generatedOwner &&
                              m_generatedEnd && binding.picture > m_generatedEnd;
      if (!DVBRIDGE::GeneratedRecoveryPending(owner.generation,owner.revision) &&
          (!m_generatedOwner || owner!=*m_generatedOwner || newSegment))
      {
        if (!DVBRIDGE::BeginGeneratedProbation(owner,newSegment))
        {
          RejectGeneratedDVCurve(picture,preferences,"prior-receipt");
          return false;
        }
        m_generatedOwner=owner;
        m_generatedPhysical=m_generatedQualified=false;
        m_generatedModel=0;
        const auto fps=CServiceBroker::GetDataCacheCore().GetVideoFps();
        const double period=m_dvContext->GeneratedAdmission().period;
        m_generatedCadence.Begin(GeneratedNow(),DVBRIDGE::MasterFramePeriodNs(
            period>0 ? 1.0/period : fps));
      }
      m_generatedEnd=end ? queue.back().binding.picture : 0;
      if (decision==HDR10AISource::Decision::Native && m_generatedOwner &&
          owner==*m_generatedOwner && FinishGeneratedCadence(false,"preparation"))
        return false;
    }
  }
  if (decision == HDR10AISource::Decision::Prepare &&
      (!m_dvBridge || !m_dvBridge->CommittedHDR10AI()))
  {
    // Prime the output before Kodi starts the playback clock.
    {
      std::lock_guard lock(m_dvCapabilityMutex);
      m_aiReady = true;
    }
    auto status = CDVBridgeGLES::FrameStatus::Pending;
    const bool pendingCurve = DVBRIDGE::AwaitingCurveSwitch(preferences.revision);
    const bool outputPrepared = PrepareDVOutputFrame(picture);
    // A nested admission can reject the pending curve and restore its predecessor.
    if (pendingCurve && !DVBRIDGE::AwaitingCurveSwitch(preferences.revision)) return false;
    const bool outputReady = outputPrepared && BeginDVBridge();
    const bool firstCadenceDraw = outputReady && m_dvContext->GeneratedAdmission().cadence &&
        m_dvContext->GeneratedAdmission().phase == CB1::GeneratedCurveAdmission::Phase::Draw;
    if (!firstCadenceDraw)
    {
      if (outputReady)
        status = m_dvBridge->PrepareHDR10AIFrame(queue.front(),
            m_dvImportGeometry, preferences, prediction, m_dvSelection.policy);
      if (outputReady && status == CDVBridgeGLES::FrameStatus::Ready &&
          !m_dvBridge->FinishGeneratedAdmission(false))
        status = CDVBridgeGLES::FrameStatus::Failed;
      const auto result = status == CDVBridgeGLES::FrameStatus::Ready ||
          status == CDVBridgeGLES::FrameStatus::Reused ? CB1_AI_READY :
          status == CDVBridgeGLES::FrameStatus::Failed ||
          status == CDVBridgeGLES::FrameStatus::Unsupported ? CB1_AI_INCOMPATIBLE : CB1_AI_PENDING;
      m_dvContext->HDR10AI().RecordStatus(outputReady ? "rgb-prepare" : "rgb-output-setup",result);
      decision = m_dvContext->HDR10AI().Preparation(binding, result, DVBRIDGE::DiagnosticNowMs());
    }
  }
  if (decision == HDR10AISource::Decision::Native &&
      RejectGeneratedDVCurve(picture,preferences,"analysis")) return false;
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    m_aiReady |= decision == HDR10AISource::Decision::Prepare;
    m_aiFallback = decision == HDR10AISource::Decision::Native;
    m_aiActive = !m_aiFallback;
    if (decision != HDR10AISource::Decision::Wait)
      m_aiSelectionPolicy=preferences.revision;
  }
  if (decision == HDR10AISource::Decision::Native)
  {
    const auto& source = m_dvContext->HDR10AI();
    const auto metrics = source.Metrics();
    DVBRIDGE::DiagnosticLog(LOGWARNING,
        "CB1 HDR10 AI: requested rendering failed stream={} revision={} policy={} stage={} status={} queue={} coverage_s={} pictures={} gpu_submissions={} readback_bytes={} inferences={} prepared={} committed={} end={} paused={} head={} last_submitted={}",
        binding.stream, binding.revision, preferences.revision,
        source.DiagnosticStage(),int(source.DiagnosticStatus()),queue.size(),
        queue.back().pts-queue.front().pts,metrics.pictures,metrics.gpu_submissions,
        metrics.readback_bytes,metrics.inferences,source.AwaitingPresentation(),bool(source.Committed()),
        end,paused,binding.picture,source.LastSubmitted());
    std::lock_guard lock(m_dvCapabilityMutex);
    RecordDVPlaybackFailure(DVBRIDGE::OutputReason::ActivationFailed,preferences.revision);
  }
  return decision == HDR10AISource::Decision::Prepare;
}
#endif

void CWinSystemGbmGLESContext::ResetDVActivation(const VideoPicture* picture)
{
  if (!picture) return;
  if (SDRBT2020DeepColorSupported())
  {
    const auto key = SDRBT2020OutputKey();
    if (m_sdrBT2020OutputKey != key)
    {
      m_sdrBT2020OutputKey = key;
      m_sdrBT2020Rejected = false;
      m_sdrSignal.reset();
    }
  }
  const auto binding = picture->doviSourceBinding.Valid() ?
      picture->doviSourceBinding : picture->doviMetadata.Binding();
  const auto revision = DVBRIDGE::FrameOutputSettings().revision;
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    if (binding.stream == m_dvActivationStream && revision == m_dvActivationPolicy) return;
    m_expansionDepth = 0;
    m_dvActivationStream = binding.stream;
    m_dvActivationPolicy = revision;
    m_dvNativeFailed = m_dvHDR10Failed = m_dvSDRFailed = m_dvPlayerLedFailed = m_dvFallbackActive = false;
    m_dvActivationReason = DVBRIDGE::OutputReason::None;
    m_dvFailedStream = m_dvFailedPolicy = 0;
  }
  m_sdrBT2020Rejected = false;
  m_hdr10Reference42212Rejected.reset();
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM)) drm->ResetDVActivation();
}

bool CWinSystemGbmGLESContext::RecoverDVActivation()
{
  if (!m_dvRecoveryPending) return true;
  if (!PollRejectedDVSurface()) return false;
  // Retire the rejected GPU work before restoring properties with clean pixels.
  if (!m_dvContext || m_dvContext->Poll() != DVBRIDGE_DV_IDLE) return false;
  if (RecoverPlayerLedSwitch()) return true;
  bool superseded = m_dvSuperseded;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  using Recovery = CTVLedEdidRecovery;
  const Recovery::Owner owner{m_dvActivationStream, DVBRIDGE::FrameOutputSettings().revision,
      CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration()};
  bool retryEDID = false;
  const bool rejectedTVLedTest = drm && m_dvRejectedRoute == DVBRIDGE::OutputRoute::NativeDV &&
      drm->DVActivationModeTestRejected() && drm->DVActivationError() == EOPNOTSUPP;
  const bool staleTVLedTest = rejectedTVLedTest && m_tvLedEdidRecovery.IsStale(owner);
  superseded |= staleTVLedTest;
  if (!superseded && rejectedTVLedTest && drm->DVActivationFailures() == 1 &&
      m_tvLedEdidRecovery.Matches(owner))
  {
    if (m_tvLedEdidRecovery.Begin(Recovery::Cause::RejectedTest, owner, DVBRIDGE::DiagnosticNowMs()))
    {
      m_lldvEdidRefresh.Set(0ms);
      CLog::Log(LOGINFO, "CB1 TV-led recovery: checking EDID after a rejected HDMI TEST");
    }
    if (m_tvLedEdidRecovery.Active(Recovery::Cause::RejectedTest))
    {
      const auto result = PollTVLedEdid();
      const bool current = owner.policy == DVBRIDGE::FrameOutputSettings().revision &&
          owner.generation == CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration();
      if (current && result == Recovery::Result::Waiting)
        return false;
      superseded = !current;
      retryEDID = current && result == Recovery::Result::Ready;
    }
  }
  // Rolling back the drawable does not discard the HDR metadata queued by
  // the candidate. Restore it with the guard on the first ordinary flip.
  if (m_hdrDeepColorPrevious && !m_hdrConversion)
    m_failedHDR10SetupRestore = true;
  // Clear the accepted DP HDR metadata with the first restored framebuffer.
  if (drm && drm->StableDPHDR10Rejected())
    m_failedHDR10SetupRestore = true;
  if (!EndDVBridge())
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    m_dvActivationReason = DVBRIDGE::OutputReason::RestoreFailed;
    return false;
  }
  // A fallback to ordinary playback has no converted flip to finish activation.
  m_dvActivating = false;
  if (drm)
    drm->SetDVActivationPending(false);
  // Supersession retired the candidate and restored connector/session state,
  // but it was not an activation failure of either the old or the new target.
  if (superseded)
  {
    if (rejectedTVLedTest)
    {
      m_tvLedEdidRecovery.Finish();
      drm->ResetDVActivation();
    }
    m_dvConfiguredOutput.reset();
    m_dvRecoveryPending = false;
    if (m_sdrBT2020Rejected || m_hdr10Reference42212Rejected)
    {
      std::lock_guard lock(m_dvCapabilityMutex);
      m_dvActivationReason = DVBRIDGE::OutputReason::None;
    }
    return true;
  }
  bool fallback;
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    fallback = m_dvFallbackActive;
  }
  const bool retry = drm && !fallback && (retryEDID || drm->CanRetryDVActivation(true));
  const auto reason = m_dvRejectedRoute == DVBRIDGE::OutputRoute::NativeDV &&
                              drm && drm->DVActivationModeTestRejected()
                          ? DVBRIDGE::OutputReason::TVLedModeRejected
                          : DVBRIDGE::OutputReason::ActivationFailed;
  if (!retry)
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    if (m_dvRejectedRoute == DVBRIDGE::OutputRoute::NativeDV) m_dvNativeFailed = true;
    if (m_dvRejectedRoute == DVBRIDGE::OutputRoute::HDR10) m_dvHDR10Failed = true;
    if (m_dvRejectedRoute == DVBRIDGE::OutputRoute::SDR) m_dvSDRFailed = true;
    if (m_dvRejectedRoute == DVBRIDGE::OutputRoute::PlayerLed) m_dvPlayerLedFailed = true;
    m_dvFallbackActive = true;
    m_dvActivationReason = reason;
    m_dvFailedStream = m_dvActivationStream;
    m_dvFailedPolicy = m_dvActivationPolicy;
  }
  m_dvConfiguredOutput.reset();
  DVBRIDGE::StreamTelemetry::NativeFailure(reason,
      drm ? drm->DVActivationError() : 0,drm ? drm->DVActivationFailures() : 0,true);
  DVBRIDGE::StreamTelemetry::PublishNativePending(
      CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration());
  if (m_tvLedEdidRecovery.Active(Recovery::Cause::RejectedTest))
    m_tvLedEdidRecovery.Finish();
  if (retry && retryEDID)
    CLog::Log(LOGINFO, "CB1 TV-led recovery: retrying HDMI TEST after EDID returned");
  m_dvRecoveryPending = false;
  return true;
}

void CWinSystemGbmGLESContext::RecordDVPlaybackFailure(DVBRIDGE::OutputReason reason,
    uint64_t selectionRevision)
{
  // Caller owns m_dvCapabilityMutex. Physical restoration failure is not scoped
  // to a superseded selection.
  if (m_dvFatalReason==DVBRIDGE::OutputReason::RestoreFailed &&
      reason!=DVBRIDGE::OutputReason::RestoreFailed) return;
  if (m_dvFatalPolicy!=selectionRevision)
  {
    m_dvFatalPolicy=selectionRevision;
    m_dvFatalConsumed=false;
  }
  if (!m_dvFatalConsumed) m_dvFatalReason=reason;
}

DVBRIDGE::OutputReason CWinSystemGbmGLESContext::ConsumeDVPlaybackFailure(
    DVBRIDGE::SourceBinding binding,uint64_t selectionRevision)
{
  std::lock_guard lock(m_dvCapabilityMutex);
  if (!binding.Valid() || binding.stream != m_dvFatalBinding.stream ||
      binding.revision != m_dvFatalBinding.revision || m_dvFatalConsumed ||
      (m_dvFatalPolicy && selectionRevision!=m_dvFatalPolicy))
    return DVBRIDGE::OutputReason::None;
  if (m_dvFatalReason != DVBRIDGE::OutputReason::None) m_dvFatalConsumed = true;
  return m_dvFatalReason;
}

void CWinSystemGbmGLESContext::RefreshNativeDVCapability()
{
  // A deferred modeset can change the active mode without a capability refresh.
  if (const bool nativeDV = SupportsNativeDVOutput(); nativeDV != m_dvCapabilities.nativeDV)
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    m_dvCapabilities.nativeDV = nativeDV;
  }
}

void CWinSystemGbmGLESContext::RefreshHDR10LinkDepth()
{
  m_hdr10Y44412Capable = SupportsNativeHDR10Format(4);
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty("max bpc") ||
      (connector->GetType().rfind("HDMI", 0) != 0 &&
       (connector->GetType() != "DP" || !connector->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR"))))
  {
    m_hdr10MaxBpc = 0;
    return;
  }

  // Native DV and LLDV temporarily own an 8-bit scanout. HDR10 setup stages
  // the saved connector depth when it releases that transport.
  // The Dolby menu also borrows the connector. Ignore its snapshot after a hotplug.
  const bool guiOwnsLink = !m_dvState.Captured() && m_guiDolbyState.Captured() &&
                           GuiConnectorEpoch() ==
                               std::pair{m_guiOutputDisplay.connector, m_guiOutputDisplay.edid};
  const auto& dolby = guiOwnsLink ? m_guiDolbyState : m_dvState;
  auto restored = dolby.Before("max bpc");
  // The temporary wide-SDR ceiling must not admit a different HDR circuit.
  if ((SDRBT2020DeepColorSupported() &&
       (connector->GetPropertyValue(SDR_BT2020_DEEP_COLOR).value_or(0) ||
       dolby.Before(SDR_BT2020_DEEP_COLOR).value_or(0))) ||
      connector->GetPropertyValue(SDR_HDMI_FORMAT).value_or(0) ||
      dolby.Before(SDR_HDMI_FORMAT).value_or(0) ||
      m_cb1ConnectorState.Before(SDR_HDMI_FORMAT).value_or(0))
    restored = m_cb1ConnectorState.Before("max bpc").value_or(
        GetEffectiveMaxBpc(DefaultMaxBpc()));
  // Packed HDR10 temporarily requests an 8-bit RGB carrier for 12-bit YCbCr.
  constexpr auto hdr10Guard = "DVBRIDGE_HDR10_DEEP_COLOR";
  if (connector->GetPropertyEnumValue(hdr10Guard, "YCbCr 4:2:2 12 bits packed") == 2 &&
      connector->GetPropertyValue(hdr10Guard) == 2 && m_cb1ConnectorState.Before("max bpc"))
    restored = m_cb1ConnectorState.Before("max bpc");
  auto depth = GetEffectiveMaxBpc(restored);
  if (restored && *restored != 0)
    depth = std::min(depth, *restored);
  if (const auto range = connector->GetRangePropertyLimits("max bpc"); range && depth != 0)
    depth = std::min(depth, range->second);
  m_hdr10MaxBpc = depth;
}

bool CWinSystemGbmGLESContext::SupportsHDR10Conversion(bool requireCurrentMode)
{
  if (!IsHDRDisplay() || !GetDisplayHDRCapabilities().SupportsHDR10())
    return false;
  auto* connector = m_DRM->GetConnector();
  if (!connector || !connector->IsConnected() || !connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    return false;
  const bool guarded = connector->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR");
  if (guarded && connector->GetType() == "DP" &&
      (!connector->SupportsProperty("max bpc") ||
       (!connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB") &&
        !connector->GetPropertyEnumValue("Colorspace", "BT2020_YCC"))))
    return false;
  return (guarded || FloatOutputUsable()) && SupportsDVOutputMode(requireCurrentMode);
}

bool CWinSystemGbmGLESContext::SupportsSDRConversion() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* mode = drm ? drm->GetSelectedMode() : nullptr;
  auto* connector = drm ? drm->GetConnector() : nullptr;
  return connector && connector->IsConnected() && mode && mode->hdisplay && mode->vdisplay &&
      mode->hdisplay <= 3840 && mode->vdisplay <= 2160 &&
      !(mode->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN));
}

bool CWinSystemGbmGLESContext::ConfigureSDRConversion(const VideoPicture& picture)
{
  if (!CompleteDVBridgePage()) return false;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || (m_dvState.Captured() && !m_dvState.Stage(*drm, true))) return false;
  if (!CaptureCB1ConnectorPreferences()) return false;
  m_failedHDR10SetupRestore = true;
  if (m_hdrDeepColorPrevious && !drm->RestoreHDR10Guard(*m_hdrDeepColorPrevious)) return false;
  m_sdrSignal.reset(); // The first rendered frame supplies the actual gamut.
  SetHDR(nullptr); // The native method returns false for SDR, including SDR-only displays.
  if (drm->GetConnector()->SupportsProperty("HDR_OUTPUT_METADATA") &&
      !drm->AddProperty(drm->GetConnector(), "HDR_OUTPUT_METADATA", 0)) return false;
  drm->StageHDR10Plus({}, picture.doviSourceInfo.informationGeneration);
  if (!BeginDVBridge()) return false;
  m_hdr10Session.reset();
  m_hdr10BasicSignal.reset();
  m_hdr10Signal.reset();
  m_hdr10SessionStream = 0;
  m_failedHDR10SetupRestore = false;
  return true;
}

namespace
{
bool IsPascal(uint16_t vendor, uint16_t device)
{
  // GP102/104/106/107/108. R580 also covers Maxwell and Volta.
  return vendor == 0x10de && device >= 0x1b00 && device < 0x1d80;
}

bool HasDolbyVisionHDR10Base(const VideoPicture& picture)
{
  const auto& source = picture.doviSourceInfo;
  return picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION && source.bl &&
         ((source.profile == 7 && source.compatibility == 6) ||
          (source.profile == 8 && source.compatibility == 1));
}

bool IsSelectedPascal(const CDRMAtomic& drm)
{
  drmDevicePtr device = nullptr;
  if (drmGetDevice2(drm.GetFileDescriptor(), 0, &device) != 0)
    return false;
  const bool pascal = device->bustype == DRM_BUS_PCI && device->deviceinfo.pci &&
      IsPascal(device->deviceinfo.pci->vendor_id, device->deviceinfo.pci->device_id);
  drmFreeDevice(&device);
  return pascal;
}
}

bool CWinSystemGbmGLESContext::PrepareHDR10Scanout(const VideoPicture* picture)
{
  const bool native = m_dvSelection.route == DVBRIDGE::OutputRoute::Vanilla && picture &&
      picture->color_transfer == AVCOL_TRC_SMPTE2084 &&
      (picture->hdrType == StreamHdrType::HDR_TYPE_HDR10 ||
       picture->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS ||
       HasDolbyVisionHDR10Base(*picture));
  if (!native && (!m_dvOutputSurface || m_dvSelection.route != DVBRIDGE::OutputRoute::HDR10))
    return false;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR") ||
      (!connector->GetType().starts_with("HDMI") && connector->GetType() != "DP"))
    return false;
  std::string driverVersion;
  std::ifstream("/sys/module/nvidia/version") >> driverVersion;
  if (!driverVersion.starts_with("580."))
    return false;
  // A live handoff releases the Dolby link ceiling in the same transaction.
  const auto maxBpc = GetEffectiveMaxBpc(m_dvState.Before("max bpc"));
  if (native && (!IsSelectedPascal(*drm) ||
                 !GetDisplayHDRCapabilities().SupportsHDR10() ||
                 !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                     SETTING_WINSYSTEM_IS_HDR_DISPLAY) ||
                 (maxBpc > 0 && maxBpc < 10)))
    return false;
  if (!ChooseEGLConfig(m_renderableType, 8))
    return false;

  if (!m_pascalHDRScanout)
  {
    try
    {
      m_pascalHDRScanout = CPascalHDR10Scanout::Create(
          m_GBM->GetDevice().Get(), *drm, m_nWidth, m_nHeight, IsSelectedPascal(*drm));
    }
    catch (const std::exception& error)
    {
      CLog::LogF(LOGWARNING, "R580 HDR10 scanout import failed: {}", error.what());
    }
    CLog::LogF(m_pascalHDRScanout ? LOGINFO : LOGWARNING,
              "R580 10-bit HDR10 scanout probe: {}",
              m_pascalHDRScanout ? "passed" : "unavailable");
  }
  if (!m_pascalHDRScanout)
    return false;
  SelectPascalHDRMode(native ? PascalHDRMode::Native : PascalHDRMode::Conversion);
  return true;
}

void CWinSystemGbmGLESContext::SelectPascalHDRMode(PascalHDRMode mode)
{
  const bool wasNative = m_pascalHDRMode == PascalHDRMode::Native;
  m_pascalHDRMode = mode;
  if (wasNative && mode != PascalHDRMode::Native)
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  BindNativePascalHDRFramebuffer();
}

void CWinSystemGbmGLESContext::BindNativePascalHDRFramebuffer()
{
  if (NativePacked422())
    glBindFramebuffer(GL_FRAMEBUFFER, m_packedHDR->Framebuffer());
  else if (m_pascalHDRMode == PascalHDRMode::Native)
    glBindFramebuffer(GL_FRAMEBUFFER, m_pascalHDRScanout->Framebuffer());
}

bool CWinSystemGbmGLESContext::DrawNativeHDR10Pair(int width, int height, const float* matrix,
                                                   float center)
{
  m_nativePairReady = false;
  if (!NativePacked422() || !NativeVideoRoute() || !m_guiCompositing ||
      !m_guiCacheValid || m_guiCachedElementCount || m_dvOverlays || m_dvPQSubtitleDraws ||
      (!m_guiWillRender && !m_guiFboClean) ||
      !GetGfxContext().IsFullScreenVideo() || GetGfxContext().GetStereoMode() != RenderStereoMode::OFF)
    return false;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->HasVisibleOverlay())
    return false;
  const auto capture = CServiceBroker::GetCaptureService();
  using KODI::RENDERING::CAPTURE::CaptureContent;
  if (capture && (!capture->TakeActive(CaptureContent::COMPOSITE).empty() ||
                  !capture->TakeActive(CaptureContent::VIDEO).empty()))
    return false;
  m_nativePairReady = m_packedHDR->DrawDirect(width, height, matrix, center);
  return m_nativePairReady;
}

std::shared_ptr<gbm_bo> CWinSystemGbmGLESContext::BlitNativePascalHDRFrame()
{
  if (NativePacked422())
    return m_packedHDR->Blit(m_nativePairReady);
  return m_pascalHDRMode == PascalHDRMode::Native ? m_pascalHDRScanout->Blit() : nullptr;
}

bool CWinSystemGbmGLESContext::StageNativePascalHDR10()
{
  if (GetEotf() != KODI::UTILS::Eotf::PQ)
    return false;
  const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm->GetConnector();
  if (!m_dvOrdinaryFrame && connector->GetPropertyValue("DVBRIDGE_HDR10_DEEP_COLOR").value_or(0) == 1)
    return true;
  drm->SetColorRangeTransition();
  return RequeueOutputProperties() &&
         drm->AddProperty(connector, "DVBRIDGE_HDR10_DEEP_COLOR", 1);
}

unsigned int CWinSystemGbmGLESContext::HDR10Framebuffer() const
{
  if (m_dvSelection.hdr10Reference44412 && m_reference444)
    return m_reference444->Framebuffer();
  return m_pascalHDRMode == PascalHDRMode::Conversion ? m_pascalHDRScanout->Framebuffer() : 0;
}

bool CWinSystemGbmGLESContext::ConfigureHDR10Conversion(const VideoPicture& picture)
{
  if (!CompleteDVBridgePage()) return false;
  m_hdr10Signal.reset();
  const bool sdrExpansion = DVBRIDGE::IsSDRExpansionSource(picture);
  const auto stream = (sdrExpansion || m_dvSelection.curve) ? picture.doviSourceBinding.stream :
      picture.doviMetadata.Binding().stream;
  if (!stream) return false;
  if (m_failedHDR10SetupRestore && !EndDVBridge())
    return false;
  if (m_dvSelection.hdr10Reference44412 && !PrepareReference444())
    return false;
  dvbridge_hdr10_session session{};
  if (m_dvSelection.curve)
  {
    session.target=pl_color_space_hdr10;
    session.target.hdr.max_luma=m_dvSelection.curve->target_nits;
    session.target.hdr.min_luma = m_dvSelection.curve->black_nits;
    session.output.max_luminance=static_cast<unsigned>(std::ceil(m_dvSelection.curve->target_nits));
    session.output.min_luminance=static_cast<unsigned>(std::lround(10000.0 * m_dvSelection.curve->black_nits));
  }
  else if (m_hdr10Session && m_hdr10SessionStream == stream) session = *m_hdr10Session;
  else if (sdrExpansion)
  {
    session.target = pl_color_space_hdr10;
    session.target.hdr.max_luma = 1000;
    session.output.max_luminance = 1000;
  }
  else if (!dvbridge_hdr10_session_init(&session, picture.doviMetadata.Data(), picture.doviMetadata.Size()))
    return false;
  auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (m_dvState.Captured() && (!atomic || !m_dvState.Stage(*atomic,true))) return false;
  VideoPicture output;
  output.SetParams(picture);
  output.color_transfer = AVCOL_TRC_SMPTE2084;
  output.color_primaries = AVCOL_PRI_BT2020;
  output.color_space = AVCOL_SPC_BT2020_NCL;
  output.colorBits = 10;
  if (m_dvSelection.curve)
  {
    output.hdrType=StreamHdrType::HDR_TYPE_HDR10;
    output.hasDisplayMetadata=false;
    output.hasLightMetadata=false;
  }
  const auto& metadata = session.output;
  if (metadata.max_luminance)
  {
    if (sdrExpansion || !output.hasDisplayMetadata)
      output.displayMetadata = {};
    output.hasDisplayMetadata = true;
    output.displayMetadata.has_luminance = metadata.max_luminance != 0;
    output.displayMetadata.max_luminance = {static_cast<int>(metadata.max_luminance), 1};
    output.displayMetadata.min_luminance = {static_cast<int>(metadata.min_luminance), 10000};
    output.hasLightMetadata = !sdrExpansion;
    output.lightMetadata.MaxCLL = metadata.max_cll;
    output.lightMetadata.MaxFALL = metadata.max_fall;
  }
  if (!CaptureCB1ConnectorPreferences()) return false;
  // Every rejected setup after this point must restore ordinary HDR/color state.
  m_failedHDR10SetupRestore = true;
  SetColorimetryForOutput(&output, false,
      m_dvSelection.hdr10Reference42212 ? std::optional{true} : std::nullopt);
  if (!SetHDR(&output))
    return false;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return false;
  if (m_dvSelection.curve)
  {
    const auto rgb = connector->GetPropertyEnumValue("Colorspace", "BT2020_RGB");
    const auto ycc = connector->GetPropertyEnumValue("Colorspace", "BT2020_YCC");
    if (!m_queuedColorspace || (m_queuedColorspace != rgb && m_queuedColorspace != ycc) ||
        !drm->AddProperty(connector, "Colorspace", *m_queuedColorspace))
      return false;
  }
  const unsigned guard = HdrReferenceGuard(m_dvSelection.hdr10Reference42212,
                                           m_dvSelection.hdr10Reference44412);
  const auto* property = connector->HDR10Property(guard);
  const auto previous = connector->GetPropertyValue(property);
  if (previous ? !drm->AddProperty(connector, property, guard) : !FloatOutputUsable())
    return false;
  // A replacement source still belongs to the original converted transport.
  if (!m_hdrDeepColorPrevious)
    m_hdrDeepColorPrevious = previous;
  if (!BeginDVBridge() || !m_dvBridge->SetHDR10Session(
          session, stream, UseLimitedColor(), m_dvSelection.hdr10Reference42210))
    return false; // Preserve the owner until the failed setup is restored.
  m_hdr10Session = session;
  m_hdr10SessionStream = stream;
  m_hdr10BasicSignal = std::make_unique<VideoPicture>();
  m_hdr10BasicSignal->color_transfer = output.color_transfer;
  m_hdr10BasicSignal->color_primaries = output.color_primaries;
  m_hdr10BasicSignal->color_space = output.color_space;
  m_hdr10BasicSignal->colorBits = output.colorBits;
  m_hdr10BasicSignal->hasDisplayMetadata = output.hasDisplayMetadata;
  m_hdr10BasicSignal->displayMetadata = output.displayMetadata;
  m_hdr10BasicSignal->hasLightMetadata = output.hasLightMetadata;
  m_hdr10BasicSignal->lightMetadata = output.lightMetadata;
  m_hdr10Signal = {metadata.max_luminance, metadata.min_luminance,
      metadata.max_cll, metadata.max_fall, ~0u};
  m_failedHDR10SetupRestore = false;
  if (m_dvSelection.reason == DVBRIDGE::OutputReason::NoDVTransport ||
      m_dvSelection.reason == DVBRIDGE::OutputReason::NoPlayerLedTransport)
    CLog::Log(LOGINFO, "CB1 fallback: selected HDR10 Rendering ({})",
              CDVPlaybackInfo::Reason(m_dvSelection.reason));
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    if (m_dvSelection.policy.mode == DVBRIDGE_MODE_HDR10PLUS)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 HDR10+ configured: pixel_mapping=none dynamic=pending-analysis framebuffer_bits={} range={}",
          GetOutputBitDepth(), UseLimitedColor() ? "limited" : "full");
    else
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge HDR10 configured: policy={} signal_target={} nits origin={} framebuffer_bits={} range={}",
          m_dvSelection.policy.mode == DVBRIDGE_MODE_HDR10_EXPERT ? "Expert" : "Basic",
        session.target.hdr.max_luma, sdrExpansion ? "CB1-SDR-target" : session.output.level6 ? "RPU-L6" : "RPU-source-PQ",
        GetOutputBitDepth(), UseLimitedColor() ? "limited" : "full");
    if (m_dvSelection.hdr10Reference42212)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 HDR10 Reference: requested HDMI {} at exactly {} bits",
          m_dvSelection.hdr10Reference44412 ? "4:4:4" : "4:2:2",
          m_dvSelection.hdr10Reference42210 ? 10 : 12);
    else if (m_hdrDeepColorPrevious)
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge HDR10: link minimum=10 bits; native HDMI bandwidth and format validation retained");
    else
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge HDR10: framebuffer_bits={} link_depth=driver-selected wire_depth=unknown", GetOutputBitDepth());
  }
  return true;
}

bool CWinSystemGbmGLESContext::RestoreFailedHDR10Setup()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;
  // A rejected HDR commit also discarded the pending Dolby Vision exit.
  // Restage it before restoring ordinary link depth in the same transaction.
  if ((m_dvState.Captured() && !m_dvState.Stage(*drm, true)) ||
      !StageCB1ConnectorPreferences(true) || !StageOrdinaryHDR10Recovery() ||
      (m_hdrDeepColorPrevious && !drm->RestoreHDR10Guard(*m_hdrDeepColorPrevious)))
  {
    drm->FlipPageTransactional(nullptr, true);
    return false;
  }
  SetColorimetry(nullptr);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glDisable(GL_SCISSOR_TEST);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  if (!m_dvBridge || !m_dvBridge->Advanced()) glFinish();
  if (!m_eglContext.TrySwapBuffers())
  {
    drm->FlipPageTransactional(nullptr, true);
    return false;
  }
  auto& surface = m_GBM->GetDevice().GetSurface();
  auto* bo = surface.LockTransactionalBuffer();
  const bool presented = drm->FlipPageTransactional(bo, true);
  surface.CompleteTransactionalBuffer(presented);
  if (!presented)
    return false;
  surface.EndTransactionalMode();
  CompleteOrdinaryHDR10Recovery();
  CompleteCB1ConnectorRestore();
  m_hdrDeepColorPrevious.reset();
  m_failedHDR10SetupRestore = false;
  return true;
}

bool CWinSystemGbmGLESContext::ConnectorPreferencesAllowed() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  return !GuiDolbyOwnsOutput() && !HasPendingDVBridgeRestore() && !m_dvOutputSurface && !HasPendingDVOutputSurface() &&
      !m_nativeDVProperties && !m_cb1ConnectorState.Captured() &&
      !m_dvOrdinaryFrame && !m_dvEndPending &&
      (!drm || !drm->HasPendingCB1Page());
}

bool CWinSystemGbmGLESContext::CaptureCB1ConnectorPreferences()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;
  const auto* connector = drm->GetConnector();
  const auto maximum = connector &&
      (connector->GetPropertyValue(SDR_BT2020_DEEP_COLOR).value_or(0) ||
       connector->GetPropertyValue(SDR_HDMI_FORMAT).value_or(0)) ?
      std::optional{GetEffectiveMaxBpc(DefaultMaxBpc())} : DefaultMaxBpc();
  if (!m_cb1ConnectorState.CaptureColorPreferences(*drm, maximum))
    return false;
  if (!m_cb1LimitedRange)
  {
    const auto range = GetColorRange();
    m_cb1LimitedRange = range == ColorRange::LIMITED;
    m_cb1OrdinaryLimitedRange = OrdinaryShaderLimitedColor();
    auto* connector = drm->GetConnector();
    if (connector && !connector->IsPropertyImmutable("Broadcast RGB").value_or(false))
    {
      const auto limited = connector->GetPropertyEnumValue("Broadcast RGB", "Limited 16:235");
      if (range == ColorRange::LIMITED)
        m_cb1BroadcastRange = limited;
      else if (range == ColorRange::AUTO)
        m_cb1BroadcastRange = connector->GetPropertyEnumValue("Broadcast RGB", "Automatic");
      // Deep-color HDR10 can need YCbCr at high pixel clocks. Dolby Vision
      // keeps its own transport format and never uses this preference.
      if (limited && m_cb1ConnectorState.Before("Broadcast RGB") &&
          drm->HasQuirk(QUIRK_AMD_HDR10_HDMI_AUTO_FORMAT) &&
          (connector->GetType() == "HDMI-A" || connector->GetType() == "DP") &&
          connector->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR"))
        m_hdr10AutoColorFormat = connector->GetPropertyEnumValue("color format", "AUTO");
    }
  }
  return true;
}

std::optional<bool> CWinSystemGbmGLESContext::TransportLimitedColor() const
{
  if (GuiDolbyOwnsOutput())
    return GuiDolbyLimited();
  if (m_cb1RestoringPreferences) return m_cb1OrdinaryLimitedRange;
  // The driver applies YCbCr limited range to full-range intermediate RGB.
  if (m_sdrConversion && SDRHDMIYcbcr(
          SDRHDMIOutputFormat(m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020)))
    return false;
  if (m_dvSelection.hdr10Reference42212) return false;
  // When the driver owns RGB quantization, give it full-range pixels.
  if ((m_sdrConversion || m_hdrConversion) &&
      m_cb1ConnectorState.Before("Broadcast RGB"))
    return false;
  return m_cb1LimitedRange;
}

bool CWinSystemGbmGLESContext::StageCB1ConnectorPreferences(bool restore)
{
  m_cb1RestoringPreferences = restore;
  m_convertedSDRYuv422 = false;
  // A quick switch may have captured the movie's native HDR metadata.
  // Stage GUI signaling on each stop restore, including an NVIDIA head restart.
  if (restore && m_dvStopPending)
    SetHDR(nullptr);
  if (!m_cb1ConnectorState.Captured()) return true;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto colorFormat = m_hdrConversion && !m_sdrConversion ?
      m_hdr10AutoColorFormat : std::nullopt;
  std::optional<uint64_t> sdrMaxBpc;
  const auto sdrFormat = !restore && m_sdrConversion ?
      SDRHDMIOutputFormat(m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020) : 0;
  const auto sdrDepth = SDRHDMIExactDepth(sdrFormat);
  const bool sdrYcbcr = SDRHDMIYcbcr(sdrFormat);
  const auto nativeGuard = NativeSDRHDMIFormatGuard(sdrFormat);
  if (sdrFormat && !nativeGuard)
  {
    auto* connector = drm ? drm->GetConnector() : nullptr;
    colorFormat = connector ?
        connector->GetPropertyEnumValue("color format", SDRHDMIColorFormatName(sdrFormat)) :
        std::nullopt;
    const bool wide = m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020;
    sdrMaxBpc = sdrDepth ? std::optional<uint64_t>{sdrDepth} :
        wide ? SDRBT2020MaxBpc() : m_cb1ConnectorState.Before("max bpc");
    if (!colorFormat || !sdrMaxBpc ||
        !m_cb1ConnectorState.Before("color format") ||
        (sdrYcbcr && !m_cb1ConnectorState.Before("Broadcast RGB")))
      return false;
  }
  else if (nativeGuard && sdrDepth && m_cb1ConnectorState.Before("max bpc"))
    sdrMaxBpc = sdrDepth;
  else if (!sdrFormat && !restore && m_sdrConversion &&
           m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 && SDRBT2020DeepColorSupported())
  {
    sdrMaxBpc = SDRBT2020MaxBpc();
    if (!sdrMaxBpc)
      return false;
    colorFormat = ConvertedSDRBT2020Yuv422();
    if (colorFormat && (!m_cb1ConnectorState.Before("color format") ||
                        !m_cb1ConnectorState.Before("Broadcast RGB")))
      return false;
  }
  const bool exact = !restore && m_hdrConversion && m_dvSelection.hdr10Reference42212;
  if (exact && (m_dvSelection.hdr10Reference44412 || m_dvSelection.hdr10Reference42212 != 8) &&
      m_cb1ConnectorState.Before("color format"))
  {
    const auto* format = m_dvSelection.hdr10Reference44412 ? "YUV 4:4:4" : "YUV 4:2:2";
    colorFormat = drm ? drm->GetConnector()->GetPropertyEnumValue("color format", format) :
                        std::nullopt;
    if (!colorFormat || !m_cb1ConnectorState.Before("color format") ||
        !m_cb1ConnectorState.Before("max bpc"))
      return false;
  }
  // RGB quantization is independent of the optional pixel format selector.
  // Leave packed transports and the SDR Auto policy with their own owners.
  const bool useRange = m_sdrConversion ? m_cb1LimitedRange.value_or(false) : m_hdrConversion;
  const bool staged = drm && m_cb1ConnectorState.Stage(*drm, restore,
      !exact && useRange ? m_cb1BroadcastRange : std::nullopt,
      colorFormat, sdrMaxBpc, sdrFormat ? SDRHDMIAMDGuard(sdrFormat) : 1, nativeGuard) &&
      (!exact || (m_cb1ConnectorState.Before("max bpc") &&
          drm->AddProperty(drm->GetConnector(), "max bpc",
              m_dvSelection.hdr10Reference44412 ? 12 : std::min(m_dvSelection.hdr10Reference42212, 12u))));
  m_convertedSDRYuv422 = staged && !sdrFormat && sdrMaxBpc && colorFormat;
  return staged;
}

bool CWinSystemGbmGLESContext::StageTransportPreferences()
{
  if (!m_cb1RestoringPreferences && m_dvState.Captured() && !m_hdrConversion)
  {
    m_convertedSDRYuv422 = false;
    return true;
  }
  if (!StageCB1ConnectorPreferences(m_cb1RestoringPreferences)) return false;
  if (m_cb1RestoringPreferences) ApplyColorspace();
  return true;
}

std::optional<uint64_t> CWinSystemGbmGLESContext::RestoredConnectorProperty(const char* name) const
{
  return m_cb1RestoringPreferences ? m_cb1ConnectorState.Before(name) : std::nullopt;
}

void CWinSystemGbmGLESContext::CompleteCB1ConnectorRestore()
{
  m_cb1ConnectorState.Restored();
  m_cb1RestoringPreferences = false;
  m_convertedSDRYuv422 = false;
  m_cb1LimitedRange.reset();
  m_cb1OrdinaryLimitedRange.reset();
  m_cb1BroadcastRange.reset();
  m_hdr10AutoColorFormat.reset();
  DeferConnectorPreferences();
}

bool CWinSystemGbmGLESContext::BeginDVBridge()
{
  if (!PollRejectedDVSurface())
  { DVBRIDGE::DiagnosticStage("output-surface-restoring"); return false; }
  if (m_dvShutdownFence && !RetireDVContext())
  { DVBRIDGE::DiagnosticStage("context-retiring"); return false; }
  const auto failure = [this](const char* stage, const char* detail = "none") {
    if (DVBRIDGE::DiagnosticsEnabled())
      DVBRIDGE::DiagnosticFailureLog(stage,
          m_dvSetupFailures.Record(DVBRIDGE::DiagnosticNowMs(), stage), LOGERROR,
          "DVBridge setup: stage={} detail={} failures={} size={}x{} depth={} renderable={}",
          stage, detail, m_dvSetupFailures.Count(), m_nWidth, m_nHeight,
          GetOutputBitDepth(), m_renderableType);
    return false;
  };
  const bool playerLed = m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed;
  const bool sdr = m_dvSelection.route == DVBRIDGE::OutputRoute::SDR;
  const bool hdr10 = m_dvSelection.route == DVBRIDGE::OutputRoute::HDR10 || sdr;
  const auto* hdr10plusDisplay = GetDisplayInfo();
  const int hdr10plusVersion = hdr10plusDisplay ? hdr10plusDisplay->HDR10PlusVersion() : -1;
  if (m_dvBridge) m_dvBridge->SetHDR10PlusVersion(hdr10plusVersion);
  if (playerLed ? !GetLldvConnectorStatus().currentTiming :
      sdr ? !SupportsSDRConversion() : !SupportsDVOutputMode())
    return failure("output-format", "unsupported-current-mode");
  const auto selected = m_DRM->GetSelectedMode();
  if (!selected || m_nWidth != selected->hdisplay || m_nHeight != selected->vdisplay)
    return failure("output-format", "drawable-size");
  const int dvDrawableDepth = playerLed ? m_dvSelection.lldvRgbScanoutBits : 8;
  const int sdrDepth = sdr ? SDRScanoutDepth(m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020) : 8;
  if (m_dvSelection.hdr10Reference42212 ?
      GetOutputBitDepth() != static_cast<int>(m_dvSelection.hdr10Reference42212) :
      sdr ? GetOutputBitDepth() < sdrDepth : hdr10 ? GetOutputBitDepth() < 10 :
      GetOutputBitDepth() != dvDrawableDepth)
    return failure("output-format", "drawable-depth");
  if (m_renderableType != EGL_OPENGL_ES3_BIT) return failure("output-format", "egl-renderable");
  if (m_dvBridge && m_dvConfiguredOutput == m_dvSelection.policy.mode &&
      (m_dvState.Captured() || m_hdrConversion))
    return (!sdr || SetGuiCompositing(AVCOL_TRC_GAMMA22)) &&
        m_guiCompositing && m_compositeShader;
  if (!CompleteDVBridgePage())
  { DVBRIDGE::DiagnosticStage("display-pending"); return false; }
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || (!drm->IsSelectedModeCommitted() &&
      m_modeHold.Holding() != CModeChangeHold::Kind::START))
    return failure("atomic-output-unavailable");
  CDVWindowRetirement::PollOnce();
  if (CDVBridgeGLES::Context::NewContextBlocked()) return failure("context-retained");
  if (!m_dvContext) m_dvContext = std::make_shared<CDVBridgeGLES::Context>();
  if (m_dvContext->GL() && m_dvContext->Poll() != DVBRIDGE_DV_IDLE)
    return failure("context-retiring");
  if (m_dvBridge && m_dvBridge->PlayerLed() != playerLed)
    m_dvBridge.reset(); // Previous renderer use was retired above.
  if (!m_dvBridge)
  {
    m_dvBridge = std::make_unique<CDVBridgeGLES>(playerLed);
    if (!m_dvBridge->Initialize(false, hdr10, m_dvContext, sdr, HDR10Framebuffer(),
                                m_dvSelection.hdr10Reference42212 == 8))
      return failure("renderer-init");
    m_dvBridge->SetHDR10PlusVersion(hdr10plusVersion);
  }
  m_GBM->GetDevice().UseDVOutputLifetime();
  const bool hadConnectorState = m_cb1ConnectorState.Captured();
  if (!CaptureCB1ConnectorPreferences())
    return failure("connector-preferences", m_cb1ConnectorState.CaptureFailure());
  if (!hdr10 && !m_dvState.Captured())
  {
    const auto* display = GetDisplayInfo();
    if (!display) return failure("drm-state-capture", "edid-unavailable");
    const auto sink = display->GetDolbyVisionCaps();
    const auto* mode = drm->GetSelectedMode();
    const double rate = mode && mode->htotal && mode->vtotal ?
        mode->clock * 1000.0 / mode->htotal / mode->vtotal : 0.0;
    if (!playerLed && !sink.supports_2160p60 &&
        mode && mode->vdisplay >= 2160 && rate > 30.01)
      return failure("output-format", "sink-dv-rate");
    if (!(playerLed ? m_dvState.CapturePlayerLed(*drm) :
          m_dvState.Capture(*drm, 0, sink.legacy_vsif)))
    {
      if (!hadConnectorState) CompleteCB1ConnectorRestore();
      return failure("drm-state-capture", m_dvState.CaptureFailure());
    }
    m_presentStall.Reset();
    if (DVBRIDGE::DiagnosticsEnabled())
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge {} state captured: hdr_static_metadata={}",
          playerLed ? "Player-Led" : "TV-Led",
          drm->GetConnector()->SupportsProperty("HDR_OUTPUT_METADATA") ? "preserved" : "not-exposed");
  }
  m_hdrConversion = hdr10;
  m_sdrConversion = sdr;
  if (sdr && m_dvPQSubtitleDraws)
  {
    m_dvPQSubtitleDraws = 0;
    CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
  }
  if (!StageCB1ConnectorPreferences(false)) return failure("connector-preferences");
  DeferConnectorPreferences();
  m_compositeShader.reset();
  const bool ready = SetGuiCompositing(sdr ? AVCOL_TRC_GAMMA22 : AVCOL_TRC_SMPTE2084);
  if (ready) m_dvConfiguredOutput = m_dvSelection.policy.mode;
  return ready;
}

bool CWinSystemGbmGLESContext::SetVideoOutput(const VideoPicture* picture)
{
  if (picture && GuiDolbyOwnsOutput() && !LeaveGuiOutputForModeset())
    return false;
#ifdef CB1_HAS_HDR10_AI
  m_hdr10HandoffPending = false;
  m_hdr10HandoffPicture.reset();
#endif
  if (picture && DVBRIDGE::DiagnosticsEnabled())
  {
    const auto binding = picture->doviSourceBinding.Valid() ? picture->doviSourceBinding : picture->doviMetadata.Binding();
    const auto preferences = DVBRIDGE::FrameOutputSettings();
    if (picture->doviSourceInfo.profile || picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
      DVBRIDGE::ObserveDiagnostic(binding.stream,binding.picture,binding.revision,
          preferences.revision,"output-admission",preferences.output != DVBRIDGE::OutputMode::Disabled,false);
  }
  if (picture && m_dvStopPending)
  {
    m_modeHold.Cancel();
    if (!StopDVBridgePlayback() || m_dvOrdinaryFrame) return false;
  }
  if (picture && ToneCurvePreviewActive() &&
      SelectedDVOutput(picture).route == DVBRIDGE::OutputRoute::Vanilla)
    return true; // A refused test image must not negotiate the source format.
  if (picture)
    m_tvLedEdidRecovery.CancelStopCheck();
  if (picture && WaitForCommittedTVLedEdid(*picture))
    return false;
  if (picture && !(SelectedDVOutput(picture).route == DVBRIDGE::OutputRoute::SDR ?
      SupportsSDRConversion() : SupportsDVOutputMode()) && DVBridgeRequested(picture))
    return true; // Configure/import first; the GUI owner must modeset before transport setup.
  if (!CompleteDVBridgePage()) return false;
  const auto preferences = DVBRIDGE::FrameOutputSettings();
  if (!RecoverDVActivation()) return false;
  ResetDVActivation(picture);
  RefreshNativeDVCapability();
  const auto capabilities = GetDVOutputCapabilities(picture);
  if (picture && ((capabilities.isDV && preferences.output != DVBRIDGE::OutputMode::Disabled &&
      (!capabilities.processingKnown || (picture->strDVELType == "FEL" && !picture->doviEnhancement))) ||
      (capabilities.isSDR && preferences.sdrSource!=DVBRIDGE::SDRSourceMode::Native && !capabilities.processingKnown)))
    return true; // Configure must reach UploadTexture before source-dependent activation.
  m_dvSelection = SelectedDVOutput(picture);
  if (picture && m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV)
    TrackTVLedEdid(TVLedEdidOwner(*picture));
  if (m_dvSelection.route == DVBRIDGE::OutputRoute::SDR &&
      m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 &&
      (m_sdrBT2020Rejected || GetSDRBT2020Support() != SDRBT2020Support::Available))
    m_dvSelection.policy.sdr.gamut = DVBRIDGE_GAMUT_BT709;
  if (!PollRejectedDVSurface()) return false;
  if (HasPendingDVOutputSurface() || m_dvOrdinaryFrame) return false;
  const bool transaction = DVBridgeRequested(picture) || m_hdrConversion || m_dvState.Captured();
  if (transaction)
  {
    // Same-format policy/frame work bypasses this actual transport transition.
    const bool playerLed = m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed;
    const bool nativeTransport = playerLed || m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV;
    const bool wasPlayerLed = m_dvBridge && m_dvBridge->PlayerLed();
    const bool active = nativeTransport ? m_dvState.Captured() && playerLed == wasPlayerLed :
        m_hdrConversion;
    m_dvActivating = DVBridgeRequested(picture) && (m_dvActivating || !active);
    if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
      drm->SetDVActivationPending(m_dvActivating);
    if (!m_dvOutputRetiring)
    {
      m_dvPriorConfiguredOutput = m_dvState.Captured() || m_hdrConversion ?
          m_dvConfiguredOutput : std::nullopt;
      m_dvPriorHDRConversion = m_hdrConversion;
      m_dvPriorSDRConversion = m_sdrConversion;
      m_dvPriorGuiCompositing = m_guiCompositing;
      m_dvPriorGuiSDRGamma = m_guiSDRGamma;
      m_dvPendingStream = picture ? (picture->doviSourceBinding.Valid() ?
          picture->doviSourceBinding.stream : picture->doviMetadata.Binding().stream) : 0;
      m_dvPendingPolicy = preferences.revision;
      m_pendingSDRBT2020OutputKey = m_sdrBT2020OutputKey;
      if (m_dvBridge)
      {
        if (!picture && m_dvState.Captured() && DVBRIDGE::BetaExtensiveDiagnosticsEnabled())
          DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=retire-output");
        m_dvBridge->Cancel();
        // Cancelled readiness cannot cross an output-format transaction.
        m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = m_dvNativeGui = false;
        m_dvOutputRetiring = true;
        if (!m_dvContext->FenceLastUse()) return false;
      }
    }
    if (m_dvContext && m_dvContext->GL() && m_dvContext->Poll() != DVBRIDGE_DV_IDLE)
      return false;
    if (!m_dvContext) m_dvContext = std::make_shared<CDVBridgeGLES::Context>();
    if (!m_dvContext->Initialize(false)) return false;
    m_dvOutputRetiring = false;
    const bool linkChange =
        nativeTransport != m_dvState.Captured() || (nativeTransport && playerLed != wasPlayerLed) ||
        ((m_dvSelection.route == DVBRIDGE::OutputRoute::HDR10 ||
          m_dvSelection.route == DVBRIDGE::OutputRoute::SDR) != m_hdrConversion) ||
        ((m_dvSelection.route == DVBRIDGE::OutputRoute::SDR) != m_sdrConversion);
    if (linkChange && m_modeAnnouncement.Pending() == CHeldModeAnnouncement::Step::NONE)
      m_modeAnnouncement.Held();
    m_GBM->GetDevice().UseDVOutputLifetime();
    m_priorPascalHDRMode = m_pascalHDRMode;
    SelectPascalHDRMode(PascalHDRMode::None);
    UseDVOutputSurfaceTransaction(true);
    const bool staged = CWinSystemGbmEGLContext::SetVideoOutput(picture);
    UseDVOutputSurfaceTransaction(false);
    if (!staged)
    {
      if (!m_dvSelection.ExpandsSDRToHDR10() &&
          RejectHDR10Reference42212(m_dvSelection.hdr10Reference42212, m_dvSelection.hdr10Reference44412))
        m_dvActivating = m_dvSuperseded = true;
      if (m_dvRecoveryPending && m_dvSelection.route == DVBRIDGE::OutputRoute::SDR &&
          RejectSDRHDMIFormat(SDRHDMIOutputFormat()))
        m_dvSuperseded = true;
      else if (m_dvRecoveryPending && m_dvSelection.route == DVBRIDGE::OutputRoute::SDR &&
          m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 && SDRBT2020DeepColorSupported())
      {
        m_sdrBT2020Rejected = true;
        m_dvSuperseded = true;
      }
      if (!HasPendingDVOutputSurface())
        SelectPascalHDRMode(m_priorPascalHDRMode);
      return false;
    }
    m_hdr10Signal.reset();
    const bool requested = DVBridgeRequested(picture);
    const bool hdr10 = m_dvSelection.route == DVBRIDGE::OutputRoute::HDR10 ||
        m_dvSelection.route == DVBRIDGE::OutputRoute::SDR;
    if (requested && m_dvSelection.hdr10Reference44412 && !PrepareReference444())
    {
      RejectHDR10Reference42212(true, true);
      RejectDVOutputSurface();
      return false;
    }
    if (requested && m_dvBridge && playerLed == wasPlayerLed &&
        !m_dvBridge->RebindOutputSurface(hdr10, m_dvSelection.route == DVBRIDGE::OutputRoute::SDR,
                                         HDR10Framebuffer(), m_dvSelection.hdr10Reference42212 == 8))
    {
      RejectDVOutputSurface();
      return false;
    }
    m_hdrConversion = false;
    m_sdrConversion = false;
    m_convertedSDRYuv422 = false;
    m_dvConfiguredOutput.reset();
    if (!requested && !PrepareOrdinaryDVOutput(picture)) return false;
    return true;
  }
  // Restore with the current surface before EGL replaces its buffers.
  if ((m_dvState.Captured() || m_hdrConversion || m_failedHDR10SetupRestore) && !EndDVBridge())
    return false;
  m_dvBridge.reset();
  const auto priorPascalMode = m_pascalHDRMode;
  SelectPascalHDRMode(PascalHDRMode::None);
  if (!CWinSystemGbmEGLContext::SetVideoOutput(picture))
  {
    SelectPascalHDRMode(priorPascalMode);
    return false;
  }
  if (priorPascalMode == PascalHDRMode::Native && m_pascalHDRMode == PascalHDRMode::None)
  {
    const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
    drm->AllowModeset();
    return drm->AddProperty(drm->GetConnector(), "DVBRIDGE_HDR10_DEEP_COLOR", 0);
  }
  return true;
}

void CWinSystemGbmGLESContext::DeferOrdinaryVideo(std::shared_ptr<const VideoPicture> picture)
{
  if (m_dvOrdinaryFrame && !m_dvStopPending)
  {
    m_deferredOrdinaryPicture = std::move(picture);
    m_deferredOrdinaryDraw = OrdinaryDraw::Deferred;
  }
}

void CWinSystemGbmGLESContext::MarkDeferredOrdinaryVideoAttempted(const VideoPicture& picture)
{
  if (m_deferredOrdinaryPicture.get() == &picture &&
      m_deferredOrdinaryDraw == OrdinaryDraw::Awaiting)
    m_deferredOrdinaryDraw = OrdinaryDraw::Attempted;
}

void CWinSystemGbmGLESContext::MarkDeferredOrdinaryVideoDrawn(const VideoPicture& picture)
{
  if (m_deferredOrdinaryPicture.get() == &picture && !m_dvStopPending)
    m_deferredOrdinaryDraw = OrdinaryDraw::Drawn;
}

bool CWinSystemGbmGLESContext::CancelDeferredOrdinaryVideo()
{
  if (!m_deferredOrdinaryPicture) return false;
  m_dvStopPending = true;
  m_deferredOrdinaryDraw = OrdinaryDraw::Deferred;
  m_videoSourceSideData.reset();
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
  return true;
}

void CWinSystemGbmGLESContext::BeginDeferredOrdinaryVideo()
{
  if (!m_deferredOrdinaryPicture) return;
  m_deferredOrdinaryDraw = OrdinaryDraw::Awaiting;
  const auto generation = m_deferredOrdinaryPicture->doviSourceInfo.informationGeneration;
  if (m_dvStopPending || (generation &&
      generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration()))
  {
    CancelDeferredOrdinaryVideo();
    // Draw a fresh ordinary GUI before the stop transaction is allowed to swap.
    PrepareOrdinaryDVOutput(nullptr);
    m_deferredOrdinaryPicture.reset();
  }
}

bool CWinSystemGbmGLESContext::PrepareRendererFrame(const VideoPicture& picture, bool& requested)
{
  // The admitted picture still owns the uncommitted ordinary drawable.
  if (m_dvOrdinaryFrame && !m_dvStopPending && m_deferredOrdinaryPicture.get() == &picture)
  {
    requested = false;
    return true;
  }
  // Keep exact buffered picture identities for immediate Quick Switch, but do
  // not run converted-output selection on every already-admitted native frame.
  if (!ToneCurvePreviewActive() && DVBRIDGE::IsSDRExpansionSource(picture) &&
      DVBRIDGE::NativeSDRPlayback(static_cast<size_t>(CB1::ToneCurves::CurveCircuit::SdrDefault)) &&
      m_dvSelection.route == DVBRIDGE::OutputRoute::Vanilla &&
      !HasPendingDVBridgeRestore() && !HasPendingDVOutputSurface() &&
      !m_dvOrdinaryFrame && !m_dvEndPending && !m_dvRecoveryPending &&
      !m_dvRejectedSurface && !m_dvRollbackFailed && !m_dvActivating &&
      !m_dvOutputRetiring && !m_dvSuperseded && !m_dvShutdownFence)
  {
    std::optional<NativeSDRAdmission> admission;
    {
      std::lock_guard lock(m_dvCapabilityMutex);
      const auto& binding = picture.doviSourceBinding;
      if (binding.Valid() && m_dvImportBinding == binding &&
          m_dvImportGeneration == m_dvCapabilities.generation)
        admission = NativeSDRAdmission{binding.stream, binding.revision,
                                        m_dvImportGeneration, m_nativeSDRCapabilityRevision,
                                        m_dvLldvStatus.connectorId, m_dvLldvStatus.edidGeneration,
                                        m_dvImportUsable};
    }
    requested = false;
    if (admission && admission == m_nativeSDRAdmission)
      return true;
    m_nativeSDRAdmission.reset();
    if (!PrepareDVOutputFrame(picture))
      return false;
    // A Quick Switch can win between the initial selector read and preparation.
    requested = m_dvSelection.route != DVBRIDGE::OutputRoute::Vanilla;
    if (!requested)
      m_nativeSDRAdmission = admission;
    return true;
  }
  m_nativeSDRAdmission.reset();
  if (!PrepareDVOutputFrame(picture))
    return false;
  requested = DVBridgeRequested(&picture);
  return true;
}

bool CWinSystemGbmGLESContext::PrepareDVOutputFrame(const VideoPicture& picture)
{
  const auto deferred = [](const char* stage) {
    DVBRIDGE::DiagnosticStage(stage);
    return false;
  };
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    const auto binding = picture.doviSourceBinding.Valid() ? picture.doviSourceBinding : picture.doviMetadata.Binding();
    const auto preferences = DVBRIDGE::FrameOutputSettings();
    if (picture.doviSourceInfo.profile || picture.hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
      DVBRIDGE::ObserveDiagnostic(binding.stream,binding.picture,binding.revision,
          preferences.revision,"output-preparation",preferences.output != DVBRIDGE::OutputMode::Disabled,false);
  }
  if (m_dvStopPending || m_dvEndPending) return deferred("output-stop-pending");
  if (WaitForCommittedTVLedEdid(picture)) return deferred("output-await-tv-led-edid");
  if (!ValidatePlayerLedSwitch(picture)) return deferred("output-lldv-switch-refused");
  if (!(SelectedDVOutput(&picture).route == DVBRIDGE::OutputRoute::SDR ?
      SupportsSDRConversion() : SupportsDVOutputMode()) && DVBridgeRequested(&picture))
    return deferred("output-mode-unavailable");
  if (m_dvRollbackFailed || !RecoverDVActivation())
  {
    if (m_dvRollbackFailed)
    {
      if (DVBRIDGE::StreamTelemetry::Read().transaction.reason != DVBRIDGE::OutputReason::RestoreFailed)
      {
        auto atomic=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
        DVBRIDGE::StreamTelemetry::NativeFailure(DVBRIDGE::OutputReason::RestoreFailed,
            0,atomic ? atomic->DVActivationFailures() : 0,false);
        DVBRIDGE::StreamTelemetry::PublishNativePending(picture.doviSourceInfo.informationGeneration);
      }
      std::lock_guard lock(m_dvCapabilityMutex);
      RecordDVPlaybackFailure(DVBRIDGE::OutputReason::RestoreFailed,0);
    }
    return deferred(m_dvRollbackFailed ? "output-restore-failed" : "output-restore-pending");
  }
  // A stopped file's GUI transaction must be presented before new video setup.
  if (m_dvOrdinaryFrame && HasPendingDVOutputSurface())
    return deferred("output-await-previous-scanout");
  ResetDVActivation(&picture);
  const auto preferences = DVBRIDGE::FrameOutputSettings(picture.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS,
      !picture.doviSourceInfo.profile && picture.hdrType == StreamHdrType::HDR_TYPE_HLG);
  const auto capabilities = GetDVOutputCapabilities(&picture, preferences);
#ifdef CB1_HAS_HDR10_AI
  if (((!capabilities.isHDR10 && !capabilities.isHLG) ||
       capabilities.hdr10AIMemoryLimited ||
       preferences.hdr10Source==DVBRIDGE::HDR10SourceMode::Native ||
       preferences.hdr10Source==DVBRIDGE::HDR10SourceMode::SDR) &&
      m_dvContext && !m_dvContext->StopHDR10AI()) return deferred("output-await-ai-retirement");
#endif
  auto selectionCapabilities = capabilities;
  auto selection = SelectedDVOutput(&picture, preferences, selectionCapabilities);
  const bool awaitingFEL = picture.strDVELType == "FEL" && !picture.doviEnhancement;
  const bool prepareDV = capabilities.isDV && preferences.output != DVBRIDGE::OutputMode::Disabled &&
      (!preferences.hdr10TransportFallback || selection.route == DVBRIDGE::OutputRoute::HDR10 ||
       selection.reason == DVBRIDGE::OutputReason::ProcessingPending ||
       (awaitingFEL && selection.reason == DVBRIDGE::OutputReason::SourceIneligible));
  if (capabilities.isSDR && preferences.sdrSource!=DVBRIDGE::SDRSourceMode::Native &&
      !capabilities.processingKnown) return deferred("output-await-sdr-import");
  if (prepareDV)
  {
    if (!capabilities.processingKnown) return deferred("output-await-source-import");
    if (awaitingFEL) return deferred("output-await-fel");
  }
  {
    const auto masterBinding=picture.doviSourceBinding.Valid() ?
        picture.doviSourceBinding : picture.doviMetadata.Binding();
    std::lock_guard lock(m_dvCapabilityMutex);
    m_masterSafety.Begin(masterBinding.stream,preferences.revision,masterBinding.revision,picture.pts,
        capabilities.isDV && preferences.output==DVBRIDGE::OutputMode::MasterReference);
  }
  if (selection.route == DVBRIDGE::OutputRoute::SDR &&
      selection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 &&
      (m_sdrBT2020Rejected || GetSDRBT2020Support() != SDRBT2020Support::Available))
    selection.policy.sdr.gamut = DVBRIDGE_GAMUT_BT709;
  const auto binding = picture.doviSourceBinding.Valid() ?
      picture.doviSourceBinding : picture.doviMetadata.Binding();
  if (HasPendingDVOutputSurface() &&
      (m_dvPendingStream != binding.stream || m_dvPendingPolicy != preferences.revision ||
       m_dvSelection.route != selection.route || m_dvSelection.policy.mode != selection.policy.mode ||
       m_dvSelection.hdr10Reference42212 != selection.hdr10Reference42212 ||
       m_dvSelection.hdr10Reference44412 != selection.hdr10Reference44412 ||
       m_dvSelection.hdr10Reference42210 != selection.hdr10Reference42210 ||
       (m_dvSelection.curve ? m_dvSelection.curve->revision : 0) !=
           (selection.curve ? selection.curve->revision : 0) ||
       m_dvSelection.lldvEdidGeneration != selection.lldvEdidGeneration ||
       m_dvSelection.lldvRgbScanoutBits != selection.lldvRgbScanoutBits ||
       (selection.route == DVBRIDGE::OutputRoute::SDR && SDRBT2020DeepColorSupported() &&
        (m_dvSelection.policy.sdr.gamut != selection.policy.sdr.gamut ||
         m_pendingSDRBT2020OutputKey != m_sdrBT2020OutputKey))))
  {
    // A pending drawable and renderer belong to their original target. Retire
    // and unwind that transaction before selecting any successor, even at the
    // same bit depth. Preserve real retirement/restoration failures.
    m_dvSuperseded = true;
    if (!RejectDVOutputSurface() || !RecoverDVActivation())
      return deferred("output-await-superseded-scanout");
  }
  if (selection.route == DVBRIDGE::OutputRoute::NativeDV)
    TrackTVLedEdid(TVLedEdidOwner(picture));
  m_dvSelection = selection;
  // Retained renderer facts belong to this render-side phase, never Configure.
  if (capabilities.sourceKnown)
  {
    auto identity = m_dvBridge ? m_dvBridge->SelectionIdentity(binding, preferences, m_dvSelection.policy.mode) :
        DVBRIDGE::SourceBinding{};
    if (!identity.Valid() && binding.Valid()) identity = {binding.stream,binding.picture,preferences.revision};
    int requested=DVBRIDGE::PolicyCode(preferences.Policy());
#ifdef CB1_HAS_HDR10_AI
    if (capabilities.isSDR) requested=DVBRIDGE::PolicyCode(preferences.SDRExpansionPolicy());
    else if (capabilities.isHDR10 || capabilities.isHLG)
      requested=DVBRIDGE::PolicyCode(preferences.HDR10Policy());
#endif
    DVBRIDGE::StreamTelemetry::NativeSelection(identity, selectionCapabilities,
        requested,DVBRIDGE::PolicyCode(m_dvSelection.policy),m_dvSelection.reason);
    if (m_dvSelection.reason!=DVBRIDGE::OutputReason::None)
      DVBRIDGE::StreamTelemetry::PublishNativePending(picture.doviSourceInfo.informationGeneration);
  }
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    m_dvAttemptFailures = drm->DVActivationFailures();
  const auto& source = picture.doviSourceInfo;
  const bool sourceSdr = picture.hdrType==StreamHdrType::HDR_TYPE_NONE;
  const int curveMode=CB1::ToneCurves::RunningCurves::Get().PreviewMode(
      !sourceSdr,CB1::ToneCurves::RunningCurves::Get().PreviewFile());
  const int playbackMode=sourceSdr ? int(preferences.sdrSource) : static_cast<int>(preferences.hdr10Source);
  const bool curveSource=AcceptsBaseToneCurve(picture, capabilities);
  const bool requestedCurve=curveSource &&
      (curveMode || playbackMode==CB1::ToneCurves::CUSTOM_SDR ||
                    playbackMode==CB1::ToneCurves::CUSTOM_HDR10);
  const bool insufficientAIMemory=m_dvSelection.reason==DVBRIDGE::OutputReason::InsufficientAIMemory;
  if (insufficientAIMemory)
    DVBRIDGE::PlaybackNotification::ReportAIMemoryFallback();
  if (requestedCurve && m_dvSelection.route == DVBRIDGE::OutputRoute::Vanilla)
  {
    if (m_dvSelection.reason!=DVBRIDGE::OutputReason::ProcessingPending &&
        FinishOutputCurveSwitch(picture.doviSourceInfo.informationGeneration, preferences.revision, false))
      return deferred("curve-output-refused");
    if ((!insufficientAIMemory && curveMode) || m_dvSelection.reason==DVBRIDGE::OutputReason::ProcessingPending)
      return deferred("curve-preview-admission");
  }
  const bool requestedCircuit=capabilities.isDV ? preferences.output!=DVBRIDGE::OutputMode::Disabled :
      (capabilities.isHDR10 || capabilities.isHLG) &&
      preferences.hdr10Source!=DVBRIDGE::HDR10SourceMode::Native;
  if (!requestedCurve && capabilities.sourceKnown && !capabilities.stereoSource && requestedCircuit &&
      picture.doviSourceInfo.profile != 20 &&
      m_dvSelection.route==DVBRIDGE::OutputRoute::Vanilla &&
      m_dvSelection.reason!=DVBRIDGE::OutputReason::None &&
      m_dvSelection.reason!=DVBRIDGE::OutputReason::ProcessingPending &&
      m_dvSelection.reason!=DVBRIDGE::OutputReason::InsufficientAIMemory &&
      (preferences.hdr10TransportFallback || !(source.el && !picture.doviEnhancement)))
  {
#ifdef CB1_HAS_HDR10_AI
    if (RejectGeneratedDVCurve(picture,preferences,"output-admission"))
      return deferred("curve-output-refused");
#endif
    std::lock_guard lock(m_dvCapabilityMutex);
    RecordDVPlaybackFailure(m_dvSelection.reason,preferences.revision);
    return false;
  }
  if (!PollRejectedDVSurface()) return deferred("output-await-rejected-scanout");
  // A format match cannot carry a fixed target across original source streams.
  if (m_dvSelection.route == DVBRIDGE::OutputRoute::HDR10 && m_hdrConversion &&
      m_hdr10Session && m_hdr10SessionStream != ((capabilities.isSDR || m_dvSelection.curve) ?
          picture.doviSourceBinding.stream : picture.doviMetadata.Binding().stream))
    return ConfigureHDR10Conversion(picture);
  if (m_dvSelection.reason == DVBRIDGE::OutputReason::TVProfileRequired)
  {
    DVBRIDGE::DiagnosticStage("output-tv-profile-required");
    if ((m_dvProfileLoggedRevision != preferences.revision || m_dvProfileLoggedStream != binding.stream) &&
        DVBRIDGE::DiagnosticLog(LOGWARNING,
            "DVBridge profile incomplete: peak={} panel={} gamut={} requirement=peak_and_gamut_required",
            preferences.peak,preferences.panel,preferences.gamut))
    {
      m_dvProfileLoggedRevision = preferences.revision;
      m_dvProfileLoggedStream = binding.stream;
    }
  }
  const bool matchedPlayerLedDepth = m_dvSelection.route != DVBRIDGE::OutputRoute::PlayerLed ||
      GetOutputBitDepth() == static_cast<int>(m_dvSelection.lldvRgbScanoutBits);
  const bool matchedSDRDepth = m_dvSelection.route != DVBRIDGE::OutputRoute::SDR ||
      !SDRBT2020DeepColorSupported() ||
      GetOutputBitDepth() == SDRScanoutDepth(m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020);
  const bool matchedHDR10Depth = m_dvSelection.route != DVBRIDGE::OutputRoute::HDR10 ||
      (m_dvSelection.hdr10Reference42212 ?
          GetOutputBitDepth() == static_cast<int>(m_dvSelection.hdr10Reference42212) && !HasFloatOutput() :
          GetOutputBitDepth() >= 10);
  if (m_dvConfiguredOutput == m_dvSelection.policy.mode && !m_dvOutputRetiring && matchedPlayerLedDepth && matchedSDRDepth && matchedHDR10Depth &&
      (m_dvSelection.route == DVBRIDGE::OutputRoute::Vanilla || m_dvState.Captured() || m_hdrConversion))
    return m_dvSelection.route != DVBRIDGE::OutputRoute::SDR ||
        SetGuiCompositing(AVCOL_TRC_GAMMA22);
  const bool requested = DVBridgeRequested(&picture);
  if (requested && m_dvBridge && !HasPendingDVOutputSurface() && matchedPlayerLedDepth && matchedSDRDepth && matchedHDR10Depth &&
      (m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed) == m_dvBridge->PlayerLed() &&
      (m_dvState.Captured() || m_hdrConversion) &&
      (m_dvSelection.route == DVBRIDGE::OutputRoute::SDR) == m_sdrConversion &&
      (m_dvSelection.route == DVBRIDGE::OutputRoute::HDR10 ||
       m_dvSelection.route == DVBRIDGE::OutputRoute::SDR) == m_hdrConversion)
  {
    // Same-format policies keep the renderer and its committed history intact.
    if (m_sdrConversion && !SetGuiCompositing(AVCOL_TRC_GAMMA22)) return false;
    if (!CompleteDVBridgePage()) return false;
    m_dvConfiguredOutput = m_dvSelection.policy.mode;
    return true;
  }
  if (!HasPendingDVOutputSurface() && !SetVideoOutput(&picture)) return false;
  m_dvSelection = selection;
  if (requested)
  {
    if (CDVBridgeGLES::Context::NewContextBlocked() ||
        (m_dvContext && m_dvContext->GL() && m_dvContext->Poll() != DVBRIDGE_DV_IDLE))
      return false;
    const bool ready = m_dvSelection.route == DVBRIDGE::OutputRoute::SDR ?
        ConfigureSDRConversion(picture) : m_dvSelection.route == DVBRIDGE::OutputRoute::HDR10 ?
        ConfigureHDR10Conversion(picture) : BeginDVBridge();
    if (!ready)
    {
      if (!m_dvSelection.ExpandsSDRToHDR10() &&
          RejectHDR10Reference42212(m_dvSelection.hdr10Reference42212, m_dvSelection.hdr10Reference44412))
        m_dvActivating = m_dvSuperseded = true;
      if (m_dvSelection.route == DVBRIDGE::OutputRoute::SDR &&
          RejectSDRHDMIFormat(SDRHDMIOutputFormat()))
        m_dvSuperseded = true;
      else if (m_dvSelection.route == DVBRIDGE::OutputRoute::SDR &&
          m_dvSelection.policy.sdr.gamut == DVBRIDGE_GAMUT_BT2020 && SDRBT2020DeepColorSupported())
      {
        m_sdrBT2020Rejected = true;
        m_dvSuperseded = true;
      }
      RejectDVOutputSurface();
      return false;
    }
  }
  else if ((HasPendingDVOutputSurface() || m_dvOrdinaryFrame) &&
           !PrepareOrdinaryDVOutput(&picture)) return false;
  m_dvConfiguredOutput = m_dvSelection.policy.mode;
  return true;
}

bool CWinSystemGbmGLESContext::PrepareOrdinaryDVOutput(const VideoPicture* picture)
{
  // Keep the current native metadata blob alive until its commit is accepted.
  if (m_dvOrdinaryFrame && !m_dvStopPending) return true;
  m_cb1RestoringPreferences = true;
  if (m_dvStopPending)
  {
    SetGuiCompositing(0);
    CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
  }
  SetColorimetry(picture, picture != nullptr);
  m_dvOrdinaryHDR = SetHDR(picture);
  SetGuiCompositing(m_dvOrdinaryHDR && picture ? picture->color_transfer : 0);
  m_dvOrdinaryFrame = true;
  return true;
}

bool CWinSystemGbmGLESContext::RejectDVOutputSurface()
{
  m_convertedSDRYuv422 = false;
  m_hdr10Signal.reset();
  // Ordinary commit rejection stays retryable through its pending frame owner.
  if (m_dvOrdinaryFrame) return false;
  if (!m_dvActivating && !HasPendingDVOutputSurface()) return true;
  if (!m_dvStopPending && !m_dvRecoveryPending)
  {
    m_dvRecoveryPending = true;
    if (!m_dvSuperseded)
    {
      m_dvRejectedRoute = m_dvSelection.route;
      if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
          drm && drm->DVActivationFailures() == m_dvAttemptFailures)
        drm->FailDVActivation(EINVAL);
    }
  }
  if (!HasPendingDVOutputSurface())
  {
    if (m_dvBridge) m_dvBridge->Cancel();
    if (!m_dvContext || !m_dvContext->FenceLastUse()) m_dvRollbackFailed = true;
    return !m_dvRollbackFailed;
  }
  if (!m_dvRejectedSurface)
  {
    m_dvRejectedSurface = true;
    m_dvConfiguredOutput.reset();
    if (m_dvBridge) m_dvBridge->Cancel();
    // The tail covers imports, resolve and the candidate's native swap commands.
    if (!m_dvContext || !m_dvContext->FenceLastUse()) m_dvRollbackFailed = true;
    if (!m_eglContext.BindPriorOutputSurface()) m_dvRollbackFailed = true;
  }
  return PollRejectedDVSurface();
}

bool CWinSystemGbmGLESContext::PollRejectedDVSurface()
{
  if (!m_dvRejectedSurface) return true;
  if (m_dvRollbackFailed || !m_dvContext) return false;
  const auto retired = m_dvContext->Poll();
  if (retired != DVBRIDGE_DV_IDLE)
  {
    if (retired == DVBRIDGE_DV_FAILED) m_dvRollbackFailed = true;
    return false;
  }
  if (!CompleteDVOutputSurface(false))
  {
    m_dvRollbackFailed = true;
    return false;
  }
  // Ordinary restoration may retain a 10-bit drawable without CB1 processing.
  SelectPascalHDRMode(m_priorPascalHDRMode);
  const bool discardedRenderer = m_dvBridge && m_dvPriorConfiguredOutput &&
      m_dvBridge->PlayerLed() != (*m_dvPriorConfiguredOutput == DVBRIDGE_MODE_PLAYER_LED);
  if (discardedRenderer)
    m_dvBridge.reset(); // The rejected renderer is retired and cannot own the restored surface.
  if (m_dvBridge && m_dvPriorConfiguredOutput &&
      !m_dvBridge->RebindOutputSurface(m_dvPriorHDRConversion, m_dvPriorSDRConversion,
                                       HDR10Framebuffer(), GetOutputBitDepth() == 8))
  {
    m_dvRollbackFailed = true;
    return false;
  }
  m_hdrConversion = m_dvPriorHDRConversion;
  m_sdrConversion = m_dvPriorSDRConversion;
  m_hdr10Signal.reset();
  m_dvConfiguredOutput = discardedRenderer ? std::nullopt : m_dvPriorConfiguredOutput;
  const bool guiReady = ConfigureGuiCompositing(m_dvPriorGuiCompositing ?
      (m_dvPriorSDRConversion ? AVCOL_TRC_GAMMA22 : AVCOL_TRC_SMPTE2084) : 0,
      m_dvPriorGuiSDRGamma);
  if (m_dvPriorGuiCompositing && !guiReady)
  {
    m_dvRollbackFailed = true;
    return false;
  }
  m_dvRejectedSurface = false;
  return true;
}

bool KODI::WINDOWING::GBM::HasDVBridgeScreenshot(CWinSystemBase& window)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm && gbm->HasDVBridgeScreenshot();
}

bool KODI::WINDOWING::GBM::UsesPresentedScreenshot(CWinSystemBase& window)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm && gbm->UsesPresentedScreenshot();
}

bool KODI::WINDOWING::GBM::IsDVBridgeScreenshotSDR(CWinSystemBase& window)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm && gbm->IsDVBridgeScreenshotSDR();
}

bool CWinSystemGbmGLESContext::ReadDVBridgeScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out, bool videoOnly,
    KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred)
{
  if (!m_dvFrame || !m_dvBridge)
  {
    const char* stage = !m_dvBridge ? "renderer-unavailable" : "video-frame-unprepared";
    if (DVBRIDGE::DiagnosticsEnabled() &&
        m_dvScreenshotFailures.Record(DVBRIDGE::DiagnosticNowMs(), stage))
      DVBRIDGE::DiagnosticLog(LOGWARNING,
          "DVBridge screenshot: stage={} frame={} bridge={} sdr={} hdr_conversion={} gui={} gui_render={} size={}x{}",
          stage, m_dvFrame, m_dvBridge != nullptr, m_sdrConversion, m_hdrConversion,
          m_guiCompositing, m_guiWillRender, m_nWidth, m_nHeight);
    return false;
  }
  // The other DV outputs have a packed carrier or display-linear RGB. Neither is BT.2020 PQ.
  if (videoOnly && !m_hdrConversion && !m_dvBridge->UsesMasterSourceCarrier())
    return false;
  if (!m_dvBridge->ReadScreenshot(out, videoOnly, 0, 0, deferred))
    return false;
  out.screenshotPeakNits = m_dvBridge->ScreenshotPeakNits();
  return true;
}

bool KODI::WINDOWING::GBM::ReadDVBridgeScreenshot(CWinSystemBase& window, KODI::RENDERING::CAPTURE::ReadbackBuffer& out, bool videoOnly,
    KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm && gbm->ReadDVBridgeScreenshot(out, videoOnly, deferred);
}

bool CWinSystemGbmGLESContext::ReadScaledDVBridgeScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out,
                                             unsigned int width, unsigned int height)
{
  return m_dvFrame && m_dvBridge && m_dvBridge->ReadScaledScreenshot(out, width, height);
}

bool KODI::WINDOWING::GBM::ReadScaledDVBridgeScreenshot(CWinSystemBase& window,
    KODI::RENDERING::CAPTURE::ReadbackBuffer& out, unsigned int width, unsigned int height)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm && gbm->ReadScaledDVBridgeScreenshot(out, width, height);
}

KODI::RENDERING::CAPTURE::StudioFrameIdentity CWinSystemGbmGLESContext::StudioScreenshotIdentity()
{
  if (HasDVBridgeScreenshot() && m_dvFrame && m_dvBridge)
  {
    const auto identity = m_dvBridge->StudioScreenshotIdentity();
    m_studioCapturePending = identity.Valid();
    m_studioCaptureAccepted = false;
    return identity;
  }
  if (m_nativeCurveDraw && NativeCurveFrameCurrent() && !m_nativeCurveFrameAbandoned)
  {
    const auto& draw = *m_nativeCurveDraw;
    m_studioCapturePending = true;
    m_studioCaptureAccepted = false;
    return {draw.generation, draw.generation, draw.serial, draw.selectionRevision,
            draw.curveId, draw.profileRevision};
  }
  return {};
}

KODI::RENDERING::CAPTURE::StudioFrameIdentity KODI::WINDOWING::GBM::StudioScreenshotIdentity(CWinSystemBase& window)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm ? gbm->StudioScreenshotIdentity() : KODI::RENDERING::CAPTURE::StudioFrameIdentity{};
}

void CWinSystemGbmGLESContext::StageNativeAnalyzer(const KODI::RENDERING::CAPTURE::AnalyzerKey& key,
    KODI::RENDERING::CAPTURE::AnalyzerPoint point, const int (&region)[4],
    const CB1::ToneCurves::NativePeakSignal& signal, bool passthrough)
{
  m_nativeAnalyzer.Queue(key, point, region, signal, passthrough);
}

void CWinSystemGbmGLESContext::StageNativeStudioPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id,
    float inputNits, float outputNits, std::array<float, 3> dynamic)
{
  m_nativeStudioPeak.reset();
  if (!m_nativeCurveDraw || !id.Valid())
    return;
  const auto& draw=*m_nativeCurveDraw;
  const KODI::RENDERING::CAPTURE::StudioFrameIdentity actual{draw.generation,draw.generation,
      draw.serial,draw.selectionRevision,draw.curveId,draw.profileRevision};
  if (id==actual)
    m_nativeStudioPeak = NativeStudioPeaks{id,inputNits,outputNits,dynamic};
}

float CWinSystemGbmGLESContext::StudioInputPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const
{
  if (!id.Valid())
    return -1.0f;
  if (HasDVBridgeScreenshot() && m_dvFrame && m_dvBridge && m_dvBridge->StudioScreenshotIdentity() == id)
    return m_dvBridge->StudioInputPeak();
  if (m_nativeStudioPeak && m_nativeStudioPeak->identity == id)
    return m_nativeStudioPeak->input;
  return -1.0f;
}

float CWinSystemGbmGLESContext::StudioSourcePeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const
{
  if (!id.Valid())
    return -1.0f;
  if (HasDVBridgeScreenshot() && m_dvFrame && m_dvBridge && m_dvBridge->StudioScreenshotIdentity() == id)
    return m_dvBridge->StudioSourcePeak();
  if (m_nativeStudioPeak && m_nativeStudioPeak->identity == id)
    return m_nativeStudioPeak->input;
  return -1.0f;
}

std::array<float, 3> CWinSystemGbmGLESContext::StudioDynamicPeak(
    const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const
{
  if (!id.Valid())
    return {};
  if (HasDVBridgeScreenshot() && m_dvFrame && m_dvBridge && m_dvBridge->StudioScreenshotIdentity() == id)
    return m_dvBridge->StudioDynamicPeak();
  return m_nativeStudioPeak && m_nativeStudioPeak->identity == id ?
      m_nativeStudioPeak->dynamic : std::array<float, 3>{};
}

float CWinSystemGbmGLESContext::StudioOutputPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const
{
  if (!id.Valid())
    return -1.0f;
  if (HasDVBridgeScreenshot() && m_dvFrame && m_dvBridge && m_dvBridge->StudioScreenshotIdentity() == id)
    return m_dvBridge->StudioOutputPeak();
  if (m_nativeStudioPeak && m_nativeStudioPeak->identity == id)
    return m_nativeStudioPeak->output;
  return -1.0f;
}

float KODI::WINDOWING::GBM::StudioInputPeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm ? gbm->StudioInputPeak(id) : -1.0f;
}

float KODI::WINDOWING::GBM::StudioSourcePeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm ? gbm->StudioSourcePeak(id) : -1.0f;
}
std::array<float, 3> KODI::WINDOWING::GBM::StudioDynamicPeak(CWinSystemBase& window,
    const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm ? gbm->StudioDynamicPeak(id) : std::array<float, 3>{};
}

float KODI::WINDOWING::GBM::StudioOutputPeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm ? gbm->StudioOutputPeak(id) : -1.0f;
}

bool KODI::WINDOWING::GBM::StudioScreenshotConfirmed(CWinSystemBase& window)
{
  auto* gbm = dynamic_cast<CWinSystemGbmGLESContext*>(&window);
  return gbm && gbm->StudioScreenshotConfirmed();
}

bool CWinSystemGbmGLESContext::CB1AsyncAvailable() const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  return m_eglFence && drm && drm->CanAsyncDVBridge() && m_dvBridge &&
      !m_dvBridge->Fallback() && !m_dvFallbackActive && !m_dvActivating &&
      !m_dvRecoveryPending && !m_dvRejectedSurface && !m_dvRollbackFailed &&
      !m_dvOutputRetiring && !m_dvShutdownFence && !m_dvStopPending && !HasPendingDVOutputSurface() &&
      m_dvSelection.route != DVBRIDGE::OutputRoute::Vanilla &&
      (m_hdrConversion || m_dvState.Captured());
}

int CWinSystemGbmGLESContext::ExportCB1GPUFence()
{
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  if (m_eglFence)
  {
    m_eglFence->CreateGPUFence();
    glFlush();
    return m_eglFence->FlushFence();
  }
#endif
  return -1;
}

bool CWinSystemGbmGLESContext::CreateCB1GPUFence(const CDVBridgeGLES::Submission& submission)
{
  // The composite readback is tied to the synchronously accepted page.
  if (m_studioCapturePending)
    return false;
#if defined(EGL_ANDROID_native_fence_sync) && defined(EGL_KHR_fence_sync)
  const auto current = m_dvBridge ? m_dvBridge->CaptureSubmission() : CDVBridgeGLES::Submission{};
  if (submission.asyncEligible && current.asyncEligible && submission.sequence &&
      submission.sequence == current.sequence && submission.target == current.target &&
      submission.resolveSerial == current.resolveSerial &&
      submission.identity.stream == current.identity.stream &&
      submission.identity.picture == current.identity.picture &&
      submission.identity.revision == current.identity.revision && CB1AsyncAvailable())
  {
    // The exported fence covers packing as well as source reconstruction.
    const int fd = ExportCB1GPUFence();
    if (fd >= 0)
    {
      const int prior = m_DRM->TakeOutFenceFd();
      if (prior >= 0) close(prior);
      m_DRM->SetInFenceFd(fd);
      return true;
    }
    glFinish();
  }
#endif
  return false;
}

bool CWinSystemGbmGLESContext::RenderDVBridge(const CDVBridgeGLES::Layer& layer,
                                            std::shared_ptr<AVFrame> enhancement,
                                            DVBRIDGE::SourceBinding enhancementBinding,
                                            const CDVMetadataBuffer& metadata,
                                            dvbridge_geometry geometry,
                                            const CDVBridgeGLES::FELSuccessor* successor)
{
  // A delayed KMS handoff must not replace the one prepared next picture.
  if (m_cb1FramePending && m_dvFrame) return true;
  m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = false;
  if (!BeginDVBridge() || (m_sdrConversion && !m_dvBridge->SetSDROutputRange(UseLimitedColor())))
    return false;
  if (m_dvBridge->PlayerLedCpuPending() && CB1AsyncAvailable())
  {
    // Retire a confirmed scanout before the next producer checks carrier availability.
    CompleteDVBridgePage(0);
    if (!CB1AsyncAvailable()) return false;
  }
  const auto capture = CServiceBroker::GetCaptureService();
  const auto preferences = DVBRIDGE::FrameOutputSettings(
      !layer.sourceInfo.profile && layer.hdr10PlusSource,
      !layer.sourceInfo.profile && layer.hlg);
  const auto compositeRequests = capture ? capture->TakeActive(
      KODI::RENDERING::CAPTURE::CaptureContent::COMPOSITE) :
      std::vector<std::shared_ptr<KODI::RENDERING::CAPTURE::CaptureRequest>>{};
  const auto capturePlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  // A GUI redraw can arrive while this exact picture still owns the
  // pending KMS page. Let the next video picture carry the new overlay.
  if (m_cb1PageSource.Valid() && layer.binding == m_cb1PageSource && m_dvState.Captured() &&
      CB1AsyncPlayback() && capturePlayer && capturePlayer->GetPlaySpeed() == 1 &&
      !capturePlayer->IsPausedPlayback() && compositeRequests.empty() &&
      (!capture || capture->TakeActive(KODI::RENDERING::CAPTURE::CaptureContent::VIDEO).empty()))
    return true;

  const bool studioCapture = !compositeRequests.empty() && compositeRequests.front()->spec.studio;
  const bool presentedCapture = studioCapture || (!compositeRequests.empty() &&
      compositeRequests.front()->spec.IsCompositeScreenshot() && UsesPresentedScreenshot());
  bool capturing = !compositeRequests.empty() &&
      (!presentedCapture || (capturePlayer && capturePlayer->IsPausedPlayback()));
  const bool masterCapture=capturing && dvbridge_mode_native_reference(m_dvSelection.policy.mode);
  if (masterCapture || (presentedCapture && capturing))
    m_dvBridge->InvalidateScreenshot();
  else if (capture && (m_hdrConversion || dvbridge_mode_native_reference(m_dvSelection.policy.mode)))
  {
    // A paused frame may already have been consumed by scanout.
    using namespace KODI::RENDERING::CAPTURE;
    const auto requests = capture->TakeActive(CaptureContent::VIDEO);
    if (!requests.empty())
    {
      const auto& spec = requests.front()->spec;
      if (spec.cadence == CaptureCadence::ONESHOT && spec.format == CaptureFormat::NATIVE &&
          !spec.width && !spec.height && (m_hdrConversion || CDVBridgeGLES::UsesMasterSourceCarrier(
              m_dvSelection.policy.mode, preferences.masterIPT, metadata)))
      {
        m_dvBridge->InvalidateScreenshot();
        // Direct HDR10 writes scanout only. Prepare its PQ RGB target for the video tap.
        if (m_hdrConversion && !m_sdrConversion)
          capturing = true;
      }
    }
  }
#ifdef CB1_HAS_HDR10_AI
  if (m_dvContext && m_dvContext->GeneratedAdmission().cadence)
    m_dvContext->GeneratedAdmission().Drawing(layer.binding.picture,GeneratedNow());
#endif
  const bool guiAvailable = m_guiWillRender || CanReuseGuiComposite();
  const bool overlayFree = (!capturing || masterCapture) &&
      (!guiAvailable || GetGUIElementCount() == 0) && !m_dvOverlays;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  m_continuousFrameEligible = !capturing && overlayFree && player && player->GetPlaySpeed() == 1 &&
      m_previousSourceStream == layer.binding.stream &&
      DVBRIDGE::ContinuousPresentationPicture(layer.pts, m_previousSourcePts) &&
      m_dvSelection.reason == DVBRIDGE::OutputReason::None;
  m_masterFramePeriodNs=m_continuousFrameEligible &&
      dvbridge_mode_native_reference(m_dvSelection.policy.mode) ?
      DVBRIDGE::MasterFramePeriodNs(CServiceBroker::GetDataCacheCore().GetVideoFps()) : 0;
  if(auto drm=std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    const auto margin=drm->TakeCB1Headroom();
    bool switched=false;
    {
      std::lock_guard lock(m_dvCapabilityMutex);
      switched=m_masterSafety.Observe(margin,m_continuousFrameEligible &&
          dvbridge_mode_native_reference(m_dvSelection.policy.mode));
    }
    if(switched)
    {
      CLog::Log(LOGWARNING,
          "CB1 Master safety: sustained headroom below 2.5ms; requested Master circuit retained");
    }
    drm->SetCB1TimingPeriod(m_masterFramePeriodNs);
  }
#ifdef CB1_HAS_HDR10_AI
  m_pilotSource.reset();
  if (layer.hdr10PlusSource && !layer.hlg && !layer.sourceInfo.profile && !capturing &&
      DVBRIDGE::GetDeferredGuidedCurve() && m_dvContext && m_dvContext->HDR10AI().MetadataOnly() &&
      dvbridge_reference_curve_geometry_supported(DVBRIDGE_MODE_STANDARD,geometry))
    m_pilotSource=layer;
#endif
  m_preparedSource = layer.binding;
  m_preparedCapture = {layer.sourceSideData, layer.testImage.lock()};
  m_preparedSourcePts = layer.pts;
  if (m_dvSelection.policy.mode == DVBRIDGE_MODE_HDR10PLUS && HDR10PlusCurveLab())
  {
    m_plusUIReason=HDR10PlusCurveReason(0);
    auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
    const uint32_t port = connector ? connector->GetId() : 0;
    const uint64_t edid = connector ? connector->VideoEpoch() : 0;
    if (m_hdr10plusCurveBinding != layer.binding)
    {
      m_hdr10plusCurveBinding = layer.binding;
      m_hdr10plusCurvePort = port;
      m_hdr10plusCurveEdid = edid;
    }
  }
  m_preparedRenderPts = m_cb1RenderPts;
  const bool mergedPQGUI = ComposeDVPQGUI();
  const bool subtitlesOnly = !capturing && guiAvailable && m_guiFbo.IsValid() &&
      m_guiFboWidth == m_nWidth && m_guiFboHeight == m_nHeight && m_compositeShader &&
      m_dvSubtitleDraws && m_dvSubtitleDraws == GetGUIElementCount() &&
      (!m_dvPQSubtitleDraws || m_dvPQSubtitleDraws == m_dvSubtitleDraws);
  const bool pqSubtitles = (subtitlesOnly || mergedPQGUI) && m_dvPQSubtitleDraws;
  const bool enhancedSubtitles = subtitlesOnly && metadata.Data() &&
      m_dvSelection.policy.mode == DVBRIDGE_MODE_ENHANCED_DV;
  const bool fullGUI = guiAvailable && GetGUIElementCount() &&
      (mergedPQGUI || CDVBridgeGLES::CanComposeSDRGUI(preferences.optimizedDV ||
          dvbridge_mode_native_reference(m_dvSelection.policy.mode),m_hdrConversion,capturing && !masterCapture,
          m_guiFboWidth,m_guiFboHeight,m_dvPQSubtitleDraws));
  const bool overlayVisible = (guiAvailable && GetGUIElementCount()) || m_dvOverlays;
  // Keep the TV's active area stable across subtitle cues, including authored bars.
  const auto outputMode = m_dvSelection.policy.mode;
  const bool tvLed = dvbridge_mode_native_reference(outputMode) ||
      outputMode == DVBRIDGE_MODE_STANDARD || outputMode == DVBRIDGE_MODE_ENHANCED_DV;
  // Kodi controls span the display. Count subtitle draws separately so a
  // dialogue line alone cannot change the active area sent to the TV.
  const bool screenOverlay = (guiAvailable && GetGUIElementCount() > m_dvSubtitleDraws) ||
      (m_dvOverlays && m_dvOverlayRequiresFullRaster);
  const bool requiresFullRaster = tvLed && (screenOverlay || preferences.l5Policy == 2 ||
      (preferences.l5Policy == 1 && player && player->CanDrawSubtitles()));
  m_dvBridge->SetOverlayVisibility(overlayVisible, requiresFullRaster);
  // A subtitle-only draw can stay in the packed carrier across cue changes.
  const bool playerLedSubtitles = m_dvBridge->PlayerLed() && enhancement && subtitlesOnly &&
      !m_dvOverlayRequiresFullRaster;
  // Prime the subtitle shader once; empty frames retain the lean native shader.
  // Captures and PQ subtitles still use the separate composition pass.
  const bool playerLedGui = m_dvBridge->PlayerLed() && !capturing &&
      (playerLedSubtitles || (fullGUI && !m_dvOverlays && !m_dvPQSubtitleDraws)) &&
      GetOutputBitDepth() == 8 &&
      GetGfxContext().GetStereoMode() == RenderStereoMode::OFF &&
      (!capture || capture->TakeActive(KODI::RENDERING::CAPTURE::CaptureContent::VIDEO).empty());
  const bool nativeOverlay = !m_hdrConversion &&
      (m_dvBridge->PlayerLed() ? playerLedGui :
       (fullGUI || subtitlesOnly || (overlayFree && !m_dvBridge->NativeOverlayPrimed()))) &&
      m_guiFbo.IsValid() && m_guiFboWidth == m_nWidth && m_guiFboHeight == m_nHeight && m_compositeShader;
  const bool nativeSubtitles = m_dvBridge->SetNativeOverlay(
      nativeOverlay ? (pqSubtitles ? m_dvPQSubtitleFbo.Texture() : m_guiFbo.Texture()) : 0,
      nativeOverlay ? m_compositeShader->GetDegammaTexture() : 0,
      nativeOverlay ? m_compositeShader->GetTransferTexture() : 0,
      fullGUI && !enhancedSubtitles && !playerLedSubtitles ? CRect(0,0,m_nWidth,m_nHeight) : m_dvSubtitleBounds,
      fullGUI && !enhancedSubtitles && !playerLedSubtitles ? m_dvGUIContentGeneration : m_dvSubtitleContent,
      pqSubtitles, true);
  if (std::getenv("CB1_PRESENTATION_AUDIT"))
  {
    static unsigned prior = ~0u;
    const unsigned route = (overlayFree ? 1 : 0) | (nativeSubtitles ? 2 : 0) |
        (pqSubtitles ? 4 : 0) | (requiresFullRaster ? 8 : 0) | (GetGUIElementCount() << 4) | (m_dvSubtitleDraws << 16);
    if (route != prior)
    {
      prior = route;
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 subtitle route: gui={} subtitle_draws={} pq_draws={} gui_render={} free={} native={} full_raster={} bounds={},{},{},{}",
          GetGUIElementCount(), m_dvSubtitleDraws, m_dvPQSubtitleDraws, m_guiWillRender, overlayFree, nativeSubtitles, requiresFullRaster,
          m_dvSubtitleBounds.x1, m_dvSubtitleBounds.y1, m_dvSubtitleBounds.x2, m_dvSubtitleBounds.y2);
    }
  }
  m_dvNativeGui = false;
  auto policy = m_dvSelection.policy;
  const bool authoredDV = layer.sourceInfo.profile && metadata.Data();
  std::optional<CB1::Processing::Config> authoredCurve;
  std::string authoredCurveName;
  using CB1::ToneCurves::CurveSource;
  using CB1::ToneCurves::PlaybackCurve;
  using CB1::ToneCurves::CurveCircuit;
  constexpr auto referenceCurve = *PlaybackCurve(CurveSource::Dv, 0);
  constexpr auto masterCurve = *PlaybackCurve(CurveSource::Dv, 4);
  constexpr auto basicCurve = *PlaybackCurve(CurveSource::Dv, 1, 0);
  constexpr auto calibratedCurve = *PlaybackCurve(CurveSource::Dv, 1, 1);
  const auto lldvCurve = authoredDV ? CurveCircuit::DvToLldv :
      layer.sdrInput ? CurveCircuit::SdrToLldv : layer.hlg ? CurveCircuit::HlgToLldv :
      layer.hdr10PlusSource ? CurveCircuit::Hdr10PlusToLldv : CurveCircuit::Hdr10ToLldv;
  const bool playerLedCurveRequested = m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed &&
      policy.mode == DVBRIDGE_MODE_PLAYER_LED && (authoredDV || !layer.sourceInfo.profile) &&
      policy.lldv_edid_version && policy.lldv_edid_generation &&
      policy.lldv_edid_generation == m_dvSelection.lldvEdidGeneration &&
      HasCurveChoice(lldvCurve, preferences);
  auto sdrCircuit = CB1::ToneCurves::SourceSdrCurve(authoredDV, layer.sourceInfo.profile != 0,
                                                  layer.hlg, layer.hdr10PlusSource);
  const bool plainHdrPreset = !sdrCircuit && !layer.sdrInput && !layer.sourceInfo.profile &&
                              m_sdrConversion && !m_dvSelection.curve;
  if (plainHdrPreset)
    sdrCircuit = CurveCircuit::Hdr10ToSdr;
  const bool basicCurveRequested = authoredDV && m_hdrConversion && !m_sdrConversion &&
      policy.mode == DVBRIDGE_MODE_HDR10_BASIC && m_hdr10Session &&
      m_hdr10SessionStream == layer.binding.stream &&
      CB1::ToneCurves::HasCurveChoice(basicCurve, preferences);
  const bool nativeCurveRequested = authoredDV && m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV &&
      ((policy.mode == DVBRIDGE_MODE_REFERENCE_COMPACT && CB1::ToneCurves::HasCurveChoice(referenceCurve, preferences)) ||
       (policy.mode == DVBRIDGE_MODE_MASTER_REFERENCE && CB1::ToneCurves::HasCurveChoice(masterCurve, preferences)));
  if ((authoredDV || (sdrCircuit && m_sdrConversion) || playerLedCurveRequested) &&
      (m_toneCurveGPU.load() || basicCurveRequested || nativeCurveRequested))
  {
    using namespace CB1::ToneCurves;
    std::optional<CurveCircuit> circuit;
    CB1::Processing::Config config{};
    config.source_hdr = true;
    if (m_sdrConversion && policy.mode == DVBRIDGE_MODE_SDR && sdrCircuit &&
        HasCurveChoice(*sdrCircuit, preferences))
    {
      double peak, gamma, black;
      if (dvbridge_sdr_target(&policy.sdr, &peak, &gamma, &black))
      {
        circuit = sdrCircuit;
        config.target_nits = static_cast<float>(peak);
        config.sdr_gamma = static_cast<float>(gamma);
        config.black_nits = static_cast<float>(black);
        config.gamut = policy.sdr.gamut;
      }
    }
    else if (authoredDV && policy.mode==DVBRIDGE_MODE_HDR10PLUS && HDR10PlusCurveLab() &&
             HasCurveChoice(CurveCircuit::DvToHdr10Plus,preferences))
    {
      const auto generation=layer.sourceInfo.informationGeneration;
      const int reason=HDR10PlusCurveReason(0);
      if (reason) BlockHDR10PlusCurve(generation,preferences.revision,reason);
      if (!reason && !HDR10PlusCurveBlocked(generation,preferences.revision))
      {
        circuit=CurveCircuit::DvToHdr10Plus;
        config.output_hdr10=true;
        config.target_nits=10000;
        config.gamut=DVBRIDGE_GAMUT_BT2020;
      }
    }
    else if (nativeCurveRequested)
    {
      circuit = policy.mode == DVBRIDGE_MODE_MASTER_REFERENCE ? masterCurve : referenceCurve;
      config.output_hdr10 = true;
      config.target_nits = 10000;
      config.gamut = DVBRIDGE_GAMUT_BT2020;
    }
    else if (authoredDV && m_hdrConversion && !m_sdrConversion)
    {
      config.output_hdr10 = true;
      if (basicCurveRequested)
      {
        circuit = basicCurve;
        config.target_nits = m_hdr10Session->target.hdr.max_luma;
        config.black_nits = m_hdr10Session->target.hdr.min_luma;
        config.gamut = DVBRIDGE_GAMUT_BT2020;
      }
      else if (policy.mode == DVBRIDGE_MODE_HDR10_EXPERT &&
          HasCurveChoice(calibratedCurve, preferences) && ToneCurveAvailable(true))
      {
        circuit = calibratedCurve;
        config.target_nits = static_cast<float>(policy.tv.peak_nits);
        config.black_nits = static_cast<float>(policy.expert_black_nits);
        config.gamut = policy.tv.gamut;
      }
    }
    else if (playerLedCurveRequested)
    {
      // HDR luminance domain; the player-led circuit still owns Dolby packing.
      circuit = lldvCurve;
      config.source_hdr = !layer.sdrInput;
      config.output_hdr10 = true;
      config.lldvPrimaries = CB1::Processing::LutCoordinates(std::span(policy.lldv_primaries));
      config.target_nits = static_cast<float>(policy.tv.peak_nits);
      config.black_nits = static_cast<float>(policy.expert_black_nits);
      config.gamut = policy.tv.gamut;
    }
    if (circuit)
    {
      config.sdr_white_nits = std::min(203.0f, config.target_nits);
      const bool nativeRegrade = *circuit == referenceCurve || *circuit == masterCurve;
      const bool nativeCurveEligible = !nativeRegrade || (ToneCurveReferenceDVAvailable() &&
          dvbridge_reference_curve_geometry_supported(policy.mode, geometry));
      if (nativeCurveEligible && (*circuit != basicCurve || ToneCurveAvailable(true)))
        authoredCurve =
            RunningCurves::Get().ConfiguredCurve(*circuit, config, preferences, authoredCurveName);
      if (plainHdrPreset && authoredCurve && !authoredCurve->conversion_preset &&
          !authoredCurve->hdr_mapping.target_peak)
      {
        authoredCurve.reset();
        authoredCurveName.clear();
      }
      if (authoredCurve && authoredCurve->conversion_preset && policy.mode == DVBRIDGE_MODE_SDR)
      {
        double peak, gamma, black;
        if (dvbridge_sdr_target(&policy.sdr, &peak, &gamma, &black))
        {
          const double profileGamma = authoredCurve->sdr_gamma ? CurveSdrGamma(authoredCurve->sdr_gamma) : gamma;
          if (peak != authoredCurve->target_nits || gamma != profileGamma ||
              black != authoredCurve->black_nits)
            policy.sdr = {DVBRIDGE_SDR_CUSTOM, authoredCurve->target_nits, profileGamma,
                          authoredCurve->black_nits, policy.sdr.gamut};
        }
      }
      const bool mappingRefused = nativeRegrade && authoredCurve &&
          !dvbridge_reference_curve_mapping_supported(metadata.Data(),metadata.Size(),&*authoredCurve);
      if (mappingRefused)
      {
        authoredCurve.reset();
        authoredCurveName.clear();
      }
      // A saved curve may fit the next film, not this session's geometry or target.
      // Retarget only an inherited request to the unadjusted circuit receipt.
      // Explicit live curve requests must still fail and roll back.
      if (!authoredCurve && !plainHdrPreset &&
          (!DVBRIDGE::AwaitingCurveSwitch(preferences.revision) ||
           DVBRIDGE::PermitInheritedCurveRefusal(layer.sourceInfo.informationGeneration,
               preferences.revision, preferences.curveChoices[static_cast<size_t>(*circuit)])))
      {
        auto key = std::make_tuple(layer.binding.stream, preferences.revision, *circuit, config.target_nits);
        static thread_local decltype(key) lastRefusal{};
        if (lastRefusal != key)
        {
          CLog::Log(LOGWARNING, "CB1 saved tone curve unavailable for {} (target {} nits, source {}x{}, output {}x{}): {}",
                    Describe(*circuit)->key, config.target_nits, geometry.source_width,
                    geometry.source_height, geometry.target_width, geometry.target_height,
                    mappingRefused ? "source mastering missing or mapping incompatible" : "target or geometry unavailable");
          const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
          CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning,
                                               strings.Get(42625), strings.Get(42627));
          lastRefusal = key;
        }
      }
    }
  }
  if (layer.sdrInput && !m_dvSelection.curve &&
      (preferences.sdrSource == DVBRIDGE::SDRSourceMode::HDR10 ||
       preferences.sdrSource == DVBRIDGE::SDRSourceMode::DolbyVision))
  {
    const bool dv = preferences.sdrSource == DVBRIDGE::SDRSourceMode::DolbyVision;
    const auto circuit = dv ? CurveCircuit::SdrExpansionDv : CurveCircuit::SdrExpansionHdr10;
    if (CB1::ToneCurves::HasCurveChoice(circuit, preferences))
    {
      auto config = CB1::ToneCurves::BaseCurveConfig(false, true, preferences);
      config.target_nits = dv ? 600 : 1000;
      config.sdr_white_nits = 203;
      config.gamut = DVBRIDGE_GAMUT_BT2020;
      authoredCurve = CB1::ToneCurves::RunningCurves::Get().ConfiguredCurve(
          circuit, config, preferences, authoredCurveName);
    }
  }
  const bool allowAsync = CB1AsyncAvailable() && !capturing;
  m_dvBridge->EnablePlayerLedCpu(m_dvBridge->PlayerLed() && GetOutputBitDepth() == 8 &&
      allowAsync && (overlayFree || (playerLedSubtitles && nativeSubtitles)) &&
      enhancement && player && player->GetPlaySpeed() == 1 && m_GBM ?
      m_GBM->GetDevice().Get() : nullptr, studioCapture && !capturing);
#ifdef CB1_HAS_HDR10_AI
  const bool aiFrame = !layer.sdrInput && !m_dvSelection.curve && !metadata.Data() && policy.mode != DVBRIDGE_MODE_SDR &&
      policy.mode != DVBRIDGE_MODE_PLAYER_LED;
  cb1_ai_result prediction{};
  if (aiFrame && m_dvBridge->PredictHDR10AI(layer.binding, preferences,
      DVBRIDGE::DiagnosticNowMs(), &prediction) != HDR10AISource::Decision::Prepare)
    return false;
#endif
  const auto prepare = [&]() {
    if (m_dvSelection.curve && !authoredDV)
      return m_dvBridge->PrepareCurveFrame(layer, geometry, preferences, policy,
                                          *m_dvSelection.curve, m_dvSelection.curveName);
#ifdef CB1_HAS_HDR10_AI
    if (aiFrame)
      return m_dvBridge->PrepareHDR10AIFrame(layer, geometry, preferences,
          prediction, policy, allowAsync, overlayFree || (preferences.optimizedDV && nativeSubtitles),
          !capturing && !m_dvPQSubtitleDraws && !m_dvOverlayRequiresFullRaster &&
              !(m_dvMenuSubtitleFbo.IsValid() && m_dvMenuSubtitleGeneration == m_dvGUIContentGeneration) &&
              GetGfxContext().GetStereoMode() == RenderStereoMode::OFF);
#endif
    return m_dvBridge->PrepareHardwareFrame(layer, enhancement, enhancementBinding,
        metadata, geometry, preferences,
        m_dvSelection.hdr10Reference42212 != 8 &&
            (overlayFree || nativeSubtitles || (m_hdrConversion && !capturing)), &policy, allowAsync,
        authoredCurve ? &*authoredCurve : nullptr, authoredCurveName);
  };
  const bool referenceRegrade = authoredDV && authoredCurve && dvbridge_mode_native_reference(policy.mode);
  const double refresh = m_DRM->GetCurrentMode().fRefreshRate;
  const auto interval = std::chrono::duration<double>(refresh >= 10 ? 1.0 / refresh : 0.02);
  const auto preparationDeadline = std::chrono::steady_clock::now() +
      (capturing ? std::chrono::duration<double>(1.0) : interval);
  auto status = prepare();
  const auto preparedAt = std::chrono::steady_clock::now();
  const auto initialStatus = status;
  const bool prefetchFEL = successor && successor->frame && metadata.Data() &&
      policy.mode == DVBRIDGE_MODE_ENHANCED_DV &&
      allowAsync && m_dvContext->AsyncPreparation(layer.binding.stream) && m_continuousFrameEligible &&
      overlayFree && geometry.source_width == 3840 && geometry.source_height == 2160 &&
      !geometry.x && !geometry.y && geometry.width == 3840 && geometry.height == 2160;
  if (!prefetchFEL)
    m_dvBridge->ClearFELPrefetch();
  else if (status == CDVBridgeGLES::FrameStatus::Pending)
    m_dvBridge->PrefetchHardwareFEL(*successor,preferences);
#ifdef CB1_HAS_HDR10_AI
  if (aiFrame)
  {
    // Future analysis may advance, but cannot withhold a ready current picture.
    for (;;)
    {
      const auto analysis = m_dvBridge->CollectHDR10AI();
      if (analysis != CB1_AI_READY && analysis != CB1_AI_PENDING)
        return false;
      const bool renderPending = status == CDVBridgeGLES::FrameStatus::Pending ||
          status == CDVBridgeGLES::FrameStatus::Busy;
      if ((!renderPending && status != CDVBridgeGLES::FrameStatus::Ready &&
           status != CDVBridgeGLES::FrameStatus::Reused) ||
          !renderPending || std::chrono::steady_clock::now() >= preparationDeadline)
        break;
      if (renderPending) status = prepare();
      if (status == CDVBridgeGLES::FrameStatus::Pending ||
          status == CDVBridgeGLES::FrameStatus::Busy)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  else
#endif
  if (capturing || layer.sdrInput || (metadata.Data() && (referenceRegrade || policy.mode == DVBRIDGE_MODE_ENHANCED_DV ||
                                      policy.mode == DVBRIDGE_MODE_HDR10PLUS)))
  {
    // Complete content analysis before Kodi advances this source picture.
    const auto deadline = preparationDeadline;
    while ((status == CDVBridgeGLES::FrameStatus::Pending ||
            status == CDVBridgeGLES::FrameStatus::Busy) &&
           std::chrono::steady_clock::now() < deadline)
    {
      if (status == CDVBridgeGLES::FrameStatus::Pending)
      {
        const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        const uint64_t waitNs = (prefetchFEL || referenceRegrade) && remaining > 0 ?
            static_cast<uint64_t>(std::min<int64_t>(remaining,2000000)) : 0;
        if (prefetchFEL || referenceRegrade || policy.mode == DVBRIDGE_MODE_HDR10PLUS)
          status = m_dvBridge->PollStatus(waitNs);
        else if (m_dvBridge->PollReady())
          status = CDVBridgeGLES::FrameStatus::Ready;
      }
      else
      {
        status = prepare();
        if (prefetchFEL && status == CDVBridgeGLES::FrameStatus::Pending)
          m_dvBridge->PrefetchHardwareFEL(*successor,preferences);
      }
      if (status != CDVBridgeGLES::FrameStatus::Ready &&
          !((prefetchFEL || referenceRegrade) && status == CDVBridgeGLES::FrameStatus::Pending))
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // Completion during the last sleep still belongs to the current picture.
    if (status == CDVBridgeGLES::FrameStatus::Pending)
    {
      if (referenceRegrade)
        status = m_dvBridge->PollStatus(0);
      else if (m_dvBridge->PollReady())
        status = CDVBridgeGLES::FrameStatus::Ready;
    }
  }
  // A paused final surface is already committed scanout, not a fresh resolve.
  const bool reused = status == CDVBridgeGLES::FrameStatus::Reused;
  m_dvFrame = status == CDVBridgeGLES::FrameStatus::Ready;
  const bool preparationFailed = status == CDVBridgeGLES::FrameStatus::Failed ||
      status == CDVBridgeGLES::FrameStatus::Unsupported;
  const auto generation = m_dvBridge->PendingSourceGeneration();
  if (authoredCurve && policy.mode==DVBRIDGE_MODE_HDR10PLUS &&
      (m_dvBridge->HDR10PlusCreativeRefused() || preparationFailed))
    BlockHDR10PlusCurve(generation,preferences.revision,m_dvBridge->HDR10PlusCreativeRefused() ? 42662 : 42661);
  const bool wrongCurve = (m_dvFrame || reused) &&
      !DVBRIDGE::CurveSwitchMatches(generation, preferences.revision,
                                     m_dvBridge->PendingCurveId(),
                                     m_dvBridge->PendingCurveProfileRevision(), m_dvBridge->PendingRecipe(),
                                     m_dvBridge->PendingSelectionRevision());
  const bool failedCurve = m_dvSelection.curve && preparationFailed;
  const bool rejectedCurve = (preparationFailed || wrongCurve) &&
      FinishOutputCurveSwitch(generation, preferences.revision, false);
  if (wrongCurve)
  {
    m_dvBridge->Cancel();
    m_dvFrame = false;
  }
  if (rejectedCurve && !HasPendingDVOutputSurface() && !m_dvActivating)
    return false;
  if (failedCurve && !HasPendingDVOutputSurface() && !m_dvActivating)
  {
    auto& curves = CB1::ToneCurves::RunningCurves::Get();
    // A rejected A/B revision must not tear down the last accepted test frame.
    if (curves.RefusePreviewRevision(curves.PreviewFile(),m_dvSelection.curve->revision))
      return false;
  }
  if (failedCurve || rejectedCurve ||
      ((m_dvBridge->PlayerLed() || layer.sdrInput) && status == CDVBridgeGLES::FrameStatus::Failed))
  {
    m_dvActivating = true;
    RejectDVOutputSurface();
  }
  if (status == CDVBridgeGLES::FrameStatus::Failed &&
      !m_dvSelection.ExpandsSDRToHDR10() &&
      RejectHDR10Reference42212(m_dvSelection.hdr10Reference42212 == 8, m_dvSelection.hdr10Reference44412))
  {
    m_dvActivating = m_dvSuperseded = true;
    RejectDVOutputSurface();
  }
  m_dvNativeGui = (m_dvFrame || reused) && m_dvBridge->NativeOverlayComposed();
  if (m_dvFrame && m_hdrConversion && !m_sdrConversion)
  {
    if (const auto* policy = m_dvBridge->HDR10Output())
    {
      const std::array<unsigned, 5> signal{policy->hdr10.max_luminance,
          policy->hdr10.min_luminance, policy->hdr10.max_cll, policy->hdr10.max_fall,
          static_cast<unsigned>(policy->nominal_target.primaries)};
      // Stage static HDR metadata only when the output reference changes.
      if (m_hdr10Signal != signal)
      {
        VideoPicture output;
        output.color_transfer = AVCOL_TRC_SMPTE2084;
        output.color_primaries = AVCOL_PRI_BT2020;
        output.color_space = AVCOL_SPC_BT2020_NCL;
        output.colorBits = 10;
        output.hasDisplayMetadata = true;
        output.displayMetadata = {};
        output.displayMetadata.has_luminance = true;
        output.displayMetadata.max_luminance = {static_cast<int>(policy->hdr10.max_luminance),1};
        output.displayMetadata.min_luminance = {static_cast<int>(policy->hdr10.min_luminance),10000};
        const auto* primaries = pl_raw_primaries_get(policy->nominal_target.primaries);
        const auto coordinate = [](float value) {
          return AVRational{static_cast<int>(std::lround(value * 50000)), 50000};
        };
        output.displayMetadata.has_primaries = true;
        output.displayMetadata.display_primaries[0][0] = coordinate(primaries->red.x);
        output.displayMetadata.display_primaries[0][1] = coordinate(primaries->red.y);
        output.displayMetadata.display_primaries[1][0] = coordinate(primaries->green.x);
        output.displayMetadata.display_primaries[1][1] = coordinate(primaries->green.y);
        output.displayMetadata.display_primaries[2][0] = coordinate(primaries->blue.x);
        output.displayMetadata.display_primaries[2][1] = coordinate(primaries->blue.y);
        output.displayMetadata.white_point[0] = coordinate(primaries->white.x);
        output.displayMetadata.white_point[1] = coordinate(primaries->white.y);
        output.hasLightMetadata = true;
        output.lightMetadata = {policy->hdr10.max_cll,policy->hdr10.max_fall};
        m_dvFrame = SetHDR(&output);
        if (m_dvFrame) m_hdr10Signal = signal;
      }
    }
    else if (m_hdr10Session && m_hdr10BasicSignal)
    {
      auto metadata = m_hdr10Session->output;
      const bool adjusted = m_dvBridge->HasPreparedToneCurve();
      if (adjusted && authoredCurve && authoredCurve->hdr_mapping.target_peak)
        metadata.max_luminance = static_cast<unsigned>(std::ceil(dvbridge_hdr10_output_peak(
            m_hdr10Session->target.hdr.max_luma, authoredCurve->hdr_mapping)));
      // Original light levels no longer describe pixels modified by the curve.
      const std::array<unsigned, 5> signal{metadata.max_luminance, metadata.min_luminance,
          adjusted ? 0 : metadata.max_cll, adjusted ? 0 : metadata.max_fall, ~0u};
      if (m_hdr10Signal != signal)
      {
        m_hdr10BasicSignal->displayMetadata.has_luminance = metadata.max_luminance != 0;
        m_hdr10BasicSignal->displayMetadata.max_luminance = {static_cast<int>(metadata.max_luminance), 1};
        m_hdr10BasicSignal->lightMetadata = {signal[2], signal[3]};
        m_dvFrame = SetHDR(m_hdr10BasicSignal.get());
        if (m_dvFrame) m_hdr10Signal = signal;
      }
    }
  }
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  bool queuedPlayerLed = false;
  if (m_dvFrame && m_dvBridge->PlayerLedCpuPrepared())
  {
    const auto transport = DVBRIDGE::SelectLldvTransport(GetLldvConnectorStatus(), m_dvSelection.lldvFormat);
    const float fps = CServiceBroker::GetDataCacheCore().GetVideoFps();
    // The FIFO is drained by KMS. Reserve a frame only at the matched 30 Hz cadence.
    const auto primeWindow = fps >= 29.9f && fps <= 30.01f && std::abs(fps - refresh) < 0.01 ?
        std::chrono::milliseconds(static_cast<int>(std::ceil(1000.0 / fps))) : 0ms;
    queuedPlayerLed = transport.edidGeneration == m_dvSelection.lldvEdidGeneration &&
        m_dvBridge->QueuePlayerLedCpu(transport, layer.pts, m_preparedRenderPts,
                                                 ExportCB1GPUFence(), layer.sourceSideData, primeWindow);
    m_dvFrame = false;
    if (!queuedPlayerLed)
    {
      m_dvActivating = true;
      RejectDVOutputSurface();
    }
  }
  m_cb1SourcePreparing = status == CDVBridgeGLES::FrameStatus::Pending ||
      status == CDVBridgeGLES::FrameStatus::Busy;
  // Retain the current regrade while the first DV modeset prevents async preparation.
  m_cb1FramePending = (metadata.Data() && (referenceRegrade || policy.mode == DVBRIDGE_MODE_ENHANCED_DV ||
                                         policy.mode == DVBRIDGE_MODE_HDR10PLUS) && m_cb1SourcePreparing) ||
      (allowAsync && (m_dvBridge->PlayerLed() || m_dvContext->AsyncPreparation(layer.binding.stream)) &&
       (m_dvFrame || m_cb1SourcePreparing));
  if (std::getenv("CB1_PRESENTATION_AUDIT"))
  {
    static unsigned samples=0,ready=0,pending=0,busy=0,repeats=0;
    static double submitMs=0,waitMs=0;
    static unsigned initialFailures=0;
    if (!m_dvFrame && initialFailures++<8)
      DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 private preparation detail: initial={} final={} refresh={} mode={} authored={} capture={} submit_ms={:.3f} wait_ms={:.3f}",
          int(initialStatus),int(status),refresh,int(policy.mode),metadata.Data()!=nullptr,capturing,
          std::chrono::duration<double,std::milli>(preparedAt-(preparationDeadline-(capturing?std::chrono::duration<double>(1.0):interval))).count(),
          std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-preparedAt).count());
    ++samples; ready+=(m_dvFrame || queuedPlayerLed); pending+=status==CDVBridgeGLES::FrameStatus::Pending;
    busy+=status==CDVBridgeGLES::FrameStatus::Busy; repeats+=reused;
    submitMs+=std::chrono::duration<double,std::milli>(preparedAt-(preparationDeadline-(capturing?std::chrono::duration<double>(1.0):interval))).count();
    waitMs+=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-preparedAt).count();
    if (samples==120)
    {
      DVBRIDGE::DiagnosticLog(LOGINFO,"CB1 private preparation: samples={} ready={} pending={} busy={} reused={} submit_ms={:.3f} wait_ms={:.3f}",samples,ready,pending,busy,repeats,submitMs/samples,waitMs/samples);
      samples=ready=pending=busy=repeats=0; submitMs=waitMs=0;
    }
  }
  return m_dvFrame || queuedPlayerLed || reused;
}

bool CWinSystemGbmGLESContext::ComposeDVPQGUI()
{
  // Resolve the actual current policy here, after BeginDVBridge, not during GUI rendering.
  if (!dvbridge_mode_native_reference(m_dvSelection.policy.mode) || m_hdrConversion ||
      !m_dvState.Captured() || !m_guiWillRender || !m_dvPQSubtitleDraws ||
      GetGUIElementCount() <= m_dvPQSubtitleDraws || !m_compositeShader ||
      !m_guiFbo.IsValid() || !m_dvPQSubtitleFbo.IsValid() ||
      m_guiFboWidth != m_nWidth || m_guiFboHeight != m_nHeight ||
      m_dvPQSubtitleWidth != m_guiFboWidth || m_dvPQSubtitleHeight != m_guiFboHeight)
    return false;
  // One merge per GUI redraw. Preparation retries must not compound translucency.
  if (m_dvPQGuiMergeAttempted)
    return m_dvPQGuiComposed;
  // An existing GL error is not evidence that this transfer completed.
  if (glGetError() != GL_NO_ERROR)
    return false;
  m_dvPQGuiMergeAttempted = true;

  GLint draw, read, viewport[4], program, active, array, vao;
  GLint blend[6], textures[3], samplers[3];
  GLboolean mask[4];
  constexpr GLenum caps[]{GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST,
      GL_DITHER, GL_CULL_FACE, GL_RASTERIZER_DISCARD, GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE};
  GLboolean enabled[std::size(caps)];
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
  glGetIntegerv(GL_VIEWPORT, viewport);
  glGetIntegerv(GL_CURRENT_PROGRAM, &program);
  glGetIntegerv(GL_ACTIVE_TEXTURE, &active);
  glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array);
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  constexpr GLenum blendNames[]{GL_BLEND_SRC_RGB, GL_BLEND_DST_RGB, GL_BLEND_SRC_ALPHA,
      GL_BLEND_DST_ALPHA, GL_BLEND_EQUATION_RGB, GL_BLEND_EQUATION_ALPHA};
  for (unsigned i = 0; i < std::size(blend); ++i)
    glGetIntegerv(blendNames[i], &blend[i]);
  for (unsigned i = 0; i < 3; ++i)
  {
    glActiveTexture(GL_TEXTURE0 + i);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &textures[i]);
    glGetIntegerv(GL_SAMPLER_BINDING, &samplers[i]);
    glBindSampler(i, 0);
  }
  for (unsigned i = 0; i < std::size(caps); ++i)
  {
    enabled[i] = glIsEnabled(caps[i]);
    glDisable(caps[i]);
  }

  const bool bound = m_dvPQSubtitleFbo.BeginRender();
  GLuint transferVao = 0, transferBuffer = 0;
  bool drawn = false;
  if (bound)
  {
    // Both textures use GUI-FBO orientation; do not apply the video-PQ flip.
    const float w = m_guiFboWidth, h = m_guiFboHeight;
    GLfloat projection[]{2.0f / w, 0, 0, 0, 0, -2.0f / h, 0, 0,
                        0, 0, -1, 0, -1, 1, 0, 1};
    const GLfloat vertices[][4]{{0, 0, 0, 1}, {w, 0, 1, 1}, {0, h, 0, 0}, {w, h, 1, 0}};
    glViewport(0, 0, m_guiFboWidth, m_guiFboHeight);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_guiFbo.Texture());
    // Native output requires GLES3. A private VAO keeps caller attributes untouched.
    glGenVertexArrays(1, &transferVao);
    glGenBuffers(1, &transferBuffer);
    const bool allocated = glGetError() == GL_NO_ERROR;
    if (transferVao && transferBuffer && allocated)
    {
      glBindVertexArray(transferVao);
      glBindBuffer(GL_ARRAY_BUFFER, transferBuffer);
      glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STREAM_DRAW);
      glEnable(GL_BLEND);
      glBlendEquation(GL_FUNC_ADD);
      // Shader emits straight PQ. Accumulate premultiplied PQ and coverage over PGS.
      glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
      m_compositeShader->SetInputPQ(false);
      m_compositeShader->SetMergePQGui(true);
      m_compositeShader->SetProjection(projection);
      const GLint pos = m_compositeShader->GetPosLoc(), tex = m_compositeShader->GetTexLoc();
      glVertexAttribPointer(pos, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), nullptr);
      glVertexAttribPointer(tex, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]),
                            reinterpret_cast<const void*>(2 * sizeof(GLfloat)));
      glEnableVertexAttribArray(pos);
      glEnableVertexAttribArray(tex);
      if (m_compositeShader->Enable() && glGetError() == GL_NO_ERROR)
      {
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        drawn = glGetError() == GL_NO_ERROR;
      }
      m_compositeShader->Disable();
      m_compositeShader->SetMergePQGui(false);
      // The shader stores a pointer; do not leave it pointing at this stack projection.
      m_compositeShader->SetProjection(nullptr);
    }
  }

  for (unsigned i = 0; i < 3; ++i)
  {
    glActiveTexture(GL_TEXTURE0 + i);
    glBindTexture(GL_TEXTURE_2D, textures[i]);
    glBindSampler(i, samplers[i]);
  }
  glActiveTexture(active);
  glBindVertexArray(vao);
  glBindBuffer(GL_ARRAY_BUFFER, array);
  glDeleteBuffers(1, &transferBuffer);
  glDeleteVertexArrays(1, &transferVao);
  glUseProgram(program);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, draw);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glBlendFuncSeparate(blend[0], blend[1], blend[2], blend[3]);
  glBlendEquationSeparate(blend[4], blend[5]);
  for (unsigned i = 0; i < std::size(caps); ++i)
    if (enabled[i]) glEnable(caps[i]); else glDisable(caps[i]);
  const bool restored = glGetError() == GL_NO_ERROR;
  m_dvPQGuiComposed = drawn && restored;
  return m_dvPQGuiComposed;
}

void CWinSystemGbmGLESContext::RecordDVSubtitle(const CRect& rect, unsigned texture)
{
  if (!m_guiCompositing || !m_guiWillRender || rect.IsEmpty())
    return;
  if (!m_dvSubtitleDraws++)
    m_dvSubtitleBounds = rect;
  else
    m_dvSubtitleBounds.Union(rect);
  // A reused glyph texture keeps a paused picture reusable. Position/fade edits rekey it.
  m_dvSubtitleContent = (m_dvSubtitleContent ^ texture) * 1099511628211ULL;
  for (float value : {rect.x1, rect.y1, rect.x2, rect.y2})
    m_dvSubtitleContent = (m_dvSubtitleContent ^ std::bit_cast<uint32_t>(value)) * 1099511628211ULL;
  if (m_dvPQSubtitleRendering)
    ++m_dvPQSubtitleDraws;
  else if (m_dvMenuSubtitleRendering)
  {
    m_dvMenuSubtitleBounds.Union(rect);
    ++m_dvMenuSubtitleDraws;
  }
}

bool CWinSystemGbmGLESContext::BeginDVPQSubtitle(bool behindMenu)
{
  if (m_sdrConversion) return false;
  if (!HasDVBridgeScreenshot() || !m_guiCompositing || !m_guiWillRender)
    return false;
  // BeginGuiComposite primes the PQ target. A failed allocation must leave
  // the ordinary SDR subtitle path available.
  const bool resize = !m_dvPQSubtitleFbo.IsValid() || m_dvPQSubtitleWidth != m_guiFboWidth ||
                      m_dvPQSubtitleHeight != m_guiFboHeight;
  if (behindMenu && resize)
    return false;
  auto& target = behindMenu ? m_dvMenuSubtitleFbo : m_dvPQSubtitleFbo;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &m_dvPQPreviousFbo);
  if (resize || !target.IsValid())
  {
    if (resize)
      m_dvMenuSubtitleFbo.Cleanup();
    target.Cleanup();
    if (!target.Initialize() ||
        !target.CreateAndBindToTexture(GL_TEXTURE_2D, m_guiFboWidth, m_guiFboHeight,
                                       behindMenu ? GL_RGBA8 : GL_RGBA16F,
                                       behindMenu ? GL_UNSIGNED_BYTE : GL_HALF_FLOAT) ||
        (GetEnabledFrontToBackRendering() &&
         !target.AttachDepthBuffer(m_guiFboWidth, m_guiFboHeight)))
    {
      DVBRIDGE::DiagnosticLog(LOGERROR, "CB1: subtitle framebuffer allocation failed");
      target.Cleanup();
      glBindFramebuffer(GL_FRAMEBUFFER, m_dvPQPreviousFbo);
      return false;
    }
    m_dvPQSubtitleWidth = m_guiFboWidth;
    m_dvPQSubtitleHeight = m_guiFboHeight;
  }
  if (!target.BeginRender())
  {
    glBindFramebuffer(GL_FRAMEBUFFER, m_dvPQPreviousFbo);
    return false;
  }
  if (behindMenu ? m_dvMenuSubtitleGeneration != m_dvGUIContentGeneration : !m_dvPQSubtitleCleared)
  {
    const bool scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    if (behindMenu)
    {
      m_dvMenuSubtitleGeneration = m_dvGUIContentGeneration;
      m_dvMenuSubtitleBounds = {};
      m_dvMenuSubtitleDraws = 0;
    }
    else
      m_dvPQSubtitleCleared = true;
  }
  m_dvPQSubtitleRendering = !behindMenu;
  m_dvMenuSubtitleRendering = behindMenu;
  return true;
}

void CWinSystemGbmGLESContext::EndDVPQSubtitle()
{
  m_dvPQSubtitleRendering = false;
  m_dvMenuSubtitleRendering = false;
  glBindFramebuffer(GL_FRAMEBUFFER, m_dvPQPreviousFbo);
}

void CWinSystemGbmGLESContext::DiscardDVBridgeFrame()
{
#ifdef CB1_HAS_HDR10_AI
  m_pilotSource.reset();
#endif
  m_preparedCapture = {};
  // Discard unsubmitted work; accepted KMS buffers retain their retirement owner.
  if (m_dvBridge) m_dvBridge->Cancel();
  m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = m_dvNativeGui = false;
}

bool CWinSystemGbmGLESContext::DeferRendererForOutputRestore()
{
  if (!m_dvStopPending || m_dvRollbackFailed)
    return false;
  // A successor no longer needs to wait for the idle GUI's refresh rate change.
  if (m_modeHold.Holding() == CModeChangeHold::Kind::STOP)
    m_modeHold.Cancel();
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
  return true;
}

bool CWinSystemGbmGLESContext::StopDVBridgePlayback()
{
  TraceHDMI(false);
  m_tvLedEdidRecovery.Stop(m_dvState.Captured() && m_dvBridge && !m_dvBridge->PlayerLed());
#ifdef CB1_HAS_HDR10_AI
  m_pilotSource.reset();
#endif
  if (!m_dvStopPending && DVBRIDGE::BetaExtensiveDiagnosticsEnabled())
    DVBRIDGE::DiagnosticLog(LOGINFO,
        "CB1 display restore: phase=stop-request tv_led={} player_led={} transport_owned={}",
        m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV,
        m_dvSelection.route == DVBRIDGE::OutputRoute::PlayerLed, m_dvState.Captured());
  if (!m_dvStopPending && HoldCB1Stop())
  {
    m_dvStopPending=true;
    return false;
  }
  if (m_modeHold.Holding() == CModeChangeHold::Kind::STOP &&
      !m_modeHold.Commits(DVBRIDGE::DiagnosticNowMs())) return false;
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    m_masterSafety={};
  }
  m_masterFramePeriodNs=0;
  m_continuousFrameEligible = false;
  m_previousSourceStream = 0;
  m_previousSourcePts = 0;
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM)) drm->SetCB1TimingPeriod(0);
  // The window outlives the renderer when a pending scanout defers teardown.
  m_dvStopPending = true;
  // Cancel an unpresented startup drawable with its existing GPU retirement.
  if (HasPendingDVOutputSurface() && !m_dvOrdinaryFrame && !RejectDVOutputSurface())
    return false;
  if (!SetVideoOutput(nullptr)) return false;
  if (!m_dvOrdinaryFrame)
  {
    SetGuiCompositing(0);
    SetColorimetry(nullptr);
    SetHDR(nullptr);
    m_dvStopPending = false;
  }
  return true;
}

bool CWinSystemGbmGLESContext::EndDVBridge()
{
#ifdef CB1_HAS_HDR10_AI
  m_pilotSource.reset();
#endif
  const bool traceRestore = m_dvState.Captured() && DVBRIDGE::BetaExtensiveDiagnosticsEnabled();
  if (traceRestore && !m_dvEndPending)
    DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=drain-scanout");
  if (!CompleteDVBridgePage())
  {
    m_dvEndPending = true;
    return false;
  }
  if (m_failedHDR10SetupRestore && !RestoreFailedHDR10Setup())
    return false;
  if (m_hdrDeepColorPrevious || (m_cb1ConnectorState.Captured() && !m_dvState.Captured()))
  {
    auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    if (!drm)
      return false;
    if (!StageCB1ConnectorPreferences(true) ||
        (m_hdrDeepColorPrevious && !drm->RestoreHDR10Guard(*m_hdrDeepColorPrevious)))
    {
      drm->FlipPageTransactional(nullptr, true);
      return false;
    }
    SetColorimetry(nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!m_dvBridge || !m_dvBridge->Advanced()) glFinish();
    if (!m_eglContext.TrySwapBuffers())
      return false;
    auto& surface = m_GBM->GetDevice().GetSurface();
    auto* bo = surface.LockTransactionalBuffer();
    AnnounceCB1Mode(false);
    const bool presented = drm->FlipPageTransactional(bo, true);
    CompleteCB1Mode(presented,false);
    surface.CompleteTransactionalBuffer(presented);
    if (!presented)
      return false;
    surface.EndTransactionalMode();
    m_hdrDeepColorPrevious.reset();
    CompleteCB1ConnectorRestore();
    if (DVBRIDGE::DiagnosticsEnabled())
      DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge HDR10: native link policy restored");
  }
  m_cb1FramePending = m_cb1SourcePreparing = m_dvFrame = false;
  m_presentStall.Reset();
  // Never reset Kodi's ordinary HDR GUI compositor unless we owned DV output.
  if (!m_dvState.Captured() && !m_hdrConversion)
  {
    m_dvSuperseded = false;
    m_dvEndPending = false;
    return true;
  }
  if (m_dvState.Captured())
  {
    if (traceRestore)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=prepare-home-frame");
    // Restore signaling with a clean ordinary framebuffer, never tunnel pixels.
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!m_dvBridge || !m_dvBridge->Advanced()) glFinish();
    AnnounceCB1Mode(false);
    if (!StageCB1ConnectorPreferences(true)) return false;
    SetColorimetry(nullptr);
    const bool swapped = m_eglContext.TrySwapBuffers();
    if (traceRestore)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=home-buffer-swap result={}", swapped);
    const bool restored = swapped && FlipDVBridgePage(m_dvState, true);
    CompleteCB1Mode(restored,false);
    if (!restored)
    {
      if (DVBRIDGE::DiagnosticsEnabled() &&
          m_dvSetupFailures.Record(DVBRIDGE::DiagnosticNowMs(), "restore"))
        DVBRIDGE::DiagnosticLog(LOGERROR, "DVBridge: output restoration failed; retaining scanout state; failures={}",
            m_dvSetupFailures.Count());
      return false;
    }
  }
  if (m_hdrConversion)
  {
    m_dvBridge.reset();
    m_reference444.reset();
  }
  else if (m_dvBridge)
    m_dvBridge->Reset();
  m_hdr10Session.reset();
  m_hdr10BasicSignal.reset();
  m_hdr10Signal.reset();
  m_hdr10SessionStream = 0;
  m_confirmedPlayerLedTransport.reset();
  m_dvResumePlayerLed = false;
  SelectPascalHDRMode(PascalHDRMode::None);
  m_hdrConversion = false;
  m_sdrConversion = false;
  m_preparedCapture = {};
  m_nativeTestImage.reset();
  m_captureActive = false;
  CServiceBroker::GetDataCacheCore().ClearPresentedTestImage();
  CompleteCB1ConnectorRestore();
  if (DVBRIDGE::DiagnosticsEnabled() &&
      m_dvSetupFailures.Recovered(DVBRIDGE::DiagnosticNowMs()))
    DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge: normal display restored after failures={}", m_dvSetupFailures.Count());
  SetGuiCompositing(0);
  m_dvSuperseded = false;
  m_dvEndPending = false;
  if (traceRestore)
    DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 display restore: phase=home-restored");
  return true;
}

bool CWinSystemGbmGLESContext::DestroyWindowSystem()
{
#ifdef HAVE_DVBRIDGE
  m_managedStudio.Finish(false);
  ReleaseNativePlus();
#endif
  m_modeHold.Cancel();
  if (!EndDVBridge())
    return false;
  m_dvBridge.reset();
  if (!RetireDVContext()) return false;
  SelectPascalHDRMode(PascalHDRMode::None);
  m_pascalHDRScanout.reset();
  m_packedHDR.reset();
  m_reference444.reset();
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    m_dvOutputTimings.clear();
  }
#ifdef HAVE_DVBRIDGE
  m_nativeAnalyzer.Reset();
#endif
  if (!CWinSystemGbmEGLContext::DestroyWindowSystem()) return false;
  std::lock_guard lock(m_dvCapabilityMutex);
  const auto generation = m_dvCapabilities.generation + 1;
  m_dvCapabilities = {};
  m_dvAvailableNativeDV = m_dvAvailableHDR10 = false;
  m_manualHDR10Formats = {};
  m_dvLldvStatus = {};
  m_dvCapabilities.generation = generation;
  m_dvImportBinding = {};
  return true;
}

bool CWinSystemGbmGLESContext::RetireDVContext()
{
#ifdef CB1_HAS_HDR10_AI
  m_pilotSource.reset();
#endif
  if (!CompleteDVBridgePage()) return false;
  if (m_dvBridge) m_dvBridge->Cancel();
  m_dvBridge.reset();
  if (!m_dvContext || !m_dvContext->GL()) return true;
  if (!m_dvShutdownFence)
  {
    m_dvShutdownFence = true;
    if (!m_dvContext->FenceLastUse()) return false;
  }
  const auto status = m_dvContext->Poll();
  if (status == DVBRIDGE_DV_BUSY)
    m_dvModeSwitchDeferred = true;
  if (status != DVBRIDGE_DV_IDLE || !m_dvContext->Close()) return false;
  // Retain the per-video setting snapshot across graphics-context recreation.
  m_dvShutdownFence = false;
  // A modeset may close the context while the old output is still retiring.
  m_dvOutputRetiring = false;
  return true;
}

bool CWinSystemGbmGLESContext::DestroyWindow()
{
#ifdef HAVE_DVBRIDGE
  m_managedStudio.Finish(false);
  ReleaseNativePlus();
#endif
  m_modeHold.Cancel();
  if (!EndDVBridge() || !RetireDVContext()) return false;
  // Drawable retirement must not discard deferred playback/SDR cleanup.
  if (HasPendingDVOutputSurface() &&
      (!m_dvOrdinaryFrame || !CompleteDVOutputSurface(false))) return false;
  m_dvOrdinaryFrame = false;
  m_deferredOrdinaryPicture.reset();
  m_deferredOrdinaryDraw = OrdinaryDraw::Deferred;
  SelectPascalHDRMode(PascalHDRMode::None);
  m_pascalHDRScanout.reset();
  m_packedHDR.reset();
  m_reference444.reset();
  if (!CWinSystemGbmEGLContext::DestroyWindow()) return false;
  m_preparedCapture = {};
  m_nativeTestImage.reset();
  m_captureActive = false;
  CServiceBroker::GetDataCacheCore().ClearPresentedTestImage();
  ObserveDVImport({}, {}, false);
  return true;
}
#endif

bool CWinSystemGbmGLESContext::CreateContext()
{
  const EGLint version = (m_renderableType == EGL_OPENGL_ES3_BIT) ? 3 : 2;

  CEGLAttributesVec contextAttribs;
  contextAttribs.Add({{EGL_CONTEXT_CLIENT_VERSION, version}});

  if (!m_eglContext.CreateContext(contextAttribs))
  {
    CLog::Log(LOGERROR, "EGL context creation failed");
    return false;
  }
#ifdef HAVE_DVBRIDGE
  {
    std::lock_guard lock(m_dvCapabilityMutex);
    const auto generation = m_dvCapabilities.generation + 1;
    m_dvCapabilities = {};
    m_dvAvailableNativeDV = m_dvAvailableHDR10 = false;
    m_manualHDR10Formats = {};
    m_dvOutputTimings.clear();
    m_dvLldvStatus = {};
    m_dvCapabilities.generation = generation;
    m_dvImportBinding = {};
    m_dvImportUsable = false;
  }
#endif
  return true;
}
