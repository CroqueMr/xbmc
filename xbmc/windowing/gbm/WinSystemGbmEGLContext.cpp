/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbmEGLContext.h"
#include "windowing/GraphicContext.h"
#include "drm/DRMAtomic.h"

#include "OptionalsReg.h"
#ifdef HAVE_DVBRIDGE
#include "ServiceBroker.h"
#include "messaging/ApplicationMessenger.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/DataCacheCore.h"
#include "utils/DVBridgeDiagnosticLog.h"
#include "utils/DVBridgePresentation.h"
#include "guilib/DirtyRegionSolvers.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "profiles/ProfileManager.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/DisplayInfo.h"
#include "utils/DVBridgeLldv.h"
#include <thread>
#include <utility>
#ifdef HAVE_LIBUDEV
#include "platform/linux/FDEventMonitor.h"
#include <libudev.h>
#include <poll.h>
#include <sys/stat.h>
#endif
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#endif
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "utils/log.h"

using namespace KODI::WINDOWING::GBM;
using namespace KODI::WINDOWING::LINUX;

#if defined(HAVE_DVBRIDGE) && defined(HAVE_LIBUDEV)
namespace
{
bool MatchesHotplug(bool sameCard, const char* hotplug, const char* connector, std::string_view id)
{
  return sameCard && hotplug && std::string_view(hotplug) == "1" &&
         (!connector || connector == id);
}
} // namespace

// The FD callback only queues work. It never dereferences a Kodi window or
// touches KMS. RemoveFD waits for callbacks before releasing the monitor.
class CWinSystemGbmEGLContext::DrmEvents
{
public:
  DrmEvents(int fd, uint32_t connector) : m_connector(std::to_string(connector))
  {
    struct stat status{};
    if (fstat(fd, &status) != 0 || !S_ISCHR(status.st_mode))
      return;
    m_card = status.st_rdev;
    m_events = CServiceBroker::GetPlatform().GetService<CFDEventMonitor>();
    if (!m_events || !m_context)
      return;
    m_monitor.reset(udev_monitor_new_from_netlink(m_context.get(), "udev"));
    if (!m_monitor ||
        udev_monitor_filter_add_match_subsystem_devtype(m_monitor.get(), "drm", nullptr) < 0 ||
        udev_monitor_enable_receiving(m_monitor.get()) < 0)
      return;
    const auto socket = udev_monitor_get_fd(m_monitor.get());
    if (socket >= 0)
      m_events->AddFD({socket, POLLIN, OnEvent, this}, m_watch);
  }

  ~DrmEvents()
  {
    if (m_watch >= 0)
      m_events->RemoveFD(m_watch);
  }

  bool Take(uint32_t connector)
  {
    return m_pending.load() && m_pending.exchange(false) && std::to_string(connector) == m_connector;
  }

private:
  static void OnEvent(int, int, short flags, void* context)
  {
    if (!(flags & POLLIN))
      return;
    auto& self = *static_cast<DrmEvents*>(context);
    while (auto* event = udev_monitor_receive_device(self.m_monitor.get()))
    {
      if (MatchesHotplug(udev_device_get_devnum(event) == self.m_card,
                         udev_device_get_property_value(event, "HOTPLUG"),
                         udev_device_get_property_value(event, "CONNECTOR"), self.m_connector))
        self.m_pending = true;
      udev_device_unref(event);
    }
  }

  std::unique_ptr<udev, decltype(&udev_unref)> m_context{udev_new(), udev_unref};
  std::unique_ptr<udev_monitor, decltype(&udev_monitor_unref)> m_monitor{nullptr, udev_monitor_unref};
  std::shared_ptr<CFDEventMonitor> m_events;
  const std::string m_connector;
  dev_t m_card{};
  int m_watch{-1};
  std::atomic<bool> m_pending{};
};
#endif

CWinSystemGbmEGLContext::CWinSystemGbmEGLContext(EGLenum platform,
                                             const std::string& platformExtension)
  : CWinSystemEGL{platform, platformExtension}
{
}

#ifdef HAVE_DVBRIDGE
namespace
{
uint64_t ScanoutTime(int fd)
{
  if (fd < 0)
    return 0;

  sync_fence_info fence{};
  sync_file_info info{};
  info.num_fences = 1;
  info.sync_fence_info = reinterpret_cast<uintptr_t>(&fence);
  if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) == 0 && info.num_fences == 1 &&
      info.status > 0 && fence.status > 0)
    return fence.timestamp_ns;
  return 0;
}
} // namespace

float CWinSystemGbmEGLContext::GetDisplayLatency()
{
  if (!NativeVideoRoute())
    return -1.0f;

  const uint64_t period = DVBRIDGE::MasterFramePeriodNs(GetGfxContext().GetFPS());
  const float estimate = m_videoTiming.EstimateMs(period, DVBRIDGE::MonotonicNowNs());
  if (estimate >= 0.0f)
    return estimate;

  // Before the first video flip use the queue depth of the active display.
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!period || !drm || !drm->LastPageAccepted() || drm->LastCommitFellBack())
    return -1.0f;
  return (drm->LastFlipNonBlocking() ? 2 : 1) * period / 1e6;
}

void CWinSystemGbmEGLContext::RecordVideoFlip(bool accepted, double pts)
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  const uint64_t period = DVBRIDGE::MasterFramePeriodNs(GetGfxContext().GetFPS());
  if (accepted && drm && !drm->LastCommitFellBack())
    m_hdmiTrace.Presented();
  if (!accepted || !drm || drm->LastCommitFellBack() || !period || !NativeVideoRoute() ||
      !std::isfinite(pts) || pts == DVD_NOPTS_VALUE)
  {
    m_videoTiming.Reset();
    m_videoTimingFence.reset();
    return;
  }

  // EGL owns the original fence and already waited for the preceding flip.
  // Read its timestamp without adding another wait or consuming EGL's fd.
  const bool queued = drm->LastFlipNonBlocking();
  const auto completed = queued ? ScanoutTime(m_videoTimingFence) : 0;
  m_videoTimingFence.attach(queued ? drm->DuplicateOutFence() : -1);
  auto& cache = CServiceBroker::GetDataCacheCore();
  m_videoTiming.Submitted(period, queued, completed, pts, cache.GetVideoProcessingGeneration(),
                          cache.GetVideoUpscaler());
}
#endif

bool CWinSystemGbmEGLContext::InitWindowSystemEGL(EGLint renderableType, EGLint apiType)
{
  if (!m_DRM && !CWinSystemGbm::InitWindowSystem())
  {
    return false;
  }

  if (!m_eglContext.CreatePlatformDisplay(m_GBM->GetDevice().Get(), m_GBM->GetDevice().Get()))
  {
    return false;
  }

  if (!m_eglContext.InitializeDisplay(apiType))
  {
    m_eglContext.Destroy();
    return false;
  }

#if defined(HAVE_DVBRIDGE) && defined(HAVE_LIBUDEV)
  if (auto* port = m_DRM->GetConnector())
    m_drmEvents = std::make_unique<DrmEvents>(m_DRM->GetFileDescriptor(), port->GetId());
#endif
  m_renderableType = renderableType;
  m_lldvRgb10Visuals.clear();
  // The DV bridge draws on GLES 3 and desktop GL
  const bool dvBridgeApi = renderableType == EGL_OPENGL_ES3_BIT || renderableType == EGL_OPENGL_BIT;
  if (dvBridgeApi)
  {
    for (const auto& format : m_DRM->GetOutputFormats())
      if (format.bpp == 10 &&
          m_eglContext.ChooseConfig(renderableType, format.drm, false, format.alpha, false, true))
        m_lldvRgb10Visuals.push_back(format.drm);
  }
  m_lldvRgb16Visual = dvBridgeApi &&
      m_eglContext.ChooseConfig(renderableType, DRM_FORMAT_ABGR16161616, false, 16, false, true);

  m_guiFloatVisual = UsesNvidiaGbm() && renderableType == EGL_OPENGL_ES3_BIT &&
      m_eglContext.ChooseConfig(renderableType, DRM_FORMAT_ABGR16161616F, false, 16, true, true);

  if (!ChooseEGLConfig(renderableType))
  {
    m_eglContext.Destroy();
    return false;
  }

  if (!CreateContext())
  {
    m_eglContext.Destroy();
    return false;
  }

  if (CEGLUtils::HasExtension(m_eglContext.GetEGLDisplay(), "EGL_ANDROID_native_fence_sync") &&
      CEGLUtils::HasExtension(m_eglContext.GetEGLDisplay(), "EGL_KHR_fence_sync"))
  {
    if (m_DRM->SupportsFencing())
    {
      m_eglFence = std::make_unique<KODI::UTILS::EGL::CEGLFence>(m_eglContext.GetEGLDisplay());
    }
    else
    {
      CLog::Log(LOGWARNING, "[GBM] EGL_KHR_fence_sync and EGL_ANDROID_native_fence_sync supported"
                            ", but DRM backend doesn't support fencing");
    }
  }
  else
  {
    CLog::Log(LOGWARNING, "[GBM] missing support for EGL_KHR_fence_sync and "
                          "EGL_ANDROID_native_fence_sync - performance may be impacted");
  }

  return true;
}

bool CWinSystemGbmEGLContext::ChooseEGLConfig(EGLint renderableType, int bitDepth)
{
  if ((m_dvOutputSurface
#ifdef HAVE_DVBRIDGE
       || m_nativeLink == NativeLink::Y422
#endif
       ) && bitDepth == 16)
    return HasLldvRgb16Scanout() &&
        m_eglContext.ChooseConfig(renderableType, DRM_FORMAT_ABGR16161616, false, 16);

  // Pick the highest active output format whose bpp is in range for the
  // requested bit depth. Policy: when bitDepth > 8, accept only entries
  // with bpp >= 10 and bpp <= bitDepth (do not silently fall back to 8).
  // When bitDepth <= 8, accept entries with bpp <= 8.
  auto outputformats = m_DRM->GetOutputFormats();

  std::vector<outputformat> candidates;
  std::ranges::copy_if(outputformats, std::back_inserter(candidates),
                       [bitDepth](const outputformat& format)
                       {
                         if (!format.active || format.drm == DRM_FORMAT_ABGR16161616)
                           return false;
                         if (bitDepth > 8)
                           return format.bpp >= 10 && format.bpp <= bitDepth;
                         return format.bpp <= 8;
                       });
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const auto& a, const auto& b) { return a.bpp > b.bpp; });

  for (const auto& format : candidates)
  {
    if (m_eglContext.ChooseConfig(renderableType, format.drm, false, format.alpha, false,
                                  false, UsesNvidiaGbm()))
      return true;
  }

  if (bitDepth > 8 && FloatOutputUsable())
    for (const auto& format : outputformats)
      if (format.active && format.drm == DRM_FORMAT_ABGR16161616F &&
          m_eglContext.ChooseConfig(renderableType, format.drm, false, format.alpha, true))
        return true;
  return false;
}

bool CWinSystemGbmEGLContext::HasLldvRgb16Scanout() const
{
  if (!m_lldvRgb16Visual || !m_DRM)
    return false;
  const auto* plane = m_DRM->GetVideoPlane() ? m_DRM->GetVideoPlane() : m_DRM->GetGuiPlane();
  return plane && plane->SupportsFormat(DRM_FORMAT_ABGR16161616);
}

bool CWinSystemGbmEGLContext::HasLldvRgb10Scanout() const
{
  if (!m_DRM || m_lldvRgb10Visuals.empty())
    return false;
  const auto* plane = m_DRM->GetVideoPlane() ? m_DRM->GetVideoPlane() : m_DRM->GetGuiPlane();
  return plane && std::ranges::any_of(m_lldvRgb10Visuals, [plane](uint32_t format) {
    return plane->SupportsFormat(format);
  });
}

unsigned CWinSystemGbmEGLContext::HDR10Reference42212Depth() const
{
  if (m_hdr10Reference42212Rejected == SDRBT2020OutputKey() || !SupportsNativeHDR10Format(2))
    return 0;
  return HDR10Y422ScanoutDepth();
}

unsigned CWinSystemGbmEGLContext::HDR10Reference42210Depth() const
{
  if (m_hdr10Reference42212Rejected == SDRBT2020OutputKey() || !SupportsNativeHDR10Format(3))
    return 0;
  return HDR10Y422ScanoutDepth() == 8 ? 8 : 10;
}

unsigned CWinSystemGbmEGLContext::HDR10Y422ScanoutDepth() const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto* display = GetDisplayInfo();
  if (!connector ||
      !connector->IsConnected() || connector->GetType() != "HDMI-A" || !display ||
      !display->SupportsYCbCr422() ||
      !display->SupportsColorimetry(KODI::UTILS::Colorimetry::BT2020_YCC))
    return 0;

  const auto* guard = connector->HDR10Property(2);
  if (connector->GetPropertyEnumValue(guard, "YCbCr 4:2:2 12 bits") == 2 &&
      HasLldvRgb16Scanout())
    return 16;
  const auto* plane = m_DRM->GetVideoPlane() ? m_DRM->GetVideoPlane() : m_DRM->GetGuiPlane();
  if (connector->GetPropertyEnumValue(guard, "YCbCr 4:2:2 12 bits packed") == 2 &&
      plane && plane->SupportsFormat(DRM_FORMAT_XRGB8888))
    return 8;
  return 0;
}

HDR10Packing CWinSystemGbmEGLContext::HDR10Y444Packing(bool expand) const
{
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (connector && connector->GetPropertyEnumValue("DVBRIDGE_HDR10_DEEP_COLOR",
                                                    "YCbCr 4:4:4 12 bits AB48") == 5)
    return expand ? HDR10Packing::Expand422AB48 : HDR10Packing::Y444AB48;
  return expand ? HDR10Packing::Expand422 : HDR10Packing::Y444;
}

bool CWinSystemGbmEGLContext::SupportsNativeHDR10Format(unsigned selection) const
{
  if (!selection)
    return true;
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto* display = GetDisplayInfo();
  if (!connector || !connector->IsConnected() || connector->GetType() != "HDMI-A" ||
      !display || !GetDisplayHDRCapabilities().SupportsHDR10() ||
      !display->SupportsColorimetry(KODI::UTILS::Colorimetry::BT2020_YCC) ||
      !connector->GetPropertyEnumValue("Colorspace", "BT2020_YCC") ||
      connector->IsPropertyImmutable("max bpc").value_or(true))
    return false;

  const auto limits = connector->GetRangePropertyLimits("max bpc");
  if (!limits)
    return false;
  if (selection == 1)
    return limits->first <= 10 && limits->second >= 10 && display->SupportsYCbCr444() &&
           display->SupportsHDMI10Bit(true) &&
           connector->GetPropertyEnumValue("DVBRIDGE_HDR10_DEEP_COLOR", "YCbCr 4:4:4 10 bits") == 3;
  if (selection == 4)
  {
    const auto* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
    return GetEffectiveMaxBpc(12) >= 12 && limits->first <= 12 && limits->second >= 12 &&
           display->SupportsYCbCr444() && display->SupportsHDMI44412Bit() && plane &&
           (HDR10Y444Packing(false) == HDR10Packing::Y444AB48
                ? plane->SupportsFormat(DRM_FORMAT_ABGR16161616)
                : plane->SupportsFormat(DRM_FORMAT_XVYU12_16161616) &&
                  connector->GetPropertyEnumValue("DVBRIDGE_HDR10_DEEP_COLOR", "YCbCr 4:4:4 12 bits XV36") == 5);
  }
  if (connector->GetPropertyId("CB1_HDR10_422") &&
      (!connector->GetPropertyEnumValue("color format", "YUV 4:2:2") ||
       (selection == 3 && !HasLldvRgb10Scanout())))
    return false;
  if (selection == 3 && display->SupportsYCbCr422() &&
      connector->GetPropertyEnumValue(connector->HDR10Property(4), "YCbCr 4:2:2 10 bits") == 4)
    return limits->first <= 10 && limits->second >= 10;
  const unsigned depth = HDR10Y422ScanoutDepth();
  const unsigned carrier = depth == 8 ? 8 : 12;
  if (!depth || (selection != 2 && !(selection == 3 && depth == 8)))
    return false;
  return limits->first <= carrier && carrier <= limits->second;
}

#ifdef HAVE_DVBRIDGE
ManualHDR10Formats CWinSystemGbmEGLContext::ReadManualHDR10Formats()
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->GetPropertyId("CB1_HDR10_422") ||
      !connector->SupportsProperty("HDR_OUTPUT_METADATA") || !IsHDRDisplay() ||
      !SupportsDVOutputMode(false))
    return {};
  return {HDR10Reference42210Depth() != 0, HDR10Reference42212Depth() != 0, SupportsDVOutputMode()};
}

bool CWinSystemGbmEGLContext::PrepareReference444()
{
  if (!SupportsNativeHDR10Format(4))
    return false;
  const auto packing = HDR10Y444Packing(true);
  if (m_reference444 && m_reference444->Matches(m_nWidth, m_nHeight, 12, packing))
    return true;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;
  auto prepared = CPascalHDR10Scanout::CreatePacked422(
      m_GBM->GetDevice().Get(), *drm, m_nWidth, m_nHeight, 12, packing);
  if (!prepared)
    return false;
  m_reference444 = std::move(prepared);
  return true;
}

CWinSystemGbmEGLContext::NativeLink CWinSystemGbmEGLContext::NativeHDR10Link(
    const VideoPicture* picture) const
{
  if (!picture || !NativeVideoRoute() || picture->hdrType != StreamHdrType::HDR_TYPE_HDR10 ||
      picture->doviSourceInfo.profile || picture->color_transfer != AVCOL_TRC_SMPTE2084 ||
      !GetDisplayHDRCapabilities().SupportsHDR10())
    return NativeLink::Off;
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!connector || !settings || !settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY))
    return NativeLink::Off;

  const auto selection = settings->GetInt("dvbridge.hdr10nativeformat");
  if (!selection)
    return connector->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR") ? NativeLink::Auto : NativeLink::Off;
  if (!SupportsNativeHDR10Format(selection))
    return NativeLink::Unavailable;
  if (selection == 4)
    return NativeLink::Y444_12;
  if (selection == 1)
    return NativeLink::Y444;
  if (selection == 3)
    return HDR10Y422ScanoutDepth() == 8 ? NativeLink::Packed422_10 : NativeLink::Y422_10;
  return HDR10Y422ScanoutDepth() == 8 ? NativeLink::Packed422 : NativeLink::Y422;
}

void CWinSystemGbmEGLContext::TraceHDMI(bool afterFlip)
{
  const auto playback = DVBRIDGE::diagnosticPlayback.load(std::memory_order_relaxed);
  if (!m_hdmiTrace.Pending(playback) || !DVBRIDGE::DiagnosticsEnabled())
    return;

  const auto now = DVBRIDGE::DiagnosticNowMs();
  bool home = false;
  if (!playback && m_hdmiTrace.Stopping())
  {
    if (!afterFlip)
      return;
    const auto* drm = dynamic_cast<const CDRMAtomic*>(m_DRM.get());
    const auto* connector = drm ? drm->GetConnector() : nullptr;
    home = !GuiVideoBusy() && (!connector || !connector->HasPropertyInventory() ||
                               (!drm->IsSDRRestorePending() && !drm->HasPendingCB1Page() &&
                                drm->IsSelectedModeCommitted()));
  }
  const auto phase = m_hdmiTrace.Poll(playback, now, home);
  if (phase == CHDMITrace::Phase::None)
    return;

  m_hdmiTrace.Report(m_DRM.get(), phase, now, m_guiOutput.format, GuiOutputPreference().format);
  if (phase == CHDMITrace::Phase::Home5 || phase == CHDMITrace::Phase::Timeout)
    m_hdmiTrace = {};
}

bool CWinSystemGbmEGLContext::MessagePump()
{
  // Serialize all KMS access on the application thread between frames. The
  // existing timed EDID checks cover drivers without hotplug notification.
  auto* port = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!port)
    return false;
  bool hotplug = false;
#ifdef HAVE_LIBUDEV
  if (m_drmEvents && m_drmEvents->Take(port->GetId()))
  {
    hotplug = true;
    m_videoSinkChanged |= RefreshDisplayInfoForVideo();
    m_checkLink = true;
  }
#endif
  if (DVBRIDGE::DetailedDiagnosticsEnabled())
  {
    // Capture idle GUI incidents too. Coalesce bursts and take one settled
    // snapshot after the last event without touching the playback observer.
    const bool audio = DVBRIDGE::diagnosticAudioPrepared.load() &&
                       DVBRIDGE::diagnosticAudioPrepared.exchange(false);
    if (hotplug || audio || m_settledTraceAt)
    {
      const auto now = DVBRIDGE::DiagnosticNowMs();
      const bool event = hotplug || audio;
      if (event)
        m_settledTraceAt = now + 1000;
      if ((event && now >= m_lastLinkTrace + 100) || now >= m_settledTraceAt)
      {
        const auto phase = hotplug ? CHDMITrace::Phase::Hotplug :
                           audio ? CHDMITrace::Phase::Audio : CHDMITrace::Phase::Settled;
        m_hdmiTrace.Report(m_DRM.get(), phase, now, m_guiOutput.format, GuiOutputPreference().format);
        m_lastLinkTrace = now;
        if (!event)
          m_settledTraceAt = 0;
      }
    }
  }
  if (std::exchange(m_checkLink, false))
  {
    if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
      drm->CheckLinkStatus();
  }
  return false;
}

bool CWinSystemGbmEGLContext::RefreshVideoSink(bool canCheckStop, bool startupEdid, bool playerLed)
{
  using namespace std::chrono_literals;
  if (canCheckStop && CheckStoppedTVLedLink())
    m_lldvEdidRefresh.Set(0ms);
  const bool changed = std::exchange(m_videoSinkChanged, false);
  if (!m_lldvEdidRefresh.IsTimePast())
    return changed;

  const bool recovering = m_tvLedEdidRecovery.Polling(DVBRIDGE::DiagnosticNowMs());
  m_lldvEdidRefresh.Set(startupEdid || recovering ? 100ms : playerLed ? 1000ms : 3000ms);
  m_checkLink = true;
  return RefreshDisplayInfoForVideo() || changed || (startupEdid && GetDisplayInfo());
}

bool CWinSystemGbmEGLContext::CheckStoppedTVLedLink()
{
  if (!m_tvLedEdidRecovery.StopCheckPending())
    return false;
  const auto id = m_tvLedEdidRecovery.TakeStopCheck(DVBRIDGE::DiagnosticNowMs());
  if (!id)
    return false;

  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  return player && !player->IsPlayingVideo() && connector && connector->GetId() == id &&
         connector->GetType() == "HDMI-A" && connector->ReprobeIfDisconnected();
}

bool CWinSystemGbmEGLContext::StageNativeHDR10(bool force)
{
  if (!force && m_nativeLinkRefused)
    return false;
  if (m_nativeLink == NativeLink::Off || (!force && !m_nativeLinkPending))
    return true;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || GetEotf() != KODI::UTILS::Eotf::PQ || !RequeueOutputProperties())
    return false;
  drm->SetColorRangeTransition();
  const bool y44412 = m_nativeLink == NativeLink::Y444_12;
  const bool y444 = y44412 || m_nativeLink == NativeLink::Y444;
  const bool y422Ten = m_nativeLink == NativeLink::Y422_10;
  if (NativeHDR10Yuv())
  {
    const auto type = y444 ? "YUV 4:4:4" : NativePacked422() ? "RGB" : "YUV 4:2:2";
    const auto format = connector->GetPropertyEnumValue("color format", type);
    const auto ycc = connector->GetPropertyEnumValue("Colorspace", "BT2020_YCC");
    const auto bpc = y44412 ? 12 : y444 || y422Ten ? 10 : NativePacked422() ? 8 : 12;
    if (!ycc || !m_nativeHDMIState.CaptureColorPreferences(*drm, DefaultMaxBpc()) ||
        (m_nativeHDMIState.Before("color format") && !format) ||
        !m_nativeHDMIState.Stage(*drm, false, {}, format) ||
        !drm->AddProperty(connector, "max bpc", bpc) ||
        !drm->AddProperty(connector, "Colorspace", *ycc))
      return false;
  }
  const unsigned value = y44412 ? 5 : y422Ten ? 4 : y444 ? 3 : NativeHDR10Yuv() ? 2 : 1;
  const auto* guard = connector->HDR10Property(value);
  if (!drm->AddProperty(connector, guard, value))
    return false;

  if (NativeHDR10Yuv() && !y444)
    drm->RequireNativeHDR10CTAMode();

  if (m_nativeLink == NativeLink::Auto && connector->IsConnected() &&
      connector->HasPropertyInventory())
  {
    const bool hdmi = connector->GetType() == "HDMI-A" ||
                      (connector->GetType() == "DP" &&
                       connector->ReadPropertyValue("CB1_NATIVE_TMDS") == 1);
    // Older Intel HDMI encoders expose only the boolean guard, without a packed 4:2:2 mode.
    const bool boolean = connector->GetRangePropertyLimits(guard) ==
                         std::pair<uint64_t, uint64_t>{0, 1};
    if (hdmi && (boolean || (connector->GetPropertyEnumValue(guard, "Off") == 0 &&
                             connector->GetPropertyEnumValue(guard, "Auto deep color") == 1)))
      drm->AllowNativeHDR10Fallback();
  }
  return true;
}

void CWinSystemGbmEGLContext::CompleteNativeHDR10(bool accepted, bool retryable)
{
  if (!m_nativeLinkPending || m_nativeLinkRefused || m_nativeLink == NativeLink::Off)
    return;
  if (!accepted)
  {
    // The modeset can precede PQ setup or a previous flip can still own the CRTC.
    // Rebuild the same guarded request on the next frame, never relax the depth.
    if (retryable && m_nativeLink == NativeLink::Auto && !m_waitForNativeHDR10Frame)
    {
      m_waitForNativeHDR10Frame = true;
      CLog::Log(LOGINFO, "HDR10 Native: retrying pending Auto output on the next frame");
      if (auto* gui = CServiceBroker::GetGUI())
        gui->GetWindowManager().MarkDirty();
      return;
    }
    CLog::Log(LOGERROR, "HDR10 Native: HDMI mode refused, stopping before a depth downgrade");
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, strings.Get(41310), strings.Get(43913));
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_STOP);
    m_nativeLinkRefused = true;
    return;
  }
  m_nativeLinkPending = false;
  m_waitForNativeHDR10Frame = false;
  m_packedHDR10TenBit = m_nativeLink == NativeLink::Packed422_10;
  CLog::Log(LOGINFO, "HDR10 Native: accepted {}",
            m_nativeLink == NativeLink::Y444_12 ? "YCbCr 4:4:4 12-bit" :
            m_nativeLink == NativeLink::Y444 ? "YCbCr 4:4:4 10-bit" :
            m_nativeLink == NativeLink::Y422_10 ? "YCbCr 4:2:2 10-bit" :
            m_nativeLink == NativeLink::Packed422_10 ? "YCbCr 4:2:2 10-bit packed" :
            NativePacked422() ? "YCbCr 4:2:2 12-bit packed" :
            m_nativeLink == NativeLink::Y422 ? "YCbCr 4:2:2 12-bit" : "Auto");
}
#endif

bool CWinSystemGbmEGLContext::RejectHDR10Reference42212(bool requested, bool y44412)
{
  if (!requested) return false;
#ifdef HAVE_DVBRIDGE
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  // A 4:2:2-only link has no guarded Auto transport to retry.
  if (y44412 || (connector && connector->GetPropertyId("CB1_HDR10_422")))
  {
    // Capture mode must not silently retry with a different wire format.
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, strings.Get(40823), strings.Get(43913));
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_STOP);
    return false;
  }
#endif
  m_hdr10Reference42212Rejected = SDRBT2020OutputKey();
  CLog::Log(LOGWARNING, "CB1 HDR10 Reference: 4:2:2 output refused; retrying Auto");
  return true;
}

bool CWinSystemGbmEGLContext::FloatOutputUsable() const
{
  if (m_floatOutputBlocked || m_renderableType == EGL_OPENGL_BIT || !m_DRM) return false;
  auto* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!plane) return false;
  const auto none = plane->GetPropertyEnumValue("NV_INPUT_COLORSPACE", "None");
  return none && plane->GetPropertyValue("NV_INPUT_COLORSPACE") == none;
}

bool CWinSystemGbmEGLContext::CreateNewWindow(const std::string& name,
                                              bool fullScreen,
                                              RESOLUTION_INFO& res)
{
  if (!m_DRM->CanSetMode(res))
  {
    CLog::Log(LOGERROR, "CWinSystemGbmEGLContext::{} - failed to set DRM mode", __FUNCTION__);
    return false;
  }

  //Notify other subsystems that we change resolution
  OnLostDevice();

  if (!DestroyWindow())
  {
    return false;
  }

  m_DRM->SelectMode(res);

  uint32_t format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);
  std::vector<uint64_t> modifierList = OutputModifiers(format);
  std::vector<uint64_t>* modifiers = &modifierList;

  if (!m_GBM->GetDevice().CreateSurface(res.iWidth, res.iHeight, format, modifiers->data(),
                                        modifiers->size()))
  {
    CLog::Log(LOGERROR, "CWinSystemGbmEGLContext::{} - failed to initialize GBM", __FUNCTION__);
    return false;
  }

  // This check + the reinterpret cast is for security reason, if the user has outdated platform header files which often is the case
  static_assert(sizeof(EGLNativeWindowType) == sizeof(gbm_surface*),
                "Declaration specifier differs in size");

  if (!m_eglContext.CreatePlatformSurface(
          m_GBM->GetDevice().GetSurface().Get(),
          reinterpret_cast<khronos_uintptr_t>(m_GBM->GetDevice().GetSurface().Get())))
  {
    return false;
  }

  if (!m_eglContext.BindContext())
  {
    return false;
  }

  if (!m_eglContext.TrySwapBuffers())
  {
    return false;
  }

  struct gbm_bo* bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
  if (!bo)
  {
    CLog::Log(LOGERROR, "CWinSystemGbmEGLContext::{} - failed to lock front buffer", __FUNCTION__);
    return false;
  }

#if defined(HAS_GBM_MODIFIERS)
  uint64_t modifier = gbm_bo_get_modifier(bo);
#else
  uint64_t modifier = DRM_FORMAT_MOD_LINEAR;
#endif
  // Offscreen has no CRTC and no scanout planes; FindGuiPlane has nothing to
  // assign, so skip the call rather than violate its post-condition that
  // m_gui_plane is set on success.
  if (m_DRM->GetCrtc() && !m_DRM->FindGuiPlane(gbm_bo_get_format(bo), modifier))
  {
    return false;
  }
  m_bFullScreen = fullScreen;
  m_nWidth = res.iWidth;
  m_nHeight = res.iHeight;
  m_fRefreshRate = res.fRefreshRate;
  CLog::Log(LOGDEBUG, "CWinSystemGbmEGLContext::{} - initialized GBM", __FUNCTION__);
  return true;
}

CWinSystemGbmEGLContext::~CWinSystemGbmEGLContext()
{
#ifdef HAVE_DVBRIDGE
  if (m_nativeDVRetirement && m_nativeDVRetirement->GL())
  {
    // RenderSystem and derived GL members have already been destroyed. This
    // final fence covers their commands before the matching context can retire.
    m_nativeDVRetirement->FenceLastUse();
    m_GBM->GetDevice().UseDVOutputLifetime();
    const bool nvidia = UsesNvidiaGbm();
    CDVWindowRetirement::Resources resources;
    resources.gbm = std::shared_ptr<CGBMUtils>(std::move(m_GBM));
    resources.drm = std::move(m_DRM);
    resources.vaapi = std::shared_ptr<CVaapiProxy>(std::move(m_vaapiProxy));
    resources.fence = std::shared_ptr<KODI::UTILS::EGL::CEGLFence>(std::move(m_eglFence));
    resources.properties = std::move(m_nativeDVProperties);
    if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(
            std::static_pointer_cast<CDRMUtils>(resources.drm));
        drm && drm->HasPendingCB1Page())
    {
      auto* gbm = static_cast<CGBMUtils*>(resources.gbm.get());
      resources.completeDisplay = [drm,gbm] {
        if (!drm->HasPendingCB1Page()) return true;
        if (!drm->CompleteCB1Page()) return false;
        gbm->GetDevice().GetSurface().CompleteTransactionalBuffer(true);
        return true;
      };
    }
    const auto egl = m_eglContext.RetainForRetirement();
    if (nvidia)
    {
      auto* gbm = static_cast<CGBMUtils*>(resources.gbm.get());
      resources.releaseDisplayBuffers = [gbm] {
        gbm->ReleaseSurfaceBuffers(true);
        gbm->ReleaseSurfaceBuffers();
      };
    }
    CDVWindowRetirement::Keep(std::move(m_nativeDVRetirement),egl,std::move(resources));
    return;
  }
#endif
  // The GBM base is destroyed before the EGL base. Finalize while both are alive.
  if (UsesNvidiaGbm() && !DestroyNvidiaWindowSystem())
  {
    CLog::LogF(LOGERROR, "Failed to retire the NVIDIA EGL window");
    // There is no caller to retry during destruction. Try the remaining
    // EGL cleanup here, while the native windows and their device still exist.
    m_GBM->ReleaseSurfaceBuffers(true);
    m_GBM->ReleaseSurfaceBuffers();
    m_eglContext.Destroy();
  }
}

bool CWinSystemGbmEGLContext::UsesNvidiaGbm() const
{
  return m_GBM && m_DRM && m_DRM->HasQuirk(QUIRK_NVIDIA_EGL_GBM);
}

bool CWinSystemGbmEGLContext::DestroyOutputSurface()
{
  if (UsesNvidiaGbm())
    return m_eglContext.DestroySurfaceAfterRelease([this] { m_GBM->ReleaseSurfaceBuffers(); });
  m_eglContext.DestroySurface();
  return true;
}

bool CWinSystemGbmEGLContext::DestroyNvidiaWindowSystem()
{
  return m_eglContext.DestroyAfterRelease([this] {
    m_GBM->ReleaseSurfaceBuffers(true);
    m_GBM->ReleaseSurfaceBuffers();
  });
}

bool CWinSystemGbmEGLContext::DestroyWindow()
{
#ifdef HAVE_DVBRIDGE
  if (!LeaveGuiOutputForModeset())
    return false;
#endif
  if (!DestroyOutputSurface())
    return false;

  CLog::Log(LOGDEBUG, "CWinSystemGbmEGLContext::{} - deinitialized GBM", __FUNCTION__);
  return true;
}

std::vector<uint64_t> CWinSystemGbmEGLContext::OutputModifiers(uint32_t format)
{
  std::vector<uint64_t> modifiers = {DRM_FORMAT_MOD_LINEAR};
  for (const auto& output : m_DRM->GetOutputFormats())
    if (output.drm == format && output.active)
    {
      modifiers = output.modifiers;
      break;
    }
#ifdef AMD_FMT_MOD_DCC_SHIFT
  const auto mode = m_DRM->GetCurrentMode();
  if (mode.dwFlags & (D3DPRESENTFLAG_MODE3DTB | D3DPRESENTFLAG_MODE3DSBS))
  {
    std::erase_if(modifiers, [](uint64_t mod) {
      return IS_AMD_FMT_MOD(mod) && AMD_FMT_MOD_GET(DCC, mod);
    });
    if (modifiers.empty()) modifiers.push_back(DRM_FORMAT_MOD_LINEAR);
  }
#endif
  return modifiers;
}

bool CWinSystemGbmEGLContext::UsesSDRScanout(const VideoPicture* picture) const
{
  if (!picture)
    return false;

#ifdef HAVE_DVBRIDGE
  // Configure runs before the first import can select the SDR converter.
  // Only a known non-PQ sink rules out native HDR10 at this point.
  if (picture->hdrType == StreamHdrType::HDR_TYPE_HDR10 &&
      picture->color_transfer == AVCOL_TRC_SMPTE2084 && !picture->doviSourceInfo.profile)
    return NativeVideoRoute() && GetDisplayInfo() && !GetDisplayHDRCapabilities().SupportsHDR10();
#endif

  return picture->hdrType == StreamHdrType::HDR_TYPE_NONE &&
         picture->color_transfer != AVCOL_TRC_SMPTE2084 &&
         picture->color_transfer != AVCOL_TRC_ARIB_STD_B67;
}

int CWinSystemGbmEGLContext::VideoOutputBitDepth(const VideoPicture* picture) const
{
  if (UsesSDRScanout(picture))
  {
    // Decoding precision does not select the SDR HDMI surface.
    const bool wide = WantsNativeSDRBT2020(picture) && NativeSDRBT2020Colorspace();
    return m_nativeSDRDeepSurfaceBlocked ? 8 : SDRScanoutDepth(wide);
  }
  return picture ? picture->colorBits : 8;
}

#ifdef HAVE_DVBRIDGE
GuiOutputDisplay CWinSystemGbmEGLContext::GuiDisplay() const
{
  const auto [connector, edid] = GuiConnectorEpoch();
  const auto* mode = m_DRM ? m_DRM->GetSelectedMode() : nullptr;
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto profiles = component ? component->GetProfileManager() : nullptr;
  if (!mode || !connector || !profiles)
    return {};
  return {connector, edid,
          {mode->clock, mode->hdisplay, mode->hsync_start, mode->hsync_end, mode->htotal,
           mode->vdisplay, mode->vsync_start, mode->vsync_end, mode->vtotal, mode->vscan, mode->flags},
          static_cast<unsigned>(profiles->GetCurrentProfileId())};
}

bool CWinSystemGbmEGLContext::GuiVideoBusy() const
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return VideoOwnsOutput() || (player && player->OwnsVideoOutput());
}

GuiOutputChoice CWinSystemGbmEGLContext::GuiOutputPreference() const
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const GuiOutputChoice choice{static_cast<GuiOutputFormat>(settings->GetInt(GUI_OUTPUT_FORMAT)),
                               static_cast<unsigned>(settings->GetInt(GUI_OUTPUT_WHITE))};
  return CGuiOutputState::Valid(choice) ? choice : GuiOutputChoice{};
}

bool CWinSystemGbmEGLContext::GuiHDRFloatUsable() const
{
  // NVIDIA GBM may expose FP16 as its only deep EGL window surface.
  if (!m_guiFloatVisual || !FloatOutputUsable())
    return false;
  const auto* plane = m_DRM->GetGuiPlane();
  return plane && plane->SupportsFormat(DRM_FORMAT_ABGR16161616F);
}

const char* CWinSystemGbmEGLContext::GuiOutputUnavailable(GuiOutputFormat format) const
{
  if (format == GuiOutputFormat::SDR)
    return nullptr;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected() || !drm->IsSelectedModeCommitted())
    return "gui-output-display-unavailable";
  const auto settings = CServiceBroker::GetSettingsComponent();
  if (!settings || !settings->GetSettings()->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY))
    return "gui-output-hdr-disabled";
  const auto dirty = settings->GetAdvancedSettings()->m_guiAlgorithmDirtyRegions;
  if (dirty != DIRTYREGION_SOLVER_FILL_VIEWPORT_ALWAYS &&
      dirty != DIRTYREGION_SOLVER_FILL_VIEWPORT_ON_CHANGE)
    return "gui-output-partial-redraw";
  if (format == GuiOutputFormat::TVLed)
  {
    const auto* mode = drm->GetSelectedMode();
    const auto* info = GetDisplayInfo();
    const double rate = mode && mode->htotal && mode->vtotal ?
        mode->clock * 1000.0 / mode->htotal / mode->vtotal : 0;
    if (!mode || !info || !SupportsNativeDVOutput() ||
        mode->hdisplay != m_nWidth || mode->vdisplay != m_nHeight ||
        (mode->vdisplay >= 2160 && rate > 30.01 && !info->GetDolbyVisionCaps().supports_2160p60) ||
        (CDVBridgeState::GetBackend(*connector) == CDVBridgeState::Backend::KERNEL &&
         drm->GetDVTransportMode() != mode))
      return "gui-output-tv-led-unsupported";
    return nullptr;
  }
  if (IsGuiPlayerLed(format))
  {
    const bool packed12 = format == GuiOutputFormat::PlayerLedPacked12;
    const auto status = GetLldvConnectorStatus();
    if (status.display.status != DVBRIDGE::LldvEdidStatus::Ready || !status.driverFormats)
      return "gui-output-lldv-unsupported";
    if (!status.currentTiming || !status.timingCommitted)
      return "gui-output-lldv-timing";
    if (m_nWidth != 3840 || m_nHeight != 2160 ||
        !DVBRIDGE::SelectGuiLldvTransport(status, packed12).connectorId)
      return packed12 ? "gui-output-unavailable" : "gui-output-lldv-unsupported";
    return nullptr;
  }
  if (!GuiHDR10SignalSupported(m_guiDolbyState.Before("max bpc")) ||
      (!HasLldvRgb10Scanout() && !GuiHDRFloatUsable()))
    return "gui-output-hdr10-unsupported";
  return nullptr;
}

void CWinSystemGbmEGLContext::RedrawGuiOutput()
{
  if (auto* gui = CServiceBroker::GetGUI())
    gui->GetWindowManager().MarkDirty();
}

void CWinSystemGbmEGLContext::TickGuiOutput()
{
  if (!m_guiOutputState.Trial())
    return;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (m_guiOutputState.Tick(GuiDisplay(), player ? player->PlaybackOpenSerial() : 0,
                            GuiVideoBusy(), CGuiOutputState::Clock::now()))
  {
    m_guiOutputPresented.Set();
    RedrawGuiOutput();
  }
}

const char* CWinSystemGbmEGLContext::PreviewGuiOutput(GuiOutputChoice choice)
{
  TickGuiOutput();
  if (!CGuiOutputState::Valid(choice))
    return "invalid-setting-value";
  if (GuiVideoBusy())
    return "stop-playback-to-change-display";
  if (const auto* reason = GuiOutputUnavailable(choice.format))
    return reason;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!m_guiOutputState.Start(choice, GuiDisplay(), player ? player->PlaybackOpenSerial() : 0,
                              CGuiOutputState::Clock::now()))
    return "gui-output-preview-busy";
  m_guiOutputPresented.Reset();
  m_guiOutputRejected.reset();
  m_guiSDRRestoreFailures = 0;
  RedrawGuiOutput();
  return nullptr;
}

bool CWinSystemGbmEGLContext::FinishGuiOutput(uint32_t token, bool keep)
{
  TickGuiOutput();
  const auto preview = m_guiOutputState.Trial();
  if (!preview || (keep && GuiOutputUnavailable(preview->choice.format)) ||
      !m_guiOutputState.Finish(token, keep))
    return false;
  m_guiOutputPresented.Set();
  if (keep)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const auto previous = GuiOutputPreference();
    if (!settings->SetInt(GUI_OUTPUT_FORMAT, static_cast<int>(preview->choice.format)) ||
        !settings->SetInt(GUI_OUTPUT_WHITE, preview->choice.whiteNits) || !settings->Save())
    {
      settings->SetInt(GUI_OUTPUT_FORMAT, static_cast<int>(previous.format));
      settings->SetInt(GUI_OUTPUT_WHITE, previous.whiteNits);
      RedrawGuiOutput();
      return false;
    }
  }
  RedrawGuiOutput();
  return true;
}

void CWinSystemGbmEGLContext::RejectGuiOutput(GuiOutputChoice choice, GuiOutputDisplay display)
{
  CLog::Log(LOGWARNING, "CB1 GUI output {} rejected; preserving the accepted scanout",
            static_cast<int>(choice.format));
  CompleteDVOutputSurface(false);
  if (m_guiOutput.format == GuiOutputFormat::SDR)
    m_guiOutputPicture.Reset();
  else if (IsGuiPlayerLed(choice.format))
    m_guiOutputPicture.ReleasePlayerLed();
  if (choice.format == GuiOutputFormat::SDR && m_guiOutput.format != GuiOutputFormat::SDR)
    ++m_guiSDRRestoreFailures;
  else
    m_guiOutputRejected = std::pair{display, choice};
  if (const auto& preview = m_guiOutputState.Trial())
    m_guiOutputState.Finish(preview->token, false);
  m_guiOutputPresented.Set();
  RedrawGuiOutput();
}

void CWinSystemGbmEGLContext::SuspendGuiOutput()
{
  if (m_guiOutputFrame && HasPendingDVOutputSurface())
    CompleteDVOutputSurface(false);
  m_guiOutputFrame.reset();
  if (const auto& preview = m_guiOutputState.Trial())
    m_guiOutputState.Finish(preview->token, false);
  m_guiOutputPresented.Set();
  m_guiOutput = {};
  m_guiOutputDisplay = {};
  m_guiSDRRestoreFailures = 0;
}

bool CWinSystemGbmEGLContext::GuiDolbyMatchesConnector() const
{
  if (!m_guiDolbyState.Captured())
    return false;

  auto* drm = dynamic_cast<CDRMAtomic*>(m_DRM.get());
  const auto [connector, edid] = GuiConnectorEpoch();
  return connector && connector == m_guiOutputDisplay.connector && edid == m_guiOutputDisplay.edid &&
         drm && m_guiDolbyState.Owns(*drm);
}

bool CWinSystemGbmEGLContext::RetireGuiDolbyTransport()
{
  if (m_guiDolbyState.Captured())
  {
    const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    auto* connector = drm ? drm->GetConnector() : nullptr;
    if (!connector || !m_guiDolbyState.Owns(*drm) ||
        *connector->GetConnectorId() != m_guiOutputDisplay.connector)
      m_guiDolbyState.Restored();
    else
    {
      const bool ready = m_guiOutputPicture.RestoreSDR(m_nWidth, m_nHeight) &&
                         m_eglContext.TrySwapBuffers();
      auto& surface = m_GBM->GetDevice().GetSurface();
      auto* bo = ready ? surface.LockTransactionalBuffer() : nullptr;
      if (!bo)
        return false;
      const bool accepted = FlipDVBridgePage(m_guiDolbyState, true, false, false, bo, 0,
          [&drm] {
            drm->StageHDR10Plus(std::nullopt, 0);
            return true;
          });
      if (!accepted)
        return false;
      DeferConnectorPreferences();
    }
  }
  return true;
}

bool CWinSystemGbmEGLContext::LeaveGuiOutputForModeset()
{
  if (m_guiOutputFrame && HasPendingDVOutputSurface() && !CompleteDVOutputSurface(false))
    return false;
  if (!RetireGuiDolbyTransport())
    return false;
  if (m_guiOutput.format != GuiOutputFormat::SDR || m_guiOutputFrame)
    m_guiOutputPicture.Reset();
  if (m_guiOutput.format != GuiOutputFormat::SDR)
  {
    const bool hdr = m_guiOutput.format == GuiOutputFormat::HDR10;
    SuspendGuiOutput();
    if (hdr)
      DetachGuiHDR10();
  }
  else if (m_guiOutputState.Trial() || m_guiOutputFrame)
    SuspendGuiOutput();
  return true;
}

void CWinSystemGbmEGLContext::PrepareGuiOutput(bool gles)
{
  TraceHDMI(false);
  TickGuiOutput();
  if (GuiVideoBusy())
  {
    if (m_guiDolbyState.Captured())
      LeaveGuiOutputForModeset();
    return;
  }
  const auto& preview = m_guiOutputState.Trial();
  auto choice = CGuiOutputState::Normalize(preview ? preview->choice : GuiOutputPreference());
  if (!preview && choice.format == GuiOutputFormat::SDR &&
      m_guiOutput.format == GuiOutputFormat::SDR)
    return;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->IsActive() || drm->HasPendingCB1Page() || HasPendingDVOutputSurface())
    return;
  if (!drm->IsSelectedModeCommitted() || drm->IsSDRRestorePending())
  {
    LeaveGuiOutputForModeset();
    return;
  }

  const auto display = GuiDisplay();
  if (!display)
    return;
  if (m_guiDolbyState.Captured() && display != m_guiOutputDisplay)
  {
    if (LeaveGuiOutputForModeset())
      RedrawGuiOutput();
    return;
  }
  if (m_guiOutputRejected == std::pair{display, choice} ||
      ((choice != m_guiOutput || display != m_guiOutputDisplay) && GuiOutputUnavailable(choice.format)))
    choice = {};
  if (choice.format == GuiOutputFormat::SDR && m_guiSDRRestoreFailures >= 2 &&
      display == m_guiOutputDisplay)
    choice = m_guiOutput; // Keep a responsive menu in the last coherent mode.
  if (m_guiDolbyState.Captured() &&
      ((choice.format == GuiOutputFormat::TVLed && IsGuiPlayerLed(m_guiOutput.format)) ||
       (IsGuiPlayerLed(choice.format) && m_guiOutput.format == GuiOutputFormat::TVLed)))
  {
    if (!RetireGuiDolbyTransport())
    {
      RejectGuiOutput(choice, display);
      return;
    }
    m_guiOutputPicture.ReleasePlayerLed();
    m_guiOutput = {};
  }
  m_guiLldvFrame = {};
  if (IsGuiPlayerLed(choice.format))
  {
    const auto status = GetLldvConnectorStatus();
    m_guiLldvFrame = DVBRIDGE::SelectGuiLldvTransport(
        status, choice.format == GuiOutputFormat::PlayerLedPacked12);
    if (!m_guiLldvFrame.connectorId)
    {
      RejectGuiOutput(choice, display);
      return;
    }
    m_guiLldvPeak = status.display.peak;
  }
  const bool changed = choice != m_guiOutput || display != m_guiOutputDisplay;
  if (choice.format == GuiOutputFormat::SDR && m_guiOutput.format == GuiOutputFormat::SDR)
  {
    // Switching to SDR from an SDR fallback needs no DRM change.
    if (preview && preview->choice.format == GuiOutputFormat::SDR)
    {
      m_guiOutputState.Presented(choice, CGuiOutputState::Clock::now());
      m_guiOutputPresented.Set();
    }
    return;
  }
  m_guiOutputFrame = choice;
  m_guiOutputFrameDisplay = display;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  m_guiOutputOpening = player ? player->PlaybackOpenSerial() : 0;
  if (!changed)
    return;
  UseDVOutputSurfaceTransaction(true);
  // If restoring SDR at 8 bits was refused, clear the HDR packet on the
  // already-accepted surface. SDR pixels can be carried by a 10-bit buffer.
  const int depth = IsGuiPlayerLed(choice.format) ? m_guiLldvFrame.rgbScanoutBits :
      choice.format == GuiOutputFormat::HDR10 ? 10 :
      (m_guiSDRRestoreFailures == 1 && display == m_guiOutputDisplay ? GetOutputBitDepth() : 8);
  const bool prepared = (choice.format == GuiOutputFormat::SDR || m_guiOutputPicture.Prepare(gles)) &&
                        SetVideoOutputDepth(nullptr, depth) &&
                        (GetOutputBitDepth() == depth ||
                         (choice.format == GuiOutputFormat::HDR10 && HasFloatOutput() &&
                          GuiHDRFloatUsable()));
  UseDVOutputSurfaceTransaction(false);
  if (!prepared)
  {
    m_guiOutputFrame.reset();
    RejectGuiOutput(choice, display);
    return;
  }
  RedrawGuiOutput();
}

bool CWinSystemGbmEGLContext::PresentGuiOutput(bool rendered, bool videoLayer)
{
  // Query the same owner used to draw the GUI before consuming the frame.
  const bool limited = m_guiOutputFrame &&
      (m_guiDolbyState.Captured() ? m_guiDolbyLimited : UseLimitedColor());
  const auto choice = std::exchange(m_guiOutputFrame, std::nullopt);
  if (!choice)
  {
    if (videoLayer)
    {
      return !LeaveGuiOutputForModeset();
    }
    if (m_guiOutput.format == GuiOutputFormat::SDR)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return true;
  }
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (videoLayer || GuiVideoBusy() || (player && player->PlaybackOpenSerial() != m_guiOutputOpening))
  {
    CompleteDVOutputSurface(false);
    return true;
  }
  if (!rendered)
  {
    if (HasPendingDVOutputSurface())
    {
      CompleteDVOutputSurface(false);
      RedrawGuiOutput();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return true;
  }

  const auto display = GuiDisplay();
  if (display != m_guiOutputFrameDisplay)
  {
    CompleteDVOutputSurface(false);
    TickGuiOutput();
    RedrawGuiOutput();
    return true;
  }
  const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
  const bool hdr = choice->format == GuiOutputFormat::HDR10;
  const bool tvLed = choice->format == GuiOutputFormat::TVLed;
  const bool playerLed = IsGuiPlayerLed(choice->format);
  const bool dolby = tvLed || playerLed;
  const bool needsCapture = dolby && !m_guiDolbyState.Captured();
  const bool restoring = !dolby && m_guiDolbyState.Captured();
  const bool changed = *choice != m_guiOutput || display != m_guiOutputDisplay;
  const bool leavingHDR = m_guiOutput.format == GuiOutputFormat::HDR10 && !hdr;
  const bool stageHDR = changed && (hdr || (leavingHDR && !dolby));
  NativeCurveHDR packet;
  if (needsCapture)
    m_guiDolbyLimited = limited;
  const auto* info = needsCapture ? GetDisplayInfo() : nullptr;
  const bool transport = !needsCapture || (info && !GuiOutputUnavailable(choice->format) &&
      (playerLed ? m_guiDolbyState.CapturePlayerLed(*drm) :
                   m_guiDolbyState.Capture(*drm, 0, info->GetDolbyVisionCaps().legacy_vsif)));
  std::optional<uint64_t> colorspace;
  const auto stageGuiDestination = [&] {
    if (stageHDR)
      colorspace = StageGuiHDR10(hdr, choice->whiteNits, packet);
    if (tvLed || restoring)
      drm->StageHDR10Plus(std::nullopt, 0);
    if (needsCapture)
      drm->AllowModeset();
    return !stageHDR || colorspace.has_value();
  };
  const bool encoded = transport &&
      (!hdr || m_guiOutputPicture.Render(m_nWidth, m_nHeight, choice->whiteNits, limited,
                                          HasFloatOutput())) &&
      (!tvLed || m_guiOutputPicture.RenderTVLed(m_nWidth, m_nHeight, choice->whiteNits, limited)) &&
      (!playerLed || m_guiOutputPicture.RenderPlayerLed(m_nWidth, m_nHeight, choice->whiteNits,
          limited, m_guiLldvPeak, m_guiLldvFrame.rgbScanoutBits,
          DVBRIDGE::LldvUses10Bits(m_guiLldvFrame.format) ? 10 : 12));
  auto& surface = m_GBM->GetDevice().GetSurface();
  auto* bo = encoded && m_eglContext.TrySwapBuffers() ? surface.LockTransactionalBuffer() : nullptr;
  bool accepted;
  if (bo && playerLed)
    accepted = FlipPlayerLedPage(m_guiDolbyState, m_guiLldvFrame, false, bo, {}, true);
  else if (bo && (tvLed || restoring))
    accepted = FlipDVBridgePage(m_guiDolbyState, restoring, false, false, bo, 0, stageGuiDestination);
  else
  {
    accepted = drm->FlipPageTransactional(bo && stageGuiDestination() ? bo : nullptr);
    surface.CompleteTransactionalBuffer(accepted);
  }
  if (!accepted)
  {
    if (needsCapture)
      m_guiDolbyState.Restored();
    RejectGuiOutput(*choice, display);
    return true;
  }
  surface.EndTransactionalMode();
  const bool surfaceAccepted = CompleteDVOutputSurface(true);
  if (stageHDR)
    CompleteGuiHDR10(hdr, *colorspace, packet);
  else if (leavingHDR)
    DetachGuiHDR10();
  if (restoring)
  {
    m_guiOutputPicture.ReleasePlayerLed();
    DeferConnectorPreferences();
  }
  m_guiOutput = *choice;
  m_guiOutputDisplay = display;
  if (!surfaceAccepted)
  {
    if (const auto& preview = m_guiOutputState.Trial())
      m_guiOutputState.Finish(preview->token, false);
    m_guiOutputPresented.Set();
    RedrawGuiOutput();
    return true;
  }
  if (choice->format == GuiOutputFormat::SDR)
  {
    m_guiOutputPicture.Reset();
    m_guiSDRRestoreFailures = 0;
  }
  m_guiOutputState.Presented(*choice, CGuiOutputState::Clock::now());
  if (m_guiOutputState.Trial() && m_guiOutputState.Trial()->presented)
    m_guiOutputPresented.Set();
  return true;
}
#endif

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbmEGLContext::SetHDR(const VideoPicture* picture)
{
  if (picture && !LeaveGuiOutputForModeset())
    return false;
  return CWinSystemGbm::SetHDR(picture);
}

void CWinSystemGbmEGLContext::SetColorimetry(const VideoPicture* picture, bool nativeSDRShader)
{
  if (picture && !LeaveGuiOutputForModeset())
    return;
  CWinSystemGbm::SetColorimetry(picture, nativeSDRShader);
}
#endif

bool CWinSystemGbmEGLContext::SetVideoOutput(const VideoPicture* videoPicture)
{
#ifdef HAVE_DVBRIDGE
  m_videoTiming.Reset();
  m_videoTimingFence.reset();
  if (videoPicture && !LeaveGuiOutputForModeset())
    return false;
  const auto next = NativeHDR10Link(videoPicture);
  if (next == NativeLink::Unavailable)
  {
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, strings.Get(41310), strings.Get(43913));
    return false;
  }
  m_priorNativeLink = m_nativeLink;
  m_nativeLink = next;
  if (!SetVideoOutputDepth(videoPicture))
  {
    if (next != NativeLink::Off)
      CLog::Log(LOGERROR, "HDR10 Native: rejected scanout for mode {}", static_cast<int>(next));
    m_nativeLink = m_priorNativeLink;
    return false;
  }
  if (!NativePacked422() && !m_dvSurfacePending)
    m_packedHDR.reset();
  m_nativeLinkPending = next != NativeLink::Off;
  if (!m_nativeLinkPending)
    m_packedHDR10TenBit = false;
  m_nativeLinkRefused = false;
  m_waitForNativeHDR10Frame = false;
  if (m_priorNativeLink != NativeLink::Off && next != m_priorNativeLink)
  {
    auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    if (!drm || (m_nativeHDMIState.Captured() && !m_nativeHDMIState.Stage(*drm, true)) ||
        !drm->RestoreHDR10Guard(0))
      return false;
    m_nativeHDMIState.Restored();
    drm->SetColorRangeTransition();
  }
  return true;
#else
  return SetVideoOutputDepth(videoPicture);
#endif
}

bool CWinSystemGbmEGLContext::SetVideoOutputDepth(const VideoPicture* videoPicture,
                                                 std::optional<int> depth)
{
  if (!m_dvOutputSurface && !videoPicture)
  {
    m_floatOutputBlocked = false;
    m_nativeSDRDeepSurfaceBlocked = false;
    m_sdrHDMIRejected.reset();
    m_floatOutputPicture.reset();
  }
  else if (!m_dvOutputSurface && videoPicture && FloatOutputUsable() &&
           videoPicture != m_floatOutputPicture.get())
  {
    m_floatOutputPicture = std::make_unique<VideoPicture>();
    m_floatOutputPicture->SetParams(*videoPicture);
  }
  if (m_dvOutputSurface)
  {
    if (m_dvSurfacePending || !m_eglContext.BeginOutputSurface()) return false;
    m_dvSurfacePending = true;
    m_priorOutputVideo = m_DRM->GetVideoPlane() != nullptr;
    m_priorOutputPlane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
    if (m_priorOutputPlane)
    {
      m_priorOutputFormat = m_priorOutputPlane->GetFormat();
      m_priorOutputModifier = m_priorOutputPlane->GetModifier();
    }
  }
  const int requestedDepth = depth ? *depth : VideoOutputBitDepth(videoPicture);
  const bool nativeDeepSDR = !m_dvOutputSurface && !m_nativeSDRDeepSurfaceBlocked &&
                             requestedDepth == 10 && UsesSDRScanout(videoPicture);
  const auto reject = [this,videoPicture,nativeDeepSDR]() {
    if (m_dvOutputSurface) RejectDVOutputSurface();
    else if (nativeDeepSDR && !m_nativeSDRDeepSurfaceBlocked)
    {
      m_nativeSDRDeepSurfaceBlocked = true;
      RejectSDRHDMIFormat(SDRHDMIOutputFormat(WantsNativeSDRBT2020(videoPicture)));
      return SetVideoOutputDepth(videoPicture);
    }
    else if (HasFloatOutput() && !m_floatOutputBlocked)
    {
      m_floatOutputBlocked = true;
      return SetVideoOutputDepth(videoPicture);
    }
    return false;
  };
  // Override: the base only flips the gui/video plane role. On EGL
  // backends we additionally rebuild the GBM and EGL output surface
  // to a wider format (e.g. AR24 -> AR30) when the video needs more
  // than 8-bit through the single output plane, then chain to the
  // base so plane-role tracking sees the new format. EGL context survives
  // across the rebuild, no shader-rebuild. The next flip forces a modeset
  // when needed (amdgpu), on other drivers it is a fast flip."
  int bitDepth = !m_dvOutputSurface && m_floatOutputBlocked ?
      8 : requestedDepth;

  // Pick an EGL config matching the target bit depth, then rebuild
  // the surface only if that pick changed the native visual ID.
  const auto currentConfig = m_eglContext.GetEGLConfig();
  uint32_t currentFormat = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);

  bool separateScanout = false;
#ifdef HAVE_DVBRIDGE
  if (m_nativeLink != NativeLink::Off)
  {
    bitDepth = m_nativeLink == NativeLink::Y422 ? 16 : 10;
    if (UsesPacked422())
    {
      const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      if (!drm || !ChooseEGLConfig(m_renderableType, 8))
        return reject();
      CLog::Log(LOGINFO, "HDR10 Native: packed output {}x{}", m_nWidth, m_nHeight);
      const unsigned bits = m_nativeLink == NativeLink::Packed422_10 ? 10 : 12;
      const auto packing = m_nativeLink == NativeLink::Y444_12 ? HDR10Y444Packing(false) : HDR10Packing::Y422;
      if (!m_packedHDR || !m_packedHDR->Matches(m_nWidth, m_nHeight, bits, packing))
      {
        auto prepared = CPascalHDR10Scanout::CreatePacked422(
            m_GBM->GetDevice().Get(), *drm, m_nWidth, m_nHeight, bits, packing);
        if (!prepared)
          return reject();
        m_packedHDR = std::move(prepared);
      }
      separateScanout = true;
    }
  }
#endif
  bool chosen = separateScanout || ChooseEGLConfig(m_renderableType, bitDepth);
  if (!chosen && nativeDeepSDR)
  {
    m_nativeSDRDeepSurfaceBlocked = true;
    RejectSDRHDMIFormat(SDRHDMIOutputFormat(WantsNativeSDRBT2020(videoPicture)));
    bitDepth = 8;
    chosen = ChooseEGLConfig(m_renderableType, bitDepth);
  }
  if (!chosen)
  {
    separateScanout = !depth && bitDepth >= 10 && !(m_dvOutputSurface && bitDepth == 16) &&
        PrepareHDR10Scanout(videoPicture);
    if (!separateScanout)
    {
      CLog::LogF(LOGERROR, "failed to choose EGL config for {}-bit", bitDepth);
      return reject();
    }
  }

  uint32_t format = m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID);

  if (format != currentFormat)
  {
    if (!m_dvOutputSurface && !DestroyOutputSurface())
    {
      m_eglContext.RestoreEGLConfig(currentConfig);
      return false;
    }

    auto modifierList = OutputModifiers(format);
    auto* modifiers = &modifierList;

    if (!m_GBM->GetDevice().CreateSurface(m_nWidth, m_nHeight, format, modifiers->data(),
                                          modifiers->size(),m_dvOutputSurface))
    {
      CLog::LogF(LOGERROR, "failed to create GBM surface");
      return reject();
    }

    auto* nativeSurface = m_GBM->GetDevice().GetSurface().Get();
    const bool created = m_dvOutputSurface ?
        m_eglContext.StageOutputSurface(nativeSurface,reinterpret_cast<khronos_uintptr_t>(nativeSurface)) :
        m_eglContext.CreatePlatformSurface(nativeSurface,reinterpret_cast<khronos_uintptr_t>(nativeSurface));
    if (!created)
    {
      return reject();
    }

    if (!m_eglContext.BindContext())
    {
      return reject();
    }

    if (!m_eglContext.TrySwapBuffers())
    {
      return reject();
    }

    CLog::LogF(LOGINFO, "Output surface recreated at {}-bit", bitDepth);

    // amdgpu disables the CRTC when RMFB removes a still-bound FB during
    // surface destroy (primary-plane invariant). Force a full modeset on
    // the next commit to re-enable the CRTC. No-op on drivers without the
    // quirk (Intel, RPi, etc.) so they keep the fast-flip path.
    if (m_DRM->HasQuirk(KODI::WINDOWING::GBM::QUIRK_NEEDSPRIMARY))
      m_DRM->SetActive(true);

    // The chained base reads the active plane's cached format and
    // modifier to decide which DRM plane satisfies the new role.
    // After a surface rebuild that cache is stale, so refresh it from
    // the new GBM front buffer (made available by TrySwapBuffers above)
    // before chaining.
    if (auto* plane = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane())
    {
      if (struct gbm_bo* bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get())
      {
        plane->SetFormat(gbm_bo_get_format(bo));
#if defined(HAS_GBM_MODIFIERS)
        plane->SetModifier(gbm_bo_get_modifier(bo));
#else
        plane->SetModifier(DRM_FORMAT_MOD_LINEAR);
#endif
      }
    }
  }

  // Chain to base for the fine-plane part: routes through FindVideoPlane
  // if videoPicture set or FindGuiPlane if videoPicture was nullptr, using
  // the now-current cached format/modifier on the active plane.
  const bool routed = CWinSystemGbm::SetVideoOutput(videoPicture);
  if (!routed) return reject();
  if (!m_dvOutputSurface && HasFloatOutput())
  {
    auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
    if (!drm || !drm->TestFramebuffer(m_GBM->GetDevice().GetSurface().GetLockedFrontBuffer()))
      return reject();
  }
  // No new drawable exists when only a same-format policy value changes.
  if (m_dvOutputSurface && format == currentFormat && !separateScanout &&
      !RetainHDR10ScanoutOnTransition())
    return CompleteDVOutputSurface(true);
  return true;
}

void CWinSystemGbmEGLContext::CheckFloatOutput(bool accepted)
{
  if (accepted || !HasFloatOutput()) return;
#ifdef HAVE_DVBRIDGE
  // Native admission owns this rejection, including its single retry budget.
  if (m_nativeLinkPending)
    return;
#endif
  m_floatOutputBlocked = true;
  if (m_floatOutputPicture && SetVideoOutput(m_floatOutputPicture.get()))
    RequeueOutputProperties();
}

bool CWinSystemGbmEGLContext::CompleteDVOutputSurface(bool submitted)
{
  if (!m_dvSurfacePending) return true;
#ifdef HAVE_DVBRIDGE
  if (!submitted)
  {
    m_nativeLink = m_priorNativeLink;
    m_nativeLinkPending = m_nativeLink != NativeLink::Off;
    m_nativeLinkRefused = false;
    m_waitForNativeHDR10Frame = false;
  }
  if (!NativePacked422())
    m_packedHDR.reset();
#endif
  // NVIDIA's GBM release callback still uses the EGL drawable's stream.
  // Rebind first on rollback, then release the discarded drawable's buffers
  // before EGL destroys it. GBM keeps the native window alive until after EGL.
  std::function<void()> releaseBuffers;
  if (UsesNvidiaGbm())
    releaseBuffers = [this, submitted] { m_GBM->ReleaseSurfaceBuffers(submitted); };
  if (!m_eglContext.CompleteOutputSurface(submitted, releaseBuffers))
    return false;
  m_GBM->GetDevice().CompleteOutputSurface(submitted);
  if (!submitted && m_priorOutputPlane)
  {
    m_priorOutputPlane->SetFormat(m_priorOutputFormat);
    m_priorOutputPlane->SetModifier(m_priorOutputModifier);
    const bool restored = m_priorOutputVideo ?
        m_DRM->FindVideoPlane(m_priorOutputFormat,m_priorOutputModifier) :
        m_DRM->FindGuiPlane(m_priorOutputFormat,m_priorOutputModifier);
    if (!restored) return false;
  }
  m_dvSurfacePending = false;
  m_priorOutputPlane = nullptr;
  return true;
}

bool CWinSystemGbmEGLContext::DestroyWindowSystem()
{
#ifdef HAVE_DVBRIDGE
#ifdef HAVE_LIBUDEV
  m_drmEvents.reset();
#endif
  m_checkLink = m_videoSinkChanged = false;
  m_lastLinkTrace = m_settledTraceAt = 0;
  if (m_guiDolbyState.Captured() && !LeaveGuiOutputForModeset())
    CLog::Log(LOGWARNING, "CB1 GUI Dolby transport could not be retired before DRM shutdown");
  m_guiDolbyState.Restored();
  m_guiOutputPicture.Reset();
#endif
  CDVDFactoryCodec::ClearHWAccels();
  VIDEOPLAYER::CRendererFactory::ClearRenderer();
  if (UsesNvidiaGbm())
  {
    if (!DestroyNvidiaWindowSystem())
      return false;
  }
  else
    m_eglContext.Destroy();

  return CWinSystemGbm::DestroyWindowSystem();
}

void CWinSystemGbmEGLContext::delete_CVaapiProxy::operator()(CVaapiProxy* p) const
{
  VaapiProxyDelete(p);
}

bool CWinSystemGbmEGLContext::BindTextureUploadContext()
{
  return m_eglContext.BindTextureUploadContext();
}

bool CWinSystemGbmEGLContext::UnbindTextureUploadContext()
{
  return m_eglContext.UnbindTextureUploadContext();
}

bool CWinSystemGbmEGLContext::HasContext()
{
  return m_eglContext.HasContext();
}
