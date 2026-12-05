/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ToneCurveLibrary.h"
#include "DVDCodecs/Video/DVOutputTransport.h"
#include "CB1ToneCurveRoute.h"

#include <cstdlib>
#include <string_view>

namespace CB1::ToneCurves
{
enum class CurveSource { Sdr, Hdr10, Hdr10Plus, Hlg, Dv, Unknown };

inline bool HDR10PlusCurveLabEnabled()
{
  static const bool enabled=[] {
    const char* value=std::getenv("CB1_HDR10PLUS_CURVE_LAB");
    return !value || std::string_view(value)=="1";
  }();
  return enabled;
}

inline constexpr bool IsHDR10PlusOutputCurve(CurveCircuit circuit)
{
  return circuit==CurveCircuit::Hdr10PlusNative || circuit==CurveCircuit::DvToHdr10Plus;
}

inline std::optional<CurveCircuit> VisibleCurve(std::optional<CurveCircuit> circuit)
{
  if (circuit && RetiredPlaybackCircuit(*circuit))
    return std::nullopt;
  return circuit && IsHDR10PlusOutputCurve(*circuit) && !HDR10PlusCurveLabEnabled() ? std::nullopt : circuit;
}

inline constexpr bool IsKodiDefaultPQ(CurveCircuit circuit)
{
  return circuit == CurveCircuit::Hdr10PlusKodiDefault || circuit == CurveCircuit::DvKodiDefault;
}

inline constexpr bool IsNativePQ(CurveCircuit circuit)
{
  return circuit == CurveCircuit::Hdr10Native || IsKodiDefaultPQ(circuit);
}

inline constexpr bool IsNativeCurveCircuit(CurveCircuit circuit)
{
  return circuit == CurveCircuit::Hdr10PlusNative || circuit == CurveCircuit::SdrDefault || IsNativePQ(circuit) ||
         circuit == CurveCircuit::HlgNative;
}

struct PlaybackChoice
{
  CurveSource source;
  int output, method, label;
  std::optional<CurveCircuit> circuit{};
  bool adaptive{}, aiOnly{};
};

// Menu order and persisted selector values are unchanged. A missing curve ID
// means the render path is not connected yet, never an available curve page.
// One private build enables both the selector and the executing guard.
constexpr std::optional<CurveCircuit> GeneratedLabCurve(CurveCircuit circuit)
{
#if !defined(CB1_GENERATED_CURVE_LAB) || CB1_GENERATED_CURVE_LAB == 1
  return circuit;
#else
  (void)circuit;
  return std::nullopt;
#endif
}

constexpr bool IsGeneratedDVCurveCircuit(CurveCircuit circuit)
{
  return circuit == CurveCircuit::Hdr10ToDv || circuit == CurveCircuit::HlgToDv ||
         circuit == CurveCircuit::Hdr10PlusToDv;
}

inline constexpr std::array PLAYBACK_CHOICES{
    PlaybackChoice{CurveSource::Sdr, 0, 0, 42656, CurveCircuit::SdrDefault},
    PlaybackChoice{CurveSource::Sdr, 2, 0, 40867, CurveCircuit::SdrExpansionDv, false, true},
    PlaybackChoice{CurveSource::Sdr, CUSTOM_SDR, 0, 42602, CurveCircuit::SdrRendering},
    PlaybackChoice{CurveSource::Sdr, CUSTOM_HDR10, 0, 42629, CurveCircuit::SdrToHdr10},
    PlaybackChoice{CurveSource::Hdr10, 1, 0, 40867, GeneratedLabCurve(CurveCircuit::Hdr10ToDv), false, true},
    PlaybackChoice{CurveSource::Hdr10, 2, 0, 42868, {}, true, true},
    PlaybackChoice{CurveSource::Hdr10, 0, 0, 41310, CurveCircuit::Hdr10Native},
    PlaybackChoice{CurveSource::Hdr10, 4, 0, 41130, CurveCircuit::Hdr10ToSdr},
    PlaybackChoice{CurveSource::Hdr10Plus, 3, 0, 40970, GeneratedLabCurve(CurveCircuit::Hdr10PlusToDv), false, true},
    PlaybackChoice{CurveSource::Hdr10Plus, 5, 0, 41014, CurveCircuit::Hdr10PlusNative},
    PlaybackChoice{CurveSource::Hdr10Plus, 0, 0, 40866, CurveCircuit::Hdr10PlusKodiDefault},
    PlaybackChoice{CurveSource::Hdr10Plus, 4, 0, 41130, CurveCircuit::Hdr10PlusToSdr, false, true},
    PlaybackChoice{CurveSource::Hlg, 1, 0, 40867, GeneratedLabCurve(CurveCircuit::HlgToDv)},
    PlaybackChoice{CurveSource::Hlg, 0, 0, 41311, CurveCircuit::HlgNative},
    PlaybackChoice{CurveSource::Hlg, 2, 0, 41130, CurveCircuit::HlgToSdr},
    PlaybackChoice{CurveSource::Dv, 4, 0, 40913, CurveCircuit::DvToDvMaster},
    PlaybackChoice{CurveSource::Dv, 0, 0, 40812, CurveCircuit::DvToDvReference},
    PlaybackChoice{CurveSource::Dv, 5, 0, 42914, {}, true},
    PlaybackChoice{CurveSource::Dv, 2, 0, 40814, CurveCircuit::DvKodiDefault},
    PlaybackChoice{CurveSource::Dv, 1, 0, 40822, CurveCircuit::DvToHdr10},
    PlaybackChoice{CurveSource::Dv, 1, 1, 40823, CurveCircuit::DvToHdr10Calibrated},
    PlaybackChoice{CurveSource::Dv, 1, 2, 40922, CurveCircuit::DvToHdr10Plus},
    PlaybackChoice{CurveSource::Dv, 6, 0, 41130, CurveCircuit::DvToSdr},
    PlaybackChoice{CurveSource::Dv, 7, 0, 41221, CurveCircuit::DvToLldv},
};

constexpr const PlaybackChoice* FindPlaybackChoice(CurveSource source, int output, int method = 0)
{
  if (source == CurveSource::Hdr10 && output == CUSTOM_SDR)
    output = 4; // legacy HDR10 to SDR selector
  if (source != CurveSource::Dv || output != 1)
    method = 0;
  for (const auto& choice : PLAYBACK_CHOICES)
    if (choice.source == source && choice.output == output && choice.method == method)
      return &choice;
  return nullptr;
}

inline std::vector<PlaybackChoice> PlaybackChoices(CurveSource source, bool ai)
{
  std::vector<PlaybackChoice> choices;
  for (const auto& choice : PLAYBACK_CHOICES)
    if (choice.source == source && (ai || !choice.aiOnly))
    {
      choices.push_back(choice);
      choices.back().circuit=VisibleCurve(choice.circuit);
    }
  return choices;
}

// Keep the canonical choice indices: capability admission also uses these indices.
constexpr bool LegacyChoiceAllowed(const PlaybackChoice& choice, bool enabled)
{
  return enabled || !choice.adaptive;
}

constexpr DVBRIDGE::OutputTransport ChoiceTransport(const PlaybackChoice& choice)
{
  using namespace DVBRIDGE;
  if (choice.source == CurveSource::Dv)
    return TransportForMode(static_cast<OutputMode>(choice.output));
  const bool tvLed = (choice.source == CurveSource::Sdr && choice.output == 2) ||
                     (choice.source == CurveSource::Hdr10 && (choice.output == 1 || choice.output == 2)) ||
                     (choice.source == CurveSource::Hdr10Plus && choice.output == 3) ||
                     (choice.source == CurveSource::Hlg && choice.output == 1);
  return tvLed ? OutputTransport::TVLed : OutputTransport::Auto;
}

inline std::vector<int> VisiblePlaybackChoiceIndices(
    const std::vector<PlaybackChoice>& choices,
    bool legacyEnabled,
    DVBRIDGE::OutputTransport transport = DVBRIDGE::OutputTransport::Auto)
{
  std::vector<int> visible;
  for (size_t i = 0; i < choices.size(); ++i)
    if (LegacyChoiceAllowed(choices[i], legacyEnabled) &&
        DVBRIDGE::AllowsTransport(transport, ChoiceTransport(choices[i])))
      visible.push_back(static_cast<int>(i));
  return visible;
}

constexpr std::optional<CurveCircuit> PlaybackCurve(CurveSource source, int output, int method = 0)
{
  const auto* choice = FindPlaybackChoice(source, output, method);
  return choice ? choice->circuit : std::nullopt;
}

inline std::optional<CurveCircuit> SourceSdrCurve(bool authoredDV, bool dvSource,
                                                  bool hlg, bool hdr10Plus)
{
  if (authoredDV) return PlaybackCurve(CurveSource::Dv, 6);
  if (dvSource) return std::nullopt;
  if (hlg) return PlaybackCurve(CurveSource::Hlg, 2);
  if (hdr10Plus) return PlaybackCurve(CurveSource::Hdr10Plus, 4);
  return std::nullopt;
}

// Basic DV -> HDR10 has a per-movie target, not the target of the current
// or previously viewed film. Store a compatible family; validate at playback.
inline bool FitsDefaultCurve(const Curve& curve, CurveCircuit circuit, float target)
{
  const auto* signature = Describe(circuit);
  return signature && (circuit == CurveCircuit::DvToHdr10 ?
      curve.route == signature->route && ValidPoints(curve) :
      FitsTarget(curve, signature->route, target));
}
}
