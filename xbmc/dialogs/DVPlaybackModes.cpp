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
                                             preferences.lldvFormat, !current);
#endif
  return {};
}

double CurveTarget(CurveCircuit circuit, const DVBRIDGE::OutputPreferences& preferences)
{
  using namespace CB1::ToneCurves;
  if (circuit == CurveCircuit::SdrDefault)
    return 100;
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
  if (circuit == CurveCircuit::DvToLldv)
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
    case CurveCircuit::SdrRendering:
      return video.output.renderingCircuit == 42602 && video.outputType == VideoOutputType::SDR;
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
      return video.output.lldv && video.outputType == VideoOutputType::DolbyVision;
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

std::optional<CB1::Processing::LutPrimaries> ProfileMenuPrimaries(CurveCircuit circuit,
    const DVBRIDGE::OutputPreferences& preferences)
{
  const auto route = CB1::ToneCurves::Describe(circuit)->route;
  const bool hdr = route == CB1::ToneCurves::Route::HdrToHdr10 ||
      route == CB1::ToneCurves::Route::SdrToHdr10;
  return CB1::ToneCurves::ProcessingPrimaries(
      circuit == CurveCircuit::DvToHdr10Calibrated ? static_cast<dvbridge_gamut>(preferences.expertGamut) :
          hdr || preferences.sdrBT2020 ? DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709, hdr, circuit);
}

CB1::Processing::ProfileTarget ReadCurveTarget(CurveCircuit circuit,
    const DVBRIDGE::OutputPreferences& preferences, bool currentLldv = false)
{
  using namespace CB1::ToneCurves;
  if (circuit == CurveCircuit::DvToLldv)
    return ReadLldvProfileTarget(preferences,currentLldv);
  const auto route = Describe(circuit)->route;
  const bool sdr = route == Route::HdrToSdr || route == Route::SdrToSdr;
  const bool expert = circuit == CurveCircuit::DvToHdr10Calibrated;
  const float black = expert ? preferences.expertBlack :
      (sdr && circuit != CurveCircuit::SdrDefault && preferences.sdrPreset == 2 ? preferences.sdrBlack : 0);
  const int gamut = expert ? preferences.expertGamut :
      !sdr || preferences.sdrBT2020 ? DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709;
  return {static_cast<float>(CurveTarget(circuit, preferences)),black,gamut,
      ProfileMenuPrimaries(circuit,preferences),{},{}};
}

bool FitsMenuProfile(CurveCircuit circuit, const CB1::ToneCurves::Curve& profile,
                     const CB1::Processing::ProfileTarget& target)
{
  using namespace CB1::ToneCurves;
  const float peak = ConversionOutputPeak(profile, target.peak);
  return FitsProfileTarget(profile, Describe(circuit)->route, peak, target.primaries, target.xy) &&
      AdvancedTargetUsable(profile, AdvancedTargetStatus(profile, peak, target.black,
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
    const float peak = ConversionOutputPeak(curve, target.peak);
    const auto advancedStatus = deferred ? AdvancedResolution::Ready :
        AdvancedTargetStatus(curve, peak, target.black, std::min(203.0f, peak), nullptr, circuit);
    const bool fits = deferred ? ValidProfile(curve) :
        FitsProfileTarget(curve, route, peak, target.primaries, target.xy);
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

const char* DefaultAssignmentRefusal(CurveCircuit circuit,const CB1::ToneCurves::Curve& profile,
                                     const std::array<uint64_t,3>& expected)
{
  using namespace CB1::ToneCurves;
  if (profile.route != Describe(circuit)->route || !SupportsProcessing(circuit,profile))
    return "unsupported-profile";
  // The dynamic HDR10 target is intentionally deferred to the selected film.
  if (circuit == CurveCircuit::DvToHdr10) return nullptr;
  const auto target=ReadCurveTarget(circuit,DVBRIDGE::DefaultOutputSettings());
  if (!ValidTarget(profile.route,target.peak)) return "target-unavailable";
  if (circuit == CurveCircuit::DvToLldv && CB1::Processing::LldvTargetToken(target)!=expected)
    return "target-changed";
  return FitsMenuProfile(circuit,profile,target) ? nullptr : "target-mismatch";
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
  const auto rows=AddCurveRows(*dialog,profile,circuit,
      ReadCurveTarget(circuit,DVBRIDGE::DefaultOutputSettings()),circuit==CurveCircuit::DvToHdr10);
  const auto* assigned=profile.Assigned(circuit);
  dialog->SetSelected(FindCurveRow(rows,assigned ? assigned->id : 0));
  dialog->Open();
  if (!dialog->IsConfirmed())
    return;

  const int row=dialog->GetSelectedItem();
  if (row<0 || row>=static_cast<int>(rows.size()))
    return;
  const auto candidate=rows[row];
  Snapshot latest;
  if (candidate.adaptive || ProfileFile()!=path || !library.Read(latest))
  {
    NotifyCurveSwitchFailure();
    return;
  }
  const auto* saved=candidate.id ? latest.Find(candidate.id) : nullptr;
  const auto target=ReadCurveTarget(circuit,DVBRIDGE::DefaultOutputSettings());
  const bool boundTarget=circuit==CurveCircuit::DvToLldv || circuit==CurveCircuit::DvToHdr10Calibrated;
  if ((candidate.id && boundTarget && candidate.target!=target) ||
      (candidate.id && (!saved || candidate.revision!=saved->revision ||
          !SupportsProcessing(circuit,*saved) || (circuit==CurveCircuit::DvToHdr10 ?
          !ValidProfile(*saved) : !FitsMenuProfile(circuit,*saved,target)))))
  {
    NotifyCurveSwitchFailure();
    return;
  }
  // The checked store operation verifies the profile revision, expected
  // assignment and native target without changing the default selectors.
  nlohmann::json request={{"version",1},{"op","assign"},{"circuit",Describe(circuit)->key},
      {"id",candidate.id},{"profileRevision",candidate.revision},{"expectedId",assigned ? assigned->id : 0}};
  if (circuit==CurveCircuit::DvToLldv && candidate.id)
    request["lldvTarget"]=CB1::Processing::LldvTargetToken(candidate.target);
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

bool SaveCircuitProfileRules(CurveCircuit circuit,
                             const ProfileRules& rules,
                             const CB1::Processing::ProfileTarget& target)
{
  auto request = CB1::ToneCurves::detail::EncodeProfileRules(rules);
  request["version"] = 1;
  request["op"] = "saveProfileRules";
  request["circuit"] = Describe(circuit)->key;
  if (circuit == CurveCircuit::DvToLldv)
  {
    const auto token = CB1::Processing::LldvTargetToken(target);
    if (token[0])
      request["lldvTarget"] = token;
  }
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
  const auto target = ReadCurveTarget(circuit, DVBRIDGE::DefaultOutputSettings());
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
      if (SaveCircuitProfileRules(circuit, rules, target))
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
      SaveCircuitProfileRules(circuit, rules, {});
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
    const bool currentLldv = circuit == CurveCircuit::DvToLldv &&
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
      if (circuit == CurveCircuit::DvToLldv || circuit == CurveCircuit::DvToHdr10Calibrated)
      {
        // The displayed target and accepted receipt are immutable here. Do
        // not issue DRM ioctls per GUI frame; the click revalidates readback.
        if (video.output.selectionRevision != selectionRevision ||
            (circuit == CurveCircuit::DvToLldv ?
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
    if (circuit == CurveCircuit::DvToLldv || circuit == CurveCircuit::DvToHdr10Calibrated)
    {
      const bool current = circuit == CurveCircuit::DvToLldv &&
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
  if (circuit == CurveCircuit::DvToLldv)
  {
    const auto prefs = DVBRIDGE::InspectOutputSettings();
    return CurveTarget(circuit, prefs ? *prefs : DVBRIDGE::DefaultOutputSettings()) > 0;
  }
  const auto route = Describe(circuit)->route;
  return CurveOutputAvailable(route == Route::SdrToHdr10 || route == Route::HdrToHdr10);
}

bool ManagedOnly(CurveCircuit circuit)
{
  return circuit == CurveCircuit::SdrRendering || circuit == CurveCircuit::SdrToHdr10;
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
  else if (dst.Width() <= 1.3f * src.Width() || dst.Height() <= 1.3f * src.Height())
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
  int selectedMethod = Requested(width, height);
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
    item->SetProperty("CB1.TextColor", reason ? "FFBEC7CB" : active ? "FF65E18D" : "FFF2F5F6");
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
      }, DefaultAssignmentRefusal);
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
  m_expertBlackPreset=settings->GetInt("dvbridge.expertblack");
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
  else if(setting->GetId()=="dvbridge.expertblackcustom")
    settings->SetBool("dvbridge.expertblackcustomset",true);
  else if(setting->GetId()=="dvbridge.expertblack")
  {
    const int mode=settings->GetInt("dvbridge.expertblack");
    if(mode==3 && !settings->GetBool("dvbridge.expertblackcustomset"))
    {
      settings->SetNumber("dvbridge.expertblackcustom",
          m_expertBlackPreset==1 ? 0.005 : m_expertBlackPreset==2 ? 0.05 : 0);
      settings->SetBool("dvbridge.expertblackcustomset",true);
    }
    if(mode!=3)m_expertBlackPreset=mode;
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
  if (!source.valid || (!source.stereoMode.empty() && source.stereoMode!="mono"))
    return StreamHdrType::HDR_TYPE_COUNT;
  const auto frame = CServiceBroker::GetDataCacheCore().GetVideoSourceSideDataSnapshot();
  return frame ? frame->PrimaryType(source.hdrType) : source.hdrType;
}

bool CDVPlaybackModes::ConfigureProfile()
{
  const auto component=CServiceBroker::GetSettingsComponent();
  const auto settings=component ? component->GetSettings() : nullptr;
  auto* dialog=CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  if (!settings || !dialog) return false;
  auto preferences=DVBRIDGE::FrameOutputSettings();
  {
    std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
    DVBRIDGE::ReadDefaultOutputSelectors().Apply(preferences);
  }
  const bool expert=preferences.output==DVBRIDGE::OutputMode::HDR10 && preferences.method==1;
  const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  std::string peak=StringUtils::Format("{:g}",expert?preferences.expertPeak:preferences.peak);
  if (expert ? !CGUIKeyboardFactory::ShowAndGetInput(peak,strings.Get(41030),false) :
               !CGUIDialogNumeric::ShowAndGetNumber(peak,strings.Get(40829))) return false;
  double value{};
  try
  {
    size_t length{};
    value=std::stod(peak,&length);
    if (length!=peak.size() || !std::isfinite(value) || value<(expert?50:0.000001) || value>10000) return false;
  }
  catch (const std::exception&) { return false; }
  dialog->Reset(); dialog->SetHeading(40836);
  for(int id : {40838,40839,40840}) dialog->Add(strings.Get(id));
  const int currentGamut=expert?preferences.expertGamut:preferences.gamut;
  dialog->SetSelected(currentGamut>0 ? currentGamut-1 : 1);
  dialog->Open();
  if (!dialog->IsConfirmed()) return false;
  const int gamut=dialog->GetSelectedItem()+1;
  auto profile=preferences;
  if(expert){profile.expertPeak=value;profile.expertGamut=gamut;}
  else{profile.peak=value;profile.gamut=gamut;}
  if (!(expert?profile.ExpertProfileValid():profile.ProfileValid())) return false;
  {
    std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
    const char* peakKey=expert?"dvbridge.expertpeak":"dvbridge.tvpeak";
    const char* gamutKey=expert?"dvbridge.expertgamut":"dvbridge.tvgamut";
    if (!settings->SetNumber(peakKey,value) || !settings->SetInt(gamutKey,gamut))
    {
      settings->SetNumber(peakKey,expert?preferences.expertPeak:preferences.peak);
      settings->SetInt(gamutKey,currentGamut);
      return false;
    }
  }
  settings->Save();
  return true;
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
bool ApplyLivePlaybackChoice(StreamHdrType nativeSource, uint64_t generation,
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
                                     *circuit == CurveCircuit::DvToLldv ||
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
    if (lldvFormat)
      active.lldvFormat = lldvFormat->preference;
  }
  else
  {
    DVBRIDGE::CancelCurveSwitch();
    if (CB1::ToneCurves::AdaptivePresetLab && choice.adaptive)
      active.AdaptiveFor(nativeSource == StreamHdrType::HDR_TYPE_DOLBYVISION) = true;
  }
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
    active.output = static_cast<DVBRIDGE::OutputMode>(output);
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
      const bool curveAvailable = circuit && (CurveCircuitAvailable(*circuit) || adaptiveAvailable(*circuit));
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
          item.SetProperty("CB1.HasCurves", known);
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
                                      active && presented.output.flags ? "FF65E18D" : "FFF2F5F6");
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
          (!settingsMenu && !curve && circuit == CurveCircuit::DvToLldv))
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
          (*circuit == CurveCircuit::DvToLldv || *circuit == CurveCircuit::DvToHdr10Calibrated);
      if (circuit && ((curve && (curve->id || boundTarget)) ||
          (!settingsMenu && *circuit == CurveCircuit::DvToLldv && !lldvFormat)))
      {
        auto preferences = DVBRIDGE::FrameOutputSettings();
        if (lldvFormat)
          preferences.lldvFormat = lldvFormat->preference;
        const bool currentLldv = *circuit == CurveCircuit::DvToLldv && !lldvFormat &&
            CircuitPresented(*circuit,cache.GetVideoProcessingInfo());
        selectedTarget = ReadCurveTarget(*circuit,preferences,currentLldv);
        if (curve && boundTarget && curve->target != selectedTarget)
        {
          failureLabel=42705;
          return false;
        }
        if (*circuit == CurveCircuit::DvToLldv &&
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
        if (*circuit == CurveCircuit::DvToLldv)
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
               settings->SetInt("dvbridge.hdr10method",choice.method) &&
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
          if (!CB1::ToneCurves::CurveMenuCurrent(generation, cache.GetVideoProcessingGeneration()))
            return false;
          if (!ApplyLivePlaybackChoice(nativeSource, generation, choice, circuit, output, adaptive,
                                       curve, lldvFormat, selectedTarget, reprime))
            return true;
        }
      }
      if (settingsMenu) settings->Save();
      if (reprime)
        ReprimePlaybackChoice();
      if (!settingsMenu)
        DVBRIDGE::FrameOutputSettings(hdr10PlusSource, hlgSource);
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
  dialog->SetProperty("CB1.LldvDetailNote", gamutNote);
  dialog->SetProperty("CB1.LldvDetails", details);
  dialog->SetProperty("CB1.LldvDetailLabels", labels);
  dialog->SetProperty("CB1.LldvDetailValues", values);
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
        {"lldv",circuit == CurveCircuit::DvToLldv},{"route",static_cast<int>(route)},
        {"circuit",signature ? signature->key : ""},
        {"legacy",choice.adaptive},{"profileSwitch",managedProfile}});
    if (apply && request["value"] == choice.label)
    {
      requested = &choice;
      available = enabled;
    }
  }

  std::optional<LldvMenuChoice> lldv;
  if (family == CurveSource::Dv)
  {
    const auto status = ReadLldvConnector();
    for (int i = 0; i <= static_cast<int>(LldvFormat::Y444_12); ++i)
    {
      const auto fmt = static_cast<LldvFormat>(i);
      const int pref = LldvMenuPreference(status, fmt, false);
      const auto resolved = ResolveLldvTransport(status, pref, false);
      const auto& t = resolved.transport;
      const std::array<uint64_t,3> token{t.connectorId,t.edidGeneration,LldvTransportBit(t)};
      response["formats"].push_back({{"value",pref},{"label",strings.Get(pref == LLDV_PACKED_422_12 ?
          41342 : LldvFormatLabel(fmt, pref == LLDV_FORCE_422_10))},{"enabled",!resolved.unavailable},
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
  if ((circuit == CurveCircuit::DvToLldv && !lldv) ||
      (circuit != CurveCircuit::DvToLldv && request.contains("format")))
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
    ApplyLivePlaybackChoice(source, generation, *requested, circuit, output, adaptive, {}, lldv, {}, next.reprime);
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
  if (next.reprime) ReprimePlaybackChoice();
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
      !active || prefs.output != OutputMode::PlayerLed);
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
  const auto circuit = VisibleCurve(ActiveCurveCircuit(SourceType(),*prefs));
  if (!circuit || !generation || video.informationGeneration != generation ||
      !video.output.stream || !video.output.picture || !video.output.revision ||
      video.output.selectionRevision != prefs->revision || !CircuitPresented(*circuit,video))
    return unavailable("awaiting-physical-receipt");
  const auto target = ReadCurveTarget(*circuit,*prefs,true);
  const auto route = Describe(*circuit)->route;
  if (!ValidTarget(route,target.peak) ||
      (*circuit == CurveCircuit::DvToLldv && !CB1::Processing::LldvTargetPresented(target,video.output)) ||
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

constexpr StudioSetting STUDIO_SETTINGS[] = {
    {"dolby","dvbridge.outputtransport","next"},
    {"dolby","dvbridge.disablel2","live"}, {"dolby","dvbridge.cmv40","live"},
    {"dolby","dvbridge.cmv40trigger","live"}, {"dolby","dvbridge.cmv40headroom","live"},
    {"dolby","dvbridge.masteroutput","live"}, {"dolby","dvbridge.felupscaling","live"},
    {"defaults","dvbridge.legacycircuits","next"},
    {"defaults","dvbridge.hybridsource","next"},
    {"targets","dvbridge.sdrpreset","live"}, {"targets","dvbridge.sdrpeak","live"},
    {"targets","dvbridge.sdrgamma","live"}, {"targets","dvbridge.sdrblack","live"},
    {"targets","dvbridge.curvehdrpeak","live"}, {"targets","dvbridge.expertpeak","live"},
    {"targets","dvbridge.expertblack","live"}, {"targets","dvbridge.expertblackcustom","live"},
    {"targets","dvbridge.expertgamut","live"}, {"targets","dvbridge.tvpeak","live"},
    {"targets","dvbridge.tvgamut","live"},
    {"upscaling",KODI::VIDEO::UPSCALER::RULE,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::AT_LEAST_1080P,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::BELOW_1080P,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::AT_MOST_30_FPS,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::ABOVE_30_FPS,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::FOLDER_PATH,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::FOLDER_FILTER,"next"},
    {"upscaling",KODI::VIDEO::UPSCALER::DEFAULT_FILTER,"next"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE,"live"},
    {"outputs",CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,"live"},
    {"outputs",CSettings::SETTING_VIDEOSCREEN_MONITOR,"display"},
    {"outputs",CSettings::SETTING_VIDEOSCREEN_RESOLUTION,"display"},
    {"outputs",CSettings::SETTING_VIDEOSCREEN_SCREENMODE,"display"},
    {"video","subtitles.bitmapauthoring","live"}, {"video","subtitles.bitmapplacement","live"},
    {"video","subtitles.bitmapoffset","live"}, {"video","subtitles.bitmapzoom","live"},
    {"video","subtitles.bitmapsdrbrightness","live"}, {"video","subtitles.bitmapsdrsaturation","live"},
    {"video","subtitles.bitmaphdrbrightness","live"}, {"video","subtitles.bitmaphdrsaturation","live"},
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

StudioJson SDRGamutItem(const CSettings& settings,const std::string& blocked)
{
  const StudioSetting entry{"targets","dvbridge.sdrgamutvalue","live"};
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
  const StudioSetting entry{"targets","dvbridge.lldvformatvalue","transport"};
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
  for (int id=0;id<=LLDV_PACKED_422_12;++id)
  {
    const int reason=LldvUnavailableLabel(status,id,allowModeSwitch);
    const auto resolved=ResolveLldvTransport(status,id,allowModeSwitch);
    const bool autoReset=id==0 && status.active==LldvFormat::Auto;
    const bool available=autoReset || (!reason && !resolved.unavailable && resolved.transport.connectorId);
    const bool forced=id==LLDV_FORCE_422_10 || resolved.transport.forced;
    const bool experimental=id==LLDV_PACKED_422_12 || resolved.transport.experimentalPacked12;
    auto option=ChoiceOption(id,StudioStrings().Get(experimental ? 41342 :
        LldvFormatLabel(LldvFormatPreference(id),forced)),available,
        reason ? StudioStrings().Get(reason) : std::string{});
    option["forced"]=forced;option["experimental"]=experimental;
    row["options"].push_back(std::move(option));
  }
  return row;
}

std::string SettingsContext(int profile,const DVBRIDGE::LldvConnectorStatus& display)
{
  return std::to_string(profile)+":"+std::to_string(display.connectorId)+":"+
      std::to_string(display.edidGeneration);
}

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
  const bool activeLldv=playing && (!active || active->output==DVBRIDGE::OutputMode::PlayerLed);
  StudioJson groups=StudioJson::array();
  const std::pair<const char*,const char*> definitions[]={
      {"dolby","Dolby Vision"},{"defaults","Default playback"},{"targets","Default conversion"},
      {"upscaling","Upscalers"},{"outputs","Audio and video outputs"},
      {"video","Video and subtitles"},{"general","Behavior and diagnostics"}};
  for (const auto& [key,label]:definitions)
  {
    StudioJson items=StudioJson::array();
    const auto add=[&](StudioJson row){if (!row.is_null()) items.push_back(std::move(row));};
    if (std::string_view(key)=="defaults")
      for (const auto& entry:STUDIO_DEFAULTS) add(DefaultItem(settings,entry,blocked,defaults));
    for (const auto& entry:STUDIO_SETTINGS)
      if (std::string_view(entry.group)==key)
      {
        const bool displaySetting = std::string_view(entry.scope)=="display";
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
      }
    if (std::string_view(key)=="targets")
    {
      add(SDRGamutItem(settings,blocked));
      add(LldvFormatItem(settings,blocked,activeLldv,display));
    }
    groups.push_back({{"key",key},{"label",label},{"items",std::move(items)}});
  }
  return {{"version",1},{"ok",true},{"context",context},{"groups",std::move(groups)}};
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
  const auto snapshot=SettingsRead(*settings,context,display);
  StudioJson item;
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
  if (!ValidSettingValue(item,value)) return StudioSettingError("invalid-value");
  const bool folderPath=id==KODI::VIDEO::UPSCALER::FOLDER_PATH;
  const auto previousFolder=folderPath ? settings->GetString(id) : std::string{};
  if (folderPath)
  {
    const auto clean=KODI::VIDEO::UPSCALER::FolderPathForSettings(value.get<std::string>());
    if (!clean) return StudioSettingError("invalid-value");
    value=*clean;
  }
  if (id=="dvbridge.expertpeak" && value.get<double>()!=0 && value.get<double>()<50)
    return StudioSettingError("invalid-value");
  std::vector<SettingWrite> writes;
  std::vector<std::string> companions;
  std::mutex* composite=nullptr;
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
      if (id=="dvbridge.expertblack")
        companions={"dvbridge.expertblackcustom","dvbridge.expertblackcustomset"};
      else if (id=="dvbridge.expertblackcustom")
        companions={"dvbridge.expertblackcustomset"};
      else if (id=="dvbridge.legacycircuits")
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
  if (item["scope"]=="display")
  {
    const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (player && player->IsPlayingVideo())
      return StudioSettingError("stop-playback-to-change-display");
  }
  if (id=="sdr.gamut" && value==1 && SDRBT2020Unavailable())
    return StudioSettingError("gamut-unavailable");
  if (id=="lldv.format")
  {
    using namespace DVBRIDGE;
    const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    const bool playing=player && player->IsPlayingVideo();
    const auto active=playing ? InspectOutputSettings() : std::nullopt;
    if (playing && (!active || active->output==OutputMode::PlayerLed))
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

void CDVPlaybackModes::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting && setting->GetId()=="dvbridge.configureprofile") ConfigureProfile();
  else if (setting && setting->GetId()=="dvbridge.playback") ShowMenu(true);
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
