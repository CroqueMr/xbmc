/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputTransport.h"
#include "settings/lib/ISettingCallback.h"
#include <string>
#include <nlohmann/json_fwd.hpp>
#include "settings/lib/ISettingsHandler.h"
enum class StreamHdrType;
namespace DVBRIDGE { struct OutputSelectors; }

class CDVPlaybackModes : public ISettingCallback, public ISettingsHandler
{
public:
  static CDVPlaybackModes& GetInstance();
  static bool MenuEnabled();
  static StreamHdrType SourceType();
  static bool ShowMenu(bool settingsMenu = false);
  static nlohmann::json HandleProcessingRequest(const nlohmann::json& request, bool trustedLocal);
  static nlohmann::json StudioCircuitRequest(const nlohmann::json& request);
  static void ServiceStudioCircuitSwitch();
  static nlohmann::json StudioDisplayState();
  static nlohmann::json StudioTargetState();
  static nlohmann::json StudioSettingsRequest(const nlohmann::json& request);
  static std::string StudioSystemBlocked();
  static void SetStudioLiveAccess(bool allowed);
  static void CancelStudioLiveEdit();
  static bool ConfigureProfile();
  static std::string DefaultPlaybackLabel();
  static DVBRIDGE::OutputSelectors EffectivePlaybackDefaults();
  static DVBRIDGE::OutputTransport DefaultDolbyVisionTransport();
  static bool UsesLldvDefault();
  static std::string LldvPreferenceLabel();
  static std::string SDRGamutLabel();
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingsLoaded() override;
  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
private:
  int m_expertBlackPreset{};
};
#endif
