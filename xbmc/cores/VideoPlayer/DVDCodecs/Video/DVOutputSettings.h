/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/CB1LegacyCircuits.h"
#include "cores/VideoPlayer/CB1StudioLiveEdit.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "DVMetadataBuffer.h"
#include "DVOutputTransport.h"
#include "utils/DVBridgeEdid.h"
#include "utils/DVBridgeLldv.h"
#include "utils/SDROutputGamut.h"
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#ifdef HAVE_DVBRIDGE
#include "dvbridge_policy.h"
#include "cb1_cmv40.h"
#endif

namespace DVBRIDGE
{
enum class HDR10SourceMode : int
{
  Native = 0, ReferenceDV = 1, EnhancedDV = 2, HDR10PlusDV = 3, SDR = 4, HDR10PlusPassthrough = 5,
  CurveSDR = 6, CurveHDR10 = 7, PlayerLed = HDR10_LLDV, HDR10PlusPlayerLed = HDR10PLUS_LLDV
};

enum class HLGSourceMode : int { Native = 0, ReferenceDV = 1, SDR = 2,
  CurveSDR = 6, CurveHDR10 = 7, PlayerLed = HLG_LLDV };
enum class SDRSourceMode : int { Native = 0, HDR10 = 1, DolbyVision = 2, CurveHDR10 = 7, PlayerLed = SDR_LLDV };

// Decoder ingress sees the last complete frame-boundary preference snapshot.
// Legacy behavior until Kodi loads its profile settings. The persisted fresh
// install default is Off; the callback below replaces this startup value.
inline std::atomic_bool processingTweaksEnabled{true};
inline bool ProcessingTweaksEnabled(){return processingTweaksEnabled.load(std::memory_order_relaxed);}
template<typename T> inline T EffectiveProcessingValue(T stored,T neutral)
{
  return ProcessingTweaksEnabled() ? stored : neutral;
}
inline std::atomic<OutputMode> playbackMode{OutputMode::Standard};
inline std::atomic<HDR10SourceMode> hdr10PlaybackMode{HDR10SourceMode::Native};
inline std::atomic<HDR10SourceMode> hdr10PlusPlaybackMode{HDR10SourceMode::Native};
inline std::atomic<HDR10SourceMode> hlgPlaybackMode{HDR10SourceMode::Native};

#ifdef HAVE_DVBRIDGE
inline int PolicyCode(const dvbridge_policy& policy)
{
  if (policy.mode==DVBRIDGE_MODE_REFERENCE_COMPACT) return 1;
  if (policy.mode==DVBRIDGE_MODE_PLAYER_LED) return 9;
  if (policy.mode==DVBRIDGE_MODE_SDR) return 8;
  if (policy.mode==DVBRIDGE_MODE_HDR10PLUS) return 7;
  return policy.mode==DVBRIDGE_MODE_ENHANCED_DV && policy.adaptive!=DVBRIDGE_ADAPTIVE_A ? 6 : int(policy.mode);
}
#endif

// Slots mirror the stable circuit IDs in CB1ToneCurveLibrary.h.
inline constexpr size_t CURVE_CIRCUIT_COUNT = 28;
using CurveChoices = std::array<uint64_t, CURVE_CIRCUIT_COUNT>;

struct FixedTonePeak
{
  enum class Source { Fallback, ContentLight, Mastering };
  float nits{10000};
  Source source{Source::Fallback};
  float AnalyzerReference(bool sdr) const
  {
    if (sdr)
      return 100.0f;
    // MaxCLL and the tone mapper's fallback are not mastering display metadata.
    return source == Source::Mastering ? nits : 0.0f;
  }
  bool operator==(const FixedTonePeak&) const = default;
};

inline FixedTonePeak ResolveFixedTonePeak(double maxCLL, double mastering)
{
  if (mastering >= 1 && mastering <= 10000)
    return {static_cast<float>(mastering), FixedTonePeak::Source::Mastering};
  if (maxCLL > 0 && maxCLL <= 10000)
    return {static_cast<float>(maxCLL), FixedTonePeak::Source::ContentLight};
  return {};
}

struct OutputPreferences
{
  CurveChoices curveChoices{};
  FixedTonePeak fixedTonePeak{};
  CB1::Studio::FrameDraft studioDraft;
  bool processingTweaks{true};
  OutputMode output{OutputMode::Standard};
  OutputTransport transport{OutputTransport::Auto};
  HDR10SourceMode hdr10Source{HDR10SourceMode::Native};
  HDR10SourceMode hdr10PlusSource{HDR10SourceMode::Native};
  HLGSourceMode hlgSource{HLGSourceMode::Native};
  SDRSourceMode sdrSource{SDRSourceMode::Native};
  double curveHdrPeak{1000};
  int sdrPreset{0};
  KODI::UTILS::SDROutputGamut sdrGamut{KODI::UTILS::SDROutputGamut::Auto};
  double sdrPeak{100}, sdrGamma{2.4}, sdrBlack{0};
  int method{0}, panel{0}, gamut{0};
  double peak{0};
  double expertPeak{}, expertBlack{};
  int expertGamut{};
  // Stored HDR display calibration. LLDV normally uses the Dolby Vision EDID.
  DisplayTarget displayTarget{};
  bool useTVProfileForLldv{};
  DisplayTarget ManualLldvTarget() const
  {
    return useTVProfileForLldv && displayTarget.Valid() ? displayTarget : DisplayTarget{};
  }
  bool hdr10Reference42210{};
  bool hdr10Reference42212{};
  bool hdr10Reference44412{};
  int lldvFormat{};
  bool hdr10TransportFallback{};
  bool optimizedDV{true};
  bool masterIPT{false};
  bool disableL2Trims{false};
  int l5Policy{0}; // TV-led offsets: preserve, clear with subtitles, always clear
  int cmv40Mode{}, cmv40Trigger{}, cmv40Headroom{20};
  int felUpscaling{0};
  bool processingOptimizations{false};
  uint64_t revision{1};

  bool ProfileValid() const
  {
    return std::isfinite(peak) && peak > 0 && peak <= 10000 &&
        panel >= 0 && panel <= 2 && gamut >= 1 && gamut <= 3;
  }

  bool ExpertProfileValid() const
  {
    return std::isfinite(expertPeak) && expertPeak>=50 && expertPeak<=10000 &&
        std::isfinite(expertBlack) && expertBlack>=0 && expertBlack<=0.5 &&
        expertGamut>=1 && expertGamut<=3;
  }

  HDR10SourceMode HLGMode() const
  {
    switch (hlgSource)
    {
      case HLGSourceMode::PlayerLed: return HDR10SourceMode::PlayerLed;
      case HLGSourceMode::ReferenceDV: return HDR10SourceMode::ReferenceDV;
      case HLGSourceMode::SDR: return HDR10SourceMode::SDR;
      case HLGSourceMode::CurveSDR: return HDR10SourceMode::CurveSDR;
      case HLGSourceMode::CurveHDR10: return HDR10SourceMode::CurveHDR10;
      default: return HDR10SourceMode::Native;
    }
  }

  HDR10SourceMode HDR10Mode(bool hdr10Plus) const
  {
    if (!hdr10Plus)
      return hdr10Source;
    // Passthrough uses Kodi's native renderer. HDMI signalling uses the saved selector.
    return hdr10PlusSource == HDR10SourceMode::HDR10PlusPassthrough ?
        HDR10SourceMode::Native : hdr10PlusSource;
  }

  bool SameValues(const OutputPreferences& other) const
  {
    return output == other.output && transport == other.transport && hdr10TransportFallback == other.hdr10TransportFallback &&
        hdr10Source == other.hdr10Source &&
        hdr10PlusSource == other.hdr10PlusSource && hlgSource == other.hlgSource &&
        processingTweaks == other.processingTweaks && curveHdrPeak == other.curveHdrPeak &&
        curveChoices == other.curveChoices && fixedTonePeak == other.fixedTonePeak &&
        sdrSource == other.sdrSource && sdrPreset == other.sdrPreset && sdrGamut == other.sdrGamut &&
        std::bit_cast<uint64_t>(sdrPeak) == std::bit_cast<uint64_t>(other.sdrPeak) &&
        std::bit_cast<uint64_t>(sdrGamma) == std::bit_cast<uint64_t>(other.sdrGamma) &&
        std::bit_cast<uint64_t>(sdrBlack) == std::bit_cast<uint64_t>(other.sdrBlack) && method == other.method &&
        panel == other.panel && gamut == other.gamut && optimizedDV == other.optimizedDV &&
        masterIPT == other.masterIPT &&
        disableL2Trims == other.disableL2Trims && l5Policy == other.l5Policy &&
        cmv40Mode == other.cmv40Mode && cmv40Trigger == other.cmv40Trigger &&
        cmv40Headroom == other.cmv40Headroom &&
        felUpscaling == other.felUpscaling &&
        processingOptimizations == other.processingOptimizations &&
        ((output!=OutputMode::HDR10 || method!=1) ||
         (expertPeak == other.expertPeak && expertBlack == other.expertBlack && expertGamut == other.expertGamut)) &&
        displayTarget == other.displayTarget && useTVProfileForLldv == other.useTVProfileForLldv &&
        hdr10Reference42210 == other.hdr10Reference42210 &&
        hdr10Reference42212 == other.hdr10Reference42212 &&
        hdr10Reference44412 == other.hdr10Reference44412 &&
        (transport!=OutputTransport::LLDV || lldvFormat==other.lldvFormat) &&
        std::bit_cast<uint64_t>(peak) == std::bit_cast<uint64_t>(other.peak);
  }

#ifdef HAVE_DVBRIDGE
  bool ProfileValid(dvbridge_mode mode) const
  {
    if (mode==DVBRIDGE_MODE_SDR)
    {
      if (sdrPreset==0 || sdrPreset==1) return true;
      return sdrPreset==2 && std::isfinite(sdrPeak) && sdrPeak>=20 && sdrPeak<=500 &&
          std::isfinite(sdrGamma) && sdrGamma>=1.8 && sdrGamma<=2.8 &&
          std::isfinite(sdrBlack) && sdrBlack>=0 && sdrBlack<=5 && sdrBlack<sdrPeak;
    }
    return mode==DVBRIDGE_MODE_HDR10_EXPERT ? ExpertProfileValid() : ProfileValid();
  }
  bool L2TrimsDisabled(dvbridge_mode mode, bool hdr10AI = false) const
  {
    return disableL2Trims && !hdr10AI &&
        (mode == DVBRIDGE_MODE_STANDARD || dvbridge_mode_native_reference(mode) ||
         mode == DVBRIDGE_MODE_PLAYER_LED || mode == DVBRIDGE_MODE_HDR10_EXPERT);
  }
  cb1_cmv40_options CMv40Options(dvbridge_mode mode, bool hdr10AI = false) const
  {
    if (hdr10AI || (mode != DVBRIDGE_MODE_STANDARD && !dvbridge_mode_native_reference(mode) &&
                    mode != DVBRIDGE_MODE_PLAYER_LED && mode != DVBRIDGE_MODE_HDR10_EXPERT)) return {};
    return {static_cast<cb1_cmv40_mode>(cmv40Mode), static_cast<unsigned>(cmv40Trigger),
        static_cast<unsigned>(cmv40Headroom), peak};
  }
  dvbridge_gamut SDRGamut(bool sourceBT2020 = false) const
  {
    return KODI::UTILS::WantsSDRBT2020(sdrGamut, sourceBT2020) ?
        DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709;
  }

  dvbridge_policy Policy(bool sourceBT2020 = false) const
  {
    dvbridge_policy result{};
    result.revision = revision;
    result.sdr={static_cast<dvbridge_sdr_preset>(sdrPreset),sdrPeak,sdrGamma,sdrBlack,
        SDRGamut(sourceBT2020)};
    switch (output)
    {
      case OutputMode::PlayerLed: result.mode = DVBRIDGE_MODE_PLAYER_LED; break;
      case OutputMode::SDR: result.mode = DVBRIDGE_MODE_SDR; break;
      case OutputMode::Disabled: result.mode = DVBRIDGE_MODE_DISABLED; break;
      case OutputMode::Standard: result.mode = DVBRIDGE_MODE_REFERENCE_COMPACT; break;
      case OutputMode::EnhancedDV:
      case OutputMode::AdaptiveB:
        result.mode=DVBRIDGE_MODE_ENHANCED_DV;
        result.adaptive=DVBRIDGE_ADAPTIVE_B_FP16;
        break;
      case OutputMode::MasterReference:
        result.mode = DVBRIDGE_MODE_MASTER_REFERENCE; result.master_ipt = masterIPT; break;
      case OutputMode::HDR10:
        result.mode = method == 2 ? DVBRIDGE_MODE_HDR10PLUS :
            method == 1 ? DVBRIDGE_MODE_HDR10_EXPERT : DVBRIDGE_MODE_HDR10_BASIC;
        break;
    }
    // Basic/native paths never consume calibration. Keep invalid user values
    // in this snapshot, rather than silently completing the stored profile.
    if (result.mode == DVBRIDGE_MODE_HDR10_EXPERT)
    {
      result.tv={expertPeak,DVBRIDGE_PANEL_OLED,static_cast<dvbridge_gamut>(expertGamut)};
      result.expert_black_nits=expertBlack;
    }
    else if (result.mode == DVBRIDGE_MODE_ENHANCED_DV)
      result.tv = {peak, static_cast<dvbridge_panel>(panel), static_cast<dvbridge_gamut>(gamut)};
    return result;
  }
  dvbridge_policy SDRExpansionPolicy() const
  {
    dvbridge_policy result{};
    result.revision = revision;
    result.mode = sdrSource == SDRSourceMode::HDR10 ? DVBRIDGE_MODE_HDR10_BASIC :
        sdrSource == SDRSourceMode::DolbyVision ? DVBRIDGE_MODE_STANDARD :
        sdrSource == SDRSourceMode::PlayerLed ? DVBRIDGE_MODE_PLAYER_LED : DVBRIDGE_MODE_DISABLED;
    return result;
  }
  dvbridge_policy HDR10Policy(bool hdr10Plus = false) const
  {
    return HDR10PolicyFor(HDR10Mode(hdr10Plus));
  }
  dvbridge_policy HDR10PolicyFor(HDR10SourceMode source, bool sourceBT2020 = false) const
  {
    auto result = Policy(sourceBT2020);
    result.master_ipt=false;
    result.expert_black_nits=0;
    result.mode = source == HDR10SourceMode::ReferenceDV ||
        source == HDR10SourceMode::HDR10PlusDV ? DVBRIDGE_MODE_STANDARD :
        source == HDR10SourceMode::EnhancedDV ? DVBRIDGE_MODE_ENHANCED_DV :
        source == HDR10SourceMode::SDR ? DVBRIDGE_MODE_SDR :
        ConvertedPlayerLed(static_cast<int>(source)) ? DVBRIDGE_MODE_PLAYER_LED : DVBRIDGE_MODE_DISABLED;
    // Same scene expansion as Adaptive DV, with predicted rather than authored guidance.
    result.adaptive = result.mode == DVBRIDGE_MODE_ENHANCED_DV ?
        DVBRIDGE_ADAPTIVE_B_FP16 : DVBRIDGE_ADAPTIVE_A;
    result.tv = result.mode == DVBRIDGE_MODE_ENHANCED_DV ?
        dvbridge_tv_profile{peak,static_cast<dvbridge_panel>(panel),static_cast<dvbridge_gamut>(gamut)} : dvbridge_tv_profile{};
    return result;
  }
#endif
};

inline std::mutex& OutputSettingsMutex()
{
  static std::mutex mutex;
  return mutex;
}

// Protected by OutputSettingsMutex. The settings store remains the sole default owner.
struct OutputSelectors
{
  bool operator==(const OutputSelectors&) const = default;
  bool authoredAdaptive{}, generatedAdaptive{};
  bool& AdaptiveFor(bool authored) { return authored ? authoredAdaptive : generatedAdaptive; }
  CurveChoices curveChoices{};
  OutputMode output{OutputMode::Standard};
  OutputTransport transport{OutputTransport::Auto};
  int requestedTransport{};
  HDR10SourceMode hdr10Source{HDR10SourceMode::Native}, hdr10PlusSource{HDR10SourceMode::Native};
  HLGSourceMode hlgSource{HLGSourceMode::Native};
  SDRSourceMode sdrSource{SDRSourceMode::Native};
  int method{};
  bool hdr10TransportFallback{};
  bool playerLedStartup{};
  int lldvFormat{};
  void Apply(OutputPreferences& preferences) const
  {
    preferences.output=output;
    preferences.transport=transport;
    preferences.hdr10TransportFallback=hdr10TransportFallback;
    preferences.method=method;
    preferences.hdr10Source=hdr10Source;
    preferences.hdr10PlusSource=hdr10PlusSource;
    preferences.hlgSource=hlgSource;
    preferences.sdrSource=sdrSource;
    preferences.curveChoices=curveChoices;
    preferences.lldvFormat=lldvFormat;
  }
};
inline std::optional<OutputSelectors> activeOutputSelectors;
// File metadata survives rollback of trial output selections.
inline FixedTonePeak playbackTonePeak{};
inline std::atomic<uint64_t> fixedTonePeakToken{};
// Latest frame preference revision, protected with its selectors.
inline uint64_t frameOutputRevision{};
inline uint64_t generatedCurvePresentedRevision{};

// Volatile editor transaction, owned by the existing playback selector mutex.
// The baseline is separate from frame preferences; no remembered ID is replaced.
inline CB1::Studio::LiveEdit studioEdit;
inline OutputPreferences studioBaseline;
inline std::atomic<uint64_t> studioFrameRevision{};
inline std::atomic_bool studioWakeRequested{};
inline std::array<uint64_t,3> studioLldvTarget{};
inline uint64_t studioOwnerEpoch{1}, studioBaselineStoreEpoch{};
inline std::atomic<uint64_t> studioStoreEpoch{1};

inline void SupersedeStudioEdit()
{
  // Caller holds OutputSettingsMutex.
  ++studioOwnerEpoch;
  studioEdit.Obsolete();
}

inline void SetStudioLiveAccess(bool allowed)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (studioEdit.SetAccess(allowed))
  {
    ++studioOwnerEpoch;
    studioWakeRequested.store(true,std::memory_order_relaxed);
  }
}

inline void CancelStudioLiveEdit()
{
  std::lock_guard lock(OutputSettingsMutex());
  if (studioEdit.Active())
  {
    SupersedeStudioEdit();
    studioWakeRequested.store(true,std::memory_order_relaxed);
  }
}

inline bool StudioDraftMatches(uint64_t generation, uint64_t selection, uint64_t draftRevision)
{
  if (!selection || studioFrameRevision.load(std::memory_order_relaxed) != selection)
    return false;
  std::lock_guard lock(OutputSettingsMutex());
  const auto frame = studioEdit.Frame();
  return frame.profile && !frame.neutral && studioEdit.generation == generation &&
      frame.revision == selection && frame.revision == draftRevision &&
      studioBaselineStoreEpoch == studioStoreEpoch.load(std::memory_order_relaxed) &&
      studioEdit.Check(studioOwnerEpoch, generation, CB1::Studio::LiveEdit::Clock::now());
}

enum class CurveRecipe { Unspecified, AuthoredReference, AuthoredAdaptive, GeneratedReference, GeneratedAdaptive };
#ifdef HAVE_DVBRIDGE
inline CurveRecipe PreparedCurveRecipe(const dvbridge_policy& policy, bool generated)
{
  if (policy.mode == DVBRIDGE_MODE_STANDARD && generated)
    return CurveRecipe::GeneratedReference;
  if (policy.mode == DVBRIDGE_MODE_REFERENCE_COMPACT && !generated)
    return CurveRecipe::AuthoredReference;
  if (policy.mode == DVBRIDGE_MODE_ENHANCED_DV && policy.adaptive == DVBRIDGE_ADAPTIVE_B_FP16)
    return generated ? CurveRecipe::GeneratedAdaptive : CurveRecipe::AuthoredAdaptive;
  return CurveRecipe::Unspecified;
}
#endif
struct PendingCurveSwitch
{
  OutputSelectors previous;
  uint64_t generation{};
  uint64_t revision{};
  uint64_t curveId{}, profileRevision{};
  bool saveLldvFormat{};
  bool allowInheritedCurveRefusal{};
  uint64_t enhancementSerial{};
  bool enhancementRequested{};
  std::chrono::steady_clock::time_point enhancementDeadline{};
  uint32_t lldvConnector{};
  uint64_t lldvEdid{};
  unsigned lldvTransport{};
  CurveRecipe recipe{};
#ifdef CB1_HAS_HDR10_AI
  uint64_t previousRevision{};
  bool generatedProbation{};
#endif
};
inline std::optional<PendingCurveSwitch> pendingCurveSwitch;
inline std::atomic<uint64_t> curveSwitchReceipt{0};
inline std::optional<int> confirmedLldvDefault;

// The caller holds OutputSettingsMutex when a new default supersedes a deferred write.
inline void CancelLldvDefaultSave()
{
  confirmedLldvDefault.reset();
  if (pendingCurveSwitch)
    pendingCurveSwitch->saveLldvFormat = false;
}

inline uint64_t DVEnhancementReprimeRevision(uint64_t generation)
{
  if (!curveSwitchReceipt.load(std::memory_order_relaxed))
    return 0;
  std::lock_guard lock(OutputSettingsMutex());
  return pendingCurveSwitch && pendingCurveSwitch->enhancementSerial &&
      pendingCurveSwitch->generation == generation ? pendingCurveSwitch->revision : 0;
}

inline bool AwaitingCurveSwitch(uint64_t revision)
{
  return revision && curveSwitchReceipt.load(std::memory_order_relaxed) == revision;
}

// The caller owns OutputSettingsMutex.
inline void ReleaseCurveSwitch()
{
  pendingCurveSwitch.reset();
  curveSwitchReceipt.store(0, std::memory_order_relaxed);
}

#ifdef CB1_HAS_HDR10_AI
inline void ResetGeneratedProbation();
inline void CancelDeferredGuidedCurve();
#endif

inline void CancelCurveSwitch()
{
#ifdef CB1_HAS_HDR10_AI
  ResetGeneratedProbation();
#endif
  ReleaseCurveSwitch();
}

inline void SetProcessingTweaksEnabled(bool enabled)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (processingTweaksEnabled.exchange(enabled,std::memory_order_relaxed)==enabled)
    return;
  SupersedeStudioEdit();
  // An unconfirmed switch cannot become the remembered state merely because
  // the user bypassed the processing layer.
  if (pendingCurveSwitch) activeOutputSelectors=pendingCurveSwitch->previous;
  CancelCurveSwitch();
  frameOutputRevision=0;
}

inline void ArmCurveSwitch(uint64_t revision)
{
  pendingCurveSwitch->revision = revision;
  curveSwitchReceipt.store(revision, std::memory_order_relaxed);
}

// The caller is already changing the selection under OutputSettingsMutex.
inline void BeginCurveSwitch(uint64_t generation, uint64_t curveId = 0,
                             uint64_t profileRevision = 0, bool saveLldvFormat = false,
                             uint32_t lldvConnector = 0, uint64_t lldvEdid = 0,
                             bool allowInheritedCurveRefusal = false,
                             CurveRecipe recipe = CurveRecipe::Unspecified,
                             unsigned lldvTransport = 0)
{
  if (!activeOutputSelectors || !generation)
    return;
  SupersedeStudioEdit();
#ifdef CB1_HAS_HDR10_AI
  CancelDeferredGuidedCurve();
#endif
  if (!pendingCurveSwitch)
  {
    pendingCurveSwitch = PendingCurveSwitch{*activeOutputSelectors, generation};
#ifdef CB1_HAS_HDR10_AI
    pendingCurveSwitch->previousRevision = frameOutputRevision;
#endif
  }
#ifdef CB1_HAS_HDR10_AI
  pendingCurveSwitch->generatedProbation = false;
#endif
  pendingCurveSwitch->generation = generation;
  pendingCurveSwitch->enhancementSerial = 0;
  pendingCurveSwitch->enhancementRequested = false;
  pendingCurveSwitch->lldvConnector = lldvConnector;
  pendingCurveSwitch->lldvEdid = lldvEdid;
  pendingCurveSwitch->lldvTransport = lldvTransport;
  pendingCurveSwitch->curveId = curveId;
  pendingCurveSwitch->profileRevision = profileRevision;
  pendingCurveSwitch->saveLldvFormat = saveLldvFormat;
  pendingCurveSwitch->allowInheritedCurveRefusal = allowInheritedCurveRefusal;
  pendingCurveSwitch->recipe = recipe;
  ArmCurveSwitch(0);
}

#ifdef CB1_HAS_HDR10_AI
struct GeneratedCurveSelection
{
  uint64_t generation{}, revision{}, stream{}, sourceRevision{};
  size_t circuit{};
  uint64_t profile{}, profileRevision{};
  bool operator==(const GeneratedCurveSelection&) const = default;
};

enum class GeneratedPageAction { Ignored, Observed, Provisional, Restored };
enum class GeneratedVerdict { Stale, Admitted, Recovering, Failed };

struct GeneratedCurveTrial
{
  GeneratedCurveSelection candidate;
  OutputSelectors previous;
  uint64_t previousProfileRevision{};
  bool presented{}, admitted{}, restoring{};
};

// Protected by OutputSettingsMutex. The last qualified selection survives a provisional page.
inline uint64_t generatedOpeningRevision{};
inline bool generatedOpening{};
inline std::optional<GeneratedCurveSelection> lastGeneratedPage;
inline std::optional<GeneratedCurveTrial> generatedTrial;

struct DeferredGuidedCurve
{
  uint64_t token, expires;
  GeneratedCurveSelection previous;
  uint64_t profile, profileRevision;
  OutputSelectors selectors;
};

inline std::optional<DeferredGuidedCurve> deferredGuidedCurve;
inline std::atomic<bool> guidedCurveRequested{false};

inline uint64_t GuidedRequestNow()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

// The caller holds OutputSettingsMutex. A queued request has no display revision yet.
inline void CancelDeferredGuidedCurve()
{
  deferredGuidedCurve.reset();
  guidedCurveRequested.store(false, std::memory_order_relaxed);
}

inline void ResetGeneratedProbation()
{
  CancelDeferredGuidedCurve();
  generatedOpeningRevision = 0;
  generatedOpening = false;
  lastGeneratedPage.reset();
  generatedTrial.reset();
}

inline bool GeneratedSelectionCurrent(const GeneratedCurveSelection& frame)
{
  return frame.generation && frame.generation == CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration() &&
      frame.stream && frame.sourceRevision && frame.revision && frame.revision == frameOutputRevision &&
      activeOutputSelectors &&
      ((frame.circuit == 17 && activeOutputSelectors->hdr10Source == HDR10SourceMode::ReferenceDV) ||
       (frame.circuit == 19 && activeOutputSelectors->hdr10PlusSource == HDR10SourceMode::HDR10PlusDV)) &&
      activeOutputSelectors->curveChoices[frame.circuit] == frame.profile &&
      (!pendingCurveSwitch || pendingCurveSwitch->revision == frame.revision);
}

// Called under OutputSettingsMutex for an explicit change within the live guided circuit.
inline bool DeferGuidedCurve(uint64_t generation, uint64_t profile, uint64_t profileRevision)
{
  constexpr size_t guidedCircuit = 19;
  if (pendingCurveSwitch || !profile || !profileRevision || !lastGeneratedPage ||
      lastGeneratedPage->generation != generation || lastGeneratedPage->circuit != guidedCircuit ||
      lastGeneratedPage->profile || lastGeneratedPage->profileRevision ||
      !GeneratedSelectionCurrent(*lastGeneratedPage))
    return false;

  const uint64_t now = GuidedRequestNow();
  if (deferredGuidedCurve && now < deferredGuidedCurve->expires && deferredGuidedCurve->previous == *lastGeneratedPage &&
      deferredGuidedCurve->selectors == *activeOutputSelectors &&
      deferredGuidedCurve->profile == profile && deferredGuidedCurve->profileRevision == profileRevision)
    return true;
  static uint64_t nextToken{};
  deferredGuidedCurve = {++nextToken, now + 2000000000, *lastGeneratedPage, profile, profileRevision, *activeOutputSelectors};
  guidedCurveRequested.store(true, std::memory_order_relaxed);
  return true;
}

inline bool DeferredGuidedCurveCurrent()
{
  if (deferredGuidedCurve && GuidedRequestNow() < deferredGuidedCurve->expires &&
      !pendingCurveSwitch && lastGeneratedPage == deferredGuidedCurve->previous &&
      GeneratedSelectionCurrent(deferredGuidedCurve->previous) &&
      *activeOutputSelectors == deferredGuidedCurve->selectors)
    return true;
  CancelDeferredGuidedCurve();
  return false;
}

inline std::optional<DeferredGuidedCurve> GetDeferredGuidedCurve()
{
  if (!guidedCurveRequested.load(std::memory_order_relaxed)) return {};
  std::lock_guard lock(OutputSettingsMutex());
  return DeferredGuidedCurveCurrent() ? deferredGuidedCurve : std::nullopt;
}

inline bool FinishDeferredGuidedCurve(uint64_t token, bool promote)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!deferredGuidedCurve || deferredGuidedCurve->token != token || !DeferredGuidedCurveCurrent())
    return false;
  const auto request = *deferredGuidedCurve;
  CancelDeferredGuidedCurve();
  if (promote)
  {
    BeginCurveSwitch(request.previous.generation, request.profile, request.profileRevision);
    activeOutputSelectors->curveChoices[request.previous.circuit] = request.profile;
  }
  return true;
}

inline bool GeneratedRestoreMatches(const GeneratedCurveSelection& frame)
{
  if (!generatedTrial || !generatedTrial->restoring || !pendingCurveSwitch ||
      !pendingCurveSwitch->generatedProbation)
    return false;
  const auto& failed = generatedTrial->candidate;
  return failed.stream == frame.stream && failed.circuit == frame.circuit &&
      (frame.generation > failed.generation ||
       (frame.generation == failed.generation && frame.sourceRevision == failed.sourceRevision)) &&
      pendingCurveSwitch->curveId == frame.profile &&
      pendingCurveSwitch->profileRevision == frame.profileRevision;
}

inline void ArmGeneratedProbation(const GeneratedCurveSelection& frame)
{
  auto& trial = *generatedTrial;
  if (!pendingCurveSwitch)
  {
    BeginCurveSwitch(frame.generation,frame.profile,frame.profileRevision,false,0,0,false,
                     frame.circuit == 19 ? CurveRecipe::Unspecified : CurveRecipe::GeneratedReference);
    pendingCurveSwitch->previous = trial.previous;
    ArmCurveSwitch(frame.revision);
  }
  pendingCurveSwitch->generation = frame.generation;
  pendingCurveSwitch->generatedProbation = true;
}

inline bool BeginGeneratedProbation(const GeneratedCurveSelection& frame, bool newSegment)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!frame.profile || !frame.profileRevision || !GeneratedSelectionCurrent(frame))
    return false;
  if (GeneratedRestoreMatches(frame)) return true;
  if (generatedTrial && !generatedTrial->restoring)
  {
    auto& trial = *generatedTrial;
    const auto& prior = trial.candidate;
    if (prior == frame && !newSegment) return true;
    if (prior == frame ||
        (prior.stream == frame.stream && prior.revision == frame.revision &&
         prior.circuit == frame.circuit && prior.profile == frame.profile &&
         prior.profileRevision == frame.profileRevision && frame.generation > prior.generation))
    {
      trial.candidate = frame;
      trial.presented = trial.admitted = false;
      ArmGeneratedProbation(frame);
      return true;
    }
  }
  auto previous = *activeOutputSelectors;
  uint64_t previousProfileRevision = 0;
  if (pendingCurveSwitch)
  {
    const auto& pending = *pendingCurveSwitch;
    if (pending.generatedProbation || !lastGeneratedPage ||
        pending.curveId != frame.profile || (pending.profileRevision && pending.profileRevision != frame.profileRevision))
      return false;
    const auto& last = *lastGeneratedPage;
    previous.curveChoices[frame.circuit] = last.profile;
    if (last.generation != frame.generation || last.stream != frame.stream ||
        last.sourceRevision != frame.sourceRevision || last.circuit != frame.circuit ||
        last.revision != pending.previousRevision || previous != pending.previous)
      return false;
    previousProfileRevision = last.profileRevision;
  }
  else
  {
    if (frame.revision != generatedOpeningRevision) return false;
    previous.curveChoices[frame.circuit] = 0;
  }
  generatedTrial = GeneratedCurveTrial{frame,previous,previousProfileRevision};
  ArmGeneratedProbation(frame);
  return true;
}

inline bool GeneratedProbationAsync(const GeneratedCurveSelection& frame, bool admitted = false)
{
  std::lock_guard lock(OutputSettingsMutex());
  return generatedTrial && generatedTrial->admitted == admitted && !generatedTrial->restoring &&
      generatedTrial->presented && generatedTrial->candidate == frame && GeneratedSelectionCurrent(frame);
}

inline bool GeneratedRecoveryPending(uint64_t generation, uint64_t revision)
{
  std::lock_guard lock(OutputSettingsMutex());
  return generatedTrial && generatedTrial->restoring && pendingCurveSwitch &&
      pendingCurveSwitch->generatedProbation && revision && pendingCurveSwitch->revision == revision &&
      generation == CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration();
}

inline bool GeneratedCurveSelectionConfirmed(uint64_t generation, size_t circuit,
                                            uint64_t profile, uint64_t profileRevision)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!generatedTrial || !pendingCurveSwitch || !pendingCurveSwitch->generatedProbation ||
      generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
    return true;
  const auto& trial = *generatedTrial;
  const auto& candidate = trial.candidate;
  if (candidate.circuit != circuit) return true;
  if (candidate.profile == profile && candidate.profileRevision == profileRevision) return false;
  return !trial.restoring || trial.previous.curveChoices[circuit] != profile ||
      trial.previousProfileRevision != profileRevision;
}

inline GeneratedPageAction RecordGeneratedPage(const GeneratedCurveSelection& frame)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!GeneratedSelectionCurrent(frame)) return GeneratedPageAction::Ignored;
  if (pendingCurveSwitch && pendingCurveSwitch->generatedProbation)
  {
    if (GeneratedRestoreMatches(frame))
    {
      lastGeneratedPage = frame;
      if (frame.profile)
      {
        generatedTrial->candidate = frame;
        generatedTrial->presented = generatedTrial->admitted = true;
        generatedTrial->restoring = false;
      }
      else
        generatedTrial.reset();
      ReleaseCurveSwitch();
      return GeneratedPageAction::Restored;
    }
    if (!generatedTrial || generatedTrial->restoring || generatedTrial->candidate != frame)
      return GeneratedPageAction::Ignored;
    generatedTrial->presented = true;
    return GeneratedPageAction::Provisional;
  }
  if (generatedTrial && generatedTrial->admitted && generatedTrial->candidate.revision == frame.revision &&
      generatedTrial->candidate != frame)
    return GeneratedPageAction::Ignored;
  lastGeneratedPage = frame;
  return GeneratedPageAction::Observed;
}

inline GeneratedVerdict FinishGeneratedProbation(const GeneratedCurveSelection& frame, bool admitted)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!generatedTrial || generatedTrial->restoring || generatedTrial->candidate != frame ||
      !GeneratedSelectionCurrent(frame))
    return GeneratedVerdict::Stale;
  auto& trial = *generatedTrial;
  if (admitted)
  {
    if (trial.admitted) return GeneratedVerdict::Admitted;
    if (!trial.presented || !pendingCurveSwitch || !pendingCurveSwitch->generatedProbation)
      return GeneratedVerdict::Stale;
    trial.admitted = true;
    lastGeneratedPage = frame;
    ReleaseCurveSwitch();
    return GeneratedVerdict::Admitted;
  }
  // A failed restoration may retain A's selectors but must never reselect B.
  if (trial.previous.curveChoices[frame.circuit] == frame.profile)
  {
    generatedTrial.reset();
    ReleaseCurveSwitch();
    return GeneratedVerdict::Failed;
  }
  activeOutputSelectors = trial.previous;
  ReleaseCurveSwitch();
  BeginCurveSwitch(frame.generation,trial.previous.curveChoices[frame.circuit],
                   trial.previousProfileRevision,false,0,0,false,
                   frame.circuit == 19 ? CurveRecipe::Unspecified : CurveRecipe::GeneratedReference);
  pendingCurveSwitch->generatedProbation = true;
  trial.restoring = true;
  return GeneratedVerdict::Recovering;
}
#endif

// A saved curve may not fit this movie's actual target or geometry.
// A live explicit curve request (including None) remains strict.
inline bool PermitInheritedCurveRefusal(uint64_t generation, uint64_t revision,
                                             uint64_t requestedId)
{
  if (!requestedId || !AwaitingCurveSwitch(revision))
    return false;
  std::lock_guard lock(OutputSettingsMutex());
  if (!pendingCurveSwitch || pendingCurveSwitch->revision != revision ||
      generation < pendingCurveSwitch->generation ||
      !pendingCurveSwitch->allowInheritedCurveRefusal ||
      pendingCurveSwitch->curveId != requestedId || pendingCurveSwitch->profileRevision)
    return false;
  pendingCurveSwitch->curveId = 0;
  pendingCurveSwitch->allowInheritedCurveRefusal = false;
  return true;
}

inline bool CurveSwitchMatches(uint64_t generation, uint64_t revision,
                               uint64_t curveId, uint64_t profileRevision,
                               CurveRecipe actual = CurveRecipe::Unspecified, uint64_t preparedRevision = 0)
{
  if (!AwaitingCurveSwitch(revision))
    return true;
  std::lock_guard lock(OutputSettingsMutex());
  if (!pendingCurveSwitch || pendingCurveSwitch->revision != revision)
    return true;
  return generation >= pendingCurveSwitch->generation &&
      (pendingCurveSwitch->recipe == CurveRecipe::Unspecified ||
       (pendingCurveSwitch->recipe == actual && preparedRevision == revision)) &&
      curveId == pendingCurveSwitch->curveId &&
      (!pendingCurveSwitch->profileRevision || profileRevision == pendingCurveSwitch->profileRevision);
}

inline bool LldvSwitchMatches(uint64_t revision, uint32_t connector, uint64_t edid,
                              unsigned transport = 0)
{
  const bool live = revision && studioFrameRevision.load(std::memory_order_relaxed) == revision;
  if (!live && !AwaitingCurveSwitch(revision))
    return true;
  std::lock_guard lock(OutputSettingsMutex());
  // A prepared Studio picture may retire after A/B, Restore or closure.
  // Session/receipt ownership cannot invalidate the same physical transport;
  // only its actual connector, EDID or format may do so.
  if (live && studioLldvTarget[0] &&
      studioLldvTarget != std::array<uint64_t,3>{connector,edid,transport})
  {
    if (studioEdit.revision == revision)
      studioEdit.Obsolete();
    return false;
  }
  return !pendingCurveSwitch || pendingCurveSwitch->revision != revision ||
      !pendingCurveSwitch->lldvConnector ||
      (pendingCurveSwitch->lldvConnector == connector && pendingCurveSwitch->lldvEdid == edid &&
       (!pendingCurveSwitch->lldvTransport || pendingCurveSwitch->lldvTransport == transport));
}

inline bool FinishCurveSwitch(uint64_t generation, uint64_t revision, bool presented,
                              bool* saveDefault = nullptr, CurveRecipe actual = CurveRecipe::Unspecified)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!pendingCurveSwitch || generation < pendingCurveSwitch->generation ||
      !revision || pendingCurveSwitch->revision != revision)
    return false;
#ifdef CB1_HAS_HDR10_AI
  if (pendingCurveSwitch->generatedProbation)
  {
    if (presented || generation != CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
      return false;
    generatedTrial.reset();
  }
#endif
  if (presented && pendingCurveSwitch->recipe != CurveRecipe::Unspecified &&
      pendingCurveSwitch->recipe != actual)
    return false;
  if (!presented)
    activeOutputSelectors = pendingCurveSwitch->previous;
  else if (pendingCurveSwitch->saveLldvFormat)
  {
    confirmedLldvDefault = activeOutputSelectors->lldvFormat;
    if (saveDefault)
      *saveDefault = true;
  }
  ReleaseCurveSwitch();
  return true;
}

// The current file owns its selector. Reading it does not load calibration
// settings or publish a new processing revision for every ordinary SDR frame.
inline bool NativeSDRPlayback(std::optional<size_t> profileSlot = std::nullopt)
{
  std::lock_guard lock(OutputSettingsMutex());
  return activeOutputSelectors && activeOutputSelectors->sdrSource == SDRSourceMode::Native &&
      (!profileSlot || (!pendingCurveSwitch && !studioEdit.Active() &&
       !studioFrameRevision.load(std::memory_order_relaxed) &&
       (!ProcessingTweaksEnabled() || !activeOutputSelectors->curveChoices[*profileSlot])));
}


inline std::optional<OutputPreferences> NativeSDRFramePreferences(size_t curveSlot)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!activeOutputSelectors || activeOutputSelectors->sdrSource!=SDRSourceMode::Native || pendingCurveSwitch ||
      !frameOutputRevision || curveSlot>=activeOutputSelectors->curveChoices.size() ||
      (studioEdit.Active() || studioFrameRevision.load(std::memory_order_relaxed)) ||
      (ProcessingTweaksEnabled() && activeOutputSelectors->curveChoices[curveSlot]))
    return {};
  OutputPreferences preferences;
  activeOutputSelectors->Apply(preferences);
  preferences.processingTweaks=ProcessingTweaksEnabled();
  if (!preferences.processingTweaks) preferences.curveChoices.fill(0);
  preferences.revision=frameOutputRevision;
  return preferences;
}

// Caller holds OutputSettingsMutex; no selector-setting callbacks take this lock.
inline OutputSelectors ReadDefaultOutputSelectors()
{
  OutputSelectors result;
  const auto component=CServiceBroker::GetSettingsComponent();
  const auto settings=component ? component->GetSettings() : nullptr;
  if (!settings) return result;
  result.requestedTransport=settings->GetInt("dvbridge.outputtransport");
  const bool legacyEnabled=settings->GetBool("dvbridge.legacycircuits");
  const int output=CB1::NormalizeLegacySelector("dvbridge.outputmode",
      settings->GetInt("dvbridge.outputmode"),legacyEnabled);
  result.output=output==3 ? OutputMode::AdaptiveB :
      output>=0 && output<=static_cast<int>(OutputMode::PlayerLed) ? static_cast<OutputMode>(output) : OutputMode::Standard;
  result.lldvFormat=confirmedLldvDefault.value_or(settings->GetInt("dvbridge.lldvformatvalue"));
  const int method=settings->GetInt("dvbridge.hdr10method");
  result.method=method>=0 && method<=2 ? method : 0;
  const int sdr=settings->GetInt("dvbridge.sdrsource");
  result.sdrSource=static_cast<SDRSourceMode>(sdr==1 ? static_cast<int>(SDRSourceMode::CurveHDR10) :
      sdr==static_cast<int>(SDRSourceMode::CurveHDR10) || sdr==2 || sdr==SDR_LLDV ? sdr : 0);
  const int hdr10=CB1::NormalizeLegacySelector("dvbridge.hdr10source",
      settings->GetInt("dvbridge.hdr10source"),legacyEnabled);
  result.hdr10Source=hdr10 == static_cast<int>(HDR10SourceMode::CurveSDR) ?
      HDR10SourceMode::SDR : (hdr10>=0 && hdr10<=2) || hdr10==4 || hdr10==HDR10_LLDV ?
      static_cast<HDR10SourceMode>(hdr10) : HDR10SourceMode::Native;
  const int plus=settings->GetInt("dvbridge.hdr10plussource");
  result.hdr10PlusSource=plus==HDR10PLUS_LLDV ? HDR10SourceMode::HDR10PlusPlayerLed :
      plus==3 ? HDR10SourceMode::HDR10PlusDV :
      plus==4 || plus==static_cast<int>(HDR10SourceMode::CurveSDR) ? HDR10SourceMode::SDR :
      plus==5 ? HDR10SourceMode::HDR10PlusPassthrough : HDR10SourceMode::Native;
  const int hlg=settings->GetInt("dvbridge.hlgsource");
  if (hlg==1) result.hlgSource=HLGSourceMode::ReferenceDV;
  if (hlg==HLG_LLDV) result.hlgSource=HLGSourceMode::PlayerLed;
  if (hlg==2 || hlg==static_cast<int>(HLGSourceMode::CurveSDR)) result.hlgSource=HLGSourceMode::SDR;
  return result;
}

inline DolbyVisionEdid OutputEdid(const dvbridge_sink_caps& sink)
{
  return {sink.status == DV_EDID_STANDARD, sink.status == DV_EDID_LLDV_ONLY};
}

inline void ResolveStartupTransport(OutputSelectors& selectors, DolbyVisionEdid edid)
{
  selectors.transport = ResolveOutputTransport(selectors.requestedTransport, edid.tvLed, edid.lldv);
  selectors.output = ResolveDolbyVisionDefault(selectors.output, selectors.transport);
  if (selectors.transport != OutputTransport::LLDV)
  {
    if (selectors.sdrSource == SDRSourceMode::PlayerLed) selectors.sdrSource = SDRSourceMode::Native;
    if (selectors.hdr10Source == HDR10SourceMode::PlayerLed) selectors.hdr10Source = HDR10SourceMode::Native;
    if (selectors.hdr10PlusSource == HDR10SourceMode::HDR10PlusPlayerLed)
      selectors.hdr10PlusSource = HDR10SourceMode::Native;
    if (selectors.hlgSource == HLGSourceMode::PlayerLed) selectors.hlgSource = HLGSourceMode::Native;
    return;
  }

  // Keep the saved TV-Led defaults for when their transport is selected again.
  if (selectors.hdr10Source == HDR10SourceMode::ReferenceDV ||
      selectors.hdr10Source == HDR10SourceMode::EnhancedDV)
    selectors.hdr10Source = HDR10SourceMode::Native;
  if (selectors.hdr10PlusSource == HDR10SourceMode::HDR10PlusDV)
    selectors.hdr10PlusSource = HDR10SourceMode::Native;
  if (selectors.hlgSource == HLGSourceMode::ReferenceDV)
    selectors.hlgSource = HLGSourceMode::Native;
  if (selectors.sdrSource == SDRSourceMode::DolbyVision)
    selectors.sdrSource = SDRSourceMode::Native;
}

inline uint64_t RememberedCurveChoice(size_t slot)
{
  std::lock_guard lock(OutputSettingsMutex());
  return activeOutputSelectors && slot < activeOutputSelectors->curveChoices.size() ?
      activeOutputSelectors->curveChoices[slot] : 0;
}

#ifdef CB1_HAS_HDR10_AI
// Protected by OutputSettingsMutex; confirmation retries without changing settings.
inline uint64_t hdr10Reselection{};
#endif

inline OutputPreferences ReadOutputTuning()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  OutputPreferences next;
  if (settings)
  {
    next.curveHdrPeak=settings->GetNumber("dvbridge.curvehdrpeak");
    next.sdrPreset=settings->GetInt("dvbridge.sdrpreset");
    next.sdrGamut = static_cast<KODI::UTILS::SDROutputGamut>(
        settings->GetInt("dvbridge.sdrgamutvalue"));
    next.sdrPeak=settings->GetNumber("dvbridge.sdrpeak");
    next.sdrGamma=settings->GetNumber("dvbridge.sdrgamma");
    next.sdrBlack=settings->GetNumber("dvbridge.sdrblack");
    const auto hdrFormat=settings->GetInt("dvbridge.hdr10reference42212");
    next.hdr10Reference42210=hdrFormat==3;
    next.hdr10Reference42212=hdrFormat==1;
    next.hdr10Reference44412=hdrFormat==2;
    const DisplayTarget target{settings->GetNumber("dvbridge.displaytargetpeak"),
                               settings->GetNumber("dvbridge.displaytargetblack"),
                               settings->GetInt("dvbridge.displaytargetgamut")};
    if (target.ProfileValid())
    {
      next.displayTarget = target;
      next.peak = next.expertPeak = target.peak;
      next.expertBlack = target.black;
      next.gamut = next.expertGamut = target.gamut;
      next.useTVProfileForLldv = target.Valid() && settings->GetBool("dvbridge.displaytargetlldv");
    }
    next.panel = settings->GetInt("dvbridge.tvpanel");
    next.felUpscaling = settings->GetInt("dvbridge.felupscaling");
    next.masterIPT = settings->GetInt("dvbridge.masteroutput")==1;
    next.disableL2Trims = settings->GetBool("dvbridge.disablel2");
    next.l5Policy = settings->GetInt("dvbridge.l5policy");
    next.cmv40Mode = settings->GetInt("dvbridge.cmv40");
    next.cmv40Trigger = settings->GetInt("dvbridge.cmv40trigger");
    next.cmv40Headroom = settings->GetInt("dvbridge.cmv40headroom");
  }
  if (next.cmv40Mode < 0 || next.cmv40Mode > 4) next.cmv40Mode = 0;
  if (next.cmv40Trigger != 1000 && next.cmv40Trigger != 2000 &&
      next.cmv40Trigger != 4000 && next.cmv40Trigger != 10000) next.cmv40Trigger = 0;
  if (next.cmv40Headroom < 0 || next.cmv40Headroom > 50) next.cmv40Headroom = 20;
  if (next.felUpscaling < 0 || next.felUpscaling > 2) next.felUpscaling = 0;
  return next;
}

inline OutputPreferences DefaultOutputSettings()
{
  std::lock_guard<std::mutex> lock(OutputSettingsMutex());
  auto next = ReadOutputTuning();
  ReadDefaultOutputSelectors().Apply(next);
  next.processingTweaks = ProcessingTweaksEnabled();
  return next;
}

inline OutputPreferences& LastFramePreferences()
{
  static OutputPreferences previous;
  return previous;
}

// Read only the last published selector snapshot; unlike FrameOutputSettings
// this cannot arm a pending switch or advance its revision.
inline std::optional<OutputPreferences> InspectOutputSettings()
{
  std::lock_guard lock(OutputSettingsMutex());
  const auto& previous = LastFramePreferences();
  if (!activeOutputSelectors || !frameOutputRevision || previous.revision != frameOutputRevision)
    return {};
  return previous;
}

inline OutputPreferences FrameOutputSettings(bool hdr10Plus = false, bool hlg = false)
{
  auto& previous = LastFramePreferences();
#ifdef CB1_HAS_HDR10_AI
  static uint64_t previousReselection{};
#endif
  std::lock_guard<std::mutex> lock(OutputSettingsMutex());
  auto next = ReadOutputTuning();
  // Only selectors belong to the file. Calibration and tuning stay live.
  (activeOutputSelectors ? *activeOutputSelectors : ReadDefaultOutputSelectors()).Apply(next);
  if (activeOutputSelectors) next.fixedTonePeak = playbackTonePeak;
  next.processingTweaks=ProcessingTweaksEnabled();
  if (!next.processingTweaks) next.curveChoices.fill(0);
  next.revision = previous.revision;
  if (studioEdit.Active())
  {
    if (!activeOutputSelectors || pendingCurveSwitch || !next.SameValues(studioBaseline) ||
        studioBaselineStoreEpoch != studioStoreEpoch.load(std::memory_order_relaxed))
      studioEdit.Obsolete();
    else
      studioEdit.Check(studioOwnerEpoch, CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration(),
                       CB1::Studio::LiveEdit::Clock::now());
    next.studioDraft = studioEdit.Frame();
  }
  bool changed = !next.SameValues(previous);
#ifdef CB1_HAS_HDR10_AI
  // The decoder may resolve the file peak after the opening selectors were published.
  if (next.fixedTonePeak != previous.fixedTonePeak && activeOutputSelectors &&
      generatedOpeningRevision && previous.revision == generatedOpeningRevision &&
      previousReselection == hdr10Reselection && !pendingCurveSwitch && !generatedTrial &&
      !lastGeneratedPage && !studioEdit.Active() && !previous.studioDraft.revision)
  {
    auto opening = previous;
    opening.fixedTonePeak = next.fixedTonePeak;
    generatedOpening |= next.SameValues(opening);
  }
  changed |= previousReselection != hdr10Reselection;
  previousReselection = hdr10Reselection;
#endif
  const bool newSwitch = pendingCurveSwitch && !pendingCurveSwitch->revision;
  if (changed || newSwitch) next.revision = NextRevision();
  else if (next.studioDraft.revision)
    next.revision = next.studioDraft.revision;
  else if (previous.studioDraft.revision && !studioEdit.finished)
    next.revision = NextRevision();
  if (pendingCurveSwitch && (changed || newSwitch))
    ArmCurveSwitch(next.revision);
  studioFrameRevision.store(next.studioDraft.revision,std::memory_order_relaxed);
  previous = next;
  frameOutputRevision = next.revision;
#ifdef CB1_HAS_HDR10_AI
  if (generatedOpening)
  {
    generatedOpeningRevision = next.revision;
    generatedOpening = false;
  }
#endif
  playbackMode.store(next.output);
  hdr10PlaybackMode.store(next.hdr10Source);
  hdr10PlusPlaybackMode.store(next.hdr10PlusSource);
  hlgPlaybackMode.store(next.HLGMode());
  // Resolve only the returned copy; alternating inputs must not churn revisions.
  if (hdr10Plus) next.hdr10Source = next.HDR10Mode(true);
  if (hlg) next.hdr10Source = next.HLGMode();
  return next;
}

// Paused GUI/late render passes can reuse the old frame. A command or
// expiration asks the existing render loop for one fresh draw, not a timer
// thread or repeated readback. There is no lock at idle.
inline bool RefreshPausedStudioFrame()
{
  bool wake = studioWakeRequested.exchange(false,std::memory_order_relaxed);
  if (!wake && studioFrameRevision.load(std::memory_order_relaxed))
  {
    std::lock_guard lock(OutputSettingsMutex());
    wake = !studioEdit.Active() ||
        studioEdit.Expired(CB1::Studio::LiveEdit::Clock::now());
  }
  if (wake)
    FrameOutputSettings();
  return wake;
}

inline bool RefuseDVEnhancementReprime(uint64_t generation)
{
  const auto revision = DVEnhancementReprimeRevision(generation);
  if (!revision || !FinishCurveSwitch(generation, revision, false))
    return false;
  FrameOutputSettings();
  return true;
}

// Only the demuxer that owns this stream may issue the position-preserving seek.
// Keep checking the deadline after the flush until the renderer accepts a frame.
inline uint64_t ClaimDVEnhancementSeek(uint64_t serial, uint64_t generation, bool canSeek,
                                      std::chrono::steady_clock::time_point now)
{
  {
    std::lock_guard lock(OutputSettingsMutex());
    if (!pendingCurveSwitch || !pendingCurveSwitch->enhancementSerial || !pendingCurveSwitch->revision)
      return 0;
    auto& pending = *pendingCurveSwitch;
    if (pending.enhancementSerial == serial && now < pending.enhancementDeadline &&
        generation >= pending.generation && generation <= pending.generation + 1)
    {
      if (pending.enhancementRequested || generation != pending.generation)
        return 0;
      if (canSeek)
      {
        pending.enhancementRequested = true;
        return pending.revision;
      }
    }
    activeOutputSelectors = pending.previous;
    CancelCurveSwitch();
  }
  FrameOutputSettings();
  return 0;
}

inline bool UsePlayerLedStartupFallback(uint64_t revision = 0)
{
  std::lock_guard lock(OutputSettingsMutex());
  if (!activeOutputSelectors || !activeOutputSelectors->playerLedStartup ||
      (revision && (revision != frameOutputRevision || pendingCurveSwitch || studioEdit.Active())))
    return false;

  activeOutputSelectors->hdr10TransportFallback = true;
  activeOutputSelectors->playerLedStartup = false;
  return true;
}

inline std::optional<bool> AdaptiveDefault(bool authored,int selector,std::optional<bool> saved)
{
  if (authored)
  {
    if (selector != 0 && selector != 3 && selector != 5) return {};
    return saved.value_or(selector != 0);
  }
  if (selector != 1 && selector != 2) return {};
  return saved.value_or(selector == 2);
}

inline void SelectOutputSettings(bool nativeDV = true,
                                 bool playerLed = true,
                                 const CurveChoices& curves = {},
                                 std::optional<bool> authoredPreset = {}, std::optional<bool> generatedPreset = {},
                                 DolbyVisionEdid edid = {}, bool retryStartup = false)
{
  {
    std::lock_guard lock(OutputSettingsMutex());
    auto defaults = ReadDefaultOutputSelectors();
    defaults.curveChoices = curves;
    defaults.authoredAdaptive = authoredPreset.value_or(defaults.output == OutputMode::EnhancedDV ||
                                                    defaults.output == OutputMode::AdaptiveB);
    defaults.generatedAdaptive = generatedPreset.value_or(defaults.hdr10Source == HDR10SourceMode::EnhancedDV);
    if (const auto preset=AdaptiveDefault(true,int(defaults.output),authoredPreset); authoredPreset && preset)
      defaults.output = *preset ? OutputMode::AdaptiveB : OutputMode::Standard;
    if (const auto preset=AdaptiveDefault(false,int(defaults.hdr10Source),generatedPreset); generatedPreset && preset)
      defaults.hdr10Source = *preset ? HDR10SourceMode::EnhancedDV : HDR10SourceMode::ReferenceDV;
    if (retryStartup && activeOutputSelectors)
    {
      defaults.requestedTransport = activeOutputSelectors->requestedTransport;
    }
    else
    {
      playbackTonePeak = {};
      // Allow the decoder to expose static metadata after the first queued picture.
      fixedTonePeakToken.store(NextRevision(), std::memory_order_relaxed);
    }
    ResolveStartupTransport(defaults, edid);
    // Snapshot transport availability for the file before opening the decoder.
    switch (defaults.output)
    {
      case OutputMode::PlayerLed:
        defaults.hdr10TransportFallback = !playerLed;
        defaults.playerLedStartup = playerLed;
        break;
      case OutputMode::Standard:
      case OutputMode::EnhancedDV:
      case OutputMode::MasterReference:
      case OutputMode::AdaptiveB:
        defaults.hdr10TransportFallback = !nativeDV;
        break;
      default:
        break;
    }
    SupersedeStudioEdit();
    activeOutputSelectors = defaults;
    frameOutputRevision = 0;
    generatedCurvePresentedRevision = 0;
    CancelCurveSwitch();
#ifdef CB1_HAS_HDR10_AI
    generatedOpening = true;
#endif
  }
  FrameOutputSettings();
}

inline bool SelectFELBaseForPlayback()
{
  {
    std::lock_guard lock(OutputSettingsMutex());
    if (!activeOutputSelectors || pendingCurveSwitch || studioEdit.Active())
      return false;
    activeOutputSelectors->output = OutputMode::Disabled;
    activeOutputSelectors->hdr10TransportFallback = false;
    activeOutputSelectors->playerLedStartup = false;
  }
  FrameOutputSettings();
  return true;
}

// The fixed mapper keeps the source range over scene changes, seeks and profile switches.
inline void CaptureFixedTonePeak(uint64_t token, double maxCLL, double mastering)
{
  const auto peak = ResolveFixedTonePeak(maxCLL, mastering);
  if (peak.source == FixedTonePeak::Source::Fallback)
    return;

  std::lock_guard lock(OutputSettingsMutex());
  if (!token || token != fixedTonePeakToken.load(std::memory_order_relaxed) || !activeOutputSelectors)
    return;
  if (peak.source == FixedTonePeak::Source::Mastering)
    fixedTonePeakToken.store(0, std::memory_order_relaxed);
  else if (playbackTonePeak.source != FixedTonePeak::Source::Fallback)
    return;
  playbackTonePeak = peak;
}

// Only initial stream admission may seed rules; manual selections use the normal transaction.
inline std::optional<CurveChoices> InitializeStartupPeakChoices(const CurveChoices& choices)
{
  CurveChoices previous;
  {
    std::lock_guard lock(OutputSettingsMutex());
    if (!activeOutputSelectors || pendingCurveSwitch || studioEdit.Active() ||
        activeOutputSelectors->curveChoices == choices) return {};
    previous = activeOutputSelectors->curveChoices;
    activeOutputSelectors->curveChoices = choices;
#ifdef CB1_HAS_HDR10_AI
    generatedOpening = true;
#endif
  }
  FrameOutputSettings();
  return previous;
}

inline bool EnhancedInfoEnabled()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  return settings && settings->GetBool("dvbridge.enhancedinfo");
}
inline bool PlaybackMenuEnabled()
{
  return true;
}
inline bool FELHardwareUpscalingEnabled()
{
  return true;
}
} // namespace DVBRIDGE
