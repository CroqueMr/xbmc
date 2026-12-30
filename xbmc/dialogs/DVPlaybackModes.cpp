/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "DVPlaybackModes.h"
#ifdef HAVE_DVBRIDGE
#include "FileItem.h"
#include "FileItemList.h"
#include "GUIUserMessages.h"
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerSettings.h"
#include "cores/VideoPlayer/VideoRenderers/NativeSpatialSource.h"
#include "GUIDialogNumeric.h"
#include "GUIDialogOK.h"
#include "GUIDialogYesNo.h"
#include "cores/VideoPlayer/CB1ToneCurveRuntime.h"
#include "cores/VideoPlayer/CB1ProfileRules.h"
#include "cores/VideoPlayer/CB1KodiProcessingService.h"
#include "cores/VideoPlayer/CB1ToneCurveChoices.h"
#include "cores/VideoSourceSideData.h"
#if defined(HAVE_GBM) && defined(HAS_GLES)
#include "windowing/gbm/WinSystemGbmGLESContext.h"
#endif
#include "guilib/GUIKeyboardFactory.h"
#include "GUIDialogKaiToast.h"
#include "GUIDialogSelect.h"
#include "GUIDialogBusy.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackNotification.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVStreamTelemetry.h"
#include "guilib/GUIComponent.h"
#include "guilib/guiinfo/VideoProcessingInfoGUI.h"
#include "guilib/GUIWindowManager.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/CB1SettingsReset.h"
#include "settings/SettingConditions.h"
#include "network/httprequesthandler/CB1StudioSettings.h"
#include "profiles/ProfileManager.h"
#include "settings/Settings.h"
#include "settings/DisplaySettings.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAESettings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/lib/SettingSection.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "utils/JSONVariantParser.h"
#include "utils/Variant.h"
#include "utils/DVBridgeDiagnosticLog.h"
#include "utils/DVBridgeLldv.h"
#ifdef HAVE_GBM
#include "windowing/gbm/WinSystemGbm.h"
#include "windowing/gbm/WinSystemGbmEGLContext.h"
#endif
#include "utils/log.h"
#include "threads/IRunnable.h"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
struct LldvMenuChoice
{
  int preference;
  uint32_t connector;
  uint64_t edid;
  unsigned transportBit{};
};
std::optional<LldvMenuChoice> ChooseLldvFormatInMenu(int preference, bool forCircuit, bool inPlayback);
void ChangeLldvDefault();
enum class PeakPromptResult
{
  Ready,
  Cancelled,
  Unavailable
};
PeakPromptResult PromptHdr10ReferencePeak(uint64_t playbackSerial);
DVBRIDGE::LldvConnectorStatus ReadLldvConnector();

DVBRIDGE::OutputSelectors DisplayedDefaults(const DVBRIDGE::LldvConnectorStatus& display)
{
  std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
  auto defaults = DVBRIDGE::ReadDefaultOutputSelectors();
  DVBRIDGE::ResolveStartupTransport(defaults, DVBRIDGE::OutputEdid(display.display.sink));
  return defaults;
}
using CB1::ToneCurves::CurveCircuit;
using CB1::ToneCurves::ProfileRuleAction;
using CB1::ToneCurves::ProfileRules;
using CB1::ToneCurves::QuickSwitchPage;
using CB1::ToneCurves::CurveSource;

struct CurveReference
{
  uint64_t id{};
  uint64_t revision{};
  bool adaptive{};
  CB1::Processing::ProfileTarget target{};
};

bool AdaptiveParent(CurveCircuit circuit)
{
  return CB1::ToneCurves::AdaptivePresetLab && CB1::ToneCurves::OffersAdaptivePreset(circuit);
}

bool AdaptiveSelector(CurveCircuit circuit,int output)
{
  return AdaptiveParent(circuit) &&
      (circuit == CurveCircuit::DvToDvReference ? output == 3 || output == 5 : output == 2);
}

bool PresetOnly(CurveCircuit circuit)
{
  using namespace CB1::ToneCurves;
  return AdaptiveParent(circuit) && circuit == CurveCircuit::Hdr10ToDv &&
      !PlaybackCurve(CurveSource::Hdr10,1);
}

std::optional<CurveCircuit> MenuCurve(const CB1::ToneCurves::PlaybackChoice& choice)
{
  if (AdaptiveParent(CurveCircuit::Hdr10ToDv) && choice.source == CurveSource::Hdr10 && choice.output == 1)
    return CurveCircuit::Hdr10ToDv;
  return choice.circuit;
}

int AdaptiveLabel(CurveCircuit circuit)
{
  return circuit == CurveCircuit::DvToDvReference ? 42914 : 42868;
}

CurveSource CurveSourceFor(StreamHdrType source)
{
  switch (source)
  {
    case StreamHdrType::HDR_TYPE_NONE: return CurveSource::Sdr;
    case StreamHdrType::HDR_TYPE_HDR10: return CurveSource::Hdr10;
    case StreamHdrType::HDR_TYPE_HDR10PLUS: return CurveSource::Hdr10Plus;
    case StreamHdrType::HDR_TYPE_HLG: return CurveSource::Hlg;
    case StreamHdrType::HDR_TYPE_DOLBYVISION: return CurveSource::Dv;
    default: return CurveSource::Unknown;
  }
}

std::optional<CurveCircuit> ActiveCurveCircuit(StreamHdrType source,
                                                const DVBRIDGE::OutputPreferences& prefs)
{
  using namespace CB1::ToneCurves;
  switch (source)
  {
    case StreamHdrType::HDR_TYPE_NONE: return PlaybackCurve(CurveSource::Sdr, int(prefs.sdrSource));
    case StreamHdrType::HDR_TYPE_HDR10: return PlaybackCurve(CurveSource::Hdr10, int(prefs.hdr10Source));
    case StreamHdrType::HDR_TYPE_HDR10PLUS: return PlaybackCurve(CurveSource::Hdr10Plus, int(prefs.hdr10PlusSource));
    case StreamHdrType::HDR_TYPE_HLG: return PlaybackCurve(CurveSource::Hlg, int(prefs.hlgSource));
    case StreamHdrType::HDR_TYPE_DOLBYVISION:
      if (prefs.hdr10TransportFallback)
        return CurveCircuit::DvToHdr10;
      return PlaybackCurve(CurveSource::Dv, int(prefs.output), prefs.method);
    default: return {};
  }
}

bool CircuitPresented(CurveCircuit circuit, const VideoProcessingInfo& video);

CB1::Processing::ProfileTarget ReadLldvProfileTarget(const DVBRIDGE::OutputPreferences& preferences,
                                                       bool current)
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  if (window && window->ToneCurveGPUAvailable())
    return CB1::Processing::LldvProfileTarget(window->GetLldvConnectorStatus(),
                                             preferences.lldvFormat, !current, preferences.ManualLldvTarget());
#endif
  return {};
}

double CurveTarget(CurveCircuit circuit, const DVBRIDGE::OutputPreferences& preferences)
{
  using namespace CB1::ToneCurves;
  if (circuit == CurveCircuit::SdrExpansionHdr10)
    return 1000;
  if (circuit == CurveCircuit::SdrExpansionDv)
    return 600;
  if (circuit == CurveCircuit::HlgNative)
    return 1000; // BT.2100 reference display, independent of the active television.
  if (circuit==CurveCircuit::Hdr10PlusNative || circuit==CurveCircuit::DvToHdr10Plus ||
      (IsGeneratedDVCurveCircuit(circuit) && GeneratedLabCurve(circuit)) ||
      AdaptiveParent(circuit) || IsNativePQ(circuit) || circuit == CurveCircuit::DvToDvReference ||
      circuit == CurveCircuit::DvToDvMaster)
    return 10000; // Absolute PQ regrade, not the television display peak.
  if (circuit == CurveCircuit::DvToHdr10Calibrated)
    return preferences.expertPeak;
  if (IsPlayerLedProfile(circuit))
    return ReadLldvProfileTarget(preferences,false).peak;
  if (circuit == CurveCircuit::DvToHdr10)
  {
    const auto video = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    return CircuitPresented(circuit, video) ? video.output.target : 0;
  }
  const auto route = Describe(circuit)->route;
  const bool sourceHdr = route == Route::HdrToSdr || route == Route::HdrToHdr10;
  const bool targetHdr = route == Route::SdrToHdr10 || route == Route::HdrToHdr10;
  return BaseCurveConfig(sourceHdr, targetHdr, preferences).target_nits;
}

bool CircuitPresented(CurveCircuit circuit, const VideoProcessingInfo& video)
{
  if (AdaptiveParent(circuit) && video.informationGeneration && video.output.flags &&
      video.outputType == VideoOutputType::DolbyVision && !video.output.lldv &&
      video.output.renderingCircuit == AdaptiveLabel(circuit))
    return true;
  if (circuit == CurveCircuit::SdrDefault && video.output.renderingCircuit == 42656)
    return video.outputType == VideoOutputType::SDR;
  if (circuit == CurveCircuit::Hdr10Native && video.output.renderingCircuit == 41310)
    return video.outputType == VideoOutputType::HDR10;
  if (CB1::ToneCurves::IsNativeCurveCircuit(circuit))
  {
    if (video.output.nativeCurveCircuit >= 0 &&
        video.output.nativeCurveCircuit != static_cast<int>(circuit))
      return false;
    if (circuit==CurveCircuit::Hdr10PlusNative)
      return video.informationGeneration && !video.output.flags && video.outputType==VideoOutputType::HDR10Plus &&
             video.output.nativeCurveCircuit==static_cast<int>(circuit);
    if (CB1::ToneCurves::IsKodiDefaultPQ(circuit))
      return video.informationGeneration && !video.output.flags &&
             video.output.nativeCurveCircuit == static_cast<int>(circuit);
    if (!video.informationGeneration || video.output.flags || !video.outputType || video.profile)
      return false;
    const bool pq = video.tags.transfer == AVCOL_TRC_SMPTE2084;
    const bool hlg = video.tags.transfer == AVCOL_TRC_ARIB_STD_B67;
    if (circuit == CurveCircuit::HlgNative)
      return hlg && video.outputType == VideoOutputType::HLG;
    return circuit == CurveCircuit::SdrDefault ? (!pq && !hlg && video.outputType == VideoOutputType::SDR) :
        (pq && (video.outputType == VideoOutputType::HDR10 || video.outputType == VideoOutputType::SDR));
  }
  if (!video.output.stream || !video.output.revision)
    return false;
  switch (circuit)
  {
    case CurveCircuit::SdrExpansionHdr10:
    case CurveCircuit::SdrExpansionDv:
      return video.output.sdrExpanded && video.outputType ==
          (circuit == CurveCircuit::SdrExpansionDv ? VideoOutputType::DolbyVision : VideoOutputType::HDR10);
    case CurveCircuit::Hdr10ToSdr:
    case CurveCircuit::DvToSdr:
      return (video.output.flags & CDVPlaybackInfo::SDR) &&
          video.outputType == VideoOutputType::SDR;
    case CurveCircuit::HlgToSdr:
      return (video.output.flags & CDVPlaybackInfo::SDR) &&
          video.outputType == VideoOutputType::SDR &&
          video.output.sdrSource == VideoSdrSource::HLG;
    case CurveCircuit::Hdr10PlusToSdr:
      return (video.output.flags & CDVPlaybackInfo::SDR) &&
          video.outputType == VideoOutputType::SDR &&
          video.output.sdrSource == VideoSdrSource::HDR10Plus;
    case CurveCircuit::DvToHdr10:
      return video.output.effective == DVBRIDGE_MODE_HDR10_BASIC &&
          video.outputType == VideoOutputType::HDR10;
    case CurveCircuit::DvToHdr10Plus:
      return video.profile && video.output.effective==DVBRIDGE_MODE_HDR10PLUS &&
             video.outputType==VideoOutputType::HDR10Plus;
    case CurveCircuit::DvToHdr10Calibrated:
      return video.output.effective == DVBRIDGE_MODE_HDR10_EXPERT && video.output.method == 1 &&
          video.outputType == VideoOutputType::HDR10;
    case CurveCircuit::Hdr10ToDv:
    case CurveCircuit::HlgToDv:
    case CurveCircuit::Hdr10PlusToDv:
      if ((!CB1::ToneCurves::GeneratedLabCurve(circuit) && !AdaptiveParent(circuit)) ||
          !video.output.hdr10AI || video.profile || video.output.lldv ||
          video.output.effective != DVBRIDGE_MODE_STANDARD || video.outputType != VideoOutputType::DolbyVision)
        return false;
      if (circuit == CurveCircuit::HlgToDv)
        return !video.output.hdr10PlusDV && video.tags.transfer == AVCOL_TRC_ARIB_STD_B67;
      return video.tags.transfer == AVCOL_TRC_SMPTE2084 &&
             video.output.hdr10PlusDV == (circuit == CurveCircuit::Hdr10PlusToDv);
    case CurveCircuit::DvToDvReference:
      return video.profile && !video.output.lldv && video.output.effective == DVBRIDGE_MODE_STANDARD &&
          video.outputType == VideoOutputType::DolbyVision;
    case CurveCircuit::DvToDvMaster:
      return video.profile && !video.output.lldv && video.output.effective == DVBRIDGE_MODE_MASTER_REFERENCE &&
          video.outputType == VideoOutputType::DolbyVision;
    case CurveCircuit::DvToLldv:
      return video.output.lldv && !video.output.renderingCircuit &&
          video.outputType == VideoOutputType::DolbyVision;
    case CurveCircuit::SdrToLldv:
    case CurveCircuit::Hdr10ToLldv:
    case CurveCircuit::Hdr10PlusToLldv:
    case CurveCircuit::HlgToLldv:
    {
      const auto& choices = CB1::ToneCurves::PLAYBACK_CHOICES;
      const auto choice = std::ranges::find_if(choices,
          [circuit](const auto& entry) { return entry.circuit == circuit; });
      return choice != choices.end() && video.output.lldv &&
          video.output.renderingCircuit == choice->label && video.outputType == VideoOutputType::DolbyVision;
    }
    case CurveCircuit::SdrToHdr10:
      return video.output.renderingCircuit == 42629 && video.outputType == VideoOutputType::HDR10;
    default:
      return false;
  }
}

void NotifyCurveSwitchFailure(int label = 42627)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(40876),
                                       strings.Get(label), 3000, false);
}

int ProfileFailureLabel(std::string_view reason)
{
  if (reason == "target-changed") return 42705;
  if (reason == "target-unavailable") return 42673;
  if (reason == "target-mismatch") return 42628;
  if (reason == "unsupported-profile" || reason == "capability-unavailable") return 42666;
  if (reason == "neutral-profile") return 42667;
  return 42627;
}

void ClearQuickSwitchProperties(CGUIDialogSelect& dialog)
{
  for (const char* property : {"CB1.PlaybackModes", "CB1.PlaybackCurves", "CB1.SwitchInput",
                               "CB1.SwitchOutput", "CB1.SwitchCircuit", "CB1.SwitchProfiles",
                               "CB1.SwitchHasUpscalers"})
    dialog.SetProperty(property, CVariant{});
  dialog.SetProperty("CB1.SwitchTabs", CVariant{});
  dialog.SetProperty("CB1.SwitchUpscalers", CVariant{});
}

std::string PlaybackOutputName(const VideoProcessingInfo& video)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  if (video.outputType)
  {
    switch (*video.outputType)
    {
      case VideoOutputType::DolbyVision:
        return video.output.lldv ? strings.Get(41344) :
            (video.output.flags & CDVPlaybackInfo::HDMI) ? "Dolby Vision · TV-Led" : "Dolby Vision";
      case VideoOutputType::HDR10: return "HDR10";
      case VideoOutputType::HDR10Plus: return "HDR10+";
      case VideoOutputType::HLG: return "HLG";
      case VideoOutputType::SDR: return "SDR";
    }
  }
  return strings.Get(40877);
}

CB1::Processing::ProfileTarget ReadCurveTarget(CurveCircuit circuit,
    const DVBRIDGE::OutputPreferences& preferences, bool current = false)
{
  using namespace CB1::ToneCurves;
  if (IsPlayerLedProfile(circuit))
  {
    auto target = ReadLldvProfileTarget(preferences,current);
    if (circuit != CurveCircuit::DvToLldv)
      target.primaries = CB1::Processing::LutPrimaries::Bt2020;
    return target;
  }
  const auto route = Describe(circuit)->route;
  const bool sdr = route == Route::HdrToSdr || route == Route::SdrToSdr;
  const bool expert = circuit == CurveCircuit::DvToHdr10Calibrated;
  const float black = expert ? preferences.expertBlack :
      (sdr && preferences.sdrPreset == 2 ? preferences.sdrBlack : 0);
  auto gamut = expert ? static_cast<dvbridge_gamut>(preferences.expertGamut) :
      sdr ? preferences.SDRGamut() : DVBRIDGE_GAMUT_BT2020;
  if (sdr && current)
  {
    const auto video = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    if (video.outputType == VideoOutputType::SDR && CircuitPresented(circuit, video) &&
        (video.output.gamut == DVBRIDGE_GAMUT_BT709 || video.output.gamut == DVBRIDGE_GAMUT_BT2020))
      gamut = static_cast<dvbridge_gamut>(video.output.gamut);
  }
  return {static_cast<float>(CurveTarget(circuit, preferences)),black,gamut,
      ProcessingPrimaries(gamut,!sdr,circuit),{},{}};
}

bool FitsMenuProfile(CurveCircuit circuit, const CB1::ToneCurves::Curve& profile,
                     const CB1::Processing::ProfileTarget& target)
{
  using namespace CB1::ToneCurves;
  const float peak = ConversionOutputPeak(profile, target.peak, circuit);
  const float domain = circuit == CurveCircuit::SdrToLldv ? target.peak : peak;
  return peak && FitsProfileTarget(profile, Describe(circuit)->route, domain, target.primaries, target.xy) &&
      AdvancedTargetUsable(profile, AdvancedTargetStatus(profile, domain, target.black,
          std::min(203.0f, peak), nullptr, circuit));
}

std::vector<CurveReference> AddCurveRows(
    CGUIDialogSelect& dialog, const CB1::ToneCurves::Snapshot& profile,
    CurveCircuit circuit, const CB1::Processing::ProfileTarget& target, bool deferred = false,
    bool adaptiveAvailable = true, bool customAvailable = true)
{
  using namespace CB1::ToneCurves;
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto route = Describe(circuit)->route;
  std::vector<CurveReference> rows(1);
  rows.front().target = target;
  CFileItem noCurve(strings.Get(42626));
  noCurve.SetProperty("CB1.TextColor", "FFF2F5F6");
  dialog.Add(noCurve);
  if (AdaptiveParent(circuit))
  {
    CFileItem item(strings.Get(AdaptiveLabel(circuit)));
    item.SetProperty("disabled", !adaptiveAvailable);
    if (!adaptiveAvailable) item.SetLabel2(strings.Get(42605));
    dialog.Add(item);
    rows.push_back({0,0,true});
  }
  if (PresetOnly(circuit)) return rows;
  for (const auto& curve : profile.curves)
  {
    if (curve.route != route)
      continue;
    const bool supported = SupportsProcessing(circuit, curve);
    const float peak = ConversionOutputPeak(curve, target.peak, circuit);
    const float domain = circuit == CurveCircuit::SdrToLldv ? target.peak : peak;
    const auto advancedStatus = deferred ? AdvancedResolution::Ready :
        AdvancedTargetStatus(curve, domain, target.black, std::min(203.0f, peak), nullptr, circuit);
    const bool fits = deferred ? ValidProfile(curve) :
        peak && FitsProfileTarget(curve, route, domain, target.primaries, target.xy);
    const bool disabled = !customAvailable || !supported || !fits ||
        !AdvancedTargetUsable(curve,advancedStatus);
    CFileItem row(curve.name);
    row.SetProperty("disabled", disabled);
    row.SetProperty("CB1.TextColor", disabled ? "FFBEC7CB" : "FFF2F5F6");
    if (!supported)
      row.SetLabel2(strings.Get(NeutralProcessingProfile(circuit, curve) ? 42667 :
          curve.tweaks.Get(CB1::Processing::Tweak::Mapping) != 0 &&
              !ProcessingCapabilities(circuit).tweaks.test(static_cast<size_t>(CB1::Processing::Tweak::Mapping)) ? 42668 : 42666));
    else if (disabled && !deferred && customAvailable && target.peak > 0 &&
             curve.advanced && curve.advanced->Active() && curve.targetNits > target.peak)
      row.SetLabel2(strings.Get(42670));
    else if (disabled && !deferred && customAvailable && target.peak > 0 &&
             !fits && curve.lut && !curve.lut->Identity())
      row.SetLabel2(strings.Get(42671));
    else if (disabled && !deferred && target.peak <= 0)
      row.SetLabel2(strings.Get(target.unavailableLabel ? target.unavailableLabel : 42673));
    else if (advancedStatus == AdvancedResolution::NoHighlightHeadroom)
      row.SetLabel2(strings.Get(42669));
    else if (disabled)
      row.SetLabel2(strings.Get(42628));
    else if (deferred)
      row.SetLabel2(strings.Get(42637));
    dialog.Add(row);
    rows.push_back({curve.id,curve.revision,false,target});
  }
  return rows;
}

int FindCurveRow(const std::vector<CurveReference>& rows, uint64_t id, bool adaptive = false)
{
  for (size_t i = 1; i < rows.size(); ++i)
    if (rows[i].adaptive == adaptive && rows[i].id == id)
      return static_cast<int>(i);
  return 0;
}

void RefreshProfileSettings()
{
  auto& windows=CServiceBroker::GetGUI()->GetWindowManager();
  const int window=windows.GetActiveWindow();
  windows.SendThreadMessage(CGUIMessage(GUI_MSG_UPDATE,window,0),window);
}

void ChooseCircuitProfile(CurveCircuit circuit)
{
  using namespace CB1::ToneCurves;
  // The private Adaptive preset lab has a separate persisted recipe owner.
  if (AdaptiveParent(circuit))
    return;
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
      WINDOW_DIALOG_SELECT);
  if (!dialog)
    return;
  const auto path=ProfileFile();
  const Library library(path);
  Snapshot profile;
  if (!library.Read(profile))
  {
    NotifyCurveSwitchFailure();
    return;
  }
  dialog->Reset();
  dialog->SetUseDetails(true);
  dialog->SetHeading(42633);
  std::vector<CurveReference> rows(1);
  dialog->Add(CFileItem(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(42626)));
  for (const auto& curve : profile.curves)
    if (curve.route == Describe(circuit)->route)
    {
      dialog->Add(CFileItem(curve.name));
      rows.push_back({curve.id, curve.revision, false, {}});
    }
  const auto* assigned=profile.Assigned(circuit);
  dialog->SetSelected(FindCurveRow(rows,assigned ? assigned->id : 0));
  dialog->Open();
  if (!dialog->IsConfirmed())
    return;

  const int row=dialog->GetSelectedItem();
  if (row<0 || row>=static_cast<int>(rows.size()))
    return;
  const auto candidate=rows[row];
  if (ProfileFile()!=path)
    return;

  // Assignment is checked against the stored profile and circuit under the library lock.
  const nlohmann::json request={{"version",1},{"op","assign"},{"circuit",Describe(circuit)->key},
      {"id",candidate.id},{"profileRevision",candidate.revision},{"expectedId",assigned ? assigned->id : 0}};
  const auto response=CDVPlaybackModes::HandleProcessingRequest(request,true);
  if (!response.value("ok",false))
    NotifyCurveSwitchFailure(ProfileFailureLabel(response.value("reason",std::string{})));
}

int SelectProfileItem(int heading, const std::vector<CFileItem>& items, bool details = false,
                      int focus = 0)
{
  auto* dialog=CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog || items.empty()) return -1;
  dialog->Reset();
  dialog->SetHeading(heading);
  dialog->SetUseDetails(details);
  for (const auto& item : items) dialog->Add(item);
  dialog->SetSelected(std::clamp(focus, 0, static_cast<int>(items.size()) - 1));
  dialog->Open();
  return dialog->IsConfirmed() ? dialog->GetSelectedItem() : -1;
}

std::vector<CB1::ToneCurves::PlaybackChoice> CircuitProfileChoices(const nlohmann::json& assignments)
{
  using namespace CB1::ToneCurves;
  std::vector<PlaybackChoice> choices;
  const auto transport = CDVPlaybackModes::DefaultDolbyVisionTransport();
  for (const auto source:{CurveSource::Dv,CurveSource::Hdr10,CurveSource::Hdr10Plus,
                         CurveSource::Hlg,CurveSource::Sdr})
    for (const auto& choice:PLAYBACK_CHOICES)
      if (choice.source==source && !choice.adaptive && choice.circuit &&
          DVBRIDGE::AllowsTransport(transport, ChoiceTransport(choice)) &&
          assignments.contains(Describe(*choice.circuit)->key) &&
          std::ranges::none_of(choices,[&](const auto& known){return known.circuit==choice.circuit;}))
        choices.push_back(choice);
  return choices;
}

std::string PeakActionLabel(const ProfileRuleAction& action, const nlohmann::json& profiles)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  if (!action)
    return strings.Get(42734);
  if (!*action)
    return strings.Get(42735);
  for (const auto& profile : profiles)
    if (profile["id"] == *action)
      return profile["name"].get<std::string>();
  return strings.Get(42743);
}

void ChoosePeakAction(ProfileRuleAction& action,
                      CurveCircuit circuit,
                      const nlohmann::json& profiles,
                      int heading)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  std::vector<ProfileRuleAction> actions{std::nullopt, uint64_t{0}};
  std::vector<CFileItem> items{CFileItem(strings.Get(42734)), CFileItem(strings.Get(42735))};
  for (const auto& profile : profiles)
  {
    if (profile["route"] != static_cast<int>(Describe(circuit)->route))
      continue;
    auto& item = items.emplace_back(profile["name"].get<std::string>());
    item.SetLabel2(StringUtils::Format(strings.Get(42744), profile["targetNits"].get<double>()));
    actions.emplace_back(profile["id"].get<uint64_t>());
  }
  const int selected = SelectProfileItem(heading, items, true,
      static_cast<int>(std::ranges::find(actions, action) - actions.begin()));
  if (selected >= 0 && selected < static_cast<int>(actions.size()))
    action = actions[selected];
}

bool EditPeakThreshold(unsigned& value, unsigned minimum, unsigned maximum)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  std::string input = std::to_string(value);
  if (!CGUIDialogNumeric::ShowAndGetNumber(input, strings.Get(42733)))
    return false;

  unsigned nits{};
  const auto parsed = std::from_chars(input.data(), input.data() + input.size(), nits);
  if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
      nits < minimum || nits > maximum)
  {
    HELPERS::ShowOKDialogText(CVariant{42733},
                            CVariant{StringUtils::Format(strings.Get(42741), minimum, maximum)});
    return false;
  }
  value = nits;
  return true;
}

bool SaveCircuitProfileRules(CurveCircuit circuit, const ProfileRules& rules)
{
  auto request = CB1::ToneCurves::detail::EncodeProfileRules(rules);
  request["version"] = 1;
  request["op"] = "saveProfileRules";
  request["circuit"] = Describe(circuit)->key;
  const auto response = CDVPlaybackModes::HandleProcessingRequest(request, true);
  if (response.value("ok",false))
    return true;

  const auto reason = response.value("reason", std::string{});
  if (reason == "conflict")
  {
    HELPERS::ShowOKDialogText(CVariant{42731}, CVariant{42742});
    return true; // Close the stale editor so the circuit list can reload.
  }
  NotifyCurveSwitchFailure(ProfileFailureLabel(reason));
  return false;
}

void EditCircuitProfileRules(CurveCircuit circuit,
                             ProfileRules rules,
                             const nlohmann::json& profiles)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto path = CB1::ToneCurves::ProfileFile();
  if (!rules.byPeak && rules.bands.empty())
    rules.bands.push_back({1000, rules.above});
  rules.byPeak = true;
  int focus = 0;
  while (CB1::ToneCurves::ProfileFile() == path)
  {
    std::vector<CFileItem> items;
    const auto add = [&](std::string label, const ProfileRuleAction& action)
    {
      items.emplace_back(std::move(label)).SetLabel2(PeakActionLabel(action, profiles));
    };
    unsigned previous = 0;
    for (const auto& band : rules.bands)
    {
      const auto label = previous ? StringUtils::Format(strings.Get(42738), previous, band.maxNits)
                                  : StringUtils::Format(strings.Get(42737), band.maxNits);
      add(label, band.profile);
      previous = band.maxNits;
    }

    const int above = static_cast<int>(items.size());
    add(previous ? StringUtils::Format(strings.Get(42739), previous) : strings.Get(42740),
        rules.above);
    const int unknown = static_cast<int>(items.size());
    add(strings.Get(42736), rules.unknown);
    int append = -1;
    if (rules.bands.size() < 16 && previous < 10000)
    {
      append = static_cast<int>(items.size());
      items.emplace_back(strings.Get(42732));
    }
    const int save = static_cast<int>(items.size());
    items.emplace_back(strings.Get(190));
    items.emplace_back(strings.Get(222));

    const int selected = SelectProfileItem(42731, items, true, focus);
    if (selected < 0 || selected > save || CB1::ToneCurves::ProfileFile() != path)
      return;
    focus = selected;
    if (selected == save)
    {
      if (SaveCircuitProfileRules(circuit, rules))
        return;
    }
    else if (selected == above)
      ChoosePeakAction(rules.above, circuit, profiles, 42745);
    else if (selected == unknown)
      ChoosePeakAction(rules.unknown, circuit, profiles, 42736);
    else if (selected == append)
    {
      unsigned nits = std::min(previous + 1000, 10000u);
      if (EditPeakThreshold(nits, previous + 1, 10000))
        rules.bands.push_back({nits, rules.above});
    }
    else
    {
      auto& band = rules.bands[selected];
      const int edit = SelectProfileItem(42731, {CFileItem(strings.Get(42733)),
          CFileItem(strings.Get(42747)), CFileItem(strings.Get(42746))});
      if (edit == 0)
      {
        const auto min = selected == 0 ? 1u : rules.bands[selected - 1].maxNits + 1;
        const auto max = selected + 1 == above ? 10000u : rules.bands[selected + 1].maxNits - 1;
        EditPeakThreshold(band.maxNits, min, max);
      }
      else if (edit == 1)
        ChoosePeakAction(band.profile, circuit, profiles, 42747);
      else if (edit == 2)
        rules.bands.erase(rules.bands.begin() + selected);
    }
  }
}


void ShowCircuitProfiles()
{
  using namespace CB1::ToneCurves;
  const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto path=ProfileFile();
  int focus = 0;
  while (ProfileFile()==path)
  {
    const auto list=CDVPlaybackModes::HandleProcessingRequest({{"version",1},{"op","list"}},true);
    if (!list.value("ok",false))
    {
      NotifyCurveSwitchFailure();
      return;
    }
    const auto choices=CircuitProfileChoices(list["assignments"]);
    std::vector<CFileItem> items;
    std::vector<std::optional<ProfileRules>> modes;
    const auto& ruleRows = list["profileRules"];
    for (const auto& choice:choices)
    {
      const auto circuit=*choice.circuit;
      const auto* signature=Describe(circuit);
      std::string source;
      switch (choice.source)
      {
        case CurveSource::Dv: source=strings.Get(39200); break;
        case CurveSource::Hdr10: source=strings.Get(44619); break;
        case CurveSource::Hdr10Plus: source=strings.Get(39201); break;
        case CurveSource::Hlg: source="HLG"; break;
        case CurveSource::Sdr: source=strings.Get(44617); break;
        default: break;
      }
      CFileItem item(strings.Get(choice.label));
      std::string name=strings.Get(231);
      const auto assigned=list["assignments"][signature->key];
      if (assigned!=0)
        for (const auto& profile:list["profiles"])
          if (profile["id"]==assigned)
          {
            name=profile["name"].get<std::string>();
            break;
          }
      auto& mode = modes.emplace_back();
      if (!list.value("profileRulesError", false) && ruleRows.contains(signature->key))
      {
        ProfileRules decoded;
        if (CB1::ToneCurves::detail::DecodeProfileRules(ruleRows[signature->key], decoded))
          mode = std::move(decoded);
      }
      std::string detail=source+" · "+strings.Get(42626)+": "+name;
      if (mode)
        detail = source + " · " + (mode->byPeak
            ? StringUtils::Format(strings.Get(42748), mode->bands.size())
            : strings.Get(42729) + " · " + name);
      if (AdaptiveParent(circuit))
      {
        item.SetProperty("disabled",true);
        detail+=" / "+strings.Get(42712);
      }
      item.SetLabel2(detail);
      items.push_back(std::move(item));
    }
    const int selected=SelectProfileItem(42710, items, true, focus);
    if (selected<0 || selected>=static_cast<int>(choices.size()) || ProfileFile()!=path)
      break;
    focus = selected;
    const auto circuit = *choices[selected].circuit;
    if (!modes[selected])
    {
      ChooseCircuitProfile(circuit);
      continue;
    }
    auto& rules = *modes[selected];
    const int mode = SelectProfileItem(42749, {CFileItem(strings.Get(42729)),
        CFileItem(strings.Get(42730))}, false, rules.byPeak ? 1 : 0);
    if (ProfileFile() != path)
      break;
    if (mode == 1)
      EditCircuitProfileRules(circuit, rules, list["profiles"]);
    else if (mode == 0 && rules.byPeak)
    {
      rules.byPeak = false;
      SaveCircuitProfileRules(circuit, rules);
    }
    else if (mode == 0)
      ChooseCircuitProfile(circuit);
  }
  RefreshProfileSettings();
}

template<typename Apply, typename Availability>
CB1::ToneCurves::QuickSwitchPage ShowCurveChoices(CGUIDialogSelect& dialog, CurveCircuit circuit, const std::string& title,
                     uint64_t generation, bool upscalers, Availability availability, Apply apply)
{
  using namespace CB1::ToneCurves;
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto route = Describe(circuit)->route;
  int focus = -1;
  while (CurveMenuCurrent(generation, cache.GetVideoProcessingGeneration()))
  {
    Snapshot profile;
    Library(ProfileFile()).Read(profile);
    const auto preferences = DVBRIDGE::FrameOutputSettings();
    const auto chosen = DVBRIDGE::RememberedCurveChoice(static_cast<size_t>(circuit));
    const bool currentLldv = IsPlayerLedProfile(circuit) &&
        CircuitPresented(circuit,cache.GetVideoProcessingInfo());
    const auto target = ReadCurveTarget(circuit,preferences,currentLldv);
    if (!ValidTarget(route, target.peak))
    {
      NotifyCurveSwitchFailure();
      return QuickSwitchPage::None;
    }
    dialog.Reset();
    dialog.SetUseDetails(true);
    dialog.SetHeading(strings.Get(40876));
    dialog.SetProperty("CB1.PlaybackModes", true);
    dialog.SetProperty("CB1.SwitchTabs", true);
    dialog.SetProperty("CB1.SwitchHasUpscalers", upscalers);
    dialog.SetProperty("CB1.SwitchProfiles", true);
    dialog.SetProperty("CB1.PlaybackCurves", true);
    dialog.SetProperty("CB1.SwitchCircuit", title);
    const auto [adaptiveAvailable,customAvailable] = availability();
    const auto rows = AddCurveRows(dialog,profile,circuit,target,false,adaptiveAvailable,customAvailable);
    const bool adaptive = AdaptiveSelector(circuit,circuit==CurveCircuit::DvToDvReference ?
        int(preferences.output) : int(preferences.hdr10Source));
    const int initial = FindCurveRow(rows, adaptive ? 0 : chosen, adaptive);
    dialog.SetPlaybackFocus(focus >= 0 && focus < static_cast<int>(rows.size()) ? focus : initial);
    dialog.SetPlaybackReceipt([&cache, &rows, circuit, generation, target,
                               selectionRevision=preferences.revision]() {
      const auto video = cache.GetVideoProcessingInfo();
      if (!CurveMenuCurrent(generation, video.informationGeneration) ||
          !CircuitPresented(circuit, video))
        return -1;
      if (IsPlayerLedProfile(circuit) || circuit == CurveCircuit::DvToHdr10Calibrated)
      {
        // The displayed target and accepted receipt are immutable here. Do
        // not issue DRM ioctls per GUI frame; the click revalidates readback.
        if (video.output.selectionRevision != selectionRevision ||
            (IsPlayerLedProfile(circuit) ?
              !CB1::Processing::LldvTargetPresented(target,video.output) :
              !CB1::Processing::CalibratedTargetPresented(target,video.output)))
          return -1;
      }
      if (AdaptiveParent(circuit) && video.output.renderingCircuit == AdaptiveLabel(circuit))
        return FindCurveRow(rows,0,true);
#ifdef CB1_HAS_HDR10_AI
      if (!DVBRIDGE::GeneratedCurveSelectionConfirmed(generation, static_cast<size_t>(circuit),
          video.output.toneCurveId, video.output.toneCurveRevision))
        return -1;
#endif
      if (video.output.toneCurve.empty())
        return 0;
      for (size_t i = 1; i < rows.size(); ++i)
        if (rows[i].id == video.output.toneCurveId &&
            rows[i].revision == video.output.toneCurveRevision)
          return static_cast<int>(i);
      return -1;
    });
    dialog.Open();
    dialog.SetPlaybackReceipt({});
    ClearQuickSwitchProperties(dialog);
    if (const auto next = dialog.PlaybackPageRequested(); next != QuickSwitchPage::None)
      return next;
    if (!dialog.IsConfirmed())
      return QuickSwitchPage::None;
    const int row = dialog.GetSelectedItem();
    if (row < 0 || row >= static_cast<int>(rows.size()))
      return QuickSwitchPage::None;
    if (IsPlayerLedProfile(circuit) || circuit == CurveCircuit::DvToHdr10Calibrated)
    {
      const bool current = IsPlayerLedProfile(circuit) &&
          CircuitPresented(circuit,cache.GetVideoProcessingInfo());
      const auto fresh = ReadCurveTarget(circuit,DVBRIDGE::FrameOutputSettings(),current);
      if (fresh != rows[row].target)
      {
        NotifyCurveSwitchFailure(fresh.peak <= 0 ?
            (fresh.unavailableLabel ? fresh.unavailableLabel : 42673) : 42705);
        focus = row;
        continue;
      }
    }
    if (!apply(rows[row]))
    {
      focus = row;
      continue;
    }
    focus = row;
  }
  NotifyCurveSwitchFailure();
  return QuickSwitchPage::None;
}
bool CurveOutputAvailable(bool hdr)
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  const auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
      CServiceBroker::GetWinSystem());
  return window && window->ToneCurveAvailable(hdr);
#else
  return false;
#endif
}

bool CurveCircuitAvailable(CurveCircuit circuit)
{
  using namespace CB1::ToneCurves;
  if (PresetOnly(circuit))
    return false;
  if (IsGeneratedDVCurveCircuit(circuit))
  {
#if defined(HAVE_GBM) && defined(CB1_HAS_HDR10_AI) && defined(HAS_GLES)
    const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (!GeneratedLabCurve(circuit) || !window || !window->ToneCurveGPUAvailable())
      return false;
    const auto video = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    return !CircuitPresented(circuit, video) || video.output.nativeCurveGeometry.value_or(false);
#else
    return false;
#endif
  }
  if (circuit==CurveCircuit::Hdr10PlusNative || circuit==CurveCircuit::DvToHdr10Plus)
  {
#if defined(HAVE_GBM) && defined(HAS_GLES)
    auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
    const auto video=CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    if (!window || window->HDR10PlusCurveUIReason()) return false;
    return !CircuitPresented(circuit,video) || video.output.nativeCurveGeometry.value_or(circuit==CurveCircuit::DvToHdr10Plus);
#else
    return false;
#endif
  }
  if (circuit == CurveCircuit::DvToDvReference || circuit == CurveCircuit::DvToDvMaster)
  {
#if defined(HAVE_GBM) && defined(HAS_GLES)
    const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (!window || !window->ToneCurveReferenceDVAvailable())
      return false;
    const auto present = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    if (CircuitPresented(circuit, present) && present.output.nativeCurveGeometry &&
        !*present.output.nativeCurveGeometry)
      return false;
    if (circuit == CurveCircuit::DvToDvMaster)
    {
      const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
      VideoStreamInfo video;
      if (player && player->IsPlayingVideo())
        player->GetVideoStreamInfo(CURRENT_STREAM, video);
      if (video.valid && (video.width != 3840 || video.height != 2160))
        return false;
      const auto prefs = DVBRIDGE::InspectOutputSettings();
      const auto caps = window->GetDVOutputCapabilities(nullptr, prefs ? *prefs : DVBRIDGE::DefaultOutputSettings(), true);
      return caps.processing[DVBRIDGE_MODE_MASTER_REFERENCE].usable;
    }
    return true;
#else
    return false;
#endif
  }
  if (circuit == CurveCircuit::SdrDefault && CurveOutputAvailable(false))
    return true;
  if (IsNativeCurveCircuit(circuit))
  {
#if defined(HAVE_GBM) && defined(HAS_GLES)
    const auto* window = dynamic_cast<const KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(
        CServiceBroker::GetWinSystem());
    if (!window || !window->ToneCurveGPUAvailable())
      return false;
    const auto video = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
    if (circuit == CurveCircuit::HlgNative || IsKodiDefaultPQ(circuit))
      return CircuitPresented(circuit, video) && video.output.nativeCurveGeometry.value_or(false);
    if (CircuitPresented(circuit, video))
      return video.output.nativeCurveGeometry.value_or(false) &&
          (circuit != CurveCircuit::Hdr10Native || video.outputType == VideoOutputType::HDR10);
    return true;
#else
    return false;
#endif
  }
  if (circuit == CurveCircuit::SdrExpansionHdr10 || circuit == CurveCircuit::SdrExpansionDv)
    return CircuitPresented(circuit, CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo());
  if (IsPlayerLedProfile(circuit))
  {
    const auto prefs = DVBRIDGE::InspectOutputSettings();
    return CurveTarget(circuit, prefs ? *prefs : DVBRIDGE::DefaultOutputSettings()) > 0;
  }
  const auto route = Describe(circuit)->route;
  return CurveOutputAvailable(route == Route::SdrToHdr10 || route == Route::HdrToHdr10);
}

bool ManagedOnly(CurveCircuit circuit)
{
  return circuit == CurveCircuit::SdrToHdr10;
}

bool PlayingSDR()
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  VideoStreamInfo info;
  if (player && player->IsPlayingVideo()) player->GetVideoStreamInfo(CURRENT_STREAM,info);
  return info.valid && info.hdrType==StreamHdrType::HDR_TYPE_NONE &&
      (info.stereoMode.empty() || info.stereoMode=="mono");
}

int UpscalerUnavailable(int method, const VideoStreamInfo& stream,
                       const VideoProcessingInfo& video, const CApplicationPlayer& player)
{
  using namespace KODI::VIDEO::UPSCALER;
  const auto& src = stream.SrcRect;
  const auto& dst = stream.DestRect;
  if (!stream.valid || stream.width <= 0 || stream.height <= 0 ||
      src.Width() <= 0 || src.Height() <= 0 || dst.Width() <= 0 || dst.Height() <= 0)
    return 41526;
  if (!Enlarges(src.Width(), src.Height(), dst.Width(), dst.Height()))
    return 41521;
  if (method == KODI_DEFAULT)
    return 0;
  if (method == VS_SCALINGMETHOD_ARTCNN &&
      !CnnEnlargement(src.Width(), src.Height(), dst.Width(), dst.Height()))
    return 41524;
  if (ExternalSkipsMinorUpscaling(method) &&
      IsMinorExternalEnlargement(src.Width(), src.Height(), dst.Width(), dst.Height()))
    return 41530;
  // CB1 fits its processed picture through the shared spatial stage.
  // The actual representation is supplied by the renderer, not its circuit name.
  if (video.output.flags)
    return 0;
  if (!UsesShaderHooks(method))
    return player.Supports(static_cast<ESCALINGMETHOD>(method)) ? 0 : 41525;
  // The ordinary shader render path still checks the actual textures, frame
  // field, viewport, colour values and GPU at presentation. Don't guess those.
  const bool pq = video.tags.transfer == AVCOL_TRC_SMPTE2084;
  const bool hlg = video.tags.transfer == AVCOL_TRC_ARIB_STD_B67;
  const bool hdr = video.outputType == VideoOutputType::HDR10 ||
      video.outputType == VideoOutputType::HDR10Plus || video.outputType == VideoOutputType::HLG;
  if (UsesExternalHooks(method))
  {
    if (!video.outputType || !ExternalSupportsSignal(method,
        ExternalSignal(hdr, pq, hlg, video.tags.fullRange, video.sourceBits)))
      return 41522;
  }
  else if (!CnnEnlargement(src.Width(), src.Height(), dst.Width(), dst.Height()))
    return 41524;
  // The actual matrix, field and textures are renderer-owned. Unknown telemetry
  // is provisional; observed tags use the same domain rules as that renderer.
  const int bits = video.sourceBits ? video.sourceBits : hdr ? 10 : 8;
  const int primaries = video.tags.primaries >= 0 ? video.tags.primaries :
      hdr ? AVCOL_PRI_BT2020 : AVCOL_PRI_UNSPECIFIED;
  const int transfer = video.tags.transfer >= 0 ? video.tags.transfer :
      hdr ? (video.outputType == VideoOutputType::HLG ? AVCOL_TRC_ARIB_STD_B67 : AVCOL_TRC_SMPTE2084) :
            AVCOL_TRC_UNSPECIFIED;
  if (!NativeSpatialTagsSupported(hdr, bits, primaries, transfer))
    return 41527;
  return 0;
}

void FillPlaybackUpscalers(CGUIDialogSelect& dialog,
                           const CApplicationPlayer& player,
                           const VideoProcessingInfo& video,
                           std::function<void(int)> selectUpscaler)
{
  using namespace KODI::VIDEO::UPSCALER;
  VideoStreamInfo stream;
  player.GetVideoStreamInfo(CURRENT_STREAM, stream);
  const unsigned int width = std::max(0, stream.width);
  const unsigned int height = std::max(0, stream.height);
  int selectedMethod = UseKodiZoom(stream.SrcRect, stream.DestRect) ? KODI_DEFAULT
                                                                    : Requested(width, height);
  IntegerSettingOptions options;
  FillOptions({}, options, selectedMethod);
  // Quick access to the existing default and modern scalers. Keep every
  // installed option available below them in the same native list.
  std::stable_partition(options.begin(), options.end(), [](const auto& option) {
    return option.value == KODI_DEFAULT || option.value == VS_SCALINGMETHOD_AUTO ||
        UsesFSR1(option.value) || UsesShaderHooks(option.value);
  });
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  CFileItemList items;
  int selected = -1;
  for (const auto& option : options)
  {
    const int reason = UpscalerUnavailable(option.value, stream, video, player);
    const bool active = option.value == selectedMethod;
    if (active) selected = items.Size();
    auto item = std::make_shared<CFileItem>(option.label);
    item->SetProperty("CB1.UpscalerMethod", option.value);
    item->SetProperty("disabled", reason != 0);
    item->SetProperty("CB1.TextColor", reason ? "FFBEC7CB" : active ? "CB1Accent" : "FFF2F5F6");
    item->SetProperty("CB1.SwitchStatus", reason ? strings.Get(40851) : active ? strings.Get(40878) : std::string{});
    item->SetLabel2(reason ? strings.Get(reason) : std::string{});
    items.Add(item);
  }
  const auto size = [&](const CRect& rect) {
    return rect.Width() > 0 && rect.Height() > 0 ?
        StringUtils::Format("{:.0f} × {:.0f}", rect.Width(), rect.Height()) : strings.Get(40877);
  };
  dialog.SetPlaybackUpscalers(items, selected, size(stream.SrcRect), size(stream.DestRect),
                              std::move(selectUpscaler));
}

void ResetCB1Settings()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player->IsPlaying())
  {
    CGUIDialogOK::ShowAndGetInput(CVariant{41513}, CVariant{41516});
    return;
  }
  if (!CGUIDialogYesNo::ShowAndGetInput(CVariant{41513}, CVariant{41515}))
    return;
  // Playback can start while the confirmation is open.
  if (player->IsPlaying())
  {
    CGUIDialogOK::ShowAndGetInput(CVariant{41513}, CVariant{41516});
    return;
  }

  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  std::vector<std::pair<SettingPtr, std::string>> changed;
  for (const auto& section : settings->GetSections())
    for (const auto& category : section->GetCategories())
      for (const auto& group : category->GetGroups())
        for (const auto& setting : group->GetSettings())
          if (!setting->IsReference() && !setting->IsDefault() &&
              CB1::IsResettableSetting(setting->GetId(), setting->GetType()))
            changed.emplace_back(setting, setting->ToString());

  if (changed.empty())
    return;
  for (const auto& entry : changed)
    entry.first->Reset();
  if (std::ranges::all_of(changed, [](const auto& entry) { return entry.first->IsDefault(); }) &&
      settings->Save())
    return;

  for (const auto& [setting, value] : changed)
    if (!setting->FromString(value))
      CLog::Log(LOGERROR, "Could not restore CB1 setting {}", setting->GetId());
  CGUIDialogOK::ShowAndGetInput(CVariant{41513}, CVariant{41517});
}
}

CDVPlaybackModes& CDVPlaybackModes::GetInstance()
{
  static CDVPlaybackModes instance;
  return instance;
}

nlohmann::json CDVPlaybackModes::HandleProcessingRequest(const nlohmann::json& request,
                                                       bool trustedLocal)
{
  using namespace CB1::ToneCurves;
  return CB1::Processing::HandleKodiProcessingRequest(request, trustedLocal,
      [](const DVBRIDGE::OutputPreferences& p) -> std::optional<CurveCircuit>
      {
        return ActiveCurveCircuit(SourceType(),p);
      }, CurveCircuitAvailable, CircuitPresented,
      [](CurveCircuit circuit,const DVBRIDGE::OutputPreferences& prefs) {
        return ReadCurveTarget(circuit,prefs,true);
      });
}

namespace
{
void ResetLegacyDefaults(CSettings& settings)
{
  if (settings.GetBool("dvbridge.legacycircuits")) return;
  for (const auto* id : {"dvbridge.outputmode","dvbridge.hdr10source"})
  {
    const int value=settings.GetInt(id);
    const int next=CB1::NormalizeLegacySelector(id,value,false);
    if (next!=value) settings.SetInt(id,next);
  }
}
}

void CDVPlaybackModes::OnSettingsLoaded()
{
  const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
  ResetLegacyDefaults(*settings);
  DVBRIDGE::SetProcessingTweaksEnabled(settings->GetBool("dvbridge.processingtweaks"));
}

bool CDVPlaybackModes::OnSettingChanging(const std::shared_ptr<const CSetting>& setting)
{
  const auto value=std::dynamic_pointer_cast<const CSettingInt>(setting);
  if (!value || !CB1::IsLegacyCircuit(value->GetId(),value->GetValue())) return true;
  const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
  return !settings->IsLoaded() || settings->GetBool("dvbridge.legacycircuits");
}

void CDVPlaybackModes::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if(!setting)return;
  const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
  if(setting->GetId()=="dvbridge.legacycircuits")
    ResetLegacyDefaults(*settings);
  else if(setting->GetId()=="dvbridge.processingtweaks")
  {
    DVBRIDGE::SetProcessingTweaksEnabled(settings->GetBool("dvbridge.processingtweaks"));
    DVBRIDGE::FrameOutputSettings();
  }
}

bool CDVPlaybackModes::MenuEnabled()
{
  return DVBRIDGE::PlaybackMenuEnabled();
}

StreamHdrType CDVPlaybackModes::SourceType()
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  VideoStreamInfo source;
  if (player->IsPlayingVideo()) player->GetVideoStreamInfo(CURRENT_STREAM,source);
  if (!source.valid)
    return StreamHdrType::HDR_TYPE_COUNT;
  auto& cache = CServiceBroker::GetDataCacheCore();
  if (!source.stereoMode.empty() && source.stereoMode != "mono")
  {
    const auto info = cache.GetVideoProcessingInfo();
    if (info.profile != 20 || !info.multiview || info.packedViews || !info.outputType ||
        !info.informationGeneration || info.informationGeneration != cache.GetVideoProcessingGeneration())
      return StreamHdrType::HDR_TYPE_COUNT;
  }
  const auto frame = cache.GetVideoSourceSideDataSnapshot();
  return frame ? frame->PrimaryType(source.hdrType) : source.hdrType;
}

std::string CDVPlaybackModes::DefaultPlaybackLabel()
{
  const auto defaults = EffectivePlaybackDefaults();
  if (const auto* choice = CB1::ToneCurves::FindPlaybackChoice(CurveSource::Dv,
      int(defaults.output), defaults.method))
    return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(choice->label);
  return {};
}

DVBRIDGE::OutputSelectors CDVPlaybackModes::EffectivePlaybackDefaults()
{
  return DisplayedDefaults(ReadLldvConnector());
}

DVBRIDGE::OutputTransport CDVPlaybackModes::DefaultDolbyVisionTransport()
{
  const auto display = DVBRIDGE::OutputEdid(ReadLldvConnector().sink);
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  return DVBRIDGE::ResolveOutputTransport(settings->GetInt("dvbridge.outputtransport"),
                                          display.tvLed, display.lldv);
}

bool CDVPlaybackModes::UsesLldvDefault()
{
  const auto transport = DefaultDolbyVisionTransport();
  return transport == DVBRIDGE::OutputTransport::LLDV ||
      (transport == DVBRIDGE::OutputTransport::Auto &&
       CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt("dvbridge.outputmode") ==
           int(DVBRIDGE::OutputMode::PlayerLed));
}

namespace
{
std::shared_ptr<CSettingInt> PlaybackChoiceSetting(bool defaults, StreamHdrType source)
{
  const char* id = defaults ? "dvbridge.playback" :
      source == StreamHdrType::HDR_TYPE_NONE ? "dvbridge.sdrplaybackchoice" :
      source == StreamHdrType::HDR_TYPE_HLG ? "dvbridge.hlgplaybackchoice" :
      source == StreamHdrType::HDR_TYPE_HDR10PLUS ? "dvbridge.hdr10plusplaybackchoice" :
      source == StreamHdrType::HDR_TYPE_HDR10 ? "dvbridge.hdr10playbackchoice" : "dvbridge.playbackchoice";
  return std::make_shared<CSettingInt>(id);
}

void RefreshPlaybackOptions(const std::shared_ptr<CSettingInt>& setting,
                            const std::vector<CB1::ToneCurves::PlaybackChoice>& choices,
                            std::vector<IntegerSettingOption>& options, bool playback)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  for (auto& option : options)
  {
    option.label = strings.Get(choices[option.value].label);
    option.properties.clear();
    option.label2.clear();
  }
  CSettingConditions::DVOutputOptions(setting, options, playback);
}

// Caller owns the current file's selectors. A deferred guided profile publishes its own revision.
bool ApplyLivePlaybackChoice(StreamHdrType nativeSource, uint64_t generation, uint64_t serial,
                             const CB1::ToneCurves::PlaybackChoice& choice,
                             std::optional<CurveCircuit> circuit, int output, bool adaptive,
                             const std::optional<CurveReference>& curve,
                             const std::optional<LldvMenuChoice>& lldvFormat,
                             const CB1::Processing::ProfileTarget& selectedTarget, bool& reprime)
{
  const bool sdrSource = nativeSource == StreamHdrType::HDR_TYPE_NONE;
  const bool hlgSource = nativeSource == StreamHdrType::HDR_TYPE_HLG;
  const bool hdr10PlusSource = nativeSource == StreamHdrType::HDR_TYPE_HDR10PLUS;
  const bool hdr10Source = nativeSource == StreamHdrType::HDR_TYPE_HDR10 || hdr10PlusSource;
  if (!DVBRIDGE::activeOutputSelectors)
    DVBRIDGE::activeOutputSelectors=DVBRIDGE::ReadDefaultOutputSelectors();
  auto& active=*DVBRIDGE::activeOutputSelectors;
  const int priorSource = sdrSource ? int(active.sdrSource) : hlgSource ? int(active.hlgSource) :
      hdr10PlusSource ? int(active.hdr10PlusSource) : int(active.hdr10Source);
#ifdef CB1_HAS_HDR10_AI
  if (DVBRIDGE::ProcessingTweaksEnabled() && hdr10PlusSource && priorSource == output && circuit == CurveCircuit::Hdr10PlusToDv &&
      curve && !adaptive && curve->id &&
      DVBRIDGE::DeferGuidedCurve(generation, curve->id, curve->revision))
    return false;
  DVBRIDGE::CancelDeferredGuidedCurve();
#endif
  if (circuit)
  {
    auto& remembered = active.curveChoices[static_cast<size_t>(*circuit)];
    const bool circuitChanged = nativeSource == StreamHdrType::HDR_TYPE_DOLBYVISION ?
        int(active.output) != output || active.method != choice.method :
        priorSource != output;
    const bool enabled = DVBRIDGE::ProcessingTweaksEnabled();
    if ((!CB1::ToneCurves::IsNativeCurveCircuit(*circuit) || curve || remembered) &&
        (circuitChanged || (enabled && curve && remembered != curve->id) ||
         (lldvFormat && active.lldvFormat != lldvFormat->preference)))
      DVBRIDGE::BeginCurveSwitch(generation, !enabled || adaptive ? 0 : curve ? curve->id : (PresetOnly(*circuit) ? 0 : remembered),
                                 enabled && curve ? curve->revision : 0, false,
                                 lldvFormat ? lldvFormat->connector : selectedTarget.transport.connectorId,
                                 lldvFormat ? lldvFormat->edid : selectedTarget.transport.edidGeneration,
                                 !curve && !adaptive && (*circuit == CurveCircuit::DvToHdr10 ||
                                     IsPlayerLedProfile(*circuit) ||
                                     *circuit == CurveCircuit::DvToHdr10Calibrated ||
                                     *circuit == CurveCircuit::DvToDvMaster ||
                                     *circuit == CurveCircuit::DvToDvReference ||
                                     CB1::ToneCurves::IsNativeCurveCircuit(*circuit)),
                                 !AdaptiveParent(*circuit) ? DVBRIDGE::CurveRecipe::Unspecified :
                                 *circuit==CurveCircuit::DvToDvReference ?
                                   (adaptive ? DVBRIDGE::CurveRecipe::AuthoredAdaptive : DVBRIDGE::CurveRecipe::AuthoredReference) :
                                   (adaptive ? DVBRIDGE::CurveRecipe::GeneratedAdaptive : DVBRIDGE::CurveRecipe::GeneratedReference),
                                 lldvFormat ? lldvFormat->transportBit :
                                     selectedTarget.transport.connectorId ?
                                         DVBRIDGE::LldvTransportBit(selectedTarget.transport) : 0);
    if (curve && AdaptiveParent(*circuit))
      active.AdaptiveFor(*circuit == CurveCircuit::DvToDvReference) = adaptive;
    if (curve && !adaptive)
      remembered = curve->id;
  }
  else
  {
    if (lldvFormat && DVBRIDGE::ConvertedPlayerLed(choice.output))
      DVBRIDGE::BeginCurveSwitch(generation,0,0,false,lldvFormat->connector,lldvFormat->edid,
          false,DVBRIDGE::CurveRecipe::Unspecified,lldvFormat->transportBit);
    else
      DVBRIDGE::CancelCurveSwitch();
    if (CB1::ToneCurves::AdaptivePresetLab && choice.adaptive)
      active.AdaptiveFor(nativeSource == StreamHdrType::HDR_TYPE_DOLBYVISION) = true;
  }
  if (lldvFormat) active.lldvFormat = lldvFormat->preference;
  if (sdrSource) active.sdrSource=static_cast<DVBRIDGE::SDRSourceMode>(output);
  else if (hlgSource)
  {
    const auto next = static_cast<DVBRIDGE::HLGSourceMode>(output);
    reprime = next == DVBRIDGE::HLGSourceMode::ReferenceDV && active.hlgSource != next;
    active.hlgSource = next;
  }
  else if (hdr10PlusSource) active.hdr10PlusSource=static_cast<DVBRIDGE::HDR10SourceMode>(output);
  else if (hdr10Source) active.hdr10Source=static_cast<DVBRIDGE::HDR10SourceMode>(output);
  else
  {
    const auto next = static_cast<DVBRIDGE::OutputMode>(output);
    if (active.output == DVBRIDGE::OutputMode::Disabled && next != active.output)
    {
      const auto stream = DVBRIDGE::StreamTelemetry::Read();
      if (generation && stream.informationGeneration == generation && stream.profile == 7 && stream.el)
      {
        if (!DVBRIDGE::pendingCurveSwitch)
          DVBRIDGE::BeginCurveSwitch(generation);
        DVBRIDGE::pendingCurveSwitch->enhancementSerial = serial;
        DVBRIDGE::pendingCurveSwitch->enhancementDeadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(8);
        reprime = true;
      }
    }
    active.output = next;
    active.method = choice.method;
    active.hdr10TransportFallback = false;
    active.playerLedStartup = false;
  }
#ifdef CB1_HAS_HDR10_AI
  if ((hdr10Source || hlgSource) && output != 0 &&
      (priorSource != output || !circuit))
    ++DVBRIDGE::hdr10Reselection;
#endif
  return true;
}

void ReprimePlaybackChoice()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player->CanSeek() && !player->IsInMenu() && player->GetPlaySpeed() == 1.0f)
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_SEEK_TIME, player->GetTime());
}
}

bool CDVPlaybackModes::ShowMenu(bool settingsMenu)
{
  if (!settingsMenu && !MenuEnabled()) return false;
  const uint64_t upscalerToken = settingsMenu ? 0 : KODI::VIDEO::UPSCALER::PlaybackToken();
  const auto playback = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const uint64_t playbackSerial = playback ? playback->PlaybackOpenSerial() : 0;
  auto* dialog=CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog) return false;
  const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto nativeSource=settingsMenu ? StreamHdrType::HDR_TYPE_DOLBYVISION : SourceType();
  const bool hdr10PlusSource=nativeSource==StreamHdrType::HDR_TYPE_HDR10PLUS;
  const bool hdr10Source=nativeSource==StreamHdrType::HDR_TYPE_HDR10 ||
                         nativeSource==StreamHdrType::HDR_TYPE_HDR10PLUS;
  const bool hlgSource=nativeSource==StreamHdrType::HDR_TYPE_HLG;
  const auto source=DVBRIDGE::StreamTelemetry::Read().transaction.capabilities;
  // The stream type determines the menu; per-picture admission determines
  // which conversions are available, even just after opening or seeking.
  const bool sdrSource=!settingsMenu && nativeSource==StreamHdrType::HDR_TYPE_NONE;
  if (!sdrSource && !hdr10Source && !hlgSource && nativeSource!=StreamHdrType::HDR_TYPE_DOLBYVISION) return false;
#ifdef CB1_HAS_HDR10_AI
  constexpr bool ai = true;
#else
  constexpr bool ai = false;
#endif
  const auto choices = CB1::ToneCurves::PlaybackChoices(CurveSourceFor(nativeSource), ai);
  const int count = static_cast<int>(choices.size());
  const char* sourceSetting=sdrSource ? "dvbridge.sdrsource" : hlgSource ? "dvbridge.hlgsource" : hdr10PlusSource ? "dvbridge.hdr10plussource" : "dvbridge.hdr10source";
  const auto choiceSetting=PlaybackChoiceSetting(settingsMenu, nativeSource);
  auto& cache = CServiceBroker::GetDataCacheCore();
  const uint64_t generation = cache.GetVideoProcessingGeneration();
  int circuitFocus = -1;
  auto startPage = QuickSwitchPage::Circuits;
  while (true)
  {
    auto preferences=DVBRIDGE::FrameOutputSettings(hdr10PlusSource);
    if (settingsMenu)
      EffectivePlaybackDefaults().Apply(preferences);
    const auto visible=CB1::ToneCurves::VisiblePlaybackChoiceIndices(
        choices, settings->GetBool("dvbridge.legacycircuits"), preferences.transport);
    const auto dialogRow = [&](int index) {
      const auto it=std::ranges::find(visible,index);
      return it==visible.end() ? -1 : static_cast<int>(it-visible.begin());
    };
    std::vector<IntegerSettingOption> options;
    int current=-1;
    const auto video = cache.GetVideoProcessingInfo();
    const bool activeFallback = !settingsMenu &&
        nativeSource == StreamHdrType::HDR_TYPE_DOLBYVISION &&
        preferences.hdr10TransportFallback && video.output.flags &&
        video.outputType == VideoOutputType::HDR10;
    const bool aiMemoryFallback = !settingsMenu && source.hdr10AIMemoryLimited;
    if (aiMemoryFallback)
    {
      if (preferences.hdr10Source >= DVBRIDGE::HDR10SourceMode::ReferenceDV &&
          preferences.hdr10Source <= DVBRIDGE::HDR10SourceMode::HDR10PlusDV)
        preferences.hdr10Source = DVBRIDGE::HDR10SourceMode::Native;
      if (preferences.hdr10PlusSource == DVBRIDGE::HDR10SourceMode::HDR10PlusDV)
        preferences.hdr10PlusSource = DVBRIDGE::HDR10SourceMode::Native;
      if (preferences.hlgSource == DVBRIDGE::HLGSourceMode::ReferenceDV)
        preferences.hlgSource = DVBRIDGE::HLGSourceMode::Native;
    }
    const auto currentOutput = activeFallback ? DVBRIDGE::OutputMode::HDR10 : preferences.output;
    const int currentMethod = activeFallback ? 0 : preferences.method;
    for(int i=0;i<count;++i)
    {
      options.emplace_back(strings.Get(choices[i].label),i);
      const auto& choice=choices[i];
      if (sdrSource ? int(preferences.sdrSource)==choice.output :
          hlgSource ? (int(preferences.hlgSource)==choice.output) :
          hdr10PlusSource ? (int(preferences.hdr10PlusSource)==choice.output) :
          hdr10Source ? (int(preferences.hdr10Source)==choice.output ||
                         (nativeSource == StreamHdrType::HDR_TYPE_HDR10 &&
                          int(preferences.hdr10Source)==CB1::ToneCurves::CUSTOM_SDR &&
                          choice.output==static_cast<int>(DVBRIDGE::HDR10SourceMode::SDR))) :
          (int(currentOutput)==choice.output &&
          (choice.output!=1 || currentMethod==choice.method))) current=i;
    }
    const auto updateOptions = [&] {
      RefreshPlaybackOptions(choiceSetting, choices, options, !settingsMenu);
    };
    updateOptions();
    const auto adaptiveAvailable = [&](CurveCircuit circuit) {
      if (!AdaptiveParent(circuit)) return false;
      for (size_t i=0;i<choices.size();++i)
        if (choices[i].adaptive)
          return std::ranges::none_of(options[i].properties, [](const auto& p) {
            return p.first == "disabled" && p.second.asBoolean();
          });
      return false;
    };
    DVBRIDGE::DiagnosticLog(LOGINFO,
        "Playback mode menu: native_source={} source_known={} dv={} hdr10={} hdr10plus={} processing_known={} requested={} hdr10source={}",
        int(nativeSource), source.sourceKnown, source.isDV, source.isHDR10, source.isHDR10Plus, source.processingKnown,
        int(preferences.output), int(preferences.hdr10Source));
    dialog->Reset();
    dialog->SetHeading(strings.Get(settingsMenu ? 40811 : 40876));
    if (!settingsMenu)
    {
      dialog->SetProperty("CB1.SwitchTabs", true);
      dialog->SetProperty("CB1.SwitchInput", sdrSource ? "SDR" : hlgSource ? "HLG" : hdr10PlusSource ? "HDR10+" : hdr10Source ? "HDR10" : "Dolby Vision");
      dialog->SetProperty("CB1.SwitchOutput", PlaybackOutputName(video));
    }
    bool recommendMaster = false;
    bool recommendLldv = false;
#ifdef HAVE_GBM
    if (!settingsMenu && nativeSource == StreamHdrType::HDR_TYPE_DOLBYVISION)
    {
      const auto* window =
          dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
      const auto selectable = [&](DVBRIDGE::OutputMode mode) {
        return std::ranges::any_of(visible, [&](int index) {
          const auto& option=options[index];
          return choices[index].output == static_cast<int>(mode) &&
              std::ranges::none_of(option.properties, [](const auto& property) {
                return (property.first == "disabled" || property.first == "cb1ChooseLldv") &&
                    property.second.asBoolean();
              });
        });
      };
      if (window)
      {
        const auto status = window->GetLldvConnectorStatus().sink.status;
        recommendMaster = status == DV_EDID_STANDARD &&
            selectable(DVBRIDGE::OutputMode::MasterReference);
        recommendLldv = status == DV_EDID_LLDV_ONLY &&
            selectable(DVBRIDGE::OutputMode::PlayerLed);
      }
    }
#endif
    dialog->SetUseDetails(true);
    const auto pendingReason = strings.Get(41142);
    CB1::ToneCurves::Snapshot menuProfiles;
    const bool profilesEnabled = !settingsMenu && settings->GetBool("dvbridge.studio") &&
        DVBRIDGE::ProcessingTweaksEnabled() &&
        CB1::ToneCurves::Library(CB1::ToneCurves::ProfileFile()).Read(menuProfiles);
    const auto makeRow = [&](const IntegerSettingOption& option,
                             const VideoProcessingInfo& presented) {
      const auto& choice = choices[option.value];
      const bool gray = settingsMenu && std::ranges::any_of(option.properties, [](const auto& property) {
        return property.first == "disabled" && property.second.asBoolean();
      });
      CFileItem item(settingsMenu ? (gray ? "[COLOR grey]" + option.label + "[/COLOR]" : option.label)
                                  : strings.Get(choice.label));
      item.SetLabel2(option.label2);
      for(const auto& [name,value] : option.properties) item.SetProperty(name,value);
      const auto circuit = MenuCurve(choice);
      const bool customAvailable = circuit && CurveCircuitAvailable(*circuit);
      const bool curveAvailable = customAvailable || (circuit && adaptiveAvailable(*circuit));
      const bool managedAvailable = !circuit || !ManagedOnly(*circuit) || curveAvailable;
      const bool disabled = item.GetProperty("disabled").asBoolean() || !managedAvailable;
      if (!managedAvailable)
      {
        item.SetProperty("disabled", true);
        item.SetLabel2(strings.Get(42605));
      }
      const bool active = !settingsMenu && !(CB1::ToneCurves::AdaptivePresetLab && choice.adaptive) &&
          (circuit ? CircuitPresented(*circuit, presented) : sdrSource ?
           presented.output.sdrExpanded &&
               (presented.outputType==VideoOutputType::DolbyVision ? 2 : 1)==choice.output :
           option.value == current);
      if (!settingsMenu && !disabled)
      {
        if (curveAvailable)
        {
          const double target = *circuit == CurveCircuit::DvToHdr10 ?
              (active ? presented.output.target : 0) : CurveTarget(*circuit, preferences);
          const bool known = CB1::ToneCurves::ValidTarget(
              CB1::ToneCurves::Describe(*circuit)->route, target);
          bool hasProfile = false;
          if (known && profilesEnabled && customAvailable && !PresetOnly(*circuit))
          {
            const auto output = ReadCurveTarget(*circuit, preferences, active);
            hasProfile = std::ranges::any_of(menuProfiles.curves, [&](const auto& curve) {
              return curve.route == CB1::ToneCurves::Describe(*circuit)->route &&
                     CB1::ToneCurves::SupportsProcessing(*circuit, curve) &&
                     FitsMenuProfile(*circuit, curve, output);
            });
          }
          item.SetProperty("CB1.HasCurves", hasProfile);
          if (!known)
            item.SetLabel2(strings.Get(42634));
        }
        else if (option.label2.empty() && circuit &&
                 (*circuit==CurveCircuit::Hdr10PlusNative || *circuit==CurveCircuit::DvToHdr10Plus))
        {
          int reason=42660;
#if defined(HAVE_GBM) && defined(HAS_GLES)
          if (auto* win=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem()))
            reason=win->HDR10PlusCurveUIReason();
#endif
          if (!reason && presented.output.nativeCurveCircuit==static_cast<int>(*circuit))
            reason=presented.output.nativeCurveReason;
          item.SetLabel2(strings.Get(reason?reason:42661));
        }
        else if (option.label2.empty() && circuit && CB1::ToneCurves::IsKodiDefaultPQ(*circuit) &&
                 presented.output.nativeCurveCircuit == static_cast<int>(*circuit) &&
                 presented.output.nativeCurveReason)
          item.SetLabel2(strings.Get(presented.output.nativeCurveReason));
      }
      item.SetProperty("CB1.TextColor", disabled ? "FFBEC7CB" :
                                      active && presented.output.flags ? "CB1Accent" : "FFF2F5F6");
      if (!settingsMenu)
      {
        item.SetProperty("CB1.SwitchStatus", disabled ? strings.Get(40851) :
                                            active ? strings.Get(40878) : std::string{});
        if (recommendMaster && !disabled && option.label2.empty() &&
            choice.output == static_cast<int>(DVBRIDGE::OutputMode::PlayerLed))
          item.SetLabel2(strings.Get(40881));
        else if (recommendLldv && disabled &&
                 choice.output == static_cast<int>(DVBRIDGE::OutputMode::MasterReference))
          item.SetLabel2(strings.Get(41506));
      }
      item.Select(active);
      return item;
    };
    for (int index : visible)
    {
      const auto& option=options[index];
      DVBRIDGE::DiagnosticLog(LOGINFO, "Playback mode option: value={} label={} reason={}",
          option.value, option.label, option.label2);
      const auto item = makeRow(option, video);
      const int row = dialog->Add(item);
      if (item.IsSelected())
        dialog->SetSelected(row);
    }
    if (settingsMenu)
      dialog->SetSelected(dialogRow(current));
    else
    {
      dialog->SetPlaybackFocus(dialogRow(circuitFocus >= 0 ? circuitFocus : current));
      dialog->SetProperty("CB1.PlaybackModes", true);
      const auto processingPending = [&] {
        return std::ranges::any_of(visible, [&](int index) {
          return options[index].label2 == pendingReason;
        });
      };
      bool pendingOptions = processingPending();
      const auto basicTargetKnown = [](const VideoProcessingInfo& info) {
        return CircuitPresented(CurveCircuit::DvToHdr10, info) &&
            CB1::ToneCurves::ValidTarget(CB1::ToneCurves::Route::HdrToHdr10, info.output.target);
      };
      bool pendingTarget = current >= 0 &&
          choices[current].circuit == CurveCircuit::DvToHdr10 &&
          !basicTargetKnown(video);
      if (pendingOptions || pendingTarget)
      {
        // A seek clears both capabilities and the displayed frame receipt.
        // Keep the list and its focus while the current generation catches up.
        dialog->SetPlaybackRefresh([&, processingPending, basicTargetKnown, pendingOptions,
                                    pendingTarget](CFileItemList& items) mutable {
          if (!CB1::ToneCurves::CurveMenuCurrent(generation, cache.GetVideoProcessingGeneration()))
          {
            dialog->Close(true);
            return true;
          }
          const bool optionsReady = pendingOptions &&
              DVBRIDGE::StreamTelemetry::Read().transaction.capabilities.processingKnown;
          const auto presented = cache.GetVideoProcessingInfo();
          const bool targetReady = pendingTarget &&
              CB1::ToneCurves::CurveMenuCurrent(generation, presented.informationGeneration) &&
              basicTargetKnown(presented);
          if (!optionsReady && !targetReady)
            return false;
          if (optionsReady)
          {
            updateOptions();
            pendingOptions = processingPending();
          }
          pendingTarget = pendingTarget && !targetReady;
          for (int row = 0; row < items.Size(); ++row)
            *items.Get(row) = makeRow(options[visible[row]], presented);
          dialog->SetProperty("CB1.SwitchOutput", PlaybackOutputName(presented));
          return !pendingOptions && !pendingTarget;
        });
      }
    }
    if (!settingsMenu && upscalerToken && KODI::VIDEO::UPSCALER::PlaybackToken() == upscalerToken)
    {
      const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
      const auto selectUpscaler = [dialog, upscalerToken, nativeSource](int method) {
        using namespace KODI::VIDEO::UPSCALER;
        if (PlaybackToken() != upscalerToken || SourceType() != nativeSource)
          return;

        const auto currentPlayer =
            CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
        VideoStreamInfo stream;
        currentPlayer->GetVideoStreamInfo(CURRENT_STREAM, stream);
        if (stream.width <= 0 || stream.height <= 0)
          return;
        const auto currentVideo = CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
        if (currentPlayer->IsPlayingVideo() &&
            !UpscalerUnavailable(method, stream, currentVideo, *currentPlayer) &&
            SetPlaybackMethod(upscalerToken, method))
        {
          FillPlaybackUpscalers(*dialog, *currentPlayer, currentVideo, {});
        }
      };
      FillPlaybackUpscalers(*dialog, *player, video, selectUpscaler);
    }
    dialog->OpenOnPlaybackAudio(startPage == QuickSwitchPage::Audio);
    dialog->OpenOnPlaybackUpscalers(startPage == QuickSwitchPage::Upscalers);
    const bool hasUpscalers = dialog->HasPlaybackUpscalers();
    dialog->Open();
    const bool upscalePage = dialog->IsPlaybackUpscalerPage();
    dialog->SetPlaybackRefresh({});
    ClearQuickSwitchProperties(*dialog);
    if (!settingsMenu && upscalePage && dialog->PlaybackPageRequested() != QuickSwitchPage::Curves)
      return true;
    const auto navigation = dialog->PlaybackPageRequested();
    if (!dialog->IsConfirmed() && navigation != QuickSwitchPage::Curves)
      return true;
    const int selectedRow = navigation == QuickSwitchPage::Curves ? dialog->PlaybackFocus() :
        dialog->GetSelectedItem();
    if (selectedRow < 0 || selectedRow >= static_cast<int>(visible.size()))
      return true;
    const int selected = visible[selectedRow];
    const auto& choice = choices[selected];
    const auto circuit = MenuCurve(choice);
    int failureLabel=42627;
    bool cancelled=false;
    auto applyChoice = [&](std::optional<CurveReference> curve) {
      failureLabel=42627;
      cancelled=false;
      bool adaptive = curve && curve->adaptive;
      if (!curve && !settingsMenu && circuit && AdaptiveParent(*circuit))
      {
        std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
        if (DVBRIDGE::activeOutputSelectors)
          adaptive = DVBRIDGE::activeOutputSelectors->AdaptiveFor(*circuit == CurveCircuit::DvToDvReference);
      }
      const int output = adaptive && circuit ? (*circuit==CurveCircuit::DvToDvReference ? 5 : 2) : choice.output;
      const auto currentSource = [&] {
        return settingsMenu || (SourceType() == nativeSource &&
            (!sdrSource || PlayingSDR()) &&
            CB1::ToneCurves::CurveMenuCurrent(generation, cache.GetVideoProcessingGeneration()));
      };
      if (!currentSource() || !CB1::ToneCurves::LegacyChoiceAllowed(choice,
          settings->GetBool("dvbridge.legacycircuits")))
        return false;

      auto& selectedOption = options[selected];
      const auto has = [&](std::string_view name) {
        return std::ranges::any_of(selectedOption.properties, [name](const auto& property) {
          return property.first == name && property.second.asBoolean();
        });
      };
      updateOptions();
      if ((adaptive && (!circuit || !adaptiveAvailable(*circuit))) || (!adaptive && has("disabled")) ||
          (circuit && ((curve && (curve->id || !AdaptiveParent(*circuit))) || ManagedOnly(*circuit)) &&
          !CurveCircuitAvailable(*circuit)))
        return false;
      std::optional<LldvMenuChoice> lldvFormat;
      if (has("cb1ChooseLldv") ||
          (!settingsMenu && !curve && ChoiceTransport(choice) == DVBRIDGE::OutputTransport::LLDV))
      {
        const int preference = settingsMenu ? settings->GetInt("dvbridge.lldvformatvalue") :
            DVBRIDGE::FrameOutputSettings().lldvFormat;
        lldvFormat = ChooseLldvFormatInMenu(preference, true, !settingsMenu);
        if (!lldvFormat)
        {
          cancelled=true;
          return false;
        }
        if (!currentSource()) return false;
      }
      CB1::Processing::ProfileTarget selectedTarget;
      const bool boundTarget = circuit &&
          (IsPlayerLedProfile(*circuit) || *circuit == CurveCircuit::DvToHdr10Calibrated);
      if (circuit && ((curve && (curve->id || boundTarget)) ||
          (!settingsMenu && IsPlayerLedProfile(*circuit) && !lldvFormat)))
      {
        auto preferences = DVBRIDGE::FrameOutputSettings();
        if (lldvFormat)
          preferences.lldvFormat = lldvFormat->preference;
        const bool currentLldv = IsPlayerLedProfile(*circuit) && !lldvFormat &&
            CircuitPresented(*circuit,cache.GetVideoProcessingInfo());
        selectedTarget = ReadCurveTarget(*circuit,preferences,currentLldv);
        if (curve && boundTarget && curve->target != selectedTarget)
        {
          failureLabel=42705;
          return false;
        }
        if (IsPlayerLedProfile(*circuit) &&
            (!selectedTarget.transport.connectorId ||
             (lldvFormat && (lldvFormat->connector != selectedTarget.transport.connectorId ||
                             lldvFormat->edid != selectedTarget.transport.edidGeneration ||
                             lldvFormat->transportBit != DVBRIDGE::LldvTransportBit(selectedTarget.transport)))))
          return false;
      }
      if (curve)
      {
        using namespace CB1::ToneCurves;
        if (!circuit)
          return false;
        if (curve->id)
        {
          Snapshot profile;
          if (!Library(ProfileFile()).Read(profile))
            return false;
          const auto* saved = profile.Find(curve->id);
          if (!saved || saved->revision != curve->revision) return false;
          if (!SupportsProcessing(*circuit,*saved))
          {
            failureLabel=42666;
            return false;
          }
          if (!FitsMenuProfile(*circuit,*saved,selectedTarget))
          {
            failureLabel=selectedTarget.peak>0 ? 42628 :
                selectedTarget.unavailableLabel ? selectedTarget.unavailableLabel : 42673;
            return false;
          }
        }
      }

      // A same-circuit selection on the managed backend is a profile
      // transaction, not a transport switch. Use the local service owner
      // for both the picker and future trusted clients.
      if (!settingsMenu && curve && !curve->adaptive && circuit && !lldvFormat &&
          !AdaptiveParent(*circuit) && !CB1::ToneCurves::IsGeneratedDVCurveCircuit(*circuit) &&
          !CB1::ToneCurves::IsHDR10PlusOutputCurve(*circuit) &&
          DVBRIDGE::ProcessingTweaksEnabled() &&
          CB1::ToneCurves::ProcessingCapabilities(*circuit).tweaks.any() &&
          CircuitPresented(*circuit, cache.GetVideoProcessingInfo()))
      {
        const auto prefs = DVBRIDGE::FrameOutputSettings(hdr10PlusSource, hlgSource);
        nlohmann::json request = {{"version", 1}, {"op", "apply"},
            {"circuit", CB1::ToneCurves::Describe(*circuit)->key},
            {"enabled", true}, {"id", curve->id}, {"profileRevision", curve->revision},
            {"generation", generation}, {"revision", prefs.revision}};
        if (IsPlayerLedProfile(*circuit))
          request["lldvTarget"] = CB1::Processing::LldvTargetToken(curve->target);
        const auto response = CDVPlaybackModes::HandleProcessingRequest(request,true);
        const auto state = response.value("state", std::string{});
        if (response.value("ok", false) &&
            (state == "pending" || state == "configured" || state == "presented"))
          return true;
        const auto reason=response.value("reason",std::string("unavailable"));
        failureLabel=ProfileFailureLabel(reason);
        CLog::Log(LOGDEBUG, "CB1 profile request refused: {}",reason);
        return false;
      }

      int method = choice.method;
      if (settingsMenu && circuit == CurveCircuit::DvToHdr10Calibrated &&
          (!playback || !playback->IsPlayingVideo()) &&
          !DVBRIDGE::DefaultOutputSettings().ExpertProfileValid())
      {
        const auto result = PromptHdr10ReferencePeak(playbackSerial);
        if (result == PeakPromptResult::Unavailable)
          return false;
        if (result == PeakPromptResult::Cancelled)
          method = 0; // HDR10 Rendering shares the HDR10 output selector with LLDV Reference.
      }

      bool reprime = false;
      {
        std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
        if (settingsMenu)
        {
          const int priorOutput=settings->GetInt("dvbridge.outputmode");
          const int priorHDR10=settings->GetInt(sourceSetting);
          const int priorMethod=settings->GetInt("dvbridge.hdr10method");
          if (!((hdr10Source || hlgSource) ? settings->SetInt(sourceSetting,output) :
              (settings->SetInt("dvbridge.outputmode",output) &&
               settings->SetInt("dvbridge.hdr10method",method) &&
               (!lldvFormat || settings->SetInt("dvbridge.lldvformatvalue", lldvFormat->preference)))))
          {
            settings->SetInt("dvbridge.outputmode",priorOutput);
            settings->SetInt(sourceSetting,priorHDR10);
            settings->SetInt("dvbridge.hdr10method",priorMethod);
            return false;
          }
          if (lldvFormat)
            DVBRIDGE::CancelLldvDefaultSave();
        }
        else
        {
          if (!CB1::ToneCurves::CurveMenuCurrent(generation, cache.GetVideoProcessingGeneration()) ||
              (DVBRIDGE::pendingCurveSwitch && DVBRIDGE::pendingCurveSwitch->enhancementSerial))
            return false;
          if (!ApplyLivePlaybackChoice(nativeSource, generation, playbackSerial, choice, circuit, output, adaptive,
                                       curve, lldvFormat, selectedTarget, reprime))
            return true;
        }
      }
      if (settingsMenu) settings->Save();
      if (!settingsMenu)
        DVBRIDGE::FrameOutputSettings(hdr10PlusSource, hlgSource);
      if (reprime && hlgSource)
        ReprimePlaybackChoice();
      return true;
    };

    if (navigation != QuickSwitchPage::Curves)
    {
      if (!applyChoice(std::nullopt) && !settingsMenu && circuit && !cancelled)
        NotifyCurveSwitchFailure(failureLabel);
      return true;
    }
    if (!circuit)
      return true;
    startPage = ShowCurveChoices(*dialog, *circuit, strings.Get(choice.label), generation, hasUpscalers,
                         [&] { updateOptions(); return std::pair{adaptiveAvailable(*circuit),CurveCircuitAvailable(*circuit)}; },
                         [&](CurveReference curve) {
                           if (applyChoice(curve))
                             return true;
                           if (!cancelled) NotifyCurveSwitchFailure(failureLabel);
                           return false;
                         });
    if (startPage == QuickSwitchPage::None)
      return true;
    circuitFocus = selected;
  }
}

namespace
{
int LldvFormatLabel(DVBRIDGE::LldvFormat format, bool forced)
{
  return forced ? 41217 : 41202 + static_cast<int>(format);
}

DVBRIDGE::LldvConnectorStatus ReadLldvConnector()
{
#ifdef HAVE_GBM
  const auto* gbm = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (gbm)
    return gbm->GetLldvConnectorStatus();
#endif
  return {};
}

int SDRBT2020Unavailable()
{
#ifdef HAVE_GBM
  const auto* gbm = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem());
  if (gbm)
  {
    using Support = KODI::WINDOWING::GBM::CWinSystemGbm::SDRBT2020Support;
    const auto native = gbm->GetSDRBT2020Support(true);
    const auto converted = gbm->GetSDRBT2020Support();
    if (native == Support::Available || converted == Support::Available)
      return 0;
    if (native == Support::Display || converted == Support::Display)
      return 41274;
  }
#endif
  return 41275;
}

void ShowSDRGamutMenu()
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return;

  const int reason = SDRBT2020Unavailable();
  dialog->Reset();
  dialog->SetHeading(strings.Get(41270));
  dialog->SetUseDetails(true);
  static constexpr int values[] = {0, 2, 1};
  dialog->Add(CFileItem(strings.Get(40984)));
  dialog->Add(CFileItem(strings.Get(41272)));
  const auto label = strings.Get(41273);
  CFileItem wide(reason ? "[COLOR grey]" + label + "[/COLOR]" : label);
  wide.SetProperty("disabled", reason != 0);
  if (reason)
    wide.SetLabel2(strings.Get(reason));
  dialog->Add(wide);
  const int value = settings->GetInt("dvbridge.sdrgamutvalue");
  dialog->SetSelected(value == 1 ? 2 : value == 2 ? 1 : 0);
  dialog->Open();
  const int selected = dialog->GetSelectedItem();
  if (dialog->IsConfirmed() && selected >= 0 && selected < static_cast<int>(std::size(values)) &&
      (values[selected] != 1 || !SDRBT2020Unavailable()) &&
      settings->SetInt("dvbridge.sdrgamutvalue", values[selected]))
    settings->Save();
}

int LldvMenuPreference(const DVBRIDGE::LldvConnectorStatus& status, DVBRIDGE::LldvFormat format,
                       bool allowModeSwitch)
{
  using namespace DVBRIDGE;
  if (LldvRequiresForcing(format, status.driverFormats, status.forced42210) ||
      (format == LldvFormat::Y422_10 &&
       SelectLldvTransport(status, LLDV_FORCE_422_10, allowModeSwitch).forced))
    return LLDV_FORCE_422_10;
  if (format == LldvFormat::Y422_12 &&
      SelectLldvTransport(status, LLDV_PACKED_422_12, allowModeSwitch).experimentalPacked12)
    return LLDV_PACKED_422_12;
  return static_cast<int>(format);
}

void SetOutputDisplayDetails(CGUIDialogSelect& dialog,
                             const DVBRIDGE::LldvConnectorStatus& status)
{
  using namespace DVBRIDGE;
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  std::string details, labels, values;
  const auto addDetail = [&](int id, const std::string& value) {
    const auto label = strings.Get(id);
    if (!details.empty())
    {
      details += '\n';
      labels += '\n';
      values += '\n';
    }
    details += label + ": " + value;
    labels += label;
    values += value;
  };
  const auto& display = status.display;
  if (display.sink.length)
  {
    addDetail(41323, StringUtils::Format("v{}", display.sink.version));
    addDetail(41324, strings.Get(display.sink.status == DV_EDID_LLDV_ONLY ? 41291 :
                                dvbridge_lldv_422(display.sink) ? 41292 : 41293));
  }
  else
    addDetail(41323, strings.Get(40851));
  if (const unsigned bits = dvbridge_lldv_444_bits(display.sink))
    addDetail(41341, StringUtils::Format("{}-bit", bits));
  if (display.status == LldvEdidStatus::Incomplete)
    addDetail(41330, StringUtils::Format("{} / {} bytes", display.received, display.expected));
  if (display.peak > 0)
  {
    addDetail(41325, StringUtils::Format("{:.0f} nits", display.peak));
    addDetail(41326, StringUtils::Format("{:g} nits", display.black));
    for (unsigned i = 0; i < 3; ++i)
      addDetail(41327 + i, StringUtils::Format("{:.4f}, {:.4f}",
                                             display.reported[i * 2], display.reported[i * 2 + 1]));
  }
  const auto gamutNote = display.SignificantGamutAdjustment() ? strings.Get(41343) : std::string{};
  if (!gamutNote.empty())
    details += "\n\n" + gamutNote;
  dialog.SetProperty("CB1.LldvDetailNote", gamutNote);
  dialog.SetProperty("CB1.LldvDetails", details);
  dialog.SetProperty("CB1.LldvDetailLabels", labels);
  dialog.SetProperty("CB1.LldvDetailValues", values);
}

std::optional<LldvMenuChoice> ChooseLldvFormatInMenu(int saved, bool forCircuit, bool inPlayback)
{
  using namespace DVBRIDGE;
  const auto status = ReadLldvConnector();
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return std::nullopt;

  const bool allowModeSwitch = !inPlayback && status.active == LldvFormat::Auto;
  const auto preferred = SelectLldvTransport(status, 0, allowModeSwitch).format;
  const auto requiresForcing = [&](LldvFormat format) {
    return LldvMenuPreference(status, format, allowModeSwitch) == LLDV_FORCE_422_10;
  };
  const auto preferenceFor = [&](LldvFormat format) {
    return LldvMenuPreference(status, format, allowModeSwitch);
  };
  dialog->Reset();
  dialog->SetHeading(strings.Get(41200));
  // Estuary displays the format notes inline.
  const bool estuary = settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN) == "skin.estuary";
  dialog->SetUseDetails(!estuary);
  dialog->EnableButton(!estuary, 41320);

  const int summary = LldvUnavailableLabel(status, saved, allowModeSwitch);
  const bool chooseFormat = summary && LldvCanChooseFormat(status, allowModeSwitch);
  std::string summaryText = strings.Get(summary ? 41322 : 41321);
  if (summary)
    summaryText += '\n' + strings.Get(chooseFormat ? LLDV_CHOOSE_FORMAT_LABEL : summary);
  dialog->SetProperty("CB1.LldvStatus", summaryText);

  SetOutputDisplayDetails(*dialog, status);
  for (int i = 0; i <= static_cast<int>(LldvFormat::Y444_12); ++i)
  {
    const auto format = static_cast<LldvFormat>(i);
    const bool forced = requiresForcing(format);
    const int preference = preferenceFor(format);
    const int reason = LldvUnavailableLabel(status, preference, allowModeSwitch);
    const bool disabled = reason != 0 &&
        (format != LldvFormat::Auto || forCircuit || status.active != LldvFormat::Auto);
    const auto label = strings.Get(LldvFormatLabel(format, !estuary && forced));
    CFileItem item(disabled ? "[COLOR grey]" + label + "[/COLOR]" : label);
    item.SetProperty("disabled", disabled);
    if (reason)
      item.SetLabel2(strings.Get(reason));
    else if (i == 0)
      item.SetLabel2(preferred == LldvFormat::Auto ? strings.Get(41213)
          : strings.Get(LldvFormatLabel(preferred, !estuary && requiresForcing(preferred))));
    else if (preference == LLDV_PACKED_422_12)
      item.SetLabel2(strings.Get(41342));
    else if (format == status.active)
      item.SetLabel2(strings.Get(status.activeForced && !requiresForcing(format) ? 41218 : 41214));
    else
      item.SetLabel2(strings.Get(format == LldvFormat::Y422_10 ? 41216 : 41215));
    if (estuary)
    {
      if (disabled)
        item.SetProperty("CB1.LldvFocusNote", strings.Get(reason == 41210 ? 41332 : reason));
      else if (i == 0 || preference == LLDV_PACKED_422_12)
        item.SetProperty("CB1.LldvNote", item.GetLabel2());
      else if (forced)
        item.SetProperty("CB1.LldvNote", strings.Get(41331));
    }
    dialog->Add(item);
  }
  const auto selected = LldvFormatPreference(saved);
  dialog->SetSelected(selected <= LldvFormat::Y444_12 ? static_cast<int>(selected) : 0);
  dialog->Open();
  for (const char* key : {"CB1.LldvStatus", "CB1.LldvDetails", "CB1.LldvDetailLabels",
                          "CB1.LldvDetailValues", "CB1.LldvDetailNote"})
    dialog->SetProperty(key, CVariant{});
  const auto current = ReadLldvConnector();
  const int choice = dialog->GetSelectedItem();
  if (!dialog->IsConfirmed())
    return std::nullopt;
  if (choice < 0 || choice > static_cast<int>(LldvFormat::Y444_12))
  {
    NotifyCurveSwitchFailure();
    return std::nullopt;
  }
  if (current.connectorId != status.connectorId || current.edidGeneration != status.edidGeneration)
  {
    NotifyCurveSwitchFailure(42705);
    return std::nullopt;
  }
  const auto format = static_cast<LldvFormat>(choice);
  const int preference = preferenceFor(format);
  const int reason = LldvUnavailableLabel(current, preference, !inPlayback && current.active == LldvFormat::Auto);
  if ((format != LldvFormat::Auto || forCircuit || current.active != LldvFormat::Auto) && reason)
  {
    NotifyCurveSwitchFailure(reason);
    return std::nullopt;
  }
  const auto transport = SelectLldvTransport(current,preference,!inPlayback && current.active == LldvFormat::Auto);
  return LldvMenuChoice{preference,current.connectorId,current.edidGeneration,
                        transport.connectorId ? LldvTransportBit(transport) : 0};
}

void ChangeLldvDefault()
{
  using namespace DVBRIDGE;
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto playingLldv = [&] {
    return player && player->IsPlayingVideo() &&
        CircuitPresented(CurveCircuit::DvToLldv, cache.GetVideoProcessingInfo());
  };
  const bool inPlayback = playingLldv();
  const auto generation = cache.GetVideoProcessingGeneration();
  const auto preference = ChooseLldvFormatInMenu(inPlayback ? FrameOutputSettings().lldvFormat :
      settings->GetInt("dvbridge.lldvformatvalue"), false, inPlayback);
  if (!preference || inPlayback != playingLldv())
    return;

  bool pending = false;
  {
    std::lock_guard lock(OutputSettingsMutex());
    if (inPlayback)
    {
      if (!CB1::ToneCurves::CurveMenuCurrent(generation, cache.GetVideoProcessingGeneration()) ||
          !activeOutputSelectors || activeOutputSelectors->output != OutputMode::PlayerLed)
        return;
      auto& active = *activeOutputSelectors;
      pending = active.lldvFormat != preference->preference || pendingCurveSwitch.has_value();
      if (pending)
      {
        const auto curve = ProcessingTweaksEnabled() ? active.curveChoices[static_cast<size_t>(CurveCircuit::DvToLldv)] : 0;
        BeginCurveSwitch(generation, curve, 0, true, preference->connector, preference->edid,
                         true, CurveRecipe::Unspecified, preference->transportBit);
        active.lldvFormat = preference->preference;
      }
    }
    if (!pending)
    {
      if (!settings->SetInt("dvbridge.lldvformatvalue", preference->preference))
        return;
      CancelLldvDefaultSave();
    }
  }
  if (pending)
    FrameOutputSettings();
  else
    settings->Save();
}
} // namespace

void CDVPlaybackModes::SetStudioLiveAccess(bool allowed)
{
  DVBRIDGE::SetStudioLiveAccess(allowed);
}

void CDVPlaybackModes::CancelStudioLiveEdit()
{
  DVBRIDGE::CancelStudioLiveEdit();
}

namespace
{
using PlaybackChoice = CB1::ToneCurves::PlaybackChoice;
using CircuitClock = std::chrono::steady_clock;

struct StudioCircuitSwitch
{
  uint64_t serial{}, generation{}, revision{}, owner{}, stream{}, picture{};
  StreamHdrType source{StreamHdrType::HDR_TYPE_COUNT};
  PlaybackChoice choice{};
  int requestedLabel{}, previousLabel{};
  DVBRIDGE::OutputSelectors previous, candidate;
  std::optional<LldvMenuChoice> lldv;
  bool reprime{};
  CircuitClock::time_point deadline{};
  std::string state{"idle"}, reason;
};

// Web commands and their settlement both run on the native GUI owner.
StudioCircuitSwitch studioCircuit;

bool ChoicePresented(const PlaybackChoice& choice, const VideoProcessingInfo& video)
{
  using namespace CB1::ToneCurves;
  const auto& output = video.output;
  if (!output.stream || !output.picture || !output.revision || !output.selectionRevision ||
      !video.outputType)
    return false;
  const auto* raw = FindPlaybackChoice(choice.source, choice.output, choice.method);
  if (!raw) return false;
  if (DVBRIDGE::ConvertedPlayerLed(choice.output))
    return video.outputType == VideoOutputType::DolbyVision && output.lldv &&
        output.renderingCircuit == choice.label;
  if (raw->circuit == CurveCircuit::Hdr10Native && output.renderingCircuit == 41310)
    return CircuitPresented(CurveCircuit::Hdr10Native, video);
  if (raw->circuit && IsNativeCurveCircuit(*raw->circuit))
    return !output.flags && output.nativeCurveCircuit == static_cast<int>(*raw->circuit) &&
        (*raw->circuit != CurveCircuit::Hdr10PlusNative || video.outputType == VideoOutputType::HDR10Plus);
  if (raw->circuit == CurveCircuit::DvToHdr10Plus)
    return video.profile && (output.flags & CDVPlaybackInfo::HDR10PLUS) &&
        video.outputType == VideoOutputType::HDR10Plus;
  if (choice.adaptive)
    return video.outputType == VideoOutputType::DolbyVision && !output.lldv &&
        (choice.source == CurveSource::Dv ? video.profile && output.effective == 6 :
         !video.profile && output.hdr10AI && output.effective == DVBRIDGE_MODE_ENHANCED_DV);
  if (choice.source != CurveSource::Dv && choice.source != CurveSource::Sdr &&
      (choice.output == 1 || (choice.source == CurveSource::Hdr10Plus && choice.output == 3)))
    return video.outputType == VideoOutputType::DolbyVision && !video.profile && !output.lldv &&
        output.hdr10AI && output.effective == DVBRIDGE_MODE_STANDARD &&
        output.hdr10PlusDV == (choice.source == CurveSource::Hdr10Plus) &&
        video.tags.transfer == (choice.source == CurveSource::Hlg ? AVCOL_TRC_ARIB_STD_B67 :
                                                                   AVCOL_TRC_SMPTE2084);
  return raw->circuit && CircuitPresented(*raw->circuit, video);
}

const PlaybackChoice* PresentedChoice(CurveSource source, const DVBRIDGE::OutputPreferences& prefs,
                                      const VideoProcessingInfo& video)
{
  using namespace CB1::ToneCurves;
  const int selected = source == CurveSource::Dv ? static_cast<int>(prefs.output) :
      source == CurveSource::Sdr ? static_cast<int>(prefs.sdrSource) :
      source == CurveSource::Hdr10Plus ? static_cast<int>(prefs.hdr10PlusSource) :
      source == CurveSource::Hlg ? static_cast<int>(prefs.hlgSource) : static_cast<int>(prefs.hdr10Source);
  const auto* configured = FindPlaybackChoice(source, selected, prefs.method);
  if (configured && ChoicePresented(*configured, video)) return configured;
  for (const auto& choice : PLAYBACK_CHOICES)
    if (choice.source == source && ChoicePresented(choice, video)) return &choice;
  return nullptr;
}

nlohmann::json CircuitTransaction()
{
  const auto& tx = studioCircuit;
  return {{"state",tx.state},{"reason",tx.reason},{"value",tx.requestedLabel},{"revision",tx.revision},
          {"serial",tx.serial},{"generation",tx.generation},{"stream",tx.stream},{"picture",tx.picture}};
}
}

void CDVPlaybackModes::ServiceStudioCircuitSwitch()
{
  using namespace DVBRIDGE;
  auto& tx = studioCircuit;
  if (tx.state != "pending") return;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || !player->IsPlayingVideo() || player->PlaybackOpenSerial() != tx.serial)
  {
    tx.state = "obsolete";
    tx.reason = "stale-player";
    return;
  }
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto generation = cache.GetVideoProcessingGeneration();
  const auto source = SourceType();
  const auto video = cache.GetVideoProcessingInfo();
  const bool matched = video.informationGeneration == generation &&
      video.output.selectionRevision == tx.revision && ChoicePresented(tx.choice, video) &&
      (!tx.lldv || (video.output.lldv && video.output.lldv->connectorId == tx.lldv->connector &&
       video.output.lldv->edidGeneration == tx.lldv->edid &&
       video.output.lldv->transportBit == tx.lldv->transportBit));
  {
    std::lock_guard lock(OutputSettingsMutex());
    if (player->PlaybackOpenSerial() != tx.serial ||
        !activeOutputSelectors || *activeOutputSelectors != tx.candidate ||
        frameOutputRevision != tx.revision || studioOwnerEpoch != tx.owner)
    {
      const bool restored = activeOutputSelectors && *activeOutputSelectors == tx.previous &&
          studioOwnerEpoch == tx.owner;
      tx.state = restored ? "refused" : "obsolete";
      tx.reason = restored ? "output-refused" : "stale-selection";
      return;
    }
    if (tx.reprime && generation == tx.generation + 1 && source == tx.source)
    {
      tx.generation = generation;
      tx.reprime = false;
    }
    const bool stale = generation != tx.generation || generation != cache.GetVideoProcessingGeneration() ||
        source != tx.source;
    if (studioEdit.AccessAllowed() && !stale && !pendingCurveSwitch && matched)
    {
      tx.state = "presented";
      tx.stream = video.output.stream;
      tx.picture = video.output.picture;
      return;
    }
    if (studioEdit.AccessAllowed() && !stale && CircuitClock::now() < tx.deadline)
      return;
    if (pendingCurveSwitch && pendingCurveSwitch->revision == tx.revision)
      CancelCurveSwitch();
    activeOutputSelectors = tx.previous;
    tx.state = stale ? "obsolete" : "refused";
    tx.reason = stale ? "stale-generation" : !studioEdit.AccessAllowed() ? "studio-disabled" :
                                                                    "output-not-presented";
    studioWakeRequested.store(true, std::memory_order_relaxed);
  }
  FrameOutputSettings();
}

nlohmann::json CDVPlaybackModes::StudioCircuitRequest(const nlohmann::json& request)
{
  using namespace CB1::ToneCurves;
  using namespace DVBRIDGE;
  using Json = nlohmann::json;
  const auto error = [](const char* reason) {
    return Json{{"version",1},{"ok",false},{"reason",reason}};
  };
  const bool apply = request.value("op", std::string{}) == "circuitSwitch";
  if ((!apply && request.size() != 2) ||
      (apply && (request.size() != (request.contains("format") ? 8u : 6u) ||
       !request.contains("serial") || !request.contains("generation") || !request.contains("revision") ||
       !request.contains("value") || !request["value"].is_number_integer())))
    return error("invalid-request");
  ServiceStudioCircuitSwitch();
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  Json response = {{"version",1},{"ok",true},{"serial",0},{"generation",0},{"revision",0},
                   {"source",""},{"output",""},{"current",nullptr},{"options",Json::array()},{"formats",Json::array()},
                   {"transaction",{{"state","idle"}}}};
  if (!player || !player->IsPlayingVideo() || player->GetCurrentPlayer() != "VideoPlayer" ||
      player->CurvePreviewToken())
    return apply ? error("stale-player") : response;
  const auto serial = player->PlaybackOpenSerial();
  const auto source = SourceType();
  const auto family = CurveSourceFor(source);
  const auto generation = cache.GetVideoProcessingGeneration();
  const auto prefs = InspectOutputSettings();
  if (family == CurveSource::Unknown || !generation || !prefs)
    return apply ? error("no-active-circuit") : response;

  const bool pending = studioCircuit.state == "pending";
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto video = cache.GetVideoProcessingInfo();
  const auto* current = video.informationGeneration == generation &&
      video.output.selectionRevision == prefs->revision ? PresentedChoice(family, *prefs, video) : nullptr;
  response["serial"] = serial;
  response["generation"] = generation;
  response["revision"] = prefs->revision;
  response["source"] = family == CurveSource::Dv ? "Dolby Vision" : family == CurveSource::Sdr ? "SDR" :
      family == CurveSource::Hdr10Plus ? "HDR10+" : family == CurveSource::Hlg ? "HLG" : "HDR10";
  if (video.informationGeneration == generation && video.output.stream && video.output.picture &&
      video.output.revision) response["output"] = PlaybackOutputName(video);
  if (studioCircuit.serial == serial) response["transaction"] = CircuitTransaction();
  if (pending) response["current"] = studioCircuit.previousLabel;
  else if (current)
  {
    response["current"] = current->label;
    response["effectiveId"] = video.output.toneCurveId;
    response["fallback"] = prefs->hdr10TransportFallback;
  }
  if (apply && (request["serial"] != serial || request["generation"] != generation ||
                request["revision"] != prefs->revision))
    return error("stale-selection");

#ifdef CB1_HAS_HDR10_AI
  constexpr bool ai = true;
#else
  constexpr bool ai = false;
#endif
  const auto choices = PlaybackChoices(family, ai);
  const bool legacy = settings->GetBool("dvbridge.legacycircuits");
  const auto visible = VisiblePlaybackChoiceIndices(choices, legacy, prefs->transport);
  std::vector<IntegerSettingOption> options;
  for (size_t i = 0; i < choices.size(); ++i)
    options.emplace_back(strings.Get(choices[i].label), static_cast<int>(i));
  RefreshPlaybackOptions(PlaybackChoiceSetting(false, source), choices, options, true);
  const auto blocked = [&](int i) {
    return std::ranges::any_of(options[i].properties, [](const auto& p) {
      return p.first == "disabled" && p.second.asBoolean();
    });
  };
  bool externalPending;
  {
    std::lock_guard lock(OutputSettingsMutex());
    externalPending = pendingCurveSwitch.has_value() || confirmedLldvDefault.has_value();
  }
  const PlaybackChoice* requested = nullptr;
  bool available = false;
  for (int i : visible)
  {
    const auto& choice = choices[i];
    const auto circuit = MenuCurve(choice);
    const bool managed = circuit && ManagedOnly(*circuit) && !CurveCircuitAvailable(*circuit);
    const bool enabled = current && !pending && !externalPending && !player->IsInMenu() &&
        !blocked(i) && !managed;
    const auto reason = pending || externalPending ? "playback-switch-pending" :
        !current ? "awaiting-physical-receipt" : player->IsInMenu() ? "disc-menu-active" :
        managed ? strings.Get(42605) : options[i].label2;
    const auto* signature = circuit ? Describe(*circuit) : nullptr;
    const auto route = signature ? signature->route : Route::HdrToHdr10;
    const bool managedProfile = circuit && !choice.adaptive && !AdaptiveParent(*circuit) &&
        !IsGeneratedDVCurveCircuit(*circuit) && !IsHDR10PlusOutputCurve(*circuit);
    response["options"].push_back({{"value",choice.label},{"label",strings.Get(choice.label)},
        {"enabled",enabled},{"reason",reason},{"current",response["current"] == choice.label},
        {"lldv",ChoiceTransport(choice) == OutputTransport::LLDV},
        {"route",static_cast<int>(ConvertedPlayerLed(choice.output) && family == CurveSource::Sdr ?
            Route::SdrToHdr10 : route)},
        {"circuit",signature ? signature->key : ""},
        {"legacy",choice.adaptive},{"profileSwitch",managedProfile}});
    if (apply && request["value"] == choice.label)
    {
      requested = &choice;
      available = enabled;
    }
  }

  std::optional<LldvMenuChoice> lldv;
  if (std::ranges::any_of(visible,[&](int i) {
        return ChoiceTransport(choices[i]) == OutputTransport::LLDV;
      }))
  {
    const auto status = ReadLldvConnector();
    for (int i = 0; i <= static_cast<int>(LldvFormat::Y444_12); ++i)
    {
      const auto fmt = static_cast<LldvFormat>(i);
      const int pref = LldvMenuPreference(status, fmt, false);
      const auto resolved = ResolveLldvTransport(status, pref, false);
      const auto& t = resolved.transport;
      const std::array<uint64_t,3> token{t.connectorId,t.edidGeneration,LldvTransportBit(t)};
      auto label=strings.Get(LldvFormatLabel(fmt, false));
      if (pref==LLDV_PACKED_422_12 || pref==LLDV_FORCE_422_10 ||
          t.experimentalPacked12 || t.forced)
        label+=" · "+strings.Get(43862);
      response["formats"].push_back({{"value",pref},{"label",std::move(label)},{"enabled",!resolved.unavailable},
          {"reason",resolved.unavailable ? strings.Get(resolved.unavailable) : std::string{}},
          {"lldvTarget",token}});
      if (apply && !resolved.unavailable && t.connectorId && request.contains("format") &&
          request["format"] == pref && request.contains("lldvTarget") && request["lldvTarget"] == Json(token))
        lldv = LldvMenuChoice{pref,t.connectorId,t.edidGeneration,LldvTransportBit(t)};
    }
  }
  if (!apply) return response;
  if (pending || externalPending) return error("playback-switch-pending");
  if (!requested || !available) return error("circuit-unavailable");
  const auto circuit = MenuCurve(*requested);
  const bool playerLedChoice = ChoiceTransport(*requested) == OutputTransport::LLDV;
  if ((playerLedChoice && !lldv) || (!playerLedChoice && request.contains("format")))
    return error("target-changed");
  if (player->PlaybackOpenSerial() != serial || SourceType() != source ||
      (family == CurveSource::Sdr && !PlayingSDR()) || !LegacyChoiceAllowed(*requested,settings->GetBool("dvbridge.legacycircuits")))
    return error("stale-selection");
  StudioCircuitSwitch next;
  next.serial = serial;
  next.generation = generation;
  next.source = source;
  next.choice = *requested;
  next.requestedLabel = requested->label;
  next.previousLabel = current->label;
  next.lldv = lldv;
  {
    std::lock_guard lock(OutputSettingsMutex());
    if (!studioEdit.AccessAllowed()) return error("studio-disabled");
    if (studioEdit.Active()) return error("live-edit-active");
    if (!activeOutputSelectors || frameOutputRevision != prefs->revision ||
        cache.GetVideoProcessingGeneration() != generation)
      return error("stale-selection");
    if (pendingCurveSwitch || confirmedLldvDefault) return error("playback-switch-pending");
    next.previous = *activeOutputSelectors;
    const bool adaptive = circuit && AdaptiveParent(*circuit) &&
        activeOutputSelectors->AdaptiveFor(*circuit == CurveCircuit::DvToDvReference);
    if (adaptive && std::ranges::none_of(visible,[&](int i) { return choices[i].adaptive && !blocked(i); }))
      return error("circuit-unavailable");
    const int output = adaptive ? (*circuit == CurveCircuit::DvToDvReference ? 5 : 2) : requested->output;
    ApplyLivePlaybackChoice(source, generation, serial, *requested, circuit, output, adaptive, {}, lldv, {}, next.reprime);
    if (adaptive)
    {
      if (const auto* actual = FindPlaybackChoice(family,output)) next.choice = *actual;
    }
    next.owner = studioOwnerEpoch;
    next.candidate = *activeOutputSelectors;
    studioWakeRequested.store(true, std::memory_order_relaxed);
  }
  next.revision = FrameOutputSettings().revision;
  next.state = "pending";
  next.deadline = CircuitClock::now() + std::chrono::seconds(8);
  if (next.reprime && source == StreamHdrType::HDR_TYPE_HLG) ReprimePlaybackChoice();
  studioCircuit = std::move(next);
  return StudioCircuitRequest({{"version",1},{"op","circuitChoices"}});
}

nlohmann::json CDVPlaybackModes::StudioDisplayState()
{
  using namespace DVBRIDGE;
  using Json = nlohmann::json;
  const auto status = ReadLldvConnector();
  std::string model;
  Json hdr10, hdr10Plus, hlg, chromaticity;
#ifdef HAVE_GBM
  if (const auto* gbm = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
  {
    model = gbm->GetStudioDisplayModel(status.connectorId,status.edidGeneration);
    if (const auto edid = gbm->GetStudioDisplayEdid(status.connectorId,status.edidGeneration))
    {
      hdr10 = edid->hdr.SupportsHDR10();
      hdr10Plus = edid->hdr.SupportsHDR10Plus();
      hlg = edid->hdr.SupportsHLG();
      if (edid->chromaticity)
        chromaticity = *edid->chromaticity;
    }
  }
#endif
  const auto active = SourceType() != StreamHdrType::HDR_TYPE_COUNT ?
      InspectOutputSettings() : std::nullopt;
  const auto prefs = active ? *active : DefaultOutputSettings();
  const auto& display = status.display;
  const bool ready = display.status == LldvEdidStatus::Ready;
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  Json formats = Json::array();
  for (int id = 0; id <= LLDV_PACKED_422_12; ++id)
  {
    const auto choice = ResolveLldvTransport(status,id,true);
    const auto format = LldvFormatPreference(id);
    const bool forced = id == LLDV_FORCE_422_10;
    const bool packed = id == LLDV_PACKED_422_12;
    const auto& transport = choice.transport;
    const bool available = !choice.unavailable && transport.connectorId;
    const bool selected = available && status.modeCommitted && status.active == transport.format &&
        status.activeForced == transport.forced &&
        status.activeRgbScanoutBits == transport.rgbScanoutBits &&
        status.activeExperimentalPacked12 == transport.experimentalPacked12;
    formats.push_back({{"id",id},{"label",packed ? strings.Get(41342) : strings.Get(LldvFormatLabel(format,forced))},
        {"status",available ? "available" : "unavailable"},{"reason",LldvCompatibilityReason(status,id)},
        {"active",selected},{"native",available && !transport.forced && !transport.experimentalPacked12},
        {"forced",available ? transport.forced : forced},
        {"experimental",available ? transport.experimentalPacked12 : packed},
        {"scanoutBits",available ? Json(transport.rgbScanoutBits) : Json()}});
  }
  const auto target = CB1::Processing::LldvProfileTarget(status,prefs.lldvFormat,
      !active || prefs.output != OutputMode::PlayerLed, prefs.ManualLldvTarget());
  const auto token = CB1::Processing::LldvTargetToken(target);
  const auto defaultToken = CB1::Processing::LldvTargetToken(
      ReadCurveTarget(CurveCircuit::DvToLldv,DefaultOutputSettings()));
  return {{"available",ready},{"status",ready ? "ready" : "unavailable"},
      {"reason",LldvEdidReason(display.status)},{"model",(model.empty() || model == "unknown") ? Json() : Json(model)},
      {"connector",std::to_string(status.connectorId)},{"edidGeneration",std::to_string(status.edidGeneration)},
      {"peak",ready ? Json(display.peak) : Json()},{"black",ready ? Json(display.black) : Json()},
      {"primaries",ready ? Json(display.primaries) : Json()},
      {"reportedPrimaries",ready ? Json(display.reported) : Json()},
      {"edidChromaticity",std::move(chromaticity)},
      {"gamutAdjusted",display.GamutAdjusted()},
      {"tvLed",display.sink.status == DV_EDID_STANDARD ? Json(true) :
          (display.sink.status == DV_EDID_LLDV_ONLY || display.sink.status == DV_EDID_NO_DV) ? Json(false) : Json()},
      {"dolbyVersion",display.sink.length ? Json(display.sink.version) : Json()},
      {"lldv",display.sink.status == DV_EDID_STANDARD || display.sink.status == DV_EDID_LLDV_ONLY ||
                  display.sink.status == DV_EDID_NO_DV ? Json(dvbridge_lldv_422(display.sink)) : Json()},
      {"hdr10",std::move(hdr10)},{"hdr10Plus",std::move(hdr10Plus)},{"hlg",std::move(hlg)},
      {"lldvTarget",token[0] ? Json(token) : Json()},
      {"defaultLldvTarget",defaultToken[0] ? Json(defaultToken) : Json()},{"formats",std::move(formats)}};
}

nlohmann::json CDVPlaybackModes::StudioTargetState()
{
  using namespace CB1::ToneCurves;
  using Json = nlohmann::json;
  const auto unavailable = [](const char* reason) {
    return Json{{"available",false},{"reason",reason}};
  };
  const auto prefs = DVBRIDGE::InspectOutputSettings();
  if (!prefs)
    return unavailable("no-active-circuit");
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto video = cache.GetVideoProcessingInfo();
  const auto generation = cache.GetVideoProcessingGeneration();
  const auto sourceType = SourceType();
  const auto circuit = VisibleCurve(ActiveCurveCircuit(sourceType,*prefs));
  const bool hlg = UsesHlgReference(circuit);
  if (!circuit || !generation || video.informationGeneration != generation ||
      !video.output.stream || !video.output.picture || !video.output.revision ||
      video.output.selectionRevision != prefs->revision || !CircuitPresented(*circuit,video))
    return unavailable("awaiting-physical-receipt");
  const auto target = ReadCurveTarget(*circuit,*prefs,true);
  const auto route = Describe(*circuit)->route;
  if (!ValidTarget(route,target.peak) ||
      (IsPlayerLedProfile(*circuit) && !CB1::Processing::LldvTargetPresented(target,video.output)) ||
      (*circuit == CurveCircuit::DvToHdr10Calibrated && !CB1::Processing::CalibratedTargetPresented(target,video.output)))
    return unavailable("target-unavailable");
  const auto fresh = DVBRIDGE::InspectOutputSettings();
  if (!fresh || fresh->revision != prefs->revision || cache.GetVideoProcessingGeneration() != generation)
    return unavailable("stale-selection");
  const auto token = CB1::Processing::LldvTargetToken(target);
  const bool mastering = video.sourceMastering && std::isfinite(video.sourceMax) && video.sourceMax > 0;
  const bool light = video.sourceLight && video.sourceCLL > 0;
  return {{"available",true},{"reason",""},{"circuit",Describe(*circuit)->key},
      {"route",static_cast<int>(route)},{"peak",target.peak},{"black",target.black},
      {"white",std::min(203.0f,target.peak)},{"gamut",target.gamut},
      {"sourcePeak",mastering ? Json(video.sourceMax) : light ? Json(video.sourceCLL) : Json()},
      {"sourcePeakKind",mastering ? "mastering" : light ? "content-light" : "unknown"},
      {"fixedSourcePeak",route == Route::SdrToSdr ? 100.0f :
          hlg ? 1000.0f : prefs->fixedTonePeak.nits},
      {"fixedSourcePeakKind",route == Route::SdrToSdr ? "sdr" : hlg ? "hlg" :
          prefs->fixedTonePeak.source == DVBRIDGE::FixedTonePeak::Source::ContentLight ? "content-light" :
          prefs->fixedTonePeak.source == DVBRIDGE::FixedTonePeak::Source::Mastering ? "mastering" : "fallback"},
      {"manualLldvTarget",video.output.lldv && video.output.lldv->manualTarget},
      {"lldvTarget",token[0] ? Json(token) : Json()}};
}

namespace
{
using StudioJson = CB1::Studio::Json;
using CB1::Studio::SettingWrite;

struct StudioSetting
{
  const char* group;
  const char* id;
  const char* scope;
};

constexpr auto SDR_HDMI_FORMAT_SETTING = "dvbridge.sdrhdmiformat";
constexpr auto SDR_HDMI_DEPTH_SETTING = "dvbridge.sdrhdmidepth";

constexpr StudioSetting STUDIO_SETTINGS[] = {
    {"output-formats","dvbridge.outputtransport","next"},
    {"output-formats","dvbridge.masteroutput","live"},
    {"output-formats","dvbridge.hdr10nativeformat","transport"},
    {"output-formats","dvbridge.hdr10reference42212","transport"},
    {"output-formats",SDR_HDMI_FORMAT_SETTING,"transport"},
    {"output-formats",SDR_HDMI_DEPTH_SETTING,"transport"},
    {"dolby","dvbridge.disablel2","live"}, {"dolby","dvbridge.disablel5","live"},
    {"dolby","dvbridge.cmv40","live"},
    {"dolby","dvbridge.cmv40trigger","live"}, {"dolby","dvbridge.cmv40headroom","live"},
    {"dolby","dvbridge.felupscaling","live"},
    {"defaults","dvbridge.legacycircuits","next"},
    {"defaults","dvbridge.hybridsource","next"},
    {"targets","dvbridge.sdrpreset","live"}, {"targets","dvbridge.sdrpeak","live"},
    {"targets","dvbridge.sdrgamma","live"}, {"targets","dvbridge.sdrblack","live"},
    {"upscaling",KODI::VIDEO::UPSCALER::RULE,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::AT_LEAST_1080P,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::BELOW_1080P,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::AT_MOST_30_FPS,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::ABOVE_30_FPS,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::FOLDER_PATH,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::FOLDER_FILTER,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::DEFAULT_FILTER,"next"},
    {"outputs",CSettings::SETTING_VIDEOSCREEN_MONITOR,"display"},
    {"outputs",CSettings::SETTING_VIDEOSCREEN_RESOLUTION,"display"},
    {"outputs",CSettings::SETTING_VIDEOSCREEN_SCREENMODE,"display"},
    {"outputs",CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE,"next"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_CHANNELS,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH,"live"},
    {"video","subtitles.bitmapauthoring","live"}, {"video","subtitles.bitmapplacement","live"},
    {"video","subtitles.bitmapoffset","live"}, {"video","subtitles.bitmapzoom","live"},
    {"video","subtitles.bitmapsdrbrightness","live"}, {"video","subtitles.bitmapsdrsaturation","live"},
    {"video","subtitles.bitmaphdrbrightness","live"}, {"video","subtitles.bitmaphdrsaturation","live"},
    {"general",CSettings::SETTING_CB1_PALETTE,"general"},
    {"general","dvbridge.processingtweaks","live"}, {"general","dvbridge.enhancedinfo","general"},
    {"general","dvbridge.startupmode","general"}, {"general","debug.cb1logdetail","general"}};

struct StudioDefault
{
  const char* id;
  const char* family;
  CurveSource source;
  const char* selector;
};

constexpr StudioDefault STUDIO_DEFAULTS[] = {
    {"default.dv","Dolby Vision",CurveSource::Dv,"dvbridge.outputmode"},
    {"default.hdr10","HDR10",CurveSource::Hdr10,"dvbridge.hdr10source"},
    {"default.hdr10plus","HDR10+",CurveSource::Hdr10Plus,"dvbridge.hdr10plussource"},
    {"default.hlg","HLG",CurveSource::Hlg,"dvbridge.hlgsource"},
    {"default.sdr","SDR",CurveSource::Sdr,"dvbridge.sdrsource"}};

const auto& StudioStrings()
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
}

StudioJson StudioSettingError(const std::string& reason)
{
  return {{"version",1},{"ok",false},{"reason",reason}};
}

std::string SettingsBlocked()
{
  std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
  if (DVBRIDGE::studioEdit.Active()) return "live-edit-active";
  if (DVBRIDGE::pendingCurveSwitch || DVBRIDGE::confirmedLldvDefault)
    return "playback-switch-pending";
  return {};
}

StringSettingOptionsFiller DeviceOptions(std::string_view id)
{
  if (id == CSettings::SETTING_VIDEOSCREEN_MONITOR)
    return CDisplaySettings::SettingOptionsMonitorsFiller;
  if (id == CSettings::SETTING_VIDEOSCREEN_SCREENMODE)
    return CDisplaySettings::SettingOptionsRefreshRatesFiller;
  if (id == CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)
    return ActiveAE::CActiveAESettings::SettingOptionsAudioDevicesFiller;
  if (id == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE)
    return ActiveAE::CActiveAESettings::SettingOptionsAudioDevicesPassthroughFiller;
  return nullptr;
}

StudioJson NativeValue(const CSettings& settings,const std::string& id)
{
  const auto setting=settings.GetSetting(id);
  if (!setting) return {};
  switch (setting->GetType())
  {
    case SettingType::Boolean: return static_cast<const CSettingBool&>(*setting).GetValue();
    case SettingType::Integer: return static_cast<const CSettingInt&>(*setting).GetValue();
    case SettingType::Number: return static_cast<const CSettingNumber&>(*setting).GetValue();
    case SettingType::String:
      if (id==KODI::VIDEO::UPSCALER::FOLDER_PATH)
        return KODI::VIDEO::UPSCALER::FolderPathForSettings(settings.GetString(id)).value_or("");
      if (DeviceOptions(id)) return settings.GetString(id);
      return {};
    default: return {};
  }
}

bool SetNativeValue(CSettings& settings,const std::string& id,const StudioJson& value)
{
  const auto setting=settings.GetSetting(id);
  if (!setting) return false;
  switch (setting->GetType())
  {
    case SettingType::Boolean: return value.is_boolean() && settings.SetBool(id,value.get<bool>());
    case SettingType::Integer: return value.is_number_integer() && settings.SetInt(id,value.get<int>());
    case SettingType::Number: return value.is_number() && settings.SetNumber(id,value.get<double>());
    case SettingType::String: return DeviceOptions(id) && value.is_string() && settings.SetString(id,value.get<std::string>());
    default: return false;
  }
}

StudioJson ChoiceOption(const StudioJson& value,const std::string& label,bool enabled=true,const std::string& reason={})
{
  return {{"value",value},{"label",label},{"enabled",enabled},{"reason",reason}};
}

bool DisabledOption(const IntegerSettingOption& option)
{
  return std::ranges::any_of(option.properties,[](const auto& property) {
    return property.first=="disabled" && property.second.asBoolean();
  });
}

// Keep Dolby preferences available for future playback. The native Kodi menu
// can hide them for the current default circuit.
StudioJson NativeItem(const CSettings& settings,const StudioSetting& entry,
                      const std::string& blocked)
{
  const auto setting=settings.GetSetting(entry.id);
  if (!setting || !setting->MeetsRequirements()) return {};
  const std::string_view id=entry.id;
  bool visible=setting->IsVisible();
  if (std::string_view(entry.group)=="output-formats") visible=true;
  if (std::string_view(entry.group)=="dolby")
  {
    if (id=="dvbridge.cmv40trigger") visible=settings.GetInt("dvbridge.cmv40")==3;
    else if (id=="dvbridge.cmv40headroom") visible=settings.GetInt("dvbridge.cmv40")==4;
    else visible=true;
  }
  const bool enabled=setting->IsEnabled() && visible && blocked.empty();
  StudioJson row={{"id",entry.id},{"label",StudioStrings().Get(setting->GetLabel())},
      {"labelId",setting->GetLabel()},{"helpId",setting->GetHelp()},
      {"help",setting->GetHelp()>0 ? StudioStrings().Get(setting->GetHelp()) : std::string{}},
      {"value",NativeValue(settings,entry.id)},{"enabled",enabled},{"visible",visible},
      {"reason",!blocked.empty() ? blocked : enabled ? "" : "dependency-not-met"},
      {"scope",entry.scope},{"options",StudioJson::array()}};
  switch (setting->GetType())
  {
    case SettingType::Boolean:
      row["kind"]="boolean";
      row["default"]=static_cast<const CSettingBool&>(*setting).GetDefault();
      break;
    case SettingType::Integer:
    {
      const auto& integer=static_cast<const CSettingInt&>(*setting);
      row["default"]=integer.GetDefault();
      if (integer.GetOptionsType()==SettingOptionsType::StaticTranslatable)
      {
        row["kind"]="choice";
        for (const auto& option:integer.GetTranslatableOptions())
        {
          auto choice=ChoiceOption(option.value,StudioStrings().Get(option.label));
          choice["labelId"]=option.label;
          row["options"].push_back(std::move(choice));
        }
      }
      else if (integer.GetOptionsType()==SettingOptionsType::Static)
      {
        row["kind"]="choice";
        for (const auto& option:integer.GetOptions())
          row["options"].push_back(ChoiceOption(option.value,option.label,!DisabledOption(option),option.label2));
      }
      else if (integer.GetOptionsType()==SettingOptionsType::Unknown)
      {
        row["kind"]="number"; row["integer"]=true;
        row["minimum"]=integer.GetMinimum();row["maximum"]=integer.GetMaximum();row["step"]=integer.GetStep();
      }
      else if (id==CSettings::SETTING_VIDEOSCREEN_RESOLUTION)
      {
        IntegerSettingOptions options;
        int current=integer.GetValue();
        CDisplaySettings::SettingOptionsResolutionsFiller(setting, options, current);
        row["kind"]="choice";
        row["displayValue"]=current;
        for (const auto& option:options)
          row["options"].push_back(ChoiceOption(option.value,option.label,!DisabledOption(option),option.label2));
      }
      else if (integer.GetOptionsFillerName()=="cb1upscalers" &&
               std::ranges::find(KODI::VIDEO::UPSCALER::FILTER_SETTINGS,id)!=
                   KODI::VIDEO::UPSCALER::FILTER_SETTINGS.end())
      {
        // Call the native list filler with a local value. UpdateDynamicOptions
        // would replace an unavailable installed preference on a read request.
        IntegerSettingOptions options;
        int current=integer.GetValue();
        KODI::VIDEO::UPSCALER::FillOptions(setting,options,current);
        row["kind"]="choice";
        for (const auto& option:options)
        {
          auto choice=ChoiceOption(option.value,option.label,!DisabledOption(option),option.label2);
          if (const int label=KODI::VIDEO::UPSCALER::Label(option.value))
            choice["labelId"]=label;
          row["options"].push_back(std::move(choice));
        }
      }
      else return {}; // Other dynamic fillers can mutate the setting on read.
      break;
    }
    case SettingType::Number:
    {
      const auto& number=static_cast<const CSettingNumber&>(*setting);
      row["kind"]="number";row["default"]=number.GetDefault();
      row["minimum"]=number.GetMinimum();row["maximum"]=number.GetMaximum();row["step"]=number.GetStep();
      break;
    }
    case SettingType::String:
      if (id==KODI::VIDEO::UPSCALER::FOLDER_PATH)
      {
        row["kind"]="path";
        break;
      }
      if (const auto filler=DeviceOptions(id))
      {
        if (id.starts_with("audiooutput.") && !CServiceBroker::GetActiveAE()) return {};
        StringSettingOptions options;
        auto current=settings.GetString(entry.id);
        filler(setting,options,current);
        row["kind"]="choice";
        row["displayValue"]=current;
        for (const auto& option:options)
          if (option.value!="error")
            row["options"].push_back(ChoiceOption(option.value,option.label));
        if (row["options"].empty())
        {
          row["enabled"]=false;
          row["reason"]="no-output-options";
        }
      }
      else return {};
      break;
    default: return {};
  }
  return row;
}

StudioJson DefaultItem(const CSettings& settings, const StudioDefault& entry,
                       const std::string& blocked, const DVBRIDGE::OutputSelectors& defaults)
{
  using namespace CB1::ToneCurves;
  const auto setting=std::dynamic_pointer_cast<CSettingInt>(settings.GetSetting(entry.selector));
  if (!setting || !setting->MeetsRequirements()) return {};
#ifdef CB1_HAS_HDR10_AI
  constexpr bool ai=true;
#else
  constexpr bool ai=false;
#endif
  const auto choices=PlaybackChoices(entry.source,ai);
  const bool dv=entry.source==CurveSource::Dv;
  const auto method=std::dynamic_pointer_cast<CSettingInt>(settings.GetSetting("dvbridge.hdr10method"));
  if (dv && !method) return {};
  const bool legacyEnabled=settings.GetBool("dvbridge.legacycircuits");
  const int selected=CB1::NormalizeLegacySelector(entry.selector,setting->GetValue(),legacyEnabled);
  const auto* current=FindPlaybackChoice(entry.source,selected,dv ? method->GetValue() : 0);
  const auto* initial=FindPlaybackChoice(entry.source,setting->GetDefault(),dv ? method->GetDefault() : 0);
  const int effective = dv ? int(defaults.output) :
      entry.source == CurveSource::Hdr10 ? int(defaults.hdr10Source) :
      entry.source == CurveSource::Hdr10Plus ? int(defaults.hdr10PlusSource) :
      entry.source == CurveSource::Hlg ? int(defaults.hlgSource) : int(defaults.sdrSource);
  const auto* displayed = FindPlaybackChoice(entry.source, effective, dv ? defaults.method : 0);
  const auto availabilitySetting=dv ? settings.GetSetting("dvbridge.playback") : setting;
  if (!availabilitySetting) return {};
  std::vector<IntegerSettingOption> options;
  for (size_t i=0;i<choices.size();++i)
    options.emplace_back(StudioStrings().Get(choices[i].label),dv ? static_cast<int>(i) : choices[i].output);
  CSettingConditions::DVOutputOptions(availabilitySetting,options,false);
  StudioJson row={{"id",entry.id},{"family",entry.family},{"label",entry.family},
      {"help","Default for the next playback. Does not switch the open video."},
      {"kind","choice"},{"value",current ? StudioJson(current->label) : StudioJson()},
      {"default",initial ? StudioJson(initial->label) : StudioJson()},
      {"displayValue",displayed ? StudioJson(displayed->label) : StudioJson()},
      {"enabled",blocked.empty() && setting->IsEnabled()},{"visible",true},{"reason",!blocked.empty() ? blocked : setting->IsEnabled() ? "" : "dependency-not-met"},
      {"scope","next"},{"options",StudioJson::array()}};
  for (size_t i=0;i<choices.size();++i)
  {
    const auto& choice=choices[i];
    if (!LegacyChoiceAllowed(choice,legacyEnabled) ||
        !DVBRIDGE::AllowsTransport(defaults.transport, ChoiceTransport(choice)))
      continue;
    const auto& option=options[i];
    const bool chooseLldv=std::ranges::any_of(option.properties,[](const auto& property) {
      return property.first=="cb1ChooseLldv" && property.second.asBoolean();
    });
    auto item=ChoiceOption(choice.label,StudioStrings().Get(choice.label),
        !DisabledOption(option) && !chooseLldv,chooseLldv ? "Choose an available LLDV HDMI format first." : option.label2);
    const auto circuit=VisibleCurve(choice.circuit);
    item["circuit"]=circuit && !choice.adaptive ? StudioJson(Describe(*circuit)->key) : StudioJson();
    row["options"].push_back(std::move(item));
  }
  return row;
}

bool HDR10NativeAvailable(unsigned selection)
{
  if (!selection)
    return true;
#ifdef HAVE_GBM
  if (const auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmEGLContext*>(
          CServiceBroker::GetWinSystem()))
    return window->SupportsNativeHDR10Format(selection);
#endif
  return false;
}

bool IsSDRHDMISetting(std::string_view id)
{
  return id==SDR_HDMI_FORMAT_SETTING || id==SDR_HDMI_DEPTH_SETTING;
}

int SDRHDMISettingUnavailableReason(const CSettings& settings, std::string_view id, unsigned selection)
{
  // Either preference can always return to Auto, even if the other is unsupported.
  if (!selection)
    return 0;
#if defined(HAVE_GBM) && defined(HAVE_DVBRIDGE)
  if (const auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(
          CServiceBroker::GetWinSystem()))
  {
    const unsigned format=id==SDR_HDMI_FORMAT_SETTING ? selection : settings.GetInt(SDR_HDMI_FORMAT_SETTING);
    const unsigned depth=id==SDR_HDMI_DEPTH_SETTING ? selection : settings.GetInt(SDR_HDMI_DEPTH_SETTING);
    return window->GetSDRHDMIFormatUnavailableReason(format,depth);
  }
#else
  static_cast<void>(settings);
  static_cast<void>(id);
#endif
  return 43870;
}

StudioJson SDRGamutItem(const CSettings& settings,const std::string& blocked)
{
  const StudioSetting entry{"output-formats","dvbridge.sdrgamutvalue","live"};
  auto row=NativeItem(settings,entry,{});
  if (row.is_null()) return row;
  const auto action=settings.GetSetting("dvbridge.sdrgamut");
  if (!action || !action->MeetsRequirements()) return {};
  row["id"]="sdr.gamut";row["label"]=StudioStrings().Get(action->GetLabel());
  row["help"]=StudioStrings().Get(action->GetHelp());row["visible"]=true;
  row["enabled"]=action->IsEnabled() && blocked.empty();row["reason"]=!blocked.empty() ? blocked : action->IsEnabled() ? "" : "dependency-not-met";
  const int reason=SDRBT2020Unavailable();
  for (auto& option:row["options"])
    if (option["value"]==1 && reason)
    {
      option["enabled"]=false;
      option["reason"]=StudioStrings().Get(reason);
    }
  return row;
}

StudioJson LldvFormatItem(const CSettings& settings,const std::string& blocked,bool activeLldv,
                          const DVBRIDGE::LldvConnectorStatus& status)
{
  const StudioSetting entry{"output-formats","dvbridge.lldvformatvalue","transport"};
  auto row=NativeItem(settings,entry,{});
  if (row.is_null()) return row;
  const auto action=settings.GetSetting("dvbridge.lldvformat");
  if (!action || !action->MeetsRequirements()) return {};
  row["id"]="lldv.format";row["kind"]="choice";row["label"]=StudioStrings().Get(action->GetLabel());
  row["help"]=StudioStrings().Get(action->GetHelp());
  row["visible"]=true;
  row["enabled"]=!activeLldv && blocked.empty() && action->IsEnabled();
  row["reason"]=!blocked.empty() ? blocked : activeLldv ? "active-lldv-use-kodi" : action->IsEnabled() ? "" : "dependency-not-met";
  row.erase("minimum");row.erase("maximum");row.erase("step");row.erase("integer");
  row["options"]=StudioJson::array();
  using namespace DVBRIDGE;
  const bool allowModeSwitch=!activeLldv && status.active==LldvFormat::Auto;
  for (int index=0;index<=static_cast<int>(LldvFormat::Y444_12);++index)
  {
    const auto format=static_cast<LldvFormat>(index);
    const int id=LldvMenuPreference(status, format, allowModeSwitch);
    const int reason=LldvUnavailableLabel(status,id,allowModeSwitch);
    const auto resolved=ResolveLldvTransport(status,id,allowModeSwitch);
    const bool autoReset=id==0 && status.active==LldvFormat::Auto;
    const bool available=autoReset || (!reason && !resolved.unavailable && resolved.transport.connectorId);
    const bool forced=id==LLDV_FORCE_422_10 || resolved.transport.forced;
    const bool experimental=forced || resolved.transport.experimentalPacked12;
    auto option=ChoiceOption(id,StudioStrings().Get(LldvFormatLabel(format,false)),available,
        reason ? StudioStrings().Get(reason) : std::string{});
    option["forced"]=forced;option["experimental"]=experimental;
    row["options"].push_back(std::move(option));
    if (LldvFormatPreference(settings.GetInt("dvbridge.lldvformatvalue"))==format)
      row["displayValue"]=id;
  }
  return row;
}

std::string SettingsContext(int profile,const DVBRIDGE::LldvConnectorStatus& display)
{
  return std::to_string(profile)+":"+std::to_string(display.connectorId)+":"+
      std::to_string(display.edidGeneration);
}

#ifdef HAVE_GBM
using KODI::WINDOWING::GBM::CWinSystemGbmEGLContext;
using KODI::WINDOWING::GBM::CGuiOutputState;
using KODI::WINDOWING::GBM::GuiOutputFormat;

CWinSystemGbmEGLContext* GuiOutputWindow()
{
  return dynamic_cast<CWinSystemGbmEGLContext*>(CServiceBroker::GetWinSystem());
}

int GuiOutputReason(std::string_view reason)
{
  if (reason == "gui-output-display-unavailable") return 43910;
  if (reason == "gui-output-hdr-disabled") return 43911;
  if (reason == "gui-output-partial-redraw") return 43912;
  if (reason == "gui-output-hdr10-unsupported") return 43913;
  if (reason == "gui-output-tv-led-unsupported") return 43918;
  if (reason == "gui-output-lldv-timing") return 43919;
  if (reason == "gui-output-lldv-unsupported") return 43920;
  if (reason == "gui-output-preview-busy") return 43914;
  if (reason == "gui-output-unavailable") return 43915;
  if (reason == "stop-playback-to-change-display") return 43916;
  return 43914;
}

StudioJson ReadGuiOutput(CWinSystemGbmEGLContext& window)
{
  window.TickGuiOutput();
  const auto pref = window.GuiOutputPreference();
  const auto active = window.GuiOutputEffective();
  const auto trial = window.GuiOutputPreview();
  StudioJson options = StudioJson::array();
  for (int i = 0; i <= static_cast<int>(GuiOutputFormat::PlayerLedPacked12); ++i)
  {
    const auto format = static_cast<GuiOutputFormat>(i);
    const auto* reason = window.GuiOutputUnavailable(format);
    if (format == GuiOutputFormat::PlayerLedPacked12 && reason && pref.format != format &&
        active.format != format && (!trial || trial->choice.format != format))
      continue;
    options.push_back({{"value",i},{"label",StudioStrings().Get(GuiOutputLabelId(format))},
                       {"enabled",!reason},{"reason",reason ? StudioStrings().Get(GuiOutputReason(reason)) : ""}});
  }
  StudioJson preview;
  if (trial)
    preview = {{"token",trial->token},{"format",static_cast<int>(trial->choice.format)},
               {"white",CGuiOutputState::Normalize(trial->choice).whiteNits},
               {"presented",trial->presented}};
  return {{"label",StudioStrings().Get(43900)},{"whiteLabel",StudioStrings().Get(43901)},
          {"format",static_cast<int>(pref.format)},{"white",CGuiOutputState::Normalize(pref).whiteNits},
          {"effective",static_cast<int>(active.format)},
          {"whiteAdjustable",KODI::WINDOWING::GBM::HasAdjustableGuiWhite(
              trial ? trial->choice.format : pref.format)},{"options",std::move(options)},
          {"preview",std::move(preview)}};
}

void ConfirmNativeGuiOutput(CWinSystemGbmEGLContext& window, uint32_t token)
{
  if (!CGUIDialogBusy::WaitOnEvent(window.GuiOutputPresentedEvent(), 0))
  {
    window.FinishGuiOutput(token, false);
    return;
  }
  window.TickGuiOutput();
  const auto trial = window.GuiOutputPreview();
  if (!trial || trial->token != token || !trial->presented)
    return;
  const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
      trial->deadline - CGuiOutputState::Clock::now());
  if (remaining.count() <= 0)
    return;
  bool cancelled = false;
  const bool keep = CGUIDialogYesNo::ShowAndGetInput(CVariant{43900}, CVariant{43906},
      cancelled, CVariant{43908}, CVariant{43907}, static_cast<unsigned>(remaining.count()));
  window.FinishGuiOutput(token, keep && !cancelled);
}

void ShowNativeGuiOutput(CGUIDialogSelect& dialog, bool white)
{
  auto* window = GuiOutputWindow();
  if (!window)
    return;
  auto choice = window->GuiOutputPreference();
  if (white)
  {
    std::string input = std::to_string(choice.whiteNits);
    if (!CGUIDialogNumeric::ShowAndGetNumber(input, StudioStrings().Get(43901)))
      return;
    unsigned nits{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), nits);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() || nits < 80 || nits > 150)
    {
      CGUIDialogOK::ShowAndGetInput(CVariant{43901}, CVariant{43917});
      return;
    }
    choice.whiteNits = nits;
  }
  else
  {
    const auto options = ReadGuiOutput(*window)["options"];
    dialog.Reset();
    dialog.SetHeading(StudioStrings().Get(43900));
    dialog.SetUseDetails(true);
    for (const auto& option : options)
    {
      CFileItem item(option["label"].get<std::string>());
      item.SetLabel2(option["reason"].get<std::string>());
      item.SetProperty("disabled", !option["enabled"].get<bool>());
      const int index = dialog.Add(item);
      if (option["value"] == static_cast<int>(choice.format))
        dialog.SetSelected(index);
    }
    dialog.Open();
    const auto selected = dialog.GetSelectedItem();
    if (!dialog.IsConfirmed() || selected < 0 || static_cast<size_t>(selected) >= options.size() ||
        !options[selected]["enabled"].get<bool>())
      return;
    choice.format = static_cast<GuiOutputFormat>(options[selected]["value"].get<int>());
  }
  if (choice == window->GuiOutputPreference() &&
      CGuiOutputState::Normalize(choice) == window->GuiOutputEffective())
    return;
  if (const auto* reason = window->PreviewGuiOutput(choice))
    CGUIDialogOK::ShowAndGetInput(CVariant{43900}, CVariant{GuiOutputReason(reason)});
  else
    ConfirmNativeGuiOutput(*window, window->GuiOutputPreview()->token);
}
#endif

StudioJson SettingsRead(const CSettings& settings,const std::string& context,
                        const DVBRIDGE::LldvConnectorStatus& display)
{
  const auto blocked=SettingsBlocked();
  const auto defaults = DisplayedDefaults(display);
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool playing=player && player->IsPlayingVideo();
  const auto video=playing ? CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo() : VideoProcessingInfo{};
  const auto active=playing ? DVBRIDGE::InspectOutputSettings() : std::nullopt;
  const bool activeMaster=active && active->output==DVBRIDGE::OutputMode::MasterReference &&
      CDVPlaybackModes::SourceType()==StreamHdrType::HDR_TYPE_DOLBYVISION;
  // Never try to change a live HDMI transport through the defaults editor.
  const bool activeLldv=playing && (video.output.lldv || !video.outputType ||
      !active || active->output==DVBRIDGE::OutputMode::PlayerLed);
  StudioJson groups=StudioJson::array();
  const std::pair<const char*,const char*> definitions[]={
      {"dolby","Dolby Vision"},{"defaults","Default playback"},{"targets","Default conversion"},
      {"upscaling","Upscalers"},{"outputs","Audio and video outputs"},
      {"video","Video and subtitles"},{"general","Behavior and diagnostics"},
      {"output-formats","HDMI formats by circuit"}};
  for (const auto& [key,label]:definitions)
  {
    StudioJson items=StudioJson::array();
    const auto add=[&](StudioJson row){if (!row.is_null()) items.push_back(std::move(row));};
    if (std::string_view(key)=="defaults")
      for (const auto& entry:STUDIO_DEFAULTS) add(DefaultItem(settings,entry,blocked,defaults));
    for (const auto& entry:STUDIO_SETTINGS)
      if (std::string_view(entry.group)==key)
      {
        const std::string_view settingId = entry.id;
        if (settingId == "dvbridge.masteroutput" &&
            defaults.transport != DVBRIDGE::OutputTransport::TVLed)
          continue;
        const bool displaySetting = std::string_view(entry.scope)=="display" ||
            settingId=="dvbridge.hdr10nativeformat" ||
            settingId=="dvbridge.hdr10reference42212" || IsSDRHDMISetting(entry.id);
        auto row=NativeItem(settings,entry,playing && displaySetting ? "stop-playback-to-change-display" : blocked);
        if (!row.is_null() && playing)
        {
          if (std::string_view(entry.id)=="dvbridge.disablel2" && video.metadata)
            row["applicability"]=video.blocks[2] ? "Source has L2 trims." : "No L2 trims in the current source.";
          if (std::string_view(entry.id)=="dvbridge.felupscaling")
          {
            const int path=video.output.felUpscaling;
            row["applicability"]=video.fel && path>=0 && path<=2 ? "Presented FEL path: "+StudioStrings().Get(path==0 ? 40910 : path==1 ? 40909 : 42995) :
                video.fel ? "Current source has FEL; path not yet confirmed." :
                activeMaster ? "Current source has no FEL. Master Reference forces Master GPU when FEL is present." : "Current source has no FEL.";
          }
        }
        add(std::move(row));
        if (settingId == "dvbridge.outputtransport" &&
            defaults.transport == DVBRIDGE::OutputTransport::LLDV)
          add(LldvFormatItem(settings, blocked, activeLldv, display));
      }
    if (std::string_view(key)=="output-formats")
    {
      for (auto& row : items)
      {
        const auto id=row["id"].get<std::string>();
        if (id == "lldv.format")
          continue;
        if (id=="dvbridge.hdr10nativeformat")
        {
          for (auto& option : row["options"])
          {
            const bool available = HDR10NativeAvailable(option["value"].get<unsigned>());
            if (option["value"]==4)
              option["experimental"]=true;
            option["enabled"]=available;
            if (!available)
              option["reason"]=StudioStrings().Get(43913);
          }
          continue;
        }
        if (IsSDRHDMISetting(id))
        {
          for (auto& option : row["options"])
          {
            const auto selection=option["value"].get<unsigned>();
            const auto reason=SDRHDMISettingUnavailableReason(settings,id,selection);
            option["enabled"]=!reason;
            if (id==SDR_HDMI_FORMAT_SETTING && selection==2)
              option["experimental"]=true;
            if (reason)
              option["reason"]=StudioStrings().Get(reason);
          }
          continue;
        }
        const int label=id=="dvbridge.outputtransport" ? 43855 :
            id=="dvbridge.hdr10reference42212" ? 40823 : 43857;
        row["labelId"]=label;
        row["label"]=StudioStrings().Get(label);
        if (id=="dvbridge.hdr10reference42212")
        {
          bool supported=false;
#ifdef HAVE_GBM
          if (const auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmEGLContext*>(
                  CServiceBroker::GetWinSystem()))
            supported=window->SupportsHDR10Reference42212();
#endif
          for (auto& option : row["options"])
            if (option["value"]!=0)
            {
              const auto format=option["value"].get<unsigned>();
              const bool available=format==1 ? supported : HDR10NativeAvailable(format==2 ? 4 : 3);
              if (format!=3)
                option["experimental"]=true;
              option["enabled"]=available;
              if (!available)
                option["reason"]=StudioStrings().Get(format==1 ? 43861 : 43913);
            }
        }
      }
      add(SDRGamutItem(settings,blocked));
    }
    groups.push_back({{"key",key},{"label",label},{"items",std::move(items)}});
  }
  const auto tuning = DVBRIDGE::DefaultOutputSettings();
  const auto& target = tuning.displayTarget;
  const auto values = StudioJson::array({target.peak, target.black, target.gamut,
                                          tuning.useTVProfileForLldv});
  const StudioJson targetRow{
      {"id", "display-target"}, {"scope", "display"}, {"visible", true},
      {"enabled", !playing && blocked.empty()},
      {"reason", playing ? "stop-playback-to-change-display" : blocked},
      {"value", target.ProfileValid() ? values : StudioJson{}},
  };
  StudioJson snapshot{{"version",1},{"ok",true},{"context",context},{"groups",std::move(groups)},
                      {"displayTarget",targetRow}};
#ifdef HAVE_GBM
  if (auto* window = GuiOutputWindow())
    snapshot["guiOutput"] = ReadGuiOutput(*window);
#endif
  return snapshot;
}
}

std::string CDVPlaybackModes::StudioSystemBlocked()
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->IsPlaying())
    return "system-playback-active";
  return SettingsBlocked();
}

nlohmann::json CDVPlaybackModes::StudioSettingsRequest(const nlohmann::json& request)
{
  using namespace CB1::Studio;
  const auto component=CServiceBroker::GetSettingsComponent();
  const auto settings=component ? component->GetSettings() : nullptr;
  const auto profiles=component ? component->GetProfileManager() : nullptr;
  if (!settings || !profiles || !settings->IsLoaded()) return StudioSettingError("settings-unavailable");
  const auto profile=profiles->GetCurrentProfileId();
  const auto display=ReadLldvConnector();
  const auto context=SettingsContext(profile,display);
  const auto op=request.value("op",std::string{});
  if (op=="settingsRead")
  {
    auto result=SettingsRead(*settings,context,display);
    result["profile"]=profiles->GetCurrentProfile().getName();
    return result;
  }
  const bool bypass=op=="bypass";
  if (!bypass && (op!="settingsApply" || !request.contains("context") || request["context"]!=context))
    return StudioSettingError("stale-profile-or-display");
  if (const auto blocked=SettingsBlocked();!blocked.empty()) return StudioSettingError(blocked);
  if (!bypass && (!request.contains("id") || !request["id"].is_string() ||
      !request.contains("value") || !request.contains("expected")))
    return StudioSettingError("invalid-request");
  if (bypass && (!request.contains("enabled") || !request["enabled"].is_boolean()))
    return StudioSettingError("invalid-request");
  const auto id=bypass ? std::string("dvbridge.processingtweaks") : request["id"].get<std::string>();
  auto value=bypass ? request["enabled"] : request["value"];
#ifdef HAVE_GBM
  if (id == "gui.output" || id == "gui.white" || id == "gui.confirm")
  {
    auto* window = GuiOutputWindow();
    if (!window)
      return StudioSettingError("gui-output-unavailable");
    if (id == "gui.confirm")
    {
      if (!request["expected"].is_number_unsigned() || !value.is_boolean() ||
          request["expected"].get<uint64_t>() > UINT32_MAX ||
          !window->FinishGuiOutput(request["expected"].get<uint32_t>(), value.get<bool>()))
        return StudioSettingError("gui-output-preview-busy");
      return SettingsRead(*settings, context, display);
    }
    auto choice = window->GuiOutputPreference();
    const bool white = id == "gui.white";
    const unsigned maximum = white ? 150u : static_cast<unsigned>(GuiOutputFormat::PlayerLedPacked12);
    if (request["expected"] != (white ? choice.whiteNits : static_cast<unsigned>(choice.format)) ||
        !value.is_number_unsigned() || value.get<uint64_t>() > maximum)
      return StudioSettingError("invalid-setting-value");
    if (white)
    {
      if (!KODI::WINDOWING::GBM::HasAdjustableGuiWhite(choice.format) || value.get<unsigned>() < 80)
        return StudioSettingError("invalid-setting-value");
      choice.whiteNits = value.get<unsigned>();
    }
    else
      choice.format = static_cast<GuiOutputFormat>(value.get<unsigned>());
    if (const auto* reason = window->PreviewGuiOutput(choice))
      return StudioSettingError(reason);
    return SettingsRead(*settings, context, display);
  }
#endif
  const auto snapshot=SettingsRead(*settings,context,display);
  const bool displayTarget = id == "display-target";
  StudioJson item = displayTarget ? snapshot["displayTarget"] : StudioJson{};
  for (const auto& group:snapshot["groups"])
    for (const auto& row:group["items"])
      if (row["id"]==id) item=row;
  if (item.is_null()) return StudioSettingError("unsupported-setting");
  if (!item.value("enabled",false) || !item.value("visible",false))
    return StudioSettingError(item.value("reason",std::string("setting-disabled")));
  if (!bypass && (item["value"]!=request["expected"] ||
      (item["kind"]=="choice" && item["value"].is_number_integer() && !request["expected"].is_number_integer()) ||
      (item["kind"]=="boolean" && !request["expected"].is_boolean())))
    return StudioSettingError("stale-value");
  DVBRIDGE::DisplayTarget target;
  bool useTVProfileForLldv = false;
  if (displayTarget && !value.is_null())
  {
    if (!value.is_array() || value.size() != 4 || !value[0].is_number() ||
        !value[1].is_number() || !value[2].is_number_integer() || value[2] < 1 || value[2] > 3 ||
        !value[3].is_boolean())
      return StudioSettingError("invalid-value");
    target = {value[0].get<double>(), value[1].get<double>(), value[2].get<int>()};
    useTVProfileForLldv = value[3].get<bool>();
    if (!target.ProfileValid() || (useTVProfileForLldv && !target.Valid()))
      return StudioSettingError("invalid-value");
  }
  else if (!displayTarget && !ValidSettingValue(item,value))
    return StudioSettingError("invalid-value");
  const bool folderPath=id==KODI::VIDEO::UPSCALER::FOLDER_PATH;
  const auto previousFolder=folderPath ? settings->GetString(id) : std::string{};
  if (folderPath)
  {
    const auto clean=KODI::VIDEO::UPSCALER::FolderPathForSettings(value.get<std::string>());
    if (!clean) return StudioSettingError("invalid-value");
    value=*clean;
  }
  std::vector<SettingWrite> writes;
  std::vector<std::string> companions;
  std::mutex* composite=nullptr;
  if (displayTarget)
  {
    writes = {{"dvbridge.displaytargetpeak", target.peak},
              {"dvbridge.displaytargetblack", target.black},
              {"dvbridge.displaytargetgamut", target.ProfileValid() ? target.gamut : 2},
              {"dvbridge.displaytargetlldv", useTVProfileForLldv},
              {"dvbridge.tvprofilemigrated", true}};
    composite = &DVBRIDGE::OutputSettingsMutex();
  }
  for (const auto& entry:STUDIO_DEFAULTS)
    if (id==entry.id)
    {
      const auto selector=NativeValue(*settings,entry.selector);
      const auto method=entry.source==CurveSource::Dv ? NativeValue(*settings,"dvbridge.hdr10method") : Json(0);
      if (!selector.is_number_integer() || !method.is_number_integer()) return StudioSettingError("setting-unavailable");
      const auto* current=CB1::ToneCurves::FindPlaybackChoice(entry.source,selector.get<int>(),method.get<int>());
      if ((current ? Json(current->label) : Json())!=item["value"])
        return StudioSettingError("stale-value");
      for (const auto& choice:CB1::ToneCurves::PLAYBACK_CHOICES)
        if (choice.source==entry.source && value==choice.label &&
            CB1::ToneCurves::LegacyChoiceAllowed(choice,settings->GetBool("dvbridge.legacycircuits")))
        {
          writes.push_back({entry.selector,choice.output,selector});
          if (entry.source==CurveSource::Dv)
          {
            writes.push_back({"dvbridge.hdr10method",choice.method,method});
            composite=&DVBRIDGE::OutputSettingsMutex();
          }
          break;
        }
      if (writes.empty()) return StudioSettingError("invalid-value");
      break;
    }
  if (writes.empty())
  {
    if (id=="sdr.gamut") writes.push_back({"dvbridge.sdrgamutvalue",value,item["value"]});
    else if (id=="lldv.format") writes.push_back({"dvbridge.lldvformatvalue",value,item["value"]});
    else
    {
      const auto allowed=std::ranges::find_if(STUDIO_SETTINGS,[&](const auto& entry){return id==entry.id;});
      if (allowed==std::end(STUDIO_SETTINGS)) return StudioSettingError("unsupported-setting");
      writes.push_back({id,value,item["value"]});
      if (id=="dvbridge.legacycircuits")
        companions={"dvbridge.outputmode","dvbridge.hdr10source"};
      else if (id==CSettings::SETTING_VIDEOSCREEN_RESOLUTION)
      {
        // Kodi can restore the same timing using its explicit mode string.
        // Keep the original preference, including the DESKTOP alias.
        companions={CSettings::SETTING_VIDEOSCREEN_SCREENMODE};
      }
    }
  }
  // The owner queue serializes GUI/profile changes. Check again immediately
  // before touching CSettings and never hold the output mutex on callbacks.
  if (profiles->GetCurrentProfileId()!=profile) return StudioSettingError("stale-profile");
  const auto freshDisplay=ReadLldvConnector();
  if (SettingsContext(profile,freshDisplay)!=context) return StudioSettingError("stale-display");
  if (const auto blocked=SettingsBlocked();!blocked.empty()) return StudioSettingError(blocked);
  if (item["scope"]=="display" || id=="dvbridge.hdr10nativeformat" ||
      id=="dvbridge.hdr10reference42212" || IsSDRHDMISetting(id))
  {
    const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (player && player->IsPlayingVideo())
      return StudioSettingError("stop-playback-to-change-display");
  }
  if ((id=="dvbridge.hdr10nativeformat" && !HDR10NativeAvailable(value.get<unsigned>())) ||
      (id=="dvbridge.hdr10reference42212" && value==2 && !HDR10NativeAvailable(4)) ||
      (id=="dvbridge.hdr10reference42212" && value==3 && !HDR10NativeAvailable(3)))
    return StudioSettingError("hdr10-format-unavailable");
  if (IsSDRHDMISetting(id) && SDRHDMISettingUnavailableReason(*settings,id,value.get<unsigned>()))
    return StudioSettingError("sdr-format-unavailable");
  if (id=="sdr.gamut" && value==1 && SDRBT2020Unavailable())
    return StudioSettingError("gamut-unavailable");
  if (id=="lldv.format")
  {
    using namespace DVBRIDGE;
    const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    const bool playing=player && player->IsPlayingVideo();
    const auto active=playing ? InspectOutputSettings() : std::nullopt;
    const auto video=playing ? CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo() :
        VideoProcessingInfo{};
    if (playing && (video.output.lldv || !video.outputType ||
        !active || active->output==OutputMode::PlayerLed))
      return StudioSettingError("active-lldv-use-kodi");
    const bool allowModeSwitch=freshDisplay.active==LldvFormat::Auto;
    const int preference=value.get<int>();
    const auto resolved=ResolveLldvTransport(freshDisplay,preference,allowModeSwitch);
    if (!(preference==0 && freshDisplay.active==LldvFormat::Auto) &&
        (LldvUnavailableLabel(freshDisplay,preference,allowModeSwitch) ||
         resolved.unavailable || !resolved.transport.connectorId))
      return StudioSettingError("lldv-format-unavailable");
  }
  const auto failure=PersistSettings(writes,companions,
      [&](const std::string& key){return NativeValue(*settings,key);},
      [&](const std::string& key,const Json& next){
        if (key==KODI::VIDEO::UPSCALER::FOLDER_PATH)
        {
          // Restore the original Kodi path on failed persistence. Its network
          // credentials never enter the response or the browser's write journal.
          return settings->SetString(key,next==item["value"] ? previousFolder : next.get<std::string>());
        }
        return SetNativeValue(*settings,key,next);
      },
      [&]{return settings->Save();},composite);
  if (!failure.empty())
  {
    CLog::Log(LOGERROR,"CB1 Studio setting {} refused: {}",id,failure);
    return StudioSettingError(failure);
  }
  const auto currentDisplay=ReadLldvConnector();
  auto result=SettingsRead(*settings,SettingsContext(profile,currentDisplay),currentDisplay);
  result["profile"]=profiles->GetCurrentProfile().getName();
  result["result"]=item["scope"]=="next" || item["scope"]=="transport" ? "next-playback" : "saved";
  return result;
}

std::string CDVPlaybackModes::LldvPreferenceLabel()
{
  using namespace DVBRIDGE;
  const auto status = ReadLldvConnector();
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int saved = settings->GetInt("dvbridge.lldvformatvalue");
  const auto format = LldvFormatPreference(saved);
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  if (format != LldvFormat::Auto && LldvUnavailableLabel(status, saved, true))
    return strings.Get(40851);
  return strings.Get(LldvFormatLabel(format, SelectLldvTransport(status, saved, true).forced));
}

std::string CDVPlaybackModes::SDRGamutLabel()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int gamut = settings->GetInt("dvbridge.sdrgamutvalue");
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
      gamut == 1 ? (!SDRBT2020Unavailable() ? 41273 : 41272) : gamut == 2 ? 41272 : 40984);
}

namespace
{
std::string ActiveOutputSummary()
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto& strings=StudioStrings();
  if (!player || !player->IsPlayingVideo())
    return strings.Get(43863);
  const auto info=CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
  if (!info.outputType)
    return strings.Get(40851);
  const auto& output=info.output;
  std::string format;
  switch (*info.outputType)
  {
    case VideoOutputType::SDR: format=output.gamut==DVBRIDGE_GAMUT_BT2020 ?
        "SDR · BT.2020" : output.gamut==DVBRIDGE_GAMUT_BT709 ? "SDR · BT.709" : "SDR"; break;
    case VideoOutputType::HDR10: format="HDR10"; break;
    case VideoOutputType::HDR10Plus: format="HDR10+"; break;
    case VideoOutputType::HLG: format="HLG"; break;
    case VideoOutputType::DolbyVision: format=strings.Get(output.lldv ? 43864 : 43865); break;
  }
  if (output.width && output.height && output.refresh>0)
    format+=StringUtils::Format("\n{} × {} · {:.3f} Hz",output.width,output.height,output.refresh);
  return format;
}

bool SaveDisplayTarget(const StudioJson& snapshot, const StudioJson& value)
{
  const auto& row = snapshot["displayTarget"];
  const auto result = CDVPlaybackModes::StudioSettingsRequest({{"op", "settingsApply"},
      {"id", row["id"]}, {"value", value}, {"expected", row["value"]}, {"context", snapshot["context"]}});
  if (result.value("ok", false))
    return true;
  CGUIDialogOK::ShowAndGetInput(CVariant{43877}, CVariant{40851});
  return false;
}

PeakPromptResult PromptHdr10ReferencePeak(uint64_t playbackSerial)
{
  const auto snapshot = CDVPlaybackModes::StudioSettingsRequest({{"op", "settingsRead"}});
  if (!snapshot.value("ok", false) || !snapshot["displayTarget"].value("enabled", false))
    return PeakPromptResult::Unavailable;

  const auto& stored = snapshot["displayTarget"]["value"];
  if (!stored.is_null() && stored[0].get<double>() >= 50)
    return PeakPromptResult::Ready;

  const auto& strings = StudioStrings();
  const auto heading = strings.Get(43877) + " · " + strings.Get(43880);
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto idle = [&] {
    return !player || (!player->IsPlayingVideo() && player->PlaybackOpenSerial() == playbackSerial);
  };
  while (idle())
  {
    std::string input;
    const bool confirmed = CGUIDialogNumeric::ShowAndGetNumber(input, heading);
    if (!idle())
      return PeakPromptResult::Unavailable;
    if (!confirmed)
      return PeakPromptResult::Cancelled;

    unsigned peak{};
    const auto parsed = std::from_chars(input.data(), input.data() + input.size(), peak);
    if (parsed.ec != std::errc{} || parsed.ptr != input.data() + input.size() ||
        peak < 50 || peak > 10000)
    {
      CGUIDialogOK::ShowAndGetInput(CVariant{43877}, CVariant{strings.Get(43880) + " · 50–10000"});
      continue;
    }

    auto target = stored;
    if (target.is_null())
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      target = StudioJson::array({peak, settings->GetNumber("dvbridge.displaytargetblack"),
                                 settings->GetInt("dvbridge.displaytargetgamut"),
                                 settings->GetBool("dvbridge.displaytargetlldv")});
    }
    else
      target[0] = peak;
    return SaveDisplayTarget(snapshot, target) ? PeakPromptResult::Ready
                                               : PeakPromptResult::Unavailable;
  }
  return PeakPromptResult::Unavailable;
}

void ShowDisplayTarget(CGUIDialogSelect& dialog, const StudioJson& snapshot)
{
  const auto& row = snapshot["displayTarget"];
  if (!row.value("enabled", false))
  {
    CGUIDialogOK::ShowAndGetInput(CVariant{43877}, CVariant{43885});
    return;
  }

  const auto& stored = row["value"];
  const auto& values = stored;
  if (!stored.is_null())
  {
    dialog.Reset();
    dialog.SetHeading(43877);
    dialog.Add(StudioStrings().Get(43884));
    dialog.Add(StudioStrings().Get(15015));
    dialog.SetSelected(0);
    dialog.Open();
    if (!dialog.IsConfirmed())
      return;
    if (dialog.GetSelectedItem() == 1)
    {
      SaveDisplayTarget(snapshot, nullptr);
      return;
    }
    if (dialog.GetSelectedItem() != 0)
      return;
  }

  double peak = values.is_null() ? 0 : values[0].get<double>();
  double black = values.is_null() ? 0 : values[1].get<double>();
  const auto edit = [](double& value, int label, double minimum, double maximum) {
    std::string input = value < minimum ? std::string{} : StringUtils::Format("{:g}", value);
    while (CGUIKeyboardFactory::ShowAndGetInput(input, StudioStrings().Get(label), false))
    {
      std::ranges::replace(input, ',', '.');
      try
      {
        size_t used{};
        value = std::stod(input, &used);
        if (used == input.size() && value >= minimum && value <= maximum)
          return true;
      }
      catch (const std::exception&) {}
      CGUIDialogOK::ShowAndGetInput(CVariant{43877}, CVariant{43878});
    }
    return false;
  };
  if (!edit(peak, 43880, 1, 10000) || !edit(black, 43881, 0, .5))
    return;

  dialog.Reset();
  dialog.SetHeading(43882);
  for (int id : {40838, 40839, 40840})
    dialog.Add(StudioStrings().Get(id));
  dialog.SetSelected(values.is_null() ? 1 : values[2].get<int>() - 1);
  dialog.Open();
  if (!dialog.IsConfirmed() || dialog.GetSelectedItem() < 0)
    return;

  const int gamut = dialog.GetSelectedItem() + 1;
  bool manual = false;
  if (peak >= 50)
  {
    dialog.Reset();
    dialog.SetHeading(43922);
    dialog.Add(StudioStrings().Get(43923));
    dialog.Add(StudioStrings().Get(43877));
    dialog.SetSelected(!values.is_null() && values[3].get<bool>() ? 1 : 0);
    dialog.Open();
    if (!dialog.IsConfirmed() || dialog.GetSelectedItem() < 0)
      return;
    manual = dialog.GetSelectedItem() == 1;
  }
  SaveDisplayTarget(snapshot, StudioJson::array({peak, black, gamut, manual}));
}

void ShowOutputFormats()
{
  auto* dialog=CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!dialog)
    return;

  int focused=0;
  while (true)
  {
    const auto snapshot=CDVPlaybackModes::StudioSettingsRequest({{"op","settingsRead"}});
    if (!snapshot.value("ok",false))
      return;
    const auto& groups=snapshot["groups"];
    const auto group=std::ranges::find_if(groups,[](const auto& entry) {
      return entry["key"]=="output-formats";
    });
    if (group==groups.end() || (*group)["items"].empty())
      return;

    const auto& items=(*group)["items"];
    dialog->Reset();
    dialog->SetHeading(StudioStrings().Get(43852));
    const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
    const bool estuary=settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN)=="skin.estuary";
    dialog->SetUseDetails(!estuary);
    dialog->SetProperty("CB1.LldvStatus", StudioStrings().Get(43859)+"\n"+ActiveOutputSummary());
    SetOutputDisplayDetails(*dialog, ReadLldvConnector());
    for (const auto& row : items)
    {
      const auto label=row["label"].get<std::string>();
      CFileItem item(label);
      const auto value=row.contains("displayValue") ? row["displayValue"] : row["value"];
      for (const auto& option : row["options"])
        if (option["value"]==value)
          item.SetLabel2(option["label"].get<std::string>());
      if (estuary)
        item.SetProperty("CB1.LldvNote", item.GetLabel2());
      const bool nativeLldvSwitch=row["id"]=="lldv.format" &&
          row.value("reason",std::string{})=="active-lldv-use-kodi";
      if (!row.value("enabled",false) && !nativeLldvSwitch)
        item.SetProperty("disabled",true);
      dialog->Add(item);
    }
#ifdef HAVE_GBM
    const auto guiOutput = snapshot.value("guiOutput", StudioJson{});
    const bool hasGui = !guiOutput.is_null();
    const bool guiWhite = hasGui && KODI::WINDOWING::GBM::HasAdjustableGuiWhite(
        static_cast<GuiOutputFormat>(guiOutput["format"].get<int>()));
    if (hasGui)
    {
      const auto addGui = [&](const char* key, const std::string& text) {
        CFileItem item(guiOutput[key].get<std::string>());
        item.SetLabel2(text);
        if (estuary)
          item.SetProperty("CB1.LldvNote", text);
        dialog->Add(item);
      };
      addGui("label", StudioStrings().Get(GuiOutputLabelId(static_cast<GuiOutputFormat>(guiOutput["format"].get<int>()))));
      if (guiWhite)
        addGui("whiteLabel", StringUtils::Format("{} nits", guiOutput["white"].get<unsigned>()));
    }
#endif
    CFileItem targetItem(StudioStrings().Get(43877));
    const auto& target = snapshot["displayTarget"]["value"];
    const auto summary = target.is_null() ? StudioStrings().Get(43883) :
        StringUtils::Format("{:g} nits · {:g} nits · {}", target[0].get<double>(),
                            target[1].get<double>(), StudioStrings().Get(40837 + target[2].get<int>()));
    targetItem.SetLabel2(summary);
    if (estuary)
      targetItem.SetProperty("CB1.LldvNote", summary);
    dialog->Add(targetItem);
    dialog->SetSelected(focused);
    dialog->Open();
    for (const char* key : {"CB1.LldvStatus", "CB1.LldvDetails", "CB1.LldvDetailLabels",
                            "CB1.LldvDetailValues", "CB1.LldvDetailNote"})
      dialog->SetProperty(key,CVariant{});
    focused=dialog->GetSelectedItem();
    if (!dialog->IsConfirmed() || focused < 0)
      return;

    auto selected = static_cast<size_t>(focused);
#ifdef HAVE_GBM
    if (hasGui && selected >= items.size())
    {
      const auto extra = selected - items.size();
      if (extra == 0 || (extra == 1 && guiWhite))
      {
        ShowNativeGuiOutput(*dialog, extra == 1);
        continue;
      }
      selected -= guiWhite ? 2 : 1;
    }
#endif
    if (selected == items.size())
    {
      ShowDisplayTarget(*dialog, snapshot);
      continue;
    }
    if (selected >= items.size())
      return;

    const auto& row=items[focused];
    if (row["id"]=="lldv.format")
    {
      const auto video=CServiceBroker::GetDataCacheCore().GetVideoProcessingInfo();
      if (SettingsBlocked().empty() && (!video.output.lldv ||
          CircuitPresented(CurveCircuit::DvToLldv,video)))
        ChangeLldvDefault();
      continue;
    }

    dialog->Reset();
    dialog->SetHeading(row["label"].get<std::string>());
    dialog->SetUseDetails(true);
    const auto help =
        row["id"] == "dvbridge.masteroutput" ? row["help"].get<std::string>() : std::string{};
    if (estuary && !help.empty())
      dialog->SetProperty("CB1.OutputFormatHelp", help);
    const auto& options=row["options"];
    for (size_t i=0;i<options.size();++i)
    {
      const auto& option=options[i];
      auto label=option["label"].get<std::string>();
      if (option.value("experimental",false))
        label+=" · "+StudioStrings().Get(43862);
      CFileItem item(label);
      auto detail = option.value("reason", std::string{});
      if (!estuary && i == 0 && detail.empty())
        detail = help;
      item.SetLabel2(detail);
      item.SetProperty("disabled",!option.value("enabled",true));
      dialog->Add(item);
      if (option["value"]==row["value"])
        dialog->SetSelected(static_cast<int>(i));
    }
    dialog->Open();
    dialog->SetProperty("CB1.OutputFormatHelp", CVariant{});
    const auto chosen=dialog->GetSelectedItem();
    if (!dialog->IsConfirmed() || chosen<0 || static_cast<size_t>(chosen)>=options.size())
      continue;

    const auto& next=options[chosen];
    if (!next.value("enabled",true) || next["value"]==row["value"])
      continue;
    const auto result=CDVPlaybackModes::StudioSettingsRequest({
        {"op","settingsApply"},{"id",row["id"]},{"value",next["value"]},
        {"expected",row["value"]},{"context",snapshot["context"]}});
    if (!result.value("ok",false))
      CGUIDialogOK::ShowAndGetInput(CVariant{43852}, CVariant{40851});
  }
}
} // namespace

void CDVPlaybackModes::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting && setting->GetId()=="dvbridge.configureprofile")
  {
    auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
        WINDOW_DIALOG_SELECT);
    const auto snapshot = StudioSettingsRequest({{"op","settingsRead"}});
    if (dialog && snapshot.value("ok", false))
      ShowDisplayTarget(*dialog, snapshot);
  }
  else if (setting && setting->GetId()=="dvbridge.playback") ShowMenu(true);
  else if (setting && (setting->GetId() == "dvbridge.outputformats" ||
                       setting->GetId() == "dvbridge.playbackoutputformats"))
    ShowOutputFormats();
#ifdef HAVE_GBM
  else if (setting && setting->GetId() == "dvbridge.guioutputmenu")
  {
    if (auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
            WINDOW_DIALOG_SELECT))
      ShowNativeGuiOutput(*dialog, false);
  }
#endif
  else if (setting && setting->GetId()=="dvbridge.lldvformat") ChangeLldvDefault();
  else if (setting && setting->GetId()=="dvbridge.sdrgamut") ShowSDRGamutMenu();
  else if (setting && setting->GetId()=="dvbridge.circuitprofiles") ShowCircuitProfiles();
  else if (setting && setting->GetId()=="dvbridge.resetsettings") ResetCB1Settings();
}




void DVBRIDGE::PlaybackNotification::Emit(const std::string& text)
{
  const auto component=CServiceBroker::GetSettingsComponent();
  const auto settings=component ? component->GetSettings() : nullptr;
  if (settings && settings->GetBool("dvbridge.startupmode"))
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(40863),VideoProcessingInfoGUI::LocalizeMode(text),3000,false);
}
void DVBRIDGE::PlaybackNotification::EmitLldvRateFallback(double fps)
{
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto rate = LldvFrameRateLabel(fps);
  CLog::Log(LOGINFO, "CB1 fallback: LLDV unavailable at {} fps, HDR10 presentation accepted", rate);
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(40863),
      StringUtils::Format(strings.Get(41505), rate), 3000, false);
}
void DVBRIDGE::PlaybackNotification::ReportAIMemoryFallback()
{
  {
    std::lock_guard lock(m_mutex);
    if (m_aiMemoryNotified)
      return;
    m_aiMemoryNotified = true;
    m_pending.store(false,std::memory_order_relaxed);
  }
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, strings.Get(40863),
      strings.Get(41529), 3000, false);
}

void DVBRIDGE::PlaybackNotification::EmitAI(int mode)
{
  if (mode!=1 && mode!=4) return;
  const int label=mode==1 ? 40867 : 42868;
  Emit(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(label));
}
#endif
