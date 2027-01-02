/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "WinSystemGbm.h"
#include "cores/VideoSourceSideData.h"
#include <cstring>

#include "GBMDPMSSupport.h"
#include "OptionalsReg.h"
#include "SDROutputGamut.h"
#include "ServiceBroker.h"
#include "VideoSyncGbm.h"

#include "cores/VideoPlayer/VideoReferenceClock.h"
#include "drm/DRMAtomic.h"
#include "drm/DRMCrtc.h"
#include "drm/DRMDepthHandoff.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "cores/VideoProcessingInfo.h"
#include "drm/DVBridgeState.h"
#include "utils/DVBridgeDiagnosticLog.h"
#endif
#include "drm/DRMLegacy.h"
#include "drm/OffScreenModeSetting.h"
#include "messaging/ApplicationMessenger.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "rendering/RenderSystem.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "utils/DRMHelpers.h"
#include "utils/DisplayInfo.h"
#include "utils/HDRUtils.h"
#include "utils/Map.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <utility>
#include <vector>
#include <mutex>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string.h>

#include <xf86drm.h>

#ifndef HAVE_HDR_OUTPUT_METADATA
// HDR structs is copied from linux include/linux/hdmi.h
struct hdr_metadata_infoframe
{
  uint8_t eotf;
  uint8_t metadata_type;
  struct
  {
    uint16_t x, y;
  } display_primaries[3];
  struct
  {
    uint16_t x, y;
  } white_point;
  uint16_t max_display_mastering_luminance;
  uint16_t min_display_mastering_luminance;
  uint16_t max_cll;
  uint16_t max_fall;
};
struct hdr_output_metadata
{
  uint32_t metadata_type;
  union
  {
    struct hdr_metadata_infoframe hdmi_metadata_type1;
  };
};
#endif

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

namespace
{
constexpr int maxVblankAgeInRefreshes = 5;

std::chrono::nanoseconds RefreshPeriod(float refresh)
{
  if (!(refresh > 0.0f))
    return 0ns;

  const std::chrono::duration<double> period{1.0 / static_cast<double>(refresh)};
  if (period > std::chrono::nanoseconds::max() / maxVblankAgeInRefreshes)
    return 0ns;

  return std::chrono::duration_cast<std::chrono::nanoseconds>(period);
}

constexpr const char* BROADCAST_RGB = "Broadcast RGB";
constexpr const char* BROADCAST_RGB_AUTOMATIC = "Automatic";
constexpr const char* BROADCAST_RGB_FULL = "Full";
constexpr const char* BROADCAST_RGB_LIMITED = "Limited 16:235";

constexpr const char* COLOR_FORMAT = "color format";

constexpr const char* MAX_BPC = "max bpc";

std::filesystem::path ExternalDepthHandoffPath()
{
  const char* path = std::getenv("KODI_DRM_HANDOFF_FILE");
  return path ? std::filesystem::path(path) : std::filesystem::path{};
}

std::string ExternalDepthSink(int fd, CDRMConnector* connector)
{
  if (!connector || !connector->IsConnected() || !drmIsMaster(fd))
    return {};

  // The DRM object ID alone is not stable across GPUs or connector replacement.
  const auto edid = connector->GetEDID();
  if (edid.size() < 128 || edid.size() % 128 != 0)
    return {};

  char* device = drmGetDeviceNameFromFd2(fd);
  const auto card = device ? std::filesystem::path(device).filename() : std::filesystem::path{};
  std::free(device);
  if (card.empty())
    return {};

  std::error_code error;
  const auto gpu = std::filesystem::canonical("/sys/class/drm" / card / "device", error);
  if (error)
    return {};
  const auto driver = std::filesystem::canonical(gpu / "driver", error);
  if (error)
    return {};

  return gpu.string() + ' ' + driver.string() + ' ' + connector->GetName() + ' ' +
         std::to_string(connector->GetId()) + ' ' +
         StringUtils::ToHexadecimal(
             {reinterpret_cast<const char*>(edid.data()), edid.size()});
}

void SaveExternalMaxBpc(int fd,
                        CDRMConnector* connector,
                        std::optional<uint64_t> inherited,
                        const std::string& originalSink)
{
  const auto path = ExternalDepthHandoffPath();
  std::error_code error;
  if (path.empty() || !std::filesystem::is_regular_file(path, error) || !connector ||
      !inherited || *inherited <= 8 || originalSink.empty() ||
      connector->IsPropertyImmutable(MAX_BPC).value_or(true) ||
      connector->ReadPropertyValue(MAX_BPC) != inherited)
    return;

  // Save the value that was actually returned to the driver, not a failed request.
  if (ExternalDepthSink(fd, connector) == originalSink &&
      SaveExternalDepth(path, originalSink, *inherited))
    CLog::Log(LOGDEBUG, "Saved HDMI max bpc {} for external session", *inherited);
}

void RestoreExternalMaxBpc(int fd, CDRMConnector* connector)
{
  const auto path = ExternalDepthHandoffPath();
  std::error_code error;
  if (path.empty() || !std::filesystem::is_regular_file(path.string() + ".return", error))
    return;

  const bool writable = connector && !connector->IsPropertyImmutable(MAX_BPC).value_or(true);
  const auto current = writable ? connector->ReadPropertyValue(MAX_BPC) : std::nullopt;
  const auto limits = writable ? connector->GetRangePropertyLimits(MAX_BPC) : std::nullopt;
  const auto ceiling =
      TakeExternalDepth(path, writable ? ExternalDepthSink(fd, connector) : std::string{},
                        current.value_or(0), limits.value_or(std::pair<uint64_t, uint64_t>{}));
  if (!ceiling)
    return;

  // Only the selected connector, while Kodi owns DRM. Confirm the accepted value
  // before the existing Auto depth logic captures it.
  const bool written = connector->SetProperty(MAX_BPC, *ceiling);
  const auto actual = connector->ReadPropertyValue(MAX_BPC);
  if (!written || actual != ceiling)
  {
    // SetProperty updates the cache before readback. Never let Auto inherit an
    // unverified request when the connector inventory disappeared.
    connector->CachePropertyValue(connector->GetPropertyId(MAX_BPC),
                                  actual.value_or(*current));
    CLog::Log(LOGWARNING, "Failed to recover HDMI max bpc {} after external session", *ceiling);
    return;
  }
  CLog::Log(LOGINFO, "Recovered HDMI max bpc {} after external session", *ceiling);
}

// indexed by the "Maximum bit depth" setting, 0 is Auto
constexpr std::array<uint64_t, 4> MAX_BPC_VALUES{0, 8, 10, 12};

// HDMI 2.0 carries at most 600 MHz of TMDS characters: the pixel clock times bits per component
// / 8 for RGB and YCbCr 4:4:4, half of that for 4:2:0, and as is for 4:2:2 (24 bit container).
// 4K 50/60 Hz (594 MHz) fits as 8 bit RGB, but needs 742 MHz as 10 bit.
constexpr uint64_t HDMI_MAX_TMDS_KHZ = 600000;
// YCbCr 4:2:0 over TMDS carries twice the pixel clock, so an HDMI 2.0 source also lists 4:2:0
// modes up to 1.2 GHz (e.g. 4K120 at 1188 MHz). Only a mode above that can be FRL for sure.
constexpr uint64_t HDMI_FRL_PROOF_CLOCK_KHZ = 2 * HDMI_MAX_TMDS_KHZ;
// Max_FRL_Rate code 3 (6 Gbit/s x 4 lanes) is the lowest that carries 4K 60 Hz 10 bit RGB
constexpr int HDMI_FRL_MIN_RATE_RGB_10BIT = 3;
// the kernel's enum names of "color format", indexed by ColorFormat
constexpr std::array<const char*, 5> COLOR_FORMAT_NAMES{"AUTO", "RGB", "YUV 4:4:4", "YUV 4:2:2",
                                                        "YUV 4:2:0"};

// These map to the definitions in the linux kernel
// drivers/gpu/drm/drm_connector.c

constexpr auto ColorimetryMap = make_map<KODI::UTILS::Colorimetry, std::string_view>({
    {KODI::UTILS::Colorimetry::DEFAULT, "Default"},
    {KODI::UTILS::Colorimetry::SMPTE_170M_YCC, "SMPTE_170M_YCC"},
    {KODI::UTILS::Colorimetry::BT709_YCC, "BT709_YCC"},
    {KODI::UTILS::Colorimetry::XVYCC_601, "XVYCC_601"},
    {KODI::UTILS::Colorimetry::XVYCC_709, "XVYCC_709"},
    {KODI::UTILS::Colorimetry::SYCC_601, "SYCC_601"},
    {KODI::UTILS::Colorimetry::OPYCC_601, "opYCC_601"},
    {KODI::UTILS::Colorimetry::OPRGB, "opRGB"},
    {KODI::UTILS::Colorimetry::BT2020_CYCC, "BT2020_CYCC"},
    {KODI::UTILS::Colorimetry::BT2020_RGB, "BT2020_RGB"},
    {KODI::UTILS::Colorimetry::BT2020_YCC, "BT2020_YCC"},
    {KODI::UTILS::Colorimetry::DCI_P3_RGB_D65, "DCI-P3_RGB_D65"},
    {KODI::UTILS::Colorimetry::DCI_P3_RGB_THEATER, "DCI-P3_RGB_Theater"},
    {KODI::UTILS::Colorimetry::RGB_WIDE_FIXED, "RGB_WIDE_FIXED"},
    {KODI::UTILS::Colorimetry::RGB_WIDE_FLOAT, "RGB_WIDE_FLOAT"},
    {KODI::UTILS::Colorimetry::BT601_YCC, "BT601_YCC"},
    {KODI::UTILS::Colorimetry::ST2113_RGB, "Default"},
    {KODI::UTILS::Colorimetry::ICTCP, "Default"},
});
} // namespace

CWinSystemGbm::CWinSystemGbm()
  : m_DRM(nullptr),
    m_GBM(std::make_unique<CGBMUtils>()),
    m_libinput(std::make_unique<CLibInputHandler>())
{
  m_dpms = std::make_shared<CGBMDPMSSupport>();
  m_libinput->Start();
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->RegisterCallback(
      this, {SETTING_VIDEOSCREEN_COLORRANGE, SETTING_VIDEOSCREEN_COLORFORMAT,
             SETTING_VIDEOSCREEN_MAXBPC});
}

CWinSystemGbm::~CWinSystemGbm()
{
  CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager()->UnregisterCallback(this);
}

const std::string CWinSystemGbm::GetName()
{
  const auto* gui = m_DRM->GetGuiPlane();
  const auto* video = m_DRM->GetVideoPlane();

  std::string name = "gbm (";
  if (gui)
    name += DRMHELPERS::FourCCToString(gui->GetFormat());
  if (gui && video)
    name += " / ";
  if (video)
    name += DRMHELPERS::FourCCToString(video->GetFormat());
  name += ")";
  return name;
}

bool CWinSystemGbm::InitWindowSystem()
{
  const char* x11 = getenv("DISPLAY");
  const char* wayland = getenv("WAYLAND_DISPLAY");
  if (x11 || wayland)
  {
    CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - not allowed to run GBM under a window manager",
              __FUNCTION__);
    return false;
  }

  m_defaultMaxBpc.reset();
  m_externalDepthSink.clear();
  m_DRM = std::make_shared<CDRMAtomic>();

  if (!m_DRM->InitDrm())
  {
    CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize Atomic DRM", __FUNCTION__);
    m_DRM.reset();

    // Legacy DRM is only for drivers with no atomic modesetting support. An
    // atomic-capable driver that failed to init (e.g. no connector ready yet
    // at cold boot) must never be demoted to legacy; go headless instead.
    if (!CDRMAtomic::SupportsAtomicModesetting())
    {
      m_DRM = std::make_shared<CDRMLegacy>();
      if (!m_DRM->InitDrm())
      {
        CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize Legacy DRM", __FUNCTION__);
        m_DRM.reset();
      }
    }

    if (!m_DRM)
    {
      m_DRM = std::make_shared<COffScreenModeSetting>();
      if (!m_DRM->InitDrm())
      {
        CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to initialize off screen DRM",
                  __FUNCTION__);
        m_DRM.reset();
        return false;
      }
    }
  }

  CDRMConnector* connector = m_DRM->GetConnector();
  if (connector)
  {
#ifdef HAVE_DVBRIDGE
    RefreshDisplayInfoForVideo();
#else
    uint64_t blob{};
    m_displayEdid = connector->GetEDID(&blob, &m_maxModeClock);
    if (!m_displayEdid.empty())
      m_info = UTILS::CDisplayInfo::Create(m_displayEdid);
    connector->PublishEdid(m_info ? blob : 0, m_info ? 1 : 0);
#endif
  }

  if (!m_GBM->CreateDevice(m_DRM->GetFileDescriptor()))
  {
    m_GBM.reset();
    m_DRM.reset();
    return false;
  }

  SetColorimetry(nullptr);
  SetHDR(nullptr);

  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  MigrateLimitedRangeSetting();
  if (auto rangeSetting = settings->GetSetting(SETTING_VIDEOSCREEN_COLORRANGE))
  {
    m_colorRange = settings->GetInt(SETTING_VIDEOSCREEN_COLORRANGE);
    m_shaderColorRange = static_cast<int>(GetColorRange());
    m_nvidiaLimitedRGB = m_colorRange == static_cast<int>(ColorRange::LIMITED) &&
                          m_shaderColorRange == static_cast<int>(ColorRange::AUTO);
    rangeSetting->SetVisible(true);
    if (auto legacySetting = settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE))
      legacySetting->SetVisible(false);
  }

  if (auto formatSetting = settings->GetSetting(SETTING_VIDEOSCREEN_COLORFORMAT))
  {
    m_colorFormat = settings->GetInt(SETTING_VIDEOSCREEN_COLORFORMAT);

    const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
    formatSetting->SetVisible(std::dynamic_pointer_cast<CDRMAtomic>(m_DRM) && connector &&
                              connector->SupportsProperty(COLOR_FORMAT));

    if (connector && connector->GetType().rfind("HDMI", 0) == 0)
    {
      CLog::LogF(LOGINFO, "HDMI sink max FRL rate code {}, a mode above {} kHz is listed: {}",
                 m_info ? m_info->MaxFrlRate() : 0, HDMI_FRL_PROOF_CLOCK_KHZ,
                 m_maxModeClock > HDMI_FRL_PROOF_CLOCK_KHZ);
    }
  }

  if (auto bpcSetting = settings->GetSetting(SETTING_VIDEOSCREEN_MAXBPC))
  {
    m_maxBpc = settings->GetInt(SETTING_VIDEOSCREEN_MAXBPC);

    const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
    const bool supported = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM) && connector &&
                           connector->SupportsProperty(MAX_BPC);

    // Only consume a handoff after the selected atomic DRM device has been acquired.
    RestoreExternalMaxBpc(m_DRM->GetFileDescriptor(), supported ? connector : nullptr);

    // only once, after a cycle the property holds what Kodi wrote
    if (supported && !m_defaultMaxBpc)
    {
      m_defaultMaxBpc = connector->GetPropertyValue(MAX_BPC);
      if (!ExternalDepthHandoffPath().empty())
        m_externalDepthSink = ExternalDepthSink(m_DRM->GetFileDescriptor(), connector);
    }

    bpcSetting->SetVisible(supported);
  }


  auto setting = settings->GetSetting("videoscreen.limitguisize");
  if (setting)
    setting->SetVisible(true);

  SetHDR(nullptr);

  CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - initialized DRM", __FUNCTION__);
  return CWinSystemBase::InitWindowSystem();
}

bool CWinSystemGbm::DestroyWindowSystem()
{
  // Auto inherits the driver's ceiling at startup. Return our accepted change before
  // releasing DRM, so the next Kodi process cannot inherit our explicit limit.
  if (m_defaultMaxBpc && std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    const auto connector = m_DRM->GetConnector();
    if (connector && !connector->IsPropertyImmutable(MAX_BPC).value_or(true))
    {
      const auto current = connector->GetPropertyValue(MAX_BPC);
      const auto limits = connector->GetRangePropertyLimits(MAX_BPC);
      if (current && current != m_defaultMaxBpc && limits &&
          *m_defaultMaxBpc >= limits->first && *m_defaultMaxBpc <= limits->second &&
          connector->ReadPropertyValue(MAX_BPC) == current &&
          !connector->SetProperty(MAX_BPC, *m_defaultMaxBpc))
        CLog::Log(LOGWARNING, "Failed to restore inherited max bpc {}", *m_defaultMaxBpc);
    }
    SaveExternalMaxBpc(m_DRM->GetFileDescriptor(), connector, m_defaultMaxBpc, m_externalDepthSink);
  }

  CLog::Log(LOGDEBUG, "CWinSystemGbm::{} - deinitialized DRM", __FUNCTION__);

  m_libinput.reset();

  return true;
}

namespace
{
// Blu-ray PSR23 formats, independent of the player profile or current arrangement.
// Keep this display backend independent of the optional libbluray headers.
uint32_t Bluray3DDisplayCapabilities(const std::vector<RESOLUTION_INFO>& modes)
{
  bool p1080Ntsc = false;
  bool p720Ntsc = false;
  bool p720Pal = false;
  for (const auto& mode : modes)
  {
    if ((mode.dwFlags & D3DPRESENTFLAG_INTERLACED) ||
        !(mode.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB)))
      continue;

    const int height = mode.iBlanking > 0
                           ? (mode.iScreenHeight - mode.iBlanking) / 2
                           : mode.iScreenHeight;
    if (mode.iScreenWidth == 1920 && height == 1080)
      p1080Ntsc |= std::abs(mode.fRefreshRate - 24000.0f / 1001.0f) < 0.005f;
    if (mode.iScreenWidth == 1280 && height == 720)
    {
      p720Ntsc |= std::abs(mode.fRefreshRate - 60000.0f / 1001.0f) < 0.005f;
      p720Pal |= std::abs(mode.fRefreshRate - 50.0f) < 0.005f;
    }
  }

  // Bit 0 requires both NTSC formats, bit 1 is 720p50. Physical width is unknown;
  // neither glasses-free nor interlaced capability can be inferred from these modes.
  return (p1080Ntsc && p720Ntsc ? 0x01u : 0u) | (p720Pal ? 0x02u : 0u);
}
} // namespace

void CWinSystemGbm::UpdateResolutions()
{
  RESOLUTION_INFO current = m_DRM->GetCurrentMode();

  auto resolutions = m_DRM->GetModes();
  // Publish from the complete local enumeration, before rebuilding the GUI catalogue.
  // An empty/mono enumeration must also clear a previously advertised 3D capability.
  m_bluray3DDisplayCapabilities.store(Bluray3DDisplayCapabilities(resolutions));
  m_hasStereoDisplayMode.store(std::ranges::any_of(resolutions, [](const auto& mode) {
    return !(mode.dwFlags & D3DPRESENTFLAG_INTERLACED) &&
           (mode.dwFlags & (D3DPRESENTFLAG_MODE3DSBS | D3DPRESENTFLAG_MODE3DTB));
  }));
  if (resolutions.empty())
  {
    CDisplaySettings::GetInstance().ClearCustomResolutions();

    CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(current);
    CDisplaySettings::GetInstance().AddResolutionInfo(current);
    CDisplaySettings::GetInstance().SetDesktopResolutionInfo(current);

    CLog::Log(LOGINFO, "Found resolution {}x{} with {}x{}{} @ {:f} Hz{}", current.iWidth,
              current.iHeight, current.iScreenWidth, current.iScreenHeight,
              current.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", current.fRefreshRate,
              current.StereoLayoutTag());
  }
  else
  {
    CDisplaySettings::GetInstance().ClearCustomResolutions();

    for (auto& res : resolutions)
    {
      CServiceBroker::GetWinSystem()->GetGfxContext().ResetOverscan(res);
      CDisplaySettings::GetInstance().AddResolutionInfo(res);

      if (current.iScreenWidth == res.iScreenWidth && current.iScreenHeight == res.iScreenHeight &&
          current.iWidth == res.iWidth && current.iHeight == res.iHeight &&
          current.fRefreshRate == res.fRefreshRate && current.dwFlags == res.dwFlags)
      {
        CDisplaySettings::GetInstance().SetDesktopResolutionInfo(res);
      }

      // The layout matters as much as the geometry here: without it a half 3D mode prints
      // exactly like the 2D mode of the same timing, and the log dedupe swallows it as a
      // duplicate message.
      CLog::Log(LOGINFO, "Found resolution {}x{} with {}x{}{} @ {:f} Hz{}", res.iWidth, res.iHeight,
                res.iScreenWidth, res.iScreenHeight,
                res.dwFlags & D3DPRESENTFLAG_INTERLACED ? "i" : "", res.fRefreshRate,
                res.StereoLayoutTag());
    }
  }

  CDisplaySettings::GetInstance().ApplyCalibrations();

  // Ensure that scrubbed calibrations are always saved, otherwise would depend on calibration GUI
  CDisplaySettings::GetInstance().UpdateCalibrations();
}

void CWinSystemGbm::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting) return;
  if (setting->GetId() == SETTING_VIDEOSCREEN_COLORRANGE)
  {
    m_colorRange = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();
    if (!m_migratingColorRange)
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_colorRangeCallback);
  }
  else if (setting->GetId() == SETTING_VIDEOSCREEN_COLORFORMAT)
  {
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_colorFormatCallback);
  }
  else if (setting->GetId() == SETTING_VIDEOSCREEN_MAXBPC)
  {
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &m_maxBpcCallback);
  }
}

void CWinSystemGbm::ApplyMaxBpcSetting(void* userptr)
{
  auto winSystem = static_cast<CWinSystemGbm*>(userptr);

  winSystem->m_maxBpc = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      SETTING_VIDEOSCREEN_MAXBPC);
  winSystem->m_maxBpcFallback = false;
  winSystem->m_bpcProbe = false;
  winSystem->ApplyConnectorProperties();
}

uint64_t CWinSystemGbm::GetEffectiveMaxBpc(std::optional<uint64_t> restored) const
{
  const int setting = m_maxBpc;
  if (!m_maxBpcFallback && setting > 0 && setting < static_cast<int>(MAX_BPC_VALUES.size()))
    return MAX_BPC_VALUES[setting];

  if (restored)
    return *restored;
  const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  return connector ? connector->GetPropertyValue(MAX_BPC).value_or(0) : 0;
}

bool CWinSystemGbm::SDRBT2020DeepColorSupported() const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  return connector && connector->SupportsProperty(SDR_BT2020_DEEP_COLOR) &&
         !connector->IsPropertyImmutable(SDR_BT2020_DEEP_COLOR).value_or(true);
}

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbm::SupportsSDRHDMIDepth(unsigned depth) const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!SDRHDMIGuard(depth) || !connector || !connector->IsConnected() ||
      connector->GetType() != "HDMI-A" || !m_info ||
      !SDRBT2020DeepColorSupported() ||
      connector->IsPropertyImmutable(MAX_BPC).value_or(true) ||
      connector->IsPropertyImmutable(COLOR_FORMAT).value_or(true) ||
      !connector->GetPropertyEnumValue(COLOR_FORMAT, "RGB"))
    return false;
  const auto guard = connector->GetRangePropertyLimits(SDR_BT2020_DEEP_COLOR);
  const auto limits = connector->GetRangePropertyLimits(MAX_BPC);
  return guard && guard->second >= SDR_HDMI_RGB10 && limits &&
         limits->first <= depth && depth <= limits->second &&
         (depth == 8 || (!m_info->HDMIWithoutRGBDeepColor() && HasLldvRgb10Scanout()));
}
#endif

#ifdef HAVE_DVBRIDGE
int CWinSystemGbm::GetSDRHDMIFormatUnavailableReason(unsigned format, unsigned depth) const
{
  if (format > 2 || (depth && depth != 8 && depth != 10))
    return 43870;
  const auto selection = SDRHDMIFormatForSettings(format, depth);
  if (!selection)
    return 0;

  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected() || connector->GetType() != "HDMI-A" || !m_info)
    return 43871;

  const bool ycbcr = SDRHDMIYcbcr(selection);
  const auto amdGuard = connector->GetRangePropertyLimits(SDR_BT2020_DEEP_COLOR);
  const auto amdMode = SDRHDMIAMDGuard(selection);
  const bool amd = SDRBT2020DeepColorSupported() && amdGuard && amdGuard->second >= amdMode &&
      !connector->IsPropertyImmutable(MAX_BPC).value_or(true) &&
      !connector->IsPropertyImmutable(COLOR_FORMAT).value_or(true) &&
      connector->GetPropertyEnumValue(COLOR_FORMAT, SDRHDMIColorFormatName(selection)) &&
      (ycbcr || !depth || SupportsSDRHDMIDepth(depth));
  if ((!amd && !NativeSDRHDMIFormatGuard(selection)) ||
      !std::dynamic_pointer_cast<CDRMAtomic>(m_DRM) ||
      connector->IsPropertyImmutable("Colorspace").value_or(true) ||
      !connector->GetPropertyEnumValue("Colorspace", ycbcr ? "BT709_YCC" : "Default"))
    return 43870;
  if ((ycbcr && !m_info->SupportsYCbCr444()) || (depth == 10 && !m_info->SupportsHDMI10Bit(ycbcr)))
    return 43871;
  if (depth)
  {
    const auto limits = connector->GetRangePropertyLimits(MAX_BPC);
    if (!limits || depth < limits->first || depth > limits->second ||
        connector->IsPropertyImmutable(MAX_BPC).value_or(true))
      return 43870;
  }

  const auto [generation, mode] = SDRBT2020OutputKey();
  return m_sdrHDMIRejected == std::tuple{generation, mode, selection} ? 43872 : 0;
}
#endif

uint64_t CWinSystemGbm::NativeSDRHDMIFormatGuard(unsigned format) const
{
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto guard = SDRHDMINativeGuard(format);
  if (!guard || !connector ||
      connector->IsPropertyImmutable(SDR_HDMI_FORMAT).value_or(true))
    return 0;
  const auto limits = connector->GetRangePropertyLimits(SDR_HDMI_FORMAT);
  return limits && limits->first <= guard && limits->second >= guard ? guard : 0;
}

unsigned CWinSystemGbm::SDRHDMIOutputFormat(bool wide) const
{
#ifdef HAVE_DVBRIDGE
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const unsigned format = settings->GetInt("dvbridge.sdrhdmiformat");
  const unsigned depth = settings->GetInt("dvbridge.sdrhdmidepth");
  const auto selection = SDRHDMIFormatForSettings(format, depth);
  if (selection && !GetSDRHDMIFormatUnavailableReason(format, depth))
  {
    if (!wide)
      return selection;
    // Keep BT.2020 when the sink only advertises it in another transport.
    const bool ycbcr = SDRHDMIYcbcr(selection);
    const auto target = ycbcr ? KODI::UTILS::Colorimetry::BT2020_YCC :
                                KODI::UTILS::Colorimetry::BT2020_RGB;
    if (m_info->SupportsColorimetry(target) && m_DRM->GetConnector()->GetPropertyEnumValue(
        "Colorspace", ycbcr ? "BT2020_YCC" : "BT2020_RGB"))
      return selection;
  }
#else
  static_cast<void>(wide);
#endif
  return 0;
}

unsigned CWinSystemGbm::NativeSDRPresentationFormat() const
{
  if (!ConnectorPreferencesAllowed())
    return 0;

  // The desktop shares the RGB range setting with native SDR movies, but
  // never their format override. Other renderers negotiate their own signal.
  if (!m_nativeSDRVideo &&
      (!m_guiColorimetry || !m_nvidiaLimitedRGB || m_hdrBlob.IsValid() || !GuiOwnsSDR()))
    return 0;
  const unsigned format = m_nativeSDRVideo ? SDRHDMIOutputFormat(m_nativeSDRSource) : 0;
#ifdef HAVE_DVBRIDGE
  // NVKMS normally owns both the RGB compression and AVI Q. Request an
  // identity scanout only when this connector can signal pre-encoded RGB.
  if (!m_nvidiaLimitedRGB || SDRHDMIYcbcr(format) || !m_info ||
      !m_info->SupportsRGBQuantizationSelection() || !m_DRM ||
      !m_DRM->HasQuirk(QUIRK_NVIDIA_EGL_GBM) || IsYuvRequested())
    return format;

  auto* connector = m_DRM->GetConnector();
  if (!connector || connector->SupportsProperty(BROADCAST_RGB))
    return format;

  const unsigned depth = GetOutputBitDepth();
  const unsigned limited = depth == 8 ? SDR_LIMITED_RGB8 : SDR_LIMITED_RGB10;
  if ((depth != 8 && depth != 10) ||
      (SDRHDMIExactDepth(format) && SDRHDMIExactDepth(format) != depth) ||
      !NativeSDRHDMIFormatGuard(limited) || GetSDRHDMIFormatUnavailableReason(1, depth))
    return format;

  // A refused limited request retries the original selection. A subsequent
  // rejection of that selection must stay on Auto, even for RGB/Auto depth.
  const auto [generation, mode] = SDRBT2020OutputKey();
  if (m_sdrHDMIRejected && std::get<0>(*m_sdrHDMIRejected) == generation &&
      std::get<1>(*m_sdrHDMIRejected) == mode &&
      (!format || std::get<2>(*m_sdrHDMIRejected) == limited))
    return format;
  return limited;
#else
  return format;
#endif
}

unsigned CWinSystemGbm::SDRHDMIOutputDepth() const
{
  return SDRHDMIExactDepth(SDRHDMIOutputFormat());
}

int CWinSystemGbm::SDRScanoutDepth(bool wide) const
{
  const unsigned format = SDRHDMIOutputFormat(wide);
  // Auto depth leaves the HDMI negotiation to KMS. Do not truncate the
  // native YCbCr picture to eight bits before a deep-colour scanout.
  if (format == SDRHDMIFormatForSettings(2, 0) && m_info && m_info->SupportsHDMI10Bit(true) &&
      HasLldvRgb10Scanout())
  {
    const auto ceiling = GetEffectiveMaxBpc(m_defaultMaxBpc);
    if (!ceiling || ceiling >= 10)
      return 10;
  }
  return (wide && SDRBT2020DeepColorSupported()) || SDRHDMIExactDepth(format) == 10 ? 10 : 8;
}

bool CWinSystemGbm::RejectSDRHDMIFormat(unsigned format)
{
#ifdef HAVE_DVBRIDGE
  if (!format)
    return false;
  const auto [generation, mode] = SDRBT2020OutputKey();
  m_sdrHDMIRejected = std::tuple{generation, mode, format};
  CLog::Log(LOGWARNING, "CB1 SDR: {} HDMI output refused (requested depth {}); retrying Auto",
            SDRHDMIColorFormatName(format), SDRHDMIExactDepth(format));
  return true;
#else
  static_cast<void>(format);
  return false;
#endif
}

std::optional<uint64_t> CWinSystemGbm::SDRBT2020MaxBpc() const
{
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return {};
  if (const auto depth = SDRHDMIOutputDepth())
    return depth;
  const bool strict = SDRBT2020DeepColorSupported();
  const auto ceiling = strict ? GetEffectiveMaxBpc(m_defaultMaxBpc) : GetEffectiveMaxBpc();
  const int setting = m_maxBpc;
  if (setting > 0 && setting < static_cast<int>(MAX_BPC_VALUES.size()) &&
      MAX_BPC_VALUES[setting] < 10)
    return {};
  if (strict && (!HasLldvRgb10Scanout() || !connector->GetPropertyValue(MAX_BPC)))
    return {};
  return SelectSDRBT2020MaxBpc(ceiling, setting == 0, strict,
                              connector->GetRangePropertyLimits(MAX_BPC));
}

bool CWinSystemGbm::WantsNativeSDRBT2020(const VideoPicture* picture) const
{
  if (!picture || picture->hdrType != StreamHdrType::HDR_TYPE_NONE ||
      picture->color_transfer == AVCOL_TRC_SMPTE2084 ||
      picture->color_transfer == AVCOL_TRC_ARIB_STD_B67 ||
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool("videoscreen.cmsenabled"))
    return false;
  auto gamut = SDROutputGamut::Auto;
#ifdef HAVE_DVBRIDGE
  gamut = static_cast<SDROutputGamut>(
      CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt("dvbridge.sdrgamutvalue"));
#endif
  return WantsSDRBT2020(gamut, picture->color_primaries == AVCOL_PRI_BT2020);
}

void CWinSystemGbm::ApplyColorFormatSetting(void* userptr)
{
  auto winSystem = static_cast<CWinSystemGbm*>(userptr);

  winSystem->m_colorFormat = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      SETTING_VIDEOSCREEN_COLORFORMAT);
  // a new choice gets a fresh try, even for a mode where the previous one was refused
  winSystem->m_colorFormatSkip = 0;

  // a format that the connector does not offer would only act as Auto, so show that
  if (!winSystem->IsColorFormatOffered(winSystem->GetColorFormat()))
  {
    CLog::LogF(LOGINFO, "the connector does not offer the chosen colour format, using Auto");
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(
        SETTING_VIDEOSCREEN_COLORFORMAT, static_cast<int>(ColorFormat::AUTO));
  }

  winSystem->ApplyConnectorProperties();
}

bool CWinSystemGbm::IsColorFormatOffered(ColorFormat format) const
{
  const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;

  // nothing to judge it by, leave the choice alone
  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM) || !connector ||
      !connector->SupportsProperty(COLOR_FORMAT))
    return true;

  const auto listed = [&](ColorFormat candidate)
  {
    const char* name = COLOR_FORMAT_NAMES[static_cast<size_t>(candidate)];
    return connector->GetPropertyEnumValue(COLOR_FORMAT, name).has_value();
  };

  // Adaptive only ever asks for the subsampled formats
  if (format == ColorFormat::ADAPTIVE)
    return listed(ColorFormat::YUV422) || listed(ColorFormat::YUV420);

  return format == ColorFormat::AUTO || listed(format);
}

ColorFormat CWinSystemGbm::GetColorFormat() const
{
  const int value = m_colorFormat;
  if (value < static_cast<int>(ColorFormat::AUTO) ||
      value > static_cast<int>(ColorFormat::ADAPTIVE))
    return ColorFormat::AUTO;

  return static_cast<ColorFormat>(value);
}

ColorFormat CWinSystemGbm::GetRequestedColorFormat() const
{
  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    return ColorFormat::AUTO;

  const auto connector = m_DRM->GetConnector();
  if (!connector || !connector->SupportsProperty(COLOR_FORMAT))
    return ColorFormat::AUTO;

  std::vector<ColorFormat> candidates;
  const ColorFormat format = GetColorFormat();
  if (format == ColorFormat::ADAPTIVE)
  {
    if (ContentNeedsSubsampling())
    {
      // 4:2:2 keeps the full vertical resolution of the chroma, but only fits up to 600 MHz
      if (m_DRM->GetModeClock() <= HDMI_MAX_TMDS_KHZ)
        candidates.push_back(ColorFormat::YUV422);
      candidates.push_back(ColorFormat::YUV420);
    }
  }
  else if (format != ColorFormat::AUTO)
  {
    candidates.push_back(format);
  }

  // Only formats that the driver lists (Intel has no YCbCr 4:2:2 on HDMI), or a colorspace tag
  // would describe the wrong encoding.
  candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](ColorFormat candidate)
                                  { return !IsColorFormatOffered(candidate); }),
                   candidates.end());

  // Auto is the last resort, after the formats refused for this mode
  candidates.push_back(ColorFormat::AUTO);

  const size_t skip = static_cast<size_t>(std::max(m_colorFormatSkip, 0));
  return candidates[std::min(skip, candidates.size() - 1)];
}

bool CWinSystemGbm::IsHdmiFrlLink() const
{
  const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return false;

  // no property tells: the sink has to do FRL, and a mode above the proof clock shows that the
  // source does too
  return m_info && m_info->MaxFrlRate() >= HDMI_FRL_MIN_RATE_RGB_10BIT &&
         m_maxModeClock > HDMI_FRL_PROOF_CLOCK_KHZ;
}

bool CWinSystemGbm::ContentNeedsSubsampling() const
{
  if (m_contentBits <= 8 || !m_DRM)
    return false;

  // DisplayPort has the bandwidth or compresses, leave it to Auto
  const auto connector = m_DRM->GetConnector();
  if (!connector || connector->GetType().rfind("HDMI", 0) != 0)
    return false;

  if (IsHdmiFrlLink())
    return false;

  // RGB fits at 8 bit
  if (const uint64_t bpc = GetEffectiveMaxBpc(); bpc != 0 && bpc < 10)
    return false;

  // 10 bit RGB needs 10/8 of the pixel clock, YCbCr 4:2:0 half of that. Subsampling only helps
  // in between: below RGB fits, above not even 4:2:0 does, or the link is HDMI 2.1 and carries RGB.
  const uint64_t clock = m_DRM->GetModeClock();

  return clock * 5 / 4 > HDMI_MAX_TMDS_KHZ && clock * 5 / 8 <= HDMI_MAX_TMDS_KHZ;
}

bool CWinSystemGbm::IsYuvRequested() const
{
  if (!ConnectorPreferencesAllowed())
  {
    const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
    return connector && IsYuvFormat(*connector, RestoredConnectorProperty(COLOR_FORMAT));
  }
  const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector) return false;
  return IsYuvFormat(*connector, m_formatRequest.queued ?
      std::optional<uint64_t>(m_formatRequest.target) : connector->GetPropertyValue(COLOR_FORMAT));
}

bool CWinSystemGbm::IsYuvFormatCommitted(const CDRMConnector& connector) const
{
  return IsYuvFormat(connector, connector.GetPropertyValue(COLOR_FORMAT));
}

bool CWinSystemGbm::IsYuvFormat(const CDRMConnector& connector,
                               std::optional<uint64_t> current) const
{
  if (!current)
    return false;

  for (const ColorFormat format : {ColorFormat::YUV444, ColorFormat::YUV422, ColorFormat::YUV420})
  {
    const auto value = connector.GetPropertyEnumValue(
        COLOR_FORMAT, COLOR_FORMAT_NAMES[static_cast<size_t>(format)]);
    if (value && *value == *current)
      return true;
  }

  return false;
}

void CWinSystemGbm::ApplyColorRangeSetting(void* userptr)
{
  auto* window = static_cast<CWinSystemGbm*>(userptr);
#ifdef HAVE_DVBRIDGE
  // A new explicit range request can retry a refused limited RGB signal.
  // Never clear a refused video format or retry it on every redraw.
  if (window->m_sdrHDMIRejected && SDRHDMIPreencoded(std::get<2>(*window->m_sdrHDMIRejected)))
    window->m_sdrHDMIRejected.reset();
#endif
  window->ApplyConnectorProperties();
}

ColorRange CWinSystemGbm::GetColorRange() const
{
  const int value = m_colorRange;
  if (value < static_cast<int>(ColorRange::AUTO) || value > static_cast<int>(ColorRange::LIMITED))
    return ColorRange::AUTO;

  // NVKMS selects the output range and AVI Q together. Without Broadcast RGB,
  // compressing the framebuffer would change the pixels but not the signal.
  if (value == static_cast<int>(ColorRange::LIMITED) && m_DRM &&
      m_DRM->HasQuirk(QUIRK_NVIDIA_EGL_GBM))
  {
    auto* connector = m_DRM->GetConnector();
    if (!connector || !connector->SupportsProperty(BROADCAST_RGB))
      return ColorRange::AUTO;
  }

  return static_cast<ColorRange>(value);
}

void CWinSystemGbm::MigrateLimitedRangeSetting()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  if (!settings->GetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE))
    return;

  const auto rangeSetting = settings->GetSetting(SETTING_VIDEOSCREEN_COLORRANGE);
  if (!rangeSetting)
    return;

  // cleared either way, or choosing Auto later would be undone by the next start
  if (rangeSetting->IsDefault())
  {
    CLog::LogF(LOGINFO, "migrating \"use limited colour range\" to the colour range setting");
    m_migratingColorRange = true;
    settings->SetInt(SETTING_VIDEOSCREEN_COLORRANGE, static_cast<int>(ColorRange::LIMITED));
    m_migratingColorRange = false;
  }

  settings->SetBool(CSettings::SETTING_VIDEOSCREEN_LIMITEDRANGE, false);
}

void CWinSystemGbm::DeferConnectorPreferences()
{
  m_connectorPreferencesDeferred = true;
  m_rangeRequest.queued = m_formatRequest.queued = m_bpcRequest.queued = false;
}

void CWinSystemGbm::ApplyConnectorProperties(bool retry)
{
  if (!ConnectorPreferencesAllowed())
  {
    DeferConnectorPreferences();
    return;
  }
  m_connectorPreferencesDeferred = false;
  m_shaderColorRange = static_cast<int>(GetColorRange());
  m_nvidiaLimitedRGB = m_colorRange == static_cast<int>(ColorRange::LIMITED) &&
                        m_shaderColorRange == static_cast<int>(ColorRange::AUTO);
  if (!retry)
  {
    m_connectorRetries = 0;
    if (m_nvidiaLimitedRGB)
      CLog::LogF(LOGDEBUG, "NVIDIA limited RGB requires native SDR HDMI range support");
  }

  ApplyBroadcastRange();
  ApplyMaxBpc();
  ApplyColorFormat();
  if (auto gui = CServiceBroker::GetGUI()) gui->GetWindowManager().MarkDirty();
}

void CWinSystemGbm::ApplyBroadcastRange()
{
  const char* targetName = BROADCAST_RGB_AUTOMATIC;
  switch (GetColorRange())
  {
    case ColorRange::FULL:
      targetName = BROADCAST_RGB_FULL;
      break;
    case ColorRange::LIMITED:
      targetName = BROADCAST_RGB_LIMITED;
      break;
    case ColorRange::AUTO:
      break;
  }

  QueueConnectorProperty(m_rangeRequest, BROADCAST_RGB, targetName);
}

bool CWinSystemGbm::QueueConnectorProperty(PropertyRequest& request,
                                           const char* property,
                                           const char* valueName)
{
  const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return false;

  const auto target = connector->GetPropertyEnumValue(property, valueName);
  if (!target)
    return false;

  return QueueConnectorProperty(request, property, *target, valueName);
}

bool CWinSystemGbm::QueueConnectorProperty(PropertyRequest& request,
                                           const char* property,
                                           uint64_t target,
                                           std::string_view label)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty(property))
    return false;

  if (connector->IsPropertyImmutable(property).value_or(false))
    return false;

  // always queue it, to replace a pending value that is not committed yet
  if (!drm->AddProperty(connector, property, target))
    return false;

  request.property = property;
  request.queued = true;
  request.target = target;

  CLog::LogF(LOGDEBUG, "queued connector \"{}\" = \"{}\"", property, label);

  const auto current = connector->GetPropertyValue(property);
  if (!current || *current != target)
  {
    drm->RequestModeset();
    if (std::strcmp(property, BROADCAST_RGB) == 0 || std::strcmp(property, COLOR_FORMAT) == 0)
      drm->SetColorRangeTransition();
  }

  return true;
}

void CWinSystemGbm::ApplyMaxBpc()
{
  const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty(MAX_BPC))
    return;

  uint64_t value = 0;
  const int setting = m_maxBpc;
  // Native wide SDR owns the temporary ceiling until a successor is presented.
  const bool guiRange = m_guiColorimetry && SDRHDMIPreencoded(m_nativeSDRFormatSubmitted);
  if ((SDRBT2020DeepColorSupported() && m_nativeSDRSubmitted) ||
      (m_nativeSDRFormatSubmitted && !guiRange))
    return;
  const auto limits = connector->GetRangePropertyLimits(MAX_BPC);
  if (!m_maxBpcFallback && setting > 0 && setting < static_cast<int>(MAX_BPC_VALUES.size()))
    value = MAX_BPC_VALUES[setting];
  else if (m_defaultMaxBpc)
    value = *m_defaultMaxBpc; // Auto, or back to it after a refusal
  else if (limits)
    value = limits->second; // fallback when the initial value was unavailable
  else
    return; // never written, so there is nothing to put back

  // the driver's limits, e.g. Intel stops at 12
  if (limits)
    value = std::clamp(value, limits->first, limits->second);

  QueueConnectorProperty(m_bpcRequest, MAX_BPC, value, std::to_string(value));
}

void CWinSystemGbm::ApplyColorFormat()
{
  if (!ConnectorPreferencesAllowed())
  {
    DeferConnectorPreferences();
    return;
  }
  const ColorFormat format = GetRequestedColorFormat();

  QueueConnectorProperty(m_formatRequest, COLOR_FORMAT,
                         COLOR_FORMAT_NAMES[static_cast<size_t>(format)]);

  if (IsYuvRequested() != m_scanoutYuv)
    ApplyColorspace();
}

bool CWinSystemGbm::IsRequestRejected(PropertyRequest& request)
{
  if (!request.queued)
    return false;

  request.queued = false;

  const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector)
    return false;

  // a refused commit is replaced by the previous request, which may hold the same value (e.g. when
  // switching modes), so the value alone does not tell
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  return (drm && !drm->LastPageAccepted()) || m_DRM->LastCommitFellBack() ||
         connector->GetPropertyValue(request.property) != request.target;
}

void CWinSystemGbm::RequeueConnectorProperties()
{
  ApplyConnectorProperties(true);

  ApplyColorspace();
  if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
      drm && m_hdrBlob.IsValid() && drm->GetConnector() &&
      drm->GetConnector()->SupportsProperty("HDR_OUTPUT_METADATA"))
    drm->AddProperty(drm->GetConnector(), "HDR_OUTPUT_METADATA", m_hdrBlob.Get());

  // The rejected commit took the modeset request along, and queueing only requests one when the
  // cached value differs from the target, which it may not (same depth, other refresh rate).
  if (m_DRM)
    m_DRM->RequestModeset();
}

void CWinSystemGbm::RetryConnectorProperties()
{
  const bool bpcPending = m_bpcRequest.queued;
  const bool rangeRejected = IsRequestRejected(m_rangeRequest);
  const bool formatRejected = IsRequestRejected(m_formatRequest);
  const bool bpcRejected = IsRequestRejected(m_bpcRequest);

  if (!rangeRejected && !formatRejected && !bpcRejected)
  {
    // the requests went through, a later rejection gets its own retry
    m_connectorRetries = 0;
    if (m_bpcProbe && bpcPending)
    {
      // the default depth went through, so the chosen one was refused
      m_bpcProbe = false;
      CLog::LogF(LOGWARNING,
                 "connector \"{}\" could not be committed with the chosen value, using the default",
                 MAX_BPC);
    }
    return;
  }

  if (auto gui = CServiceBroker::GetGUI()) gui->GetWindowManager().MarkDirty();

  // the default depth did not help, so it was not the cause: take the choice back
  bool probeFailed = false;
  if (m_bpcProbe)
  {
    m_bpcProbe = false;
    m_maxBpcFallback = false;
    probeFailed = true;
  }

  // an explicit format that the display or mode refuses is not worth a retry, likely the cause
  const bool explicitFormat = formatRejected && GetRequestedColorFormat() != ColorFormat::AUTO;
  const bool customBpc = bpcRejected && m_maxBpc > 0 && !m_maxBpcFallback;

  // format and depth are both suspects, try the default depth first so the format is kept
  if (explicitFormat && customBpc && !probeFailed)
  {
    m_bpcProbe = true;
    m_maxBpcFallback = true;
    m_maxBpcFailedMode = m_currentModeId;
    m_connectorRetries = 0;
    RequeueConnectorProperties();
    return;
  }

  // a rejected commit drops the queued properties and the modeset request, so queue them again
  if (!explicitFormat && m_connectorRetries++ < 1)
  {
    RequeueConnectorProperties();
    return;
  }

  if (explicitFormat)
  {
    const ColorFormat refused = GetRequestedColorFormat();
    m_colorFormatFailedMode = m_currentModeId;
    ++m_colorFormatSkip;

    CLog::LogF(LOGWARNING, "connector \"{}\" = \"{}\" could not be committed, using \"{}\"",
               COLOR_FORMAT, COLOR_FORMAT_NAMES[static_cast<size_t>(refused)],
               COLOR_FORMAT_NAMES[static_cast<size_t>(GetRequestedColorFormat())]);

    m_connectorRetries = 0;
    RequeueConnectorProperties();
    return;
  }

  // no format left to blame, the chosen depth may be the cause
  if (bpcRejected && m_maxBpc > 0 && !m_maxBpcFallback)
  {
    CLog::LogF(LOGWARNING, "connector \"{}\" = {} could not be committed, using the default",
               MAX_BPC, m_bpcRequest.target);

    m_maxBpcFallback = true;
    m_maxBpcFailedMode = m_currentModeId;
    m_connectorRetries = 0;
    RequeueConnectorProperties();
    return;
  }

  if (rangeRejected)
    CLog::LogF(LOGWARNING, "connector \"{}\" could not be committed", m_rangeRequest.property);
  if (formatRejected)
    CLog::LogF(LOGWARNING, "connector \"{}\" could not be committed", m_formatRequest.property);
  if (bpcRejected)
    CLog::LogF(LOGWARNING, "connector \"{}\" could not be committed", m_bpcRequest.property);
}

void CWinSystemGbm::UpdateDriverLimitedRange()
{
  bool limited = false;

  if (const CDRMConnector* connector = m_DRM ? m_DRM->GetConnector() : nullptr)
  {
    const auto current = connector->GetPropertyValue(BROADCAST_RGB);
    const auto limitedValue = connector->GetPropertyEnumValue(BROADCAST_RGB, BROADCAST_RGB_LIMITED);
    limited = current && limitedValue && *current == *limitedValue;

    // the driver's RGB to YCbCr conversion is limited range
    if (!limited)
      limited = IsYuvFormatCommitted(*connector);
  }

  m_driverLimitedRange = limited;
}

bool CWinSystemGbm::ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop)
{
  return true;
}

bool CWinSystemGbm::SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays)
{
  if (!m_DRM->CanSetMode(res))
  {
    CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to set DRM mode", __FUNCTION__);
    return false;
  }

  // Notify other subsystems that we will change resolution
  OnLostDevice();
  m_DRM->SelectMode(res);

  m_currentModeId = res.strId;
  // a refusal of a depth or format only holds for the mode it happened in
  if ((m_maxBpcFallback || m_bpcProbe) && m_maxBpcFailedMode != m_currentModeId)
  {
    m_maxBpcFallback = false;
    m_bpcProbe = false;
  }
  if (m_colorFormatSkip != 0 && m_colorFormatFailedMode != m_currentModeId)
    m_colorFormatSkip = 0;

  // the properties go out with the modeset, and are retried if it is rejected
  ApplyConnectorProperties();

  struct gbm_bo* bo = nullptr;

  if (!std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
  {
    bo = m_GBM->GetDevice().GetSurface().LockFrontBuffer().Get();
    if (!bo)
    {
      CLog::Log(LOGERROR, "CWinSystemGbm::{} - failed to lock front buffer", __FUNCTION__);
      return false;
    }
  }

  auto result = m_DRM->SetVideoMode(res, bo);

  // Complete Kodi's queued native modeset before the next EGL buffer swap.
  // This existing GBM synchronization is required for ordinary HDR as well;
  // it does not set DV signaling or override Kodi's HDR/SDR policy.
  if (result && std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    FlipPage(true, false, false);

  auto delay =
      std::chrono::milliseconds(CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                                    "videoscreen.delayrefreshchange") *
                                100);
  if (delay > 0ms)
    m_dispResetTimer.Set(delay);

  return result;
}

#ifdef HAVE_DVBRIDGE
void CWinSystemGbm::TrackTVLedEdid(CTVLedEdidRecovery::Owner owner)
{
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (m_tvLedEdidRecovery.Matches(owner) || !connector || !SupportsNativeDVOutput())
    return;

  if (m_publishedEdidBlob == 0 || m_publishedEdidBlob == UINT64_MAX)
    return;

  m_tvLedEdidRecovery.Track(owner, connector->GetId(), m_publishedEdidBlob, m_displayEdid,
                            DVBRIDGE::DiagnosticNowMs());
  if (m_tvLedEdidRecovery.Matches(owner))
    m_tvLedEdidMode = m_currentModeId;
}

CTVLedEdidRecovery::Result CWinSystemGbm::InspectTVLedEdid()
{
  const auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  return m_tvLedEdidRecovery.Inspect(connector ? connector->GetId() : 0,
                                    m_publishedEdidBlob, m_displayEdid,
                                    m_currentModeId == m_tvLedEdidMode && SupportsNativeDVOutput(),
                                    DVBRIDGE::DiagnosticNowMs());
}

bool CWinSystemGbm::RefreshDisplayInfoForVideo()
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto id = connector && connector->IsConnected() ? *connector->GetConnectorId() : 0;
  const uint64_t observationStart = DVBRIDGE::DiagnosticNowMs();
  uint64_t publishedBlob = UINT64_MAX;
  uint32_t maxClock{};
  auto edid = id ? connector->GetEDID(&publishedBlob, &maxClock) : std::vector<uint8_t>{};
  // Retry one torn or failed cached observation, never a confirmed withdrawal.
  if (id && publishedBlob == UINT64_MAX)
    edid = connector->GetEDID(&publishedBlob, &maxClock);
  if (edid.empty())
    maxClock = 0;
  if (connector && m_publishedEdidBlob && m_publishedEdidBlob != UINT64_MAX && !publishedBlob &&
      m_currentModeId == m_tvLedEdidMode &&
      m_tvLedEdidRecovery.PublishedLoss(connector->GetId(), m_displayEdid, observationStart))
    DVBRIDGE::DiagnosticLog(LOGDEBUG, "CB1 TV-led recovery: published EDID withdrawn");
  m_publishedEdidBlob = publishedBlob;
  std::lock_guard lock(m_lldvEdidMutex);
  const bool bytesChanged = edid != m_displayEdid;
  const bool videoChanged = id != m_lldvEdidConnector || maxClock != m_maxModeClock ||
                            (bytesChanged && !SameVideoSink(edid, m_displayEdid));
  if (bytesChanged || videoChanged)
  {
    // Publish the parser, Studio model and timing decisions as one snapshot.
    auto information = edid.empty() ? nullptr : UTILS::CDisplayInfo::Create(edid);
    m_displayEdid = std::move(edid);
    m_info = std::move(information);
    m_maxModeClock = maxClock;
    m_lldvDisplay = DVBRIDGE::ReadLldvDisplay(m_displayEdid.data(), m_displayEdid.size());
    m_lldvModel = m_info ? m_info->Model() : std::string{};
    m_lldvEdidConnector = id;
    if (videoChanged)
    {
      ++m_lldvEdidGeneration;
      m_lldvRejectedTimings = {};
    }
    DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge display refresh: connector={} video_changed={}",
                            id, videoChanged);
  }
  if (connector)
    connector->PublishEdid(m_info ? publishedBlob : 0, m_info ? m_lldvEdidGeneration : 0);
  return videoChanged;
}

namespace
{
double DVOutputTimingRate(const drmModeModeInfo* mode)
{
  if (!mode || !mode->hdisplay || (mode->hdisplay & 1) || !mode->vdisplay ||
      mode->hdisplay > 3840 || mode->vdisplay > 2160 ||
      uint64_t(mode->hdisplay) * mode->vdisplay < 5 * 3072u ||
      mode->vscan > 1 ||
      (mode->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN | DRM_MODE_FLAG_3D_MASK)))
    return 0.0;
  const double rate = mode->htotal && mode->vtotal
                          ? mode->clock * 1000.0 / mode->htotal / mode->vtotal
                          : 0.0;
  return CResolutionUtils::IsCB1RefreshRate(rate) ? rate : 0.0;
}

// drm_dvbridge_validate() only accepts TV-Led Dolby Vision at 1080p and 2160p.
bool IsKernelNativeDVMode(const drmModeModeInfo* mode)
{
  return mode &&
         ((mode->hdisplay == 1920 && mode->vdisplay == 1080) ||
          (mode->hdisplay == 3840 && mode->vdisplay == 2160)) &&
         DVOutputTimingRate(mode) > 0.0;
}
} // namespace

bool CWinSystemGbm::SupportsDVOutputMode(bool requireCurrentMode) const
{
  if (!m_DRM) return false;
  if (DVOutputTimingRate(m_DRM->GetSelectedMode())) return true;
  if (requireCurrentMode) return false;
  auto* connector = m_DRM->GetConnector();
  if (!connector || !connector->IsConnected()) return false;
  for (int i = 0; i < connector->GetModesCount(); ++i)
    if (DVOutputTimingRate(connector->GetModeForIndex(i))) return true;
  return false;
}

bool CWinSystemGbm::SupportsKernelNativeDVMode(bool requireCurrentMode) const
{
  if (!m_DRM) return false;
  if (IsKernelNativeDVMode(m_DRM->GetSelectedMode())) return true;
  if (requireCurrentMode) return false;
  auto* connector = m_DRM->GetConnector();
  if (!connector || !connector->IsConnected()) return false;
  for (int i = 0; i < connector->GetModesCount(); ++i)
    if (IsKernelNativeDVMode(connector->GetModeForIndex(i))) return true;
  return false;
}

std::vector<CWinSystemGbm::DVOutputTiming> CWinSystemGbm::GetDVOutputTimings() const
{
  std::vector<DVOutputTiming> timings;
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected())
    return timings;

  for (int index = 0; index < connector->GetModesCount(); ++index)
  {
    const auto* mode = connector->GetModeForIndex(index);
    const double refresh = DVOutputTimingRate(mode);
    if (refresh > 0.0)
      timings.push_back({index, mode->hdisplay, mode->vdisplay, refresh});
  }
  return timings;
}

bool CWinSystemGbm::SupportsNativeDVOutput(bool requireCurrentMode) const
{
  if (!m_info || !m_info->SupportsStandardDolbyVision() ||
      !std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
    return false;
  auto* connector = m_DRM->GetConnector();
  if (!connector || !connector->IsConnected() || !SupportsDVOutputMode(requireCurrentMode))
    return false;
  const auto backend = CDVBridgeState::GetBackend(*connector);
  return (backend == CDVBridgeState::Backend::KERNEL &&
          SupportsKernelNativeDVMode(requireCurrentMode)) ||
      (backend == CDVBridgeState::Backend::NVIDIA && m_info->SupportsRGBQuantizationSelection());
}

bool CWinSystemGbm::CompleteDVBridgePage(int timeoutMs)
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->HasPendingCB1Page()) return true;
  if (!drm->CompleteCB1Page(timeoutMs)) return false;
  m_GBM->GetDevice().GetSurface().CompleteTransactionalBuffer(true);
  return true;
}

bool CWinSystemGbm::FlipDVBridgePage(CDVBridgeState& state, bool restore, bool async,
                                    bool retainSignal, struct gbm_bo* bo, unsigned hdr10Guard,
                                    const std::function<bool()>& stageGuiDestination)
{
  if (!CompleteDVBridgePage()) return false;
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !m_GBM || !state.Captured())
    return false;
  auto& surface = m_GBM->GetDevice().GetSurface();
  if (!bo) bo = surface.LockTransactionalBuffer();
  bool valid = bo != nullptr;
  if (valid && !restore)
  {
    const auto mode = drm->GetSelectedMode();
    const auto format = gbm_bo_get_format(bo);
    valid = mode && SupportsDVOutputMode() &&
            gbm_bo_get_width(bo) == mode->hdisplay && gbm_bo_get_height(bo) == mode->vdisplay &&
            (format == DRM_FORMAT_XRGB8888 || format == DRM_FORMAT_ARGB8888) &&
            !(mode->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN));
    if (valid)
    {
      const double rate = mode->htotal && mode->vtotal
                              ? mode->clock * 1000.0 / mode->htotal / mode->vtotal : 0.0;
      valid = CResolutionUtils::IsCB1RefreshRate(rate);
    }
  }
  const auto stage = [&]() {
    // Restore the old transport first, then apply the destination frame's guard.
    // The NVIDIA head restart discards the request and must replay both.
    if (!state.Stage(*drm, restore))
      return false;
    if (stageGuiDestination)
      return stageGuiDestination();
    return StageTransportPreferences() &&
           (!restore || !retainSignal || RequeueOutputProperties()) &&
           (!hdr10Guard || !drm->GetConnector()->SupportsProperty("DVBRIDGE_HDR10_DEEP_COLOR") ||
            drm->AddProperty(drm->GetConnector(), "DVBRIDGE_HDR10_DEEP_COLOR", hdr10Guard));
  };
  if (valid)
    valid = stage();
  bool accepted = false;
  bool restarted = false;
  // Hades RC2: restart an active NVIDIA head when only the transport depth changes.
  // A queued new mode already performs that link transition in its own commit.
  if (valid && restore && state.CapturedBackend() == CDVBridgeState::Backend::NVIDIA &&
      drm->IsActive() && drm->IsSelectedModeCommitted())
  {
    drm->SetActive(false);
    const bool off = drm->FlipPageTransactional(bo, true);
    drm->SetActive(true);
    if (off)
    {
      restarted = true;
      const bool staged = stage();
      accepted = drm->FlipPageTransactional(staged ? bo : nullptr, true);
    }
    else
      valid = stage();
  }
  if (!restarted)
    accepted = drm->FlipPageTransactional(valid ? bo : nullptr, restore, async);
  if (!drm->HasPendingCB1Page()) surface.CompleteTransactionalBuffer(accepted);
  if (accepted && restore)
  {
    surface.EndTransactionalMode();
    state.Restored();
  }
  return accepted;
}
#endif

void CWinSystemGbm::FlipPage(bool rendered, bool videoLayer, bool async)
{
  FlipPage(rendered, videoLayer, async, {});
}

bool CWinSystemGbm::FlipPage(bool rendered, bool videoLayer, bool async,
                             const std::shared_ptr<gbm_bo>& carrier,
                             bool guardFrame, uint32_t hdrBlob)
{
#ifdef HAVE_DVBRIDGE
  // Only this draw may acknowledge the retry, even if buffer acquisition fails.
  const bool videoFrame = std::exchange(m_videoFrameRendered, false);
  if (m_waitForNativeHDR10Frame && (!rendered || !videoFrame))
    return false;
#endif
  if (m_videoLayerBridge && !videoLayer)
  {
    // disable video plane when video layer no longer is active
    m_videoLayerBridge->Disable();
  }

  if (!ConnectorPreferencesAllowed())
    DeferConnectorPreferences();

  auto atomic = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  bool wideTransition = false;
  if (!StageNativeSDRSignal(rendered, wideTransition))
  {
    if (atomic) atomic->DiscardPendingColorRequest();
    m_queuedColorspace.reset();
    m_nativeSDRRetryAuto = RejectSDRHDMIFormat(m_nativeSDRFormat);
    if (!m_nativeSDRRetryAuto && m_nativeSDRActive)
      m_nativeSDRRejected = true;
    if (auto gui = CServiceBroker::GetGUI()) gui->GetWindowManager().MarkDirty();
    return false;
  }
#ifdef HAVE_DVBRIDGE
  if (rendered && !StageNativeHDR10())
  {
    if (atomic)
      atomic->DiscardPendingColorRequest();
    CompleteNativeHDR10(false, GetEotf() != KODI::UTILS::Eotf::PQ);
    return false;
  }
  if (auto* connector = atomic ? atomic->GetConnector() : nullptr;
      connector && atomic->GuiHDRBaseline(connector, "HDR_OUTPUT_METADATA"))
  {
    const auto colorspace = m_queuedColorspace ? m_queuedColorspace :
        atomic->GuiHDRBaseline(connector, "Colorspace");
    if (!rendered || !colorspace || !atomic->AddProperty(connector, "Colorspace", *colorspace) ||
        !atomic->StageFrameHDRMetadata(hdrBlob ? hdrBlob : m_queuedHdrMetadata.value_or(0)))
    {
      atomic->DiscardPendingColorRequest();
      if (auto* gui = CServiceBroker::GetGUI())
        gui->GetWindowManager().MarkDirty();
      return false;
    }
  }
#endif
  if (guardFrame && (!rendered || !atomic))
    return false;
  const bool transactional = rendered && atomic &&
      (guardFrame || carrier || atomic->HasColorRangeTransition());
  struct gbm_bo* bo = nullptr;

  if (rendered)
  {
    auto& surface = m_GBM->GetDevice().GetSurface();
    bo = carrier ? surface.AdoptTransactionalBuffer(carrier.get(), carrier)
                 : transactional ? surface.LockTransactionalBuffer() : surface.LockFrontBuffer().Get();
    if (transactional && !bo)
    {
      if (auto gui = CServiceBroker::GetGUI()) gui->GetWindowManager().MarkDirty();
      return false;
    }
  }

  // A refused colour request keeps the old scanout. Release its GBM buffers
  // only after a blocking replacement has completed, as in CB1 restoration.
  if (guardFrame)
  {
    if (hdrBlob && !atomic->StageFrameHDRMetadata(hdrBlob))
    {
      m_GBM->GetDevice().GetSurface().CompleteTransactionalBuffer(false);
      return false;
    }
    atomic->SetColorRangeTransition();
  }
  m_DRM->FlipPage(bo, rendered, videoLayer, transactional ? false : async);
#ifdef HAVE_DVBRIDGE
  if (rendered && atomic)
    CompleteNativeHDR10(atomic->LastPageAccepted() && !atomic->LastCommitFellBack(),
                        atomic->LastPageBusy());
#endif
  if (transactional)
  {
    auto& surface = m_GBM->GetDevice().GetSurface();
    surface.CompleteTransactionalBuffer(atomic->LastPageAccepted());
    if (atomic->LastPageAccepted()) surface.EndTransactionalMode();
  }

  if (rendered && atomic)
  {
    if (atomic->LastPageAccepted())
    {
      m_nativeSDRSubmitted = m_nativeSDRActive;
      m_nativeSDRFormatSubmitted = m_nativeSDRFormat;
      m_nativeSDRRetryAuto = false;
      if (!m_nativeSDRFormatSubmitted)
        m_nativeSDRColorFormatBefore.reset();
    }
    else if (wideTransition)
    {
      // Retain the previous framebuffer and render the next frame into BT.709.
      m_queuedColorspace.reset();
      if (!atomic->LastPageBusy())
      {
        m_nativeSDRRetryAuto = RejectSDRHDMIFormat(m_nativeSDRFormat);
        if (!m_nativeSDRRetryAuto)
          m_nativeSDRRejected = true;
      }
      if (auto gui = CServiceBroker::GetGUI()) gui->GetWindowManager().MarkDirty();
    }
  }

  if (ConnectorPreferencesAllowed())
  {
    UpdateDriverLimitedRange();
    RetryConnectorProperties();
  }

  // !videoLayer alone cannot gate teardown: FlipPage also runs with videoLayer
  // false during a mode switch or renderer swap. use_count reaches 1 only when
  // CRendererDRMPRIME drops its bridge reference, which happens at video stop.
  if (m_videoLayerBridge && !videoLayer && m_videoLayerBridge.use_count() == 1)
  {
    // delete video layer bridge when video layer no longer is active
    m_videoLayerBridge.reset();

    //! @todo unify D2P and single-plane teardown behind one winsystem plane API
    m_DRM->ReleaseVideoPlane();
    auto* gui = m_DRM->GetGuiPlane();
    m_DRM->FindGuiPlane(gui->GetFormat(), gui->GetModifier());
  }
  if (atomic)
    return atomic->LastPageAccepted();
  return false;
}

bool CWinSystemGbm::OrdinaryShaderLimitedColor()
{
  UpdateDriverLimitedRange();
  return !m_driverLimitedRange &&
      m_shaderColorRange == static_cast<int>(ColorRange::LIMITED);
}

bool CWinSystemGbm::UseLimitedColor()
{
#ifdef HAVE_DVBRIDGE
  if (NativeHDR10Yuv())
    return false;
#endif
  // CB1 consumes the user's range in its own renderer and owns the wire conversion.
  if (!ConnectorPreferencesAllowed())
  {
    if (const auto limited = TransportLimitedColor()) return *limited;
    const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
    const auto restored = RestoredConnectorProperty(BROADCAST_RGB);
    const auto limited = connector ?
        connector->GetPropertyEnumValue(BROADCAST_RGB, BROADCAST_RGB_LIMITED) : std::nullopt;
    if ((restored && limited && *restored == *limited) || IsYuvRequested())
      return false;
    return GetColorRange() == ColorRange::LIMITED;
  }
  if (m_connectorPreferencesDeferred)
  {
    ApplyConnectorProperties();
    ApplyColorspace();
  }
  // The HDMI converter applies limited range for an explicit native YCbCr mode.
  const unsigned sdrFormat = NativeSDRPresentationFormat();
  if (SDRHDMIYcbcr(sdrFormat))
    return false;
  if (SDRHDMIPreencoded(sdrFormat))
    return true;
  UpdateDriverLimitedRange();
  bool driverLimited = m_driverLimitedRange;
  if (const auto connector = m_DRM ? m_DRM->GetConnector() : nullptr;
      connector && (m_rangeRequest.queued || m_formatRequest.queued))
  {
    const auto range = m_rangeRequest.queued ? std::optional<uint64_t>(m_rangeRequest.target) :
        connector->GetPropertyValue(BROADCAST_RGB);
    const auto limited = connector->GetPropertyEnumValue(BROADCAST_RGB, BROADCAST_RGB_LIMITED);
    const auto format = m_formatRequest.queued ? std::optional<uint64_t>(m_formatRequest.target) :
        connector->GetPropertyValue(COLOR_FORMAT);
    driverLimited = (range && limited && *range == *limited) || IsYuvFormat(*connector, format);
  }
  return !driverLimited && m_shaderColorRange == static_cast<int>(ColorRange::LIMITED);
}

float CWinSystemGbm::GetFrameLatencyAdjustment()
{
  const auto* crtc = m_DRM ? m_DRM->GetCrtc() : nullptr;
  if (!crtc)
    return 0.0f;

  const auto period = RefreshPeriod(GetGfxContext().GetFPS());
  if (period == 0ns)
    return 0.0f;

  uint64_t sequence{0};
  uint64_t vblank{0};
  if (drmCrtcGetSequence(m_DRM->GetFileDescriptor(), crtc->GetCrtcId(), &sequence, &vblank) != 0 ||
      vblank == 0)
    return 0.0f;

  // DRM and steady_clock both use CLOCK_MONOTONIC on Linux.
  const std::chrono::steady_clock::time_point lastVblank{std::chrono::nanoseconds{vblank}};
  const auto elapsed = std::chrono::steady_clock::now() - lastVblank;
  // The timestamp is for the end of the vblank interval, so it is still ahead at its start.
  if (elapsed <= -period || elapsed >= maxVblankAgeInRefreshes * period)
    return 0.0f;

  // Only the elapsed part of the current refresh shortens the remaining wait.
  return std::chrono::duration<float, std::milli>(elapsed % period).count();
}

bool CWinSystemGbm::Hide()
{
  bool ret = m_DRM->SetActive(false);
  FlipPage(false, false, false);
  return ret;
}

bool CWinSystemGbm::Show(bool raise)
{
  bool ret = m_DRM->SetActive(true);
  FlipPage(false, false, false);
  return ret;
}

void CWinSystemGbm::Register(IDispResource* resource)
{
  std::unique_lock lock(m_resourceSection);
  m_resources.push_back(resource);
}

void CWinSystemGbm::Unregister(IDispResource* resource)
{
  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*>::iterator i = find(m_resources.begin(), m_resources.end(), resource);
  if (i != m_resources.end())
  {
    m_resources.erase(i);
  }
}

void CWinSystemGbm::OnLostDevice()
{
  if (m_dispReset) return;
  CLog::Log(LOGDEBUG, "{} - notify display change event", __FUNCTION__);
  m_dispReset = true;

  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*> resources = m_resources;

  for (auto resource : resources)
  {
    if (find(m_resources.begin(), m_resources.end(), resource) == m_resources.end())
      continue;

    resource->OnLostDisplay();
  }
}

void CWinSystemGbm::OnResetDisplay()
{
  CLog::Log(LOGDEBUG, "{} - notify display reset event", __FUNCTION__);

  std::unique_lock lock(m_resourceSection);
  std::vector<IDispResource*> resources = m_resources;

  for (auto resource : resources)
  {
    if (find(m_resources.begin(), m_resources.end(), resource) == m_resources.end())
      continue;

    resource->OnResetDisplay();
  }
}

std::unique_ptr<CVideoSync> CWinSystemGbm::GetVideoSync(CVideoReferenceClock* clock)
{
  return std::make_unique<CVideoSyncGbm>(clock);
}

std::vector<std::string> CWinSystemGbm::GetConnectedOutputs()
{
  std::vector<std::string> outputs;
  outputs.emplace_back(OUTPUT_NAME_DEFAULT);
  for (const auto& name : m_DRM->GetConnectedConnectorNames())
  {
    outputs.emplace_back(name);
  }
  return outputs;
}

bool CWinSystemGbm::SetVideoOutput(const VideoPicture* videoPicture)
{
  // Base: flip the gui/video plane role for the single shared output
  // plane on GBM. videoPicture set means a video is starting and the
  // output plane should be tracked as the video plane; nullptr means
  // playback ended and the plane reverts to the gui role.
  //
  // Format and modifier come from whichever plane is currently active.
  // EGL backends override this and rebuild the GBM/EGL output surface
  // at the target bit depth before chaining here, so by the time we
  // run the active plane's cached format reflects the post-rebuild
  // surface (e.g. AR30 for 10-bit content).
  CDRMPlane* current = m_DRM->GetGuiPlane() ? m_DRM->GetGuiPlane() : m_DRM->GetVideoPlane();
  if (!current)
    return false;

  return videoPicture ? m_DRM->FindVideoPlane(current->GetFormat(), current->GetModifier())
                      : m_DRM->FindGuiPlane(current->GetFormat(), current->GetModifier());
}

void CWinSystemGbm::SetColorimetry(const VideoPicture* videoPicture, bool nativeSDRShader)
{
  SetColorimetryForOutput(videoPicture, nativeSDRShader, {});
}

void CWinSystemGbm::SetColorimetryForOutput(const VideoPicture* videoPicture, bool nativeSDRShader,
                                           std::optional<bool> yuv)
{
  const bool nativeSDR = nativeSDRShader && videoPicture &&
                         videoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE &&
                         videoPicture->color_transfer != AVCOL_TRC_SMPTE2084 &&
                         videoPicture->color_transfer != AVCOL_TRC_ARIB_STD_B67;
  m_guiColorimetry = !videoPicture;
  m_nativeSDRVideo = nativeSDR;
  m_nativeSDRSource = nativeSDR && WantsNativeSDRBT2020(videoPicture);
  m_nativeSDRRejected = false;
  if (!m_nativeSDRSource)
    m_nativeSDRActive = false;
  if (!m_nativeSDRSource && m_nativeSDRCompositor)
  {
    SetGuiCompositing(0);
    m_nativeSDRCompositor = false;
  }

  m_queuedColorspace.reset();
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;

  // Adaptive follows the video: >8 bit content may need YCbCr, so evaluate when it starts or stops
  m_contentBits = videoPicture ? videoPicture->colorBits : 0;
  if (GetColorFormat() == ColorFormat::ADAPTIVE)
    ApplyColorFormat();

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty("Colorspace"))
    return;

  KODI::UTILS::Colorimetry colorimetry = KODI::UTILS::Colorimetry::DEFAULT;

  if (videoPicture)
  {
    colorimetry = KODI::UTILS::GetColorimetry(*videoPicture);
    if (nativeSDR)
      colorimetry = KODI::UTILS::Colorimetry::BT709_YCC;
  }

  m_colorimetry = colorimetry;
#ifdef HAVE_DVBRIDGE
  if (NativeHDR10Yuv() && videoPicture && videoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10)
    yuv = true;
#endif
  ApplyColorspace(yuv);
}

std::optional<uint64_t> CWinSystemGbm::NativeSDRBT2020Colorspace(
    std::optional<bool> yuvOverride) const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected() || !connector->GetType().starts_with("HDMI") ||
      !connector->SupportsProperty("Colorspace") ||
      connector->IsPropertyImmutable("Colorspace").value_or(false) || !m_info)
    return {};
  if (!SDRBT2020MaxBpc())
    return {};

  const auto format = SDRHDMIOutputFormat(true);
  const bool yuv = yuvOverride.value_or(SDRHDMIYcbcr(format) || (!format && IsYuvRequested()));
  const auto target = yuv ? KODI::UTILS::Colorimetry::BT2020_YCC :
                           KODI::UTILS::Colorimetry::BT2020_RGB;
  if (!m_info->SupportsColorimetry(target))
    return {};
  return connector->GetPropertyEnumValue("Colorspace", ColorimetryMap.at(target));
}

bool CWinSystemGbm::BeginFrameGuiComposite(bool guiWillRender)
{
  const bool wasNative = m_nativeSDRCompositor;
#ifdef HAVE_DVBRIDGE
  if (m_nativeSDRSource && SDRBT2020DeepColorSupported())
  {
    const auto key = SDRBT2020OutputKey();
    if (key != m_nativeSDRBT2020OutputKey)
    {
      m_nativeSDRBT2020OutputKey = key;
      m_nativeSDRRejected = false;
    }
  }
#endif
  // Only the renderer that owns a single RGB scanout can compose both layers
  // into BT.2020. Keep the existing CMS and CB1 transport owners independent.
  const bool wide = m_nativeSDRSource && !m_nativeSDRRejected && ConnectorPreferencesAllowed() &&
                    m_DRM && m_DRM->GetVideoPlane() && !m_DRM->GetGuiPlane() &&
                    !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(
                        "videoscreen.cmsenabled") &&
                    NativeSDRBT2020Colorspace().has_value() &&
                    (!SDRBT2020DeepColorSupported() || GetOutputBitDepth() >= 10);
  if (wide && (!m_nativeSDRCompositor || !IsHdrComposite()))
    m_nativeSDRCompositor = SetGuiCompositing(AVCOL_TRC_BT2020_10);
  else if (!wide && m_nativeSDRCompositor)
  {
    SetGuiCompositing(0);
    m_nativeSDRCompositor = false;
  }

  const bool compositing = BeginGuiComposite(guiWillRender);
  m_nativeSDRActive = wide && m_nativeSDRCompositor && compositing;
  if (wide && !m_nativeSDRActive)
  {
    SetGuiCompositing(0);
    m_nativeSDRCompositor = false;
    m_nativeSDRRejected = true;
  }
  if (wasNative != m_nativeSDRCompositor)
  {
    // BeginRender ran before negotiation. Match the GUI shaders to the FBO
    // so the first frame also applies display range only once.
    GetRenderSystem()->UpdateGUIShaderColorState();
  }
  return compositing;
}

bool CWinSystemGbm::StageNativeSDRSignal(bool rendered, bool& wideTransition)
{
  wideTransition = false;
  m_nativeSDRFormat = m_nativeSDRFormatSubmitted;
  if (rendered)
    m_nativeSDRFormat = NativeSDRPresentationFormat();
  if (!m_nativeSDRRetryAuto && !m_nativeSDRFormat && !m_nativeSDRFormatSubmitted && !m_nativeSDRSubmitted &&
      (!rendered || (!m_nativeSDRActive && !m_nativeSDRRejected)))
    return true;

  const bool wide = rendered ? m_nativeSDRActive.load() : m_nativeSDRSubmitted;
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !connector->SupportsProperty("Colorspace"))
  {
    m_nativeSDRSubmitted = false;
    return !wide && !m_nativeSDRFormat;
  }

  const unsigned formatPreference = m_nativeSDRFormat;
  const bool ycbcr = SDRHDMIYcbcr(formatPreference);
  const uint64_t nativeGuard = NativeSDRHDMIFormatGuard(formatPreference);
  if (SDRHDMIPreencoded(formatPreference) && !nativeGuard)
    return false;
  const uint64_t currentNativeGuard = connector->GetPropertyValue(SDR_HDMI_FORMAT).value_or(0);
  std::optional<bool> formatYuv = formatPreference ? std::optional{ycbcr} : std::nullopt;
  bool formatChanged = nativeGuard != currentNativeGuard;
  if (formatChanged && !drm->AddProperty(connector, SDR_HDMI_FORMAT, nativeGuard))
    return false;
  if ((m_nativeSDRFormat && !nativeGuard) || m_nativeSDRColorFormatBefore)
  {
    const auto current = connector->GetPropertyValue(COLOR_FORMAT);
    if (!m_nativeSDRColorFormatBefore)
      m_nativeSDRColorFormatBefore = current;
    const auto format = m_nativeSDRFormat && !nativeGuard ?
        connector->GetPropertyEnumValue(COLOR_FORMAT,
            SDRHDMIColorFormatName(formatPreference)) :
        m_nativeSDRColorFormatBefore;
    if (!format || !drm->AddProperty(connector, COLOR_FORMAT, *format))
      return false;
    formatChanged |= current != format;
    formatYuv = IsYuvFormat(*connector, format);
    m_formatRequest.queued = false;
  }

  // NVKMS selects the exact RGB depth from the guard. Leave the desktop
  // ceiling available for the next HDR or Dolby Vision transaction.
  const unsigned depth = m_guiColorimetry && SDRHDMIPreencoded(formatPreference) ?
      0 : SDRHDMIExactDepth(formatPreference);
  const bool nativeDepthChanged = connector->SupportsProperty(MAX_BPC) &&
      (nativeGuard || currentNativeGuard) &&
      (depth || SDRHDMIExactDepth(m_nativeSDRFormatSubmitted));
  if (nativeDepthChanged)
  {
    const uint64_t ceiling = depth ? depth : GetEffectiveMaxBpc(m_defaultMaxBpc);
    if (connector->GetPropertyValue(MAX_BPC) != ceiling)
    {
      if (!ceiling || !drm->AddProperty(connector, MAX_BPC, ceiling))
        return false;
      formatChanged = true;
    }
    m_bpcRequest.queued = false;
  }

  const auto committed = connector->GetPropertyValue("Colorspace");
  if (wide)
  {
    const auto target = NativeSDRBT2020Colorspace(formatYuv);
    if (!target || !drm->AddProperty(connector, "Colorspace", *target))
    {
      m_queuedColorspace.reset();
      m_nativeSDRRejected = true;
      return false;
    }
    m_queuedColorspace = target;
  }
  else
  {
    // An earlier wide request may have replaced the ordinary BT.709 request
    // before it was accepted, even when no wide frame was ever submitted.
    if (!m_nativeSDRRetryAuto && !m_nativeSDRSubmitted && !m_nativeSDRFormat && !m_nativeSDRFormatSubmitted &&
        m_queuedColorspace && m_queuedColorspace == committed)
      return true;
    ApplyColorspace(formatYuv);
    if (!m_queuedColorspace)
      return false;
  }

  const bool tagChanged = m_queuedColorspace != committed;
  bool depthChanged = false;
  if (SDRBT2020DeepColorSupported())
  {
    const auto maximum = depth ? std::optional<uint64_t>{depth} :
        wide ? SDRBT2020MaxBpc() : std::optional{GetEffectiveMaxBpc(m_defaultMaxBpc)};
    const uint64_t mode = formatPreference ? SDRHDMIAMDGuard(formatPreference) : wide ? 1 : 0;
    const auto current = connector->GetPropertyValue(MAX_BPC);
    const auto guard = connector->GetPropertyValue(SDR_BT2020_DEEP_COLOR);
    if (!maximum || !current || !guard)
      return false;
    const auto limits = connector->GetRangePropertyLimits(MAX_BPC);
    if (!limits)
      return false;
    const uint64_t ceiling = std::clamp(*maximum, limits->first, limits->second);
    depthChanged = ceiling != *current || *guard != mode;
    if ((depthChanged || m_nativeSDRRejected) &&
        (!drm->AddProperty(connector, MAX_BPC, ceiling) ||
         !drm->AddProperty(connector, SDR_BT2020_DEEP_COLOR, mode)))
      return false;
    m_bpcRequest.queued = false;
  }
  const bool changed = tagChanged || depthChanged || formatChanged;
  wideTransition = (wide || m_nativeSDRFormat) && (changed || !drm->IsSelectedModeCommitted());
  // Never attach a framebuffer in the new gamut to the old atomic request.
  if (changed || wideTransition)
    drm->SetColorRangeTransition();
  if (changed)
    drm->RequestModeset();
  return true;
}

void CWinSystemGbm::ApplyColorspace(std::optional<bool> yuvOverride)
{
  m_queuedColorspace.reset();
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return;

  auto connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty("Colorspace"))
    return;

  const KODI::UTILS::Colorimetry colorimetry = m_colorimetry;
  const bool yuv = yuvOverride ? *yuvOverride : IsYuvRequested();
  m_scanoutYuv = yuv;

  // The DRM Colorspace connector property controls what colorimetry tag the
  // driver transmits in the HDMI AVI InfoFrame (or DisplayPort VSC SDP). The
  // transmitted tag must match the pixel encoding actually on the wire.
  // Kodi scans out to an RGB primary plane (XR24/XR30/AB4H), which the driver sends as RGB or
  // converts when a YCbCr "color format" is requested. Signaling YCC while sending RGB, or the
  // opposite, causes most DP-to-HDMI bridges (incl. LSPCON) to misinterpret the signal.
  //
  // The CTA-861 standard (used by both HDMI and DisplayPort for colorimetry
  // signaling) defines explicit RGB variants only for wide-gamut spaces
  // (BT.2020_RGB, DCI-P3_RGB). BT.709 RGB and BT.601 RGB are signaled via
  // "Default", with the sink inferring primaries from the transmitted mode
  // (HD resolution -> BT.709, SD resolution -> BT.601).
  //
  // For YCbCr, wide gamut content is tagged BT2020_YCC and the rest BT709_YCC: the driver's
  // conversion does not depend on the resolution, so "Default" could read an SD mode as BT.601.
  KODI::UTILS::Colorimetry scanoutColorimetry;
  switch (colorimetry)
  {
    case KODI::UTILS::Colorimetry::BT2020_YCC:
    case KODI::UTILS::Colorimetry::BT2020_CYCC:
      scanoutColorimetry =
          yuv ? KODI::UTILS::Colorimetry::BT2020_YCC : KODI::UTILS::Colorimetry::BT2020_RGB;
      break;
    default:
      // BT709_YCC, SMPTE_170M_YCC and all other YCC variants map to Default for RGB, see above
      scanoutColorimetry =
          yuv ? KODI::UTILS::Colorimetry::BT709_YCC : KODI::UTILS::Colorimetry::DEFAULT;
      break;
  }

  std::optional<uint64_t> colorspace =
      connector->GetPropertyEnumValue("Colorspace", ColorimetryMap.at(scanoutColorimetry));
  if (!colorspace && yuv)
  {
    // no YCC variant listed: an untagged signal is better than a wrong one
    scanoutColorimetry = KODI::UTILS::Colorimetry::DEFAULT;
    colorspace =
        connector->GetPropertyEnumValue("Colorspace", ColorimetryMap.at(scanoutColorimetry));
  }

  if (colorspace)
  {
    CLog::LogF(LOGDEBUG, "setting connector colorspace to {} (source {}, {} output)",
               KODI::UTILS::ColorimetryToString(scanoutColorimetry),
               KODI::UTILS::ColorimetryToString(colorimetry), yuv ? "YCbCr" : "RGB");
    if (drm->AddProperty(connector, "Colorspace", *colorspace))
    {
      m_queuedColorspace = colorspace;
      drm->SetActive(true);
    }
  }
}

namespace
{
hdr_output_metadata MakeHDRMetadata(const VideoPicture& picture, KODI::UTILS::Eotf eotf)
{
  hdr_output_metadata hdr_metadata = {};

  hdr_metadata.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;
  hdr_metadata.hdmi_metadata_type1.eotf = static_cast<uint8_t>(eotf);
  hdr_metadata.hdmi_metadata_type1.metadata_type = KODI::UTILS::HDMI_STATIC_METADATA_TYPE1;

  if (hdr_metadata.hdmi_metadata_type1.eotf)
  {
    const AVMasteringDisplayMetadata* mdmd =
        KODI::UTILS::GetMasteringDisplayMetadata(picture);
    if (mdmd && mdmd->has_primaries)
    {
      // Convert to unsigned 16-bit values in units of 0.00002,
      // where 0x0000 represents zero and 0xC350 represents 1.0000
      for (int i = 0; i < 3; i++)
      {
        hdr_metadata.hdmi_metadata_type1.display_primaries[i].x =
            std::round(av_q2d(mdmd->display_primaries[i][0]) * 50000.0);
        hdr_metadata.hdmi_metadata_type1.display_primaries[i].y =
            std::round(av_q2d(mdmd->display_primaries[i][1]) * 50000.0);

        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - display_primaries[{}].x: {}",
                  __FUNCTION__, i, hdr_metadata.hdmi_metadata_type1.display_primaries[i].x);
        CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - display_primaries[{}].y: {}",
                  __FUNCTION__, i, hdr_metadata.hdmi_metadata_type1.display_primaries[i].y);
      }
      hdr_metadata.hdmi_metadata_type1.white_point.x =
          std::round(av_q2d(mdmd->white_point[0]) * 50000.0);
      hdr_metadata.hdmi_metadata_type1.white_point.y =
          std::round(av_q2d(mdmd->white_point[1]) * 50000.0);

      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - white_point.x: {}", __FUNCTION__,
                hdr_metadata.hdmi_metadata_type1.white_point.x);
      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - white_point.y: {}", __FUNCTION__,
                hdr_metadata.hdmi_metadata_type1.white_point.y);
    }
    if (mdmd && mdmd->has_luminance)
    {
      // Convert to unsigned 16-bit value in units of 1 cd/m2,
      // where 0x0001 represents 1 cd/m2 and 0xFFFF represents 65535 cd/m2
      hdr_metadata.hdmi_metadata_type1.max_display_mastering_luminance =
          std::round(av_q2d(mdmd->max_luminance));

      // Convert to unsigned 16-bit value in units of 0.0001 cd/m2,
      // where 0x0001 represents 0.0001 cd/m2 and 0xFFFF represents 6.5535 cd/m2
      hdr_metadata.hdmi_metadata_type1.min_display_mastering_luminance =
          std::round(av_q2d(mdmd->min_luminance) * 10000.0);

      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_display_mastering_luminance: {}",
                __FUNCTION__, hdr_metadata.hdmi_metadata_type1.max_display_mastering_luminance);
      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - min_display_mastering_luminance: {}",
                __FUNCTION__, hdr_metadata.hdmi_metadata_type1.min_display_mastering_luminance);
    }

    const AVContentLightMetadata* clmd = KODI::UTILS::GetContentLightMetadata(picture);
    if (clmd)
    {
      hdr_metadata.hdmi_metadata_type1.max_cll = clmd->MaxCLL;
      hdr_metadata.hdmi_metadata_type1.max_fall = clmd->MaxFALL;

      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_cll: {}", __FUNCTION__,
                hdr_metadata.hdmi_metadata_type1.max_cll);
      CLog::Log(LOGDEBUG, LOGVIDEO, "CWinSystemGbm::{} - max_fall: {}", __FUNCTION__,
                hdr_metadata.hdmi_metadata_type1.max_fall);
    }

  }
  return hdr_metadata;
}
} // namespace

bool CWinSystemGbm::CanKeepHDR10Signal(const VideoPicture& picture) const
{
#ifdef HAVE_DVBRIDGE
  // The handoff can reuse a conventional RGB framebuffer only.
  if (NativeHDR10Yuv())
    return false;
#endif
  const auto settingsComponent = CServiceBroker::GetSettingsComponent();
  const auto settings = settingsComponent ? settingsComponent->GetSettings() : nullptr;
  if (!settings || !settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY))
    return false;

  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm || !drm->HasQuirk(QUIRK_NEEDSPRIMARY) || !drm->IsActive() ||
      !drm->IsSelectedModeCommitted() || drm->LastCommitFellBack() ||
      drm->IsSDRRestorePending() || drm->HasPendingRequest() || drm->HasPendingCB1Page() ||
      drm->HasColorRangeTransition() || drm->HDR10PlusActive() || !m_hdrBlob.IsValid() ||
      m_eotf != KODI::UTILS::Eotf::PQ || picture.color_transfer != AVCOL_TRC_SMPTE2084 ||
      KODI::UTILS::GetColorimetry(picture) != m_colorimetry || !m_queuedColorspace)
    return false;

  auto* connector = drm->GetConnector();
  const auto* crtc = drm->GetCrtc();
  if (!connector || !crtc)
    return false;

  // An HDR10+ source can retain the static PQ signal when the output cannot send HDR10+.
  if (picture.hdrType != StreamHdrType::HDR_TYPE_HDR10 &&
      (picture.hdrType != StreamHdrType::HDR_TYPE_HDR10PLUS ||
       (connector->SupportsProperty("HDR10PLUS_METADATA") &&
        (!m_info || m_info->HDR10PlusVersion() >= 0))))
    return false;

  return crtc->GetPropertyValue("ACTIVE") == 1 &&
      connector->GetPropertyValue("HDR_OUTPUT_METADATA") == m_hdrBlob.Get() &&
      connector->GetPropertyValue("Colorspace") == m_queuedColorspace;
}

bool CWinSystemGbm::PresentHDR10Handoff(const VideoPicture& picture, bool pixelsChanged)
{
  if (!CanKeepHDR10Signal(picture))
    return false;

  const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
  auto metadata = MakeHDRMetadata(picture, m_eotf);
  if (pixelsChanged)
    metadata.hdmi_metadata_type1.max_cll = metadata.hdmi_metadata_type1.max_fall = 0;
  CDRMPropertyBlob candidate(drm->GetFileDescriptor(), &metadata, sizeof(metadata));
  if (!candidate.IsValid())
    return false;

  auto& surface = m_GBM->GetDevice().GetSurface();
  auto* buffer = surface.LockTransactionalBuffer();
  const bool accepted = buffer && drm->FlipPageWithHDR10Metadata(buffer, candidate.Get());
  surface.CompleteTransactionalBuffer(accepted);
  if (!accepted)
    return false;

  surface.EndTransactionalMode();
  m_hdrBlob = std::move(candidate);
  m_hdrWire = metadata;
  m_queuedHdrMetadata = m_hdrBlob.Get();
  CLog::Log(LOGDEBUG, "HDR10 handoff committed picture and metadata blob {} together", m_hdrBlob.Get());
  return true;
}

bool CWinSystemGbm::SetHDR(const VideoPicture* videoPicture)
{
  if (!videoPicture)
    if (auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM))
      drm->SetSDRRestorePending(true);
  m_queuedHdrMetadata = 0;
  m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
  m_hdrBlob.Reset();
  m_hdrWire.reset();
  auto settingsComponent = CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return false;

  auto settings = settingsComponent->GetSettings();
  if (!settings)
    return false;

  if (!settings->GetBool(SETTING_WINSYSTEM_IS_HDR_DISPLAY))
    return false;

  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector)
    return false;

  if (!videoPicture)
  {
    if (connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    {
      CLog::LogF(LOGDEBUG, "clearing HDR_OUTPUT_METADATA");
      drm->AddProperty(connector, "HDR_OUTPUT_METADATA", 0);
      drm->SetActive(true);

    }

    return false;
  }

  // Only enable HDR for PQ (HDR10/HDR10+/DV) or HLG transfer functions
  if (videoPicture->color_transfer != AVCOL_TRC_SMPTE2084 &&
      videoPicture->color_transfer != AVCOL_TRC_ARIB_STD_B67)
  {
    return false;
  }

  KODI::UTILS::Eotf eotf = KODI::UTILS::GetEOTF(*videoPicture);

  if (connector->SupportsProperty("HDR_OUTPUT_METADATA") && m_info &&
      m_info->SupportsHDRStaticMetadataType1() && m_info->SupportsEOTF(eotf))
  {
    const auto hdr_metadata = MakeHDRMetadata(*videoPicture, eotf);
    if (hdr_metadata.hdmi_metadata_type1.eotf)
    {
      m_hdrBlob = CDRMPropertyBlob(drm->GetFileDescriptor(), &hdr_metadata, sizeof(hdr_metadata));
    }

    if (!m_hdrBlob.IsValid() ||
        !drm->AddProperty(connector, "HDR_OUTPUT_METADATA", m_hdrBlob.Get()))
    {
      m_hdrBlob.Reset();
      CLog::LogF(LOGWARNING, "HDR output rejected: metadata blob allocation or property staging failed");
      return false;
    }
    m_eotf = eotf;
    m_hdrWire = hdr_metadata;
      m_queuedHdrMetadata = m_hdrBlob.Get();
    drm->SetSDRRestorePending(false);
    drm->SetActive(true);
  }
  else
  {
    CLog::LogF(LOGWARNING, "HDR output unavailable: metadata_property={} display_metadata={} eotf_supported={}",
               connector->SupportsProperty("HDR_OUTPUT_METADATA"),
               m_info && m_info->SupportsHDRStaticMetadataType1(),
               m_info && m_info->SupportsEOTF(eotf));
  }

  return m_hdrBlob.IsValid();
}

#ifdef HAVE_DVBRIDGE
std::pair<uint32_t, uint64_t> CWinSystemGbm::GuiConnectorEpoch() const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected())
    return {};
  std::lock_guard lock(m_lldvEdidMutex);
  const auto id = *connector->GetConnectorId();
  return {id, id == m_lldvEdidConnector ? m_lldvEdidGeneration : 0};
}

bool CWinSystemGbm::GuiHDR10SignalSupported(std::optional<uint64_t> restoredBpc) const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !m_info || !m_info->SupportsHDRStaticMetadataType1() ||
      !m_info->SupportsEOTF(KODI::UTILS::Eotf::PQ) ||
      !connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    return false;
  const bool yuv = IsYuvRequested();
  const auto maxBpc = GetEffectiveMaxBpc(restoredBpc);
  return (!maxBpc || maxBpc >= 10) &&
         (!connector->GetType().starts_with("HDMI") || m_info->SupportsHDMI10Bit(yuv)) &&
         connector->GetPropertyEnumValue("Colorspace", yuv ? "BT2020_YCC" : "BT2020_RGB") &&
         connector->GetPropertyEnumValue("Colorspace", yuv ? "BT709_YCC" : "Default");
}

std::optional<uint64_t> CWinSystemGbm::StageGuiHDR10(bool hdr,
                                                          unsigned whiteNits,
                                                          NativeCurveHDR& packet)
{
  const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm->GetConnector();
  if (!connector || !connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    return {};
  const bool yuv = IsYuvRequested();
  const auto colorspace = connector->GetPropertyEnumValue(
      "Colorspace", hdr ? (yuv ? "BT2020_YCC" : "BT2020_RGB") :
                          (yuv ? "BT709_YCC" : "Default"));
  if (!colorspace)
    return {};
  if (hdr)
  {
    auto& type1 = packet.wire.hdmi_metadata_type1;
    type1.eotf = 2; // CTA-861 SMPTE ST 2084
    type1.display_primaries[0] = {35400, 14600};
    type1.display_primaries[1] = {8500, 39850};
    type1.display_primaries[2] = {6550, 2300};
    type1.white_point = {15635, 16450};
    type1.max_display_mastering_luminance = whiteNits;
    type1.max_cll = whiteNits;
    type1.max_fall = whiteNits;
    packet.blob = CDRMPropertyBlob(drm->GetFileDescriptor(), &packet.wire, sizeof(packet.wire));
    if (!packet.blob.IsValid())
      return {};
  }
  if (hdr && connector->GetPropertyValue(SDR_HDMI_FORMAT).value_or(0) &&
      !drm->AddProperty(connector, SDR_HDMI_FORMAT, 0))
    return {};
  if (!drm->AddProperty(connector, "Colorspace", *colorspace) ||
      !drm->StageFrameHDRMetadata(hdr ? packet.blob.Get() : 0))
    return {};
  drm->AllowModeset();
  return colorspace;
}

void CWinSystemGbm::CompleteGuiHDR10(bool hdr, uint64_t colorspace, NativeCurveHDR& packet)
{
  const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* connector = drm->GetConnector();
  const auto ordinary = connector ? connector->GetPropertyEnumValue(
      "Colorspace", IsYuvRequested() ? "BT709_YCC" : "Default") : std::nullopt;
  drm->RecordGuiHDR(hdr ? packet.blob.Get() : 0, ordinary.value_or(0));
  m_hdrBlob = std::move(packet.blob);
  m_hdrWire = hdr ? std::optional{packet.wire} : std::nullopt;
  m_queuedHdrMetadata = hdr ? m_hdrBlob.Get() : 0;
  m_queuedColorspace = colorspace;
  m_eotf = hdr ? KODI::UTILS::Eotf::PQ : KODI::UTILS::Eotf::TRADITIONAL_SDR;
  m_colorimetry = hdr ? KODI::UTILS::Colorimetry::BT2020_YCC :
                        KODI::UTILS::Colorimetry::DEFAULT;
}

void CWinSystemGbm::DetachGuiHDR10()
{
  // Leave the actual flip to the new owner. DV transport can acquire the same
  // scanout without competing with an ordinary-video SDR restoration.
  const auto drm = std::static_pointer_cast<CDRMAtomic>(m_DRM);
  const auto* connector = drm->GetConnector();
  m_queuedHdrMetadata = 0;
  m_queuedColorspace.reset();
  m_hdrWire.reset();
  if (connector && drm->GuiHDRBaseline(connector, "HDR_OUTPUT_METADATA"))
  {
    m_queuedColorspace = drm->GuiHDRBaseline(connector, "Colorspace");
    NativeCurveHDR packet;
    if (const auto colorspace = StageGuiHDR10(false, 0, packet))
      m_queuedColorspace = colorspace;
  }
  m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
  m_colorimetry = KODI::UTILS::Colorimetry::DEFAULT;
}

bool CWinSystemGbm::NativePQBlobCommitted(const CDRMConnector& connector) const
{
  return m_eotf == KODI::UTILS::Eotf::PQ && m_hdrWire && m_hdrBlob.IsValid() &&
         connector.ReadPropertyValue("HDR_OUTPUT_METADATA") == m_hdrBlob.Get();
}

bool CWinSystemGbm::PrepareNativeCurveHDR(const VideoSourceSideData& source, bool pixelsChanged,
                                          NativeCurveHDR& candidate) const
{
  if (!m_hdrWire || !m_hdrBlob.IsValid() || m_eotf != KODI::UTILS::Eotf::PQ)
    return false;

  // Kodi owns the native mastering packet. The post-curve image has unknown CLL/FALL.
  candidate.wire = *m_hdrWire;
  const auto* light = pixelsChanged ? nullptr : source.StaticLight();
  auto& payload = candidate.wire.hdmi_metadata_type1;
  payload.max_cll = light ? light->MaxCLL : 0;
  payload.max_fall = light ? light->MaxFALL : 0;
  if (std::memcmp(&candidate.wire, &*m_hdrWire, sizeof(candidate.wire)) != 0)
  {
    candidate.blob = CDRMPropertyBlob(m_DRM->GetFileDescriptor(), &candidate.wire, sizeof(candidate.wire));
    if (!candidate.blob.IsValid())
      return false;
    candidate.id = candidate.blob.Get();
  }
  else if (auto* connector = m_DRM->GetConnector(); !connector ||
           connector->GetPropertyValue("HDR_OUTPUT_METADATA") != m_hdrBlob.Get())
    candidate.id = m_hdrBlob.Get();
  return true;
}

void CWinSystemGbm::AcceptNativeCurveHDR(NativeCurveHDR& candidate)
{
  if (!candidate.blob.IsValid())
    return;
  m_hdrBlob = std::move(candidate.blob);
  m_hdrWire = candidate.wire;
  m_queuedHdrMetadata = m_hdrBlob.Get();
}
#endif

bool CWinSystemGbm::RequeueOutputProperties()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector) return false;
  bool valid = true;
  if (m_queuedColorspace)
    valid &= drm->AddProperty(connector, "Colorspace", *m_queuedColorspace);
  if (m_queuedHdrMetadata && connector->SupportsProperty("HDR_OUTPUT_METADATA"))
    valid &= drm->AddProperty(connector, "HDR_OUTPUT_METADATA", *m_queuedHdrMetadata);
  drm->AllowModeset();
  return valid;
}

#ifdef HAVE_DVBRIDGE
bool CWinSystemGbm::StageOrdinaryHDR10Recovery()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector)
    return false;
  if (connector->SupportsProperty("HDR_OUTPUT_METADATA") &&
      !drm->AddProperty(connector, "HDR_OUTPUT_METADATA", 0))
    return false;
  if (connector->SupportsProperty("Colorspace"))
  {
    const auto value = connector->GetPropertyEnumValue("Colorspace", "Default");
    if (!value || !drm->AddProperty(connector, "Colorspace", *value))
      return false;
  }
  drm->SetActive(true);
  return true;
}

void CWinSystemGbm::CompleteOrdinaryHDR10Recovery()
{
  m_hdrBlob.Reset();
  m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
  m_colorimetry = KODI::UTILS::Colorimetry::DEFAULT;
}
#endif

bool CWinSystemGbm::IsHDRDisplay()
{
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm)
    return false;

  auto connector = drm->GetConnector();
  if (!connector)
    return false;

  return connector->SupportsProperty("HDR_OUTPUT_METADATA") && m_info &&
         m_info->SupportsHDRStaticMetadataType1();
}

#ifdef HAVE_DVBRIDGE
namespace
{
// Five supported CTA timings, each with or without the optional 16:9 flag.
int LldvTimingIndex(const drmModeModeInfo* mode, bool cta93FractionalOnly)
{
  if (!mode)
    return -1;

  // A fractional CTA timing can be reported at 10 kHz clock precision.
  const bool fractional = mode->clock == 296703 || mode->clock == 296700;
  if (mode->hdisplay != 3840 || mode->vdisplay != 2160 || mode->vtotal != 2250 ||
      mode->vsync_start != 2168 || mode->vsync_end != 2178 || mode->hskew || mode->vscan ||
      (mode->clock != 297000 && !fractional) ||
      (mode->flags & ~DRM_MODE_FLAG_PIC_AR_16_9) !=
          (DRM_MODE_FLAG_PHSYNC | DRM_MODE_FLAG_PVSYNC))
    return -1;

  if (cta93FractionalOnly && (mode->htotal != 5500 || !fractional))
    return -1;

  const int aspect = (mode->flags & DRM_MODE_FLAG_PIC_AR_16_9) ? 5 : 0;
  if (mode->htotal == 5500 && mode->hsync_start == 5116 && mode->hsync_end == 5204)
    return aspect + fractional;
  if (mode->htotal == 5280 && mode->hsync_start == 4896 && mode->hsync_end == 4984 &&
      !fractional)
    return aspect + 2;
  if (mode->htotal == 4400 && mode->hsync_start == 4016 && mode->hsync_end == 4104)
    return aspect + 3 + fractional;
  return -1;
}
} // namespace

bool CWinSystemGbm::FlipPlayerLedPage(CDVBridgeState& state,
                                     const DVBRIDGE::LldvTransport& packed, bool async,
                                     gbm_bo* carrier, std::shared_ptr<void> lease, bool guiOutput)
{
  using namespace DVBRIDGE;
  if (!CompleteDVBridgePage())
  {
    if (guiOutput && carrier && m_GBM)
      m_GBM->GetDevice().GetSurface().CompleteTransactionalBuffer(false);
    return false;
  }
  auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  if (!drm) return false;
  const auto reject = [&]() {
    if (guiOutput && carrier && m_GBM)
      m_GBM->GetDevice().GetSurface().CompleteTransactionalBuffer(false);
    return drm->FlipPageTransactional(nullptr);
  };
  if (!m_GBM || drm->IsSDRRestorePending()) return reject();

  const auto status = GetLldvConnectorStatus();
  const int preference = packed.forced ? LLDV_FORCE_422_10 :
      packed.experimentalPacked12 ? LLDV_PACKED_422_12 : static_cast<int>(packed.format);
  const auto admitted = guiOutput ? SelectGuiLldvTransport(status, packed.experimentalPacked12) :
                                      SelectLldvTransport(status, preference);
  if (!packed.connectorId || !(packed == admitted))
    return reject();

  const char* name = packed.rgbScanoutBits > 8 ? LldvNativeEnumName(packed.format) :
      packed.forced ? "YCbCr 4:2:2 10 bits forced" :
      packed.format == LldvFormat::Y422_10 ? "YCbCr 4:2:2 10 useful bits" :
      packed.experimentalPacked12 ? "YCbCr 4:2:2 12 bits packed" : "YCbCr 4:2:2 12 bits";
  auto* connector = drm->GetConnector();
  const auto value = connector ? connector->GetPropertyEnumValue("CB1_LLDV_FORMAT", name) :
                                 std::nullopt;
  if (!value || (!state.Captured() && !state.CapturePlayerLed(*drm))) return reject();

  // The caller has swapped the packed carrier into the existing GBM surface.
  auto& surface = m_GBM->GetDevice().GetSurface();
  auto* bo = guiOutput ? carrier : carrier ? surface.AdoptTransactionalBuffer(carrier, std::move(lease)) :
                                        surface.LockTransactionalBuffer();
  if (!bo) return reject();
  const auto format = gbm_bo_get_format(bo);
  const bool validFormat = packed.rgbScanoutBits == 16 ? format == DRM_FORMAT_ABGR16161616 :
      packed.rgbScanoutBits == 10 ?
      (format == DRM_FORMAT_XRGB2101010 || format == DRM_FORMAT_ARGB2101010 ||
       format == DRM_FORMAT_XBGR2101010 || format == DRM_FORMAT_ABGR2101010) :
      (format == DRM_FORMAT_XRGB8888 || format == DRM_FORMAT_ARGB8888);
  const bool ready = validFormat &&
      gbm_bo_get_width(bo) == 3840 && gbm_bo_get_height(bo) == 2160 &&
      state.StagePlayerLed(*drm, *value, packed.rgbScanoutBits == 16 ? 12 : packed.rgbScanoutBits) &&
      (guiOutput || StageTransportPreferences());
  const bool stable = status.timingCommitted && status.active == packed.format &&
                      status.activeForced == packed.forced &&
                      status.activeRgbScanoutBits == packed.rgbScanoutBits &&
                      status.activeExperimentalPacked12 == packed.experimentalPacked12;
  if (ready)
  {
    drm->StageHDR10Plus(std::nullopt, 0);
    if (!stable)
      drm->AllowModeset();
  }
  const auto* mode = ready && !stable ? drm->GetSelectedMode() : nullptr;
  const int timing = LldvTimingIndex(mode, status.cta93FractionalOnly);
  const int clock = mode ? mode->clock : 0;
  const int htotal = mode ? mode->htotal : 0;
  bool formatRejected = false;
  const bool accepted = drm->FlipPageTransactional(ready ? bo : nullptr, false, async && stable,
      ready && !stable && timing >= 0 ? &formatRejected : nullptr);
  if (formatRejected && !guiOutput)
  {
    std::lock_guard lock(m_lldvEdidMutex);
    if (packed.connectorId == m_lldvEdidConnector && packed.edidGeneration == m_lldvEdidGeneration)
      m_lldvRejectedTimings[timing] |= LldvTransportBit(packed);
  }
  if (!accepted && !stable)
    CLog::Log(LOGWARNING, "CB1 LLDV: DRM commit refused connector={} edid_generation={} format={} forced={} staged={} clock={} htotal={} format_rejected={}",
              packed.connectorId, packed.edidGeneration, name, packed.forced, ready, clock, htotal,
              formatRejected);
  if (!drm->HasPendingCB1Page()) surface.CompleteTransactionalBuffer(accepted);
  return accepted;
}

std::pair<uint64_t, std::string> CWinSystemGbm::SDRBT2020OutputKey() const
{
  std::lock_guard lock(m_lldvEdidMutex);
  return {m_lldvEdidGeneration, m_currentModeId};
}

std::optional<uint64_t> CWinSystemGbm::ConvertedSDRBT2020Yuv422() const
{
  // An RGB framebuffer remains the renderer's input to AMD's limited-range YCbCr CSC.
  if (!SDRBT2020DeepColorSupported() || !SDRBT2020MaxBpc() || !m_DRM ||
      !m_DRM->HasQuirk(QUIRK_AMD_HDR10_HDMI_AUTO_FORMAT) || !m_info ||
      !m_info->SupportsYCbCr422() ||
      !m_info->SupportsColorimetry(KODI::UTILS::Colorimetry::BT2020_YCC))
    return {};
  const auto format = GetColorFormat();
  if (format != ColorFormat::YUV422 &&
      (format != ColorFormat::AUTO || !m_info->HDMIWithoutRGBDeepColor()))
    return {};
  auto* connector = m_DRM->GetConnector();
  if (!connector || !connector->IsConnected() || connector->GetType() != "HDMI-A" ||
      connector->IsPropertyImmutable(COLOR_FORMAT).value_or(true) ||
      connector->IsPropertyImmutable(BROADCAST_RGB).value_or(true) ||
      !connector->GetPropertyValue(COLOR_FORMAT) || !connector->GetPropertyValue(BROADCAST_RGB) ||
      !connector->GetPropertyEnumValue("Colorspace", "BT2020_YCC"))
    return {};
  return connector->GetPropertyEnumValue(COLOR_FORMAT, "YUV 4:2:2");
}

CWinSystemGbm::SDRBT2020Support CWinSystemGbm::GetSDRBT2020Support(bool nativeFormat) const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  const auto format = SDRHDMIOutputFormat(true);
  const bool yuv = SDRHDMIYcbcr(format) || (!format &&
      (nativeFormat ? IsYuvRequested() : ConvertedSDRBT2020Yuv422().has_value()));
  const auto target = yuv ? KODI::UTILS::Colorimetry::BT2020_YCC :
                            KODI::UTILS::Colorimetry::BT2020_RGB;
  if (!connector || !connector->IsConnected() || !connector->GetType().starts_with("HDMI") ||
      connector->IsPropertyImmutable("Colorspace").value_or(true) ||
      !connector->GetPropertyEnumValue("Colorspace", ColorimetryMap.at(target)))
    return SDRBT2020Support::Driver;
  if (!SDRBT2020MaxBpc())
    return SDRBT2020Support::Driver;
  if (!m_info || !m_info->SupportsColorimetry(target))
    return SDRBT2020Support::Display;
  return SDRBT2020Support::Available;
}

namespace
{
OutputRequest RequestedSignal(const VideoProcessingInfo& data,
                              const CDRMConnector::OutputProperties& props,
                              bool packedTen)
{
  const auto& output = data.output;
  if (output.flags && output.lldv)
  {
    using Encoding = VideoProcessingInfo::PlayerLed::Encoding;
    const auto encoding = output.lldv->encoding;
    return {encoding == Encoding::RGB ? OUTPUT_RGB :
            encoding == Encoding::YCbCr444 ? OUTPUT_444 : OUTPUT_422, output.bits};
  }
  if (output.flags & CDVPlaybackInfo::HDMI)
    return {OUTPUT_RGB, 8};

  // The committed guards describe Kodi's request. max bpc is only a ceiling.
  if (data.outputType == VideoOutputType::HDR10 || data.outputType == VideoOutputType::HDR10Plus)
  {
    auto request = HdrRequest(props.hdr, packedTen);
    if (!request.format)
      request.format = props.requestedColour;
    return request;
  }
  if (data.outputType == VideoOutputType::SDR)
  {
    const auto mode = props.sdr;
    if (mode && mode <= 8)
    {
      const auto depth = mode == 2 || mode == 5 || mode == 7 ? 8u :
                         mode == 3 || mode == 6 || mode == 8 ? 10u : 0u;
      return {mode <= 3 ? OUTPUT_444 : OUTPUT_RGB, depth};
    }
    const auto guard = props.wideSDR;
    if (guard >= 2 && guard <= 7)
      return {guard >= 4 && guard <= 6 ? OUTPUT_444 : OUTPUT_RGB,
              guard == 2 || guard == 5 ? 8u : guard == 3 || guard == 6 ? 10u : 0u};
  }
  return {props.requestedColour, 0};
}
} // namespace

OutputSample CWinSystemGbm::ReadOutputSample(const VideoProcessingInfo& data) const
{
  const auto drm = std::dynamic_pointer_cast<CDRMAtomic>(m_DRM);
  auto* connector = drm ? drm->GetConnector() : nullptr;
  if (!connector || !drm->GetCrtc() || !drm->IsActive())
    return {};

  const auto epoch = GuiConnectorEpoch();
  const auto& output = data.output;
  if (!epoch.first || (output.lldv && (output.lldv->connectorId != epoch.first ||
                                        output.lldv->edidGeneration != epoch.second)))
    return {};

  const auto crtc = drm->GetCrtc()->GetCrtcId();
  const auto props = connector->ReadOutputProperties(crtc);
  if (!props || epoch != GuiConnectorEpoch())
    return {};

  OutputSample sample;
  sample.request = RequestedSignal(data, *props, PackedHDR10TenBit());
  sample.minimum = sample.request.preferred &&
                   (props->hdr == 1 || data.outputType == VideoOutputType::HDR10Plus ||
                    (output.flags && output.minimumLinkBits && !output.lldv));
  sample.link = DecodeOutput(props->signal);
  sample.connection = sample.link.hdmi ? "HDMI" : GetStudioConnectorType();
  if (const auto* mode = drm->GetCommittedMode())
  {
    sample.width = mode->hdisplay;
    sample.height = mode->vdisplay;
    sample.interlaced = mode->flags & DRM_MODE_FLAG_INTERLACE;
    sample.refresh = drm->GetCommittedRefreshRate();
  }

  // Diagnostic consumers poll at UI cadence. Never query DRM on a video flip.
  if (DVBRIDGE::DiagnosticsEnabled())
  {
    const auto& request = sample.request;
    const auto& link = sample.link;
    const std::array<uint64_t, 9> key{epoch.first, epoch.second, crtc, output.stream,
                                     output.selectionRevision, request.format, request.bits,
                                     props->signal, static_cast<uint64_t>(sample.refresh * 1000)};
    bool changed;
    {
      std::lock_guard lock(m_lldvEdidMutex);
      changed = key != m_lastOutputLog;
      m_lastOutputLog = key;
    }
    if (changed)
      DVBRIDGE::DiagnosticEssentialLog(LOGINFO,
          "CB1 output connector={} epoch={} crtc={} stream={} selection={} mode={}x{} hz={:.3f} "
          "request={} bits={} source={} format={} bpc={} colour={} range={} eotf={} packed={} "
          "fallback={} picture={} revision={}",
          epoch.first, epoch.second, crtc, output.stream, output.selectionRevision, sample.width,
          sample.height, sample.refresh, request.format ? OutputFormatName(request.format) : "Auto",
          request.bits, link.readBack ? "readback" : link.format ? "programmed" : "unavailable",
          OutputFormatName(link.format), link.bits, sample.ColourSpace(), link.range, link.eotf,
          link.packed, sample.Fallback(), output.picture, output.revision);
  }
  return sample;
}

std::string CWinSystemGbm::GetStudioConnectorType() const
{
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (!connector || !connector->IsConnected())
    return {};
  const auto type = connector->GetType();
  return type.starts_with("HDMI") ? "HDMI" : type;
}

std::string CWinSystemGbm::GetStudioDisplayModel(uint32_t connector, uint64_t generation) const
{
  std::lock_guard lock(m_lldvEdidMutex);
  return connector && connector == m_lldvEdidConnector && generation == m_lldvEdidGeneration ?
      m_lldvModel : std::string{};
}

std::optional<CWinSystemGbm::StudioDisplayEdid> CWinSystemGbm::GetStudioDisplayEdid(
    uint32_t connector, uint64_t generation) const
{
  std::lock_guard lock(m_lldvEdidMutex);
  if (!m_info || !connector || connector != m_lldvEdidConnector ||
      generation != m_lldvEdidGeneration)
    return std::nullopt;
  return StudioDisplayEdid{GetDisplayHDRCapabilities(), m_info->Chromaticity()};
}

DVBRIDGE::LldvConnectorStatus CWinSystemGbm::GetLldvConnectorStatus(bool snapshot) const
{
  DVBRIDGE::LldvConnectorStatus status;
  decltype(m_lldvRejectedTimings) rejectedTimings{};
  auto* connector = m_DRM ? m_DRM->GetConnector() : nullptr;
  if (connector && connector->IsConnected())
  {
    std::lock_guard lock(m_lldvEdidMutex);
    status.connectorId = *connector->GetConnectorId();
    status.edidGeneration = m_lldvEdidGeneration;
    if (status.connectorId == m_lldvEdidConnector)
    {
      status.display = m_lldvDisplay;
      rejectedTimings = m_lldvRejectedTimings;
    }
    status.sink = status.display.sink;
  }
  if (status.connectorId && connector->SupportsProperty("CB1_LLDV_FORMAT"))
  {
    using namespace DVBRIDGE;
    const auto native10 =
        connector->GetPropertyEnumValue("CB1_LLDV_FORMAT", "YCbCr 4:2:2 10 useful bits");
    const auto output12 = connector->GetPropertyEnumValue("CB1_LLDV_FORMAT", "YCbCr 4:2:2 12 bits");
    const auto packed12 =
        connector->GetPropertyEnumValue("CB1_LLDV_FORMAT", "YCbCr 4:2:2 12 bits packed");
    const auto forced10 =
        connector->GetPropertyEnumValue("CB1_LLDV_FORMAT", "YCbCr 4:2:2 10 bits forced");
    const bool exactFormats = connector->SupportsProperty("CB1_NATIVE_LLDV_FORMATS");
    const uint64_t nativeFormats = exactFormats ?
        connector->ReadPropertyValue("CB1_NATIVE_LLDV_FORMATS").value_or(0) : 0;
    const bool native422 = !connector->SupportsProperty("CB1_NATIVE_LLDV_422") ||
        connector->ReadPropertyValue("CB1_NATIVE_LLDV_422") == 1;
    const auto active = connector->ReadPropertyValue("CB1_LLDV_FORMAT");

    for (const auto format : LLDV_PREFERRED)
    {
      const auto value = connector->GetPropertyEnumValue("CB1_LLDV_FORMAT", LldvNativeEnumName(format));
      if (!value)
        continue;
      const bool tenBits = LldvUses10Bits(format);
      const bool capable = exactFormats ? *value < 64 && (nativeFormats & (uint64_t{1} << *value)) :
          format == LldvFormat::Y422_10 ? native422 :
          format == LldvFormat::Y422_12 || format == LldvFormat::Rgb10;
      if (capable && (tenBits ? HasLldvRgb10Scanout() : HasLldvRgb16Scanout()))
      {
        status.driverFormats |= LldvBit(format);
        if (format == LldvFormat::Y422_10) status.rgb10Scanout = true;
        if (format == LldvFormat::Y422_12) status.rgb16Scanout = true;
      }
      if (active == value &&
          ((format != LldvFormat::Y422_12 &&
            !connector->SupportsProperty("CB1_NATIVE_LLDV_ACTIVE")) ||
           connector->ReadPropertyValue("CB1_NATIVE_LLDV_ACTIVE") == (exactFormats ? *value : 1)))
      {
        status.active = format;
        status.activeRgbScanoutBits = tenBits ? 10 : 16;
      }
    }

    status.packed42212 = packed12.has_value();
    status.output42212 = output12.has_value();
    if (native10) status.driverFormats |= LldvBit(LldvFormat::Y422_10);
    if (output12 || status.packed42212) status.driverFormats |= LldvBit(LldvFormat::Y422_12);
    status.forced42210 = forced10.has_value();

    if (active && active == native10)
      status.active = LldvFormat::Y422_10;
    else if (active && (active == output12 || active == packed12))
    {
      status.active = LldvFormat::Y422_12;
      status.activeExperimentalPacked12 = active == packed12;
    }
    else if (active && active == forced10)
    {
      status.active = LldvFormat::Y422_10;
      status.activeForced = true;
    }
    status.cta93FractionalOnly =
        connector->GetPropertyValue("CB1_LLDV_CTA93_23976_ONLY").value_or(0);
    const int timing = LldvTimingIndex(m_DRM->GetSelectedMode(), status.cta93FractionalOnly);
    status.currentTiming = timing >= 0;
    if (status.currentTiming)
      status.currentRejected = rejectedTimings[timing];
    // A format is refused for mode-switch admission only if every eligible
    // timing refused it. The exact target is checked before playback starts.
    unsigned rejectedInEveryMode = status.currentTiming ? status.currentRejected : ~0U;
    for (int i = 0; i < connector->GetModesCount(); ++i)
    {
      const int available =
          LldvTimingIndex(connector->GetModeForIndex(i), status.cta93FractionalOnly);
      if (available < 0)
        continue;
      status.availableTiming = true;
      rejectedInEveryMode &= rejectedTimings[available];
      if (snapshot)
        status.modeRejections.emplace_back(i, rejectedTimings[available]);
      if (!snapshot && !rejectedInEveryMode)
        break;
    }
    if (status.availableTiming)
      status.availableRejected = rejectedInEveryMode;
    status.connectorId = *connector->GetConnectorId();
    const auto* atomic = dynamic_cast<const CDRMAtomic*>(m_DRM.get());
    status.modeCommitted = status.currentTiming && atomic && atomic->IsActive() &&
                           atomic->IsSelectedModeCommitted();
    status.timingCommitted = status.modeCommitted && !atomic->HasPendingCB1Page();
  }
  return status;
}
#endif

CHDRCapabilities CWinSystemGbm::GetDisplayHDRCapabilities() const
{
  if (!m_info)
    return {};

  CHDRCapabilities caps;

  if (m_info->SupportsEOTF(UTILS::Eotf::PQ))
    caps.SetHDR10();

  if (m_info->SupportsEOTF(UTILS::Eotf::HLG))
    caps.SetHLG();

  if (m_info->SupportsDolbyVision())
    caps.SetDolbyVision();

  if (m_info->HDR10PlusVersion() >= 0)
    caps.SetHDR10Plus();

  return caps;
}
