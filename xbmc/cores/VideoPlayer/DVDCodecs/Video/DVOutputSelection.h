/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "DVOutputSettings.h"
#include "DVProfile20.h"
#include "DVPlaybackInfo.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/CB1ProcessingConfig.h"
#include "DVDVideoCodec.h"
#include <algorithm>
#include <array>

namespace DVBRIDGE
{
enum class OutputRoute { Vanilla, NativeDV, HDR10, SDR, PlayerLed };
struct OutputSelection
{
  OutputRoute route{OutputRoute::Vanilla};
  dvbridge_policy policy{};
  OutputReason reason{OutputReason::None};
  int lldvFormat{};
  uint64_t lldvEdidGeneration{};
  unsigned lldvRgbScanoutBits{8};
  std::optional<CB1::Processing::Config> curve{};
  std::string curveName{};
  // Zero for Auto, otherwise the RGB buffer used by the selected HDMI backend.
  unsigned hdr10Reference42212{};
  bool hdr10Reference44412{};
  bool hdr10Reference42210{};

  bool ExpandsSDRToHDR10() const
  {
    return route == OutputRoute::HDR10 && curve && !curve->source_hdr && curve->output_hdr10;
  }

  unsigned NextExpansionDepth(unsigned depth12, unsigned depth10) const
  {
    if (!ExpandsSDRToHDR10() || hdr10Reference42210 || hdr10Reference44412)
      return 0;
    if (!hdr10Reference42212 && depth12)
      return 12;
    // The two packed variants use the same HDMI mode and KMS guard.
    return depth10 && depth10 != hdr10Reference42212 ? 10 : 0;
  }
};

inline bool WantsPlayerLedResolution(const OutputPreferences& prefs, const VideoPicture* picture)
{
  if (picture && P20CompatibilityOnly(*picture))
    return false;
  if (!picture || picture->doviSourceInfo.profile ||
      picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    return prefs.output == OutputMode::PlayerLed && !prefs.hdr10TransportFallback;
  switch (picture->hdrType)
  {
    case StreamHdrType::HDR_TYPE_NONE: return prefs.sdrSource == SDRSourceMode::PlayerLed;
    case StreamHdrType::HDR_TYPE_HDR10: return prefs.hdr10Source == HDR10SourceMode::PlayerLed;
    case StreamHdrType::HDR_TYPE_HDR10PLUS: return prefs.hdr10PlusSource == HDR10SourceMode::HDR10PlusPlayerLed;
    case StreamHdrType::HDR_TYPE_HLG: return prefs.hlgSource == HLGSourceMode::PlayerLed;
    default: return false;
  }
}

inline OutputSelection SelectPlayerLedOutput(const OutputPreferences& preferences,
                                             const OutputCapabilities& caps,
                                             const dvbridge_policy& policy)
{
  OutputSelection result;
  result.policy = policy;
  if (!caps.playerLed) result.reason = OutputReason::NoPlayerLedTransport;
  else if (!caps.processingKnown) result.reason = OutputReason::ProcessingPending;
  else if (const auto& mode = caps.processing[policy.mode]; !mode.usable)
    result.reason = mode.reason == OutputReason::None ? OutputReason::NoGPUProcessing : mode.reason;
  else
  {
    result.route = OutputRoute::PlayerLed;
    const auto display = LldvRenderingTarget(caps.lldvDisplay, preferences.ManualLldvTarget());
    result.policy.tv = {display.peak, DVBRIDGE_PANEL_UNSET, DVBRIDGE_GAMUT_BT2020};
    result.policy.expert_black_nits = display.black;
    result.policy.lldv_edid_generation = caps.lldvEdidGeneration;
    result.policy.lldv_edid_version = display.sink.version;
    result.policy.lldv_trim_gamut = dvbridge_lldv_trim_gamut(display.reported.data());
    std::copy(display.reported.begin(), display.reported.end(), result.policy.lldv_reported_primaries);
    std::copy(display.primaries.begin(), display.primaries.end(), result.policy.lldv_primaries);
    result.lldvEdidGeneration = caps.lldvEdidGeneration;
    result.lldvRgbScanoutBits = caps.lldvRgbScanoutBits;
  }
  result.lldvFormat = preferences.lldvFormat;
  return result;
}

inline OutputSelection SelectSDRExpansionOutput(const OutputPreferences& preferences,
                                                 const OutputCapabilities& caps)
{
  const auto policy = preferences.SDRExpansionPolicy();
  if (preferences.sdrSource == SDRSourceMode::Native)
    return {};
  if (preferences.sdrSource == SDRSourceMode::PlayerLed)
    return !caps.isSDR || caps.stereoSource ?
        OutputSelection{OutputRoute::Vanilla, policy, OutputReason::SourceIneligible} :
        SelectPlayerLedOutput(preferences, caps, policy);
  if (preferences.sdrSource != SDRSourceMode::HDR10 && preferences.sdrSource != SDRSourceMode::DolbyVision)
    return {OutputRoute::Vanilla, {}, OutputReason::NoGPUProcessing};
  if (!caps.isSDR || caps.stereoSource)
    return {OutputRoute::Vanilla, policy, OutputReason::SourceIneligible};
  const bool dv = preferences.sdrSource == SDRSourceMode::DolbyVision;
  if (!dv && caps.HDR10DepthLimited())
    return {OutputRoute::Vanilla, policy, OutputReason::HDR10LinkDepthTooLow};
  if (!(dv ? caps.nativeDV : caps.hdr10))
    return {OutputRoute::Vanilla, policy, dv ? OutputReason::NoDVTransport : OutputReason::NoHDR10Transport};
  if (!caps.processingKnown)
    return {OutputRoute::Vanilla, policy, OutputReason::ProcessingPending};
  const auto& admission = caps.sdrExpansion[dv ? 1 : 0];
  if (!admission.usable)
    return {OutputRoute::Vanilla, policy, admission.reason == OutputReason::None ?
        OutputReason::NoGPUProcessing : admission.reason};
  return {dv ? OutputRoute::NativeDV : OutputRoute::HDR10, policy, OutputReason::None};
}

inline OutputSelection SelectOutput(const OutputPreferences& preferences,
                                    const OutputCapabilities& caps)
{
  OutputSelection result;
  if (caps.stereoSource)
    return {OutputRoute::Vanilla, {}, OutputReason::SourceIneligible};
  if (caps.sourceKnown && caps.isSDR)
    return SelectSDRExpansionOutput(preferences, caps);
  if (caps.sourceKnown && (caps.isHLG || caps.isHDR10) && !caps.isDV)
  {
    const auto source = caps.isHLG ? preferences.HLGMode() : preferences.HDR10Mode(caps.hdr10PlusSource);
    if (source == HDR10SourceMode::Native) return result;
    if (ConvertedPlayerLed(static_cast<int>(source)))
      return SelectPlayerLedOutput(preferences, caps, preferences.HDR10PolicyFor(source));
    if (caps.hdr10AIMemoryLimited && source >= HDR10SourceMode::ReferenceDV &&
        source <= HDR10SourceMode::HDR10PlusDV)
      return {OutputRoute::Vanilla, {}, OutputReason::InsufficientAIMemory};
    if (caps.hdr10PlusSource && source != HDR10SourceMode::HDR10PlusDV && source != HDR10SourceMode::SDR)
      return {OutputRoute::Vanilla,{},OutputReason::SourceIneligible};
    if (source == HDR10SourceMode::HDR10PlusDV && !caps.isHDR10Plus)
      return {OutputRoute::Vanilla,{},OutputReason::SourceIneligible};
    auto policy = preferences.HDR10PolicyFor(source, caps.sourceBT2020);
    if (policy.mode == DVBRIDGE_MODE_DISABLED)
      return {OutputRoute::Vanilla,{},OutputReason::SourceIneligible};
    if (policy.mode == DVBRIDGE_MODE_SDR)
    {
      if (!preferences.ProfileValid(policy.mode)) return {OutputRoute::Vanilla,{},OutputReason::SDRTargetInvalid};
      if (!caps.processingKnown || !caps.processing[policy.mode].usable)
        return {OutputRoute::Vanilla,{},!caps.processingKnown ? OutputReason::ProcessingPending : caps.processing[policy.mode].reason!=OutputReason::None ?
            caps.processing[policy.mode].reason : OutputReason::NoGPUProcessing};
      return {OutputRoute::SDR,policy,OutputReason::None};
    }
    if (policy.mode != DVBRIDGE_MODE_STANDARD && policy.mode != DVBRIDGE_MODE_REFERENCE_COMPACT && !preferences.ProfileValid(policy.mode))
      return {OutputRoute::Vanilla,{},OutputReason::TVProfileRequired};
    if (!caps.nativeDV)
      return {OutputRoute::Vanilla,{},OutputReason::NoDVTransport};
    if (!caps.processingKnown || !caps.processing[policy.mode].usable)
      return {OutputRoute::Vanilla,{},!caps.processingKnown ? OutputReason::ProcessingPending : caps.processing[policy.mode].reason!=OutputReason::None ?
          caps.processing[policy.mode].reason : OutputReason::NoGPUProcessing};
    return {OutputRoute::NativeDV,policy,OutputReason::None};
  }
  if (!caps.sourceKnown || !caps.isDV || preferences.output == OutputMode::Disabled)
    return result;
  auto policy = preferences.Policy(caps.sourceBT2020);
  result.policy=policy;
  if (preferences.hdr10TransportFallback)
  {
    if (caps.HDR10DepthLimited())
      return {OutputRoute::Vanilla, policy, OutputReason::HDR10LinkDepthTooLow};
    if (!caps.hdr10)
      return {OutputRoute::Vanilla, policy, OutputReason::NoHDR10Transport};
    auto hdr10 = preferences;
    hdr10.output = OutputMode::HDR10;
    hdr10.method = 0;
    policy = hdr10.Policy();
    if (!caps.processingKnown)
      return {OutputRoute::Vanilla, policy, OutputReason::ProcessingPending};
    const auto& admission = caps.processing[policy.mode];
    if (!admission.usable)
      return {OutputRoute::Vanilla, policy, admission.reason != OutputReason::None ?
          admission.reason : OutputReason::NoGPUProcessing};
    return {OutputRoute::HDR10, policy, preferences.output == OutputMode::PlayerLed ?
        OutputReason::NoPlayerLedTransport : OutputReason::NoDVTransport};
  }
  if (policy.mode == DVBRIDGE_MODE_PLAYER_LED)
    return SelectPlayerLedOutput(preferences, caps, policy);
  if (policy.mode == DVBRIDGE_MODE_SDR)
  {
    if (!preferences.ProfileValid(policy.mode)) return {OutputRoute::Vanilla,{},OutputReason::SDRTargetInvalid};
    if (!caps.processingKnown || !caps.processing[policy.mode].usable)
      return {OutputRoute::Vanilla,{},!caps.processingKnown ? OutputReason::ProcessingPending : caps.processing[policy.mode].reason!=OutputReason::None ?
          caps.processing[policy.mode].reason : OutputReason::NoGPUProcessing};
    return {OutputRoute::SDR,policy,OutputReason::None};
  }
  if ((policy.mode == DVBRIDGE_MODE_HDR10_BASIC || policy.mode == DVBRIDGE_MODE_HDR10_EXPERT) &&
      caps.HDR10DepthLimited())
    return {OutputRoute::Vanilla, policy, OutputReason::HDR10LinkDepthTooLow};
  // Display configuration is known before the first GPU import.
  if (preferences.output == OutputMode::HDR10 && policy.mode == DVBRIDGE_MODE_HDR10_EXPERT &&
      !preferences.ProfileValid(policy.mode))
    return {OutputRoute::Vanilla, {}, OutputReason::TVProfileRequired};
  if (!caps.processingKnown)
  {
    result.reason = OutputReason::ProcessingPending;
    return result;
  }
  if (policy.mode == DVBRIDGE_MODE_HDR10PLUS && !caps.hdr10plus)
    return {OutputRoute::Vanilla, policy, OutputReason::NoHDR10PlusTransport};
  const auto admission = [&](dvbridge_mode mode) {
    if ((mode == DVBRIDGE_MODE_HDR10_EXPERT || mode == DVBRIDGE_MODE_ENHANCED_DV) &&
        !preferences.ProfileValid(mode))
      return ModeAdmission{false, OutputReason::TVProfileRequired};
    auto value = caps.processing[mode];
    if (!value.usable && value.reason == OutputReason::None)
      value.reason = OutputReason::NoGPUProcessing;
    return value;
  };
  const bool requestedDV = preferences.output != OutputMode::HDR10;
  auto candidate = admission(policy.mode);
  if ((requestedDV ? caps.nativeDV : caps.hdr10) && candidate.usable)
    return {requestedDV ? OutputRoute::NativeDV : OutputRoute::HDR10, policy, OutputReason::None};
  result.reason = !(requestedDV ? caps.nativeDV : caps.hdr10) ?
      (requestedDV ? OutputReason::NoDVTransport : OutputReason::NoHDR10Transport) : candidate.reason;
  return {OutputRoute::Vanilla, policy, result.reason};
}
} // namespace DVBRIDGE
#endif
