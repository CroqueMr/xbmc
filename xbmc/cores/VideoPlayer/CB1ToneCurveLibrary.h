/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "CB1ProcessingTweaks.h"
#include "CB1ProcessingLut.h"
#include "CB1Clf.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <sys/file.h>
#include <unistd.h>
#include <utility>
#include <tuple>
#include <vector>

#include <libplacebo/cb1_processing.h>
#include <nlohmann/json.hpp>
#ifndef PCRE2_CODE_UNIT_WIDTH
#define PCRE2_CODE_UNIT_WIDTH 8
#endif
#include <pcre2.h>

namespace CB1::ToneCurves
{
// Persisted route numbers form part of the version 1 profile format.
enum class Route { SdrToSdr = 0, SdrToHdr10 = 1, HdrToSdr = 2, HdrToHdr10 = 3 };
enum class CurveCircuit
{
  SdrRendering,
  SdrToHdr10,
  Hdr10ToSdr,
  Hdr10Rendering, // Reserved index for profiles saved before HDR10 Native replaced this choice.
  DvToSdr,
  DvToHdr10,
  DvToHdr10Calibrated,
  DvToLldv,
  HlgToSdr,
  Hdr10PlusToSdr,
  DvToDvReference,
  DvToDvMaster,
  SdrDefault,
  Hdr10Native,
  HlgNative,
  Hdr10PlusKodiDefault,
  DvKodiDefault,
  Hdr10ToDv,
  HlgToDv,
  Hdr10PlusToDv,
  Hdr10PlusNative,
  DvToHdr10Plus,
  SdrExpansionHdr10, // Reserved index for profiles saved before SDR to HDR10 was consolidated.
  SdrExpansionDv,
};

struct CircuitSignature
{
  CurveCircuit circuit;
  const char* key;
  Route route;
};

inline constexpr std::array CIRCUITS{
    CircuitSignature{CurveCircuit::SdrRendering, "sdr-rendering", Route::SdrToSdr},
    CircuitSignature{CurveCircuit::SdrToHdr10, "sdr-hdr10", Route::SdrToHdr10},
    CircuitSignature{CurveCircuit::Hdr10ToSdr, "hdr10-sdr", Route::HdrToSdr},
    CircuitSignature{CurveCircuit::Hdr10Rendering, "hdr10-rendering", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::DvToSdr, "dv-sdr", Route::HdrToSdr},
    CircuitSignature{CurveCircuit::DvToHdr10, "dv-hdr10", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::DvToHdr10Calibrated, "dv-hdr10-calibrated", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::DvToLldv, "dv-lldv", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::HlgToSdr, "hlg-sdr", Route::HdrToSdr},
    CircuitSignature{CurveCircuit::Hdr10PlusToSdr, "hdr10plus-sdr", Route::HdrToSdr},
    CircuitSignature{CurveCircuit::DvToDvReference, "dv-dv-reference", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::DvToDvMaster, "dv-dv-master", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::SdrDefault, "sdr-default", Route::SdrToSdr},
    CircuitSignature{CurveCircuit::Hdr10Native, "hdr10-native", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::HlgNative, "hlg-native", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::Hdr10PlusKodiDefault, "hdr10plus-kodi-default", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::DvKodiDefault, "dv-kodi-default", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::Hdr10ToDv, "hdr10-dv", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::HlgToDv, "hlg-dv", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::Hdr10PlusToDv, "hdr10plus-dv", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::Hdr10PlusNative, "hdr10plus-native", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::DvToHdr10Plus, "dv-hdr10plus", Route::HdrToHdr10},
    CircuitSignature{CurveCircuit::SdrExpansionHdr10, "sdr-expanded-hdr10", Route::SdrToHdr10},
    CircuitSignature{CurveCircuit::SdrExpansionDv, "sdr-expanded-dv", Route::SdrToHdr10},
};

inline constexpr bool RetiredPlaybackCircuit(CurveCircuit circuit)
{
  return circuit == CurveCircuit::Hdr10Rendering || circuit == CurveCircuit::SdrExpansionHdr10;
}

inline const CircuitSignature* Describe(CurveCircuit circuit)
{
  const auto found = std::find_if(CIRCUITS.begin(), CIRCUITS.end(),
                                  [circuit](const auto& entry) { return entry.circuit == circuit; });
  return found == CIRCUITS.end() ? nullptr : &*found;
}

inline std::optional<CurveCircuit> ManagedCircuit(Route route)
{
  switch (route)
  {
    case Route::SdrToSdr:
      return CurveCircuit::SdrRendering;
    case Route::SdrToHdr10:
      return CurveCircuit::SdrToHdr10;
    case Route::HdrToSdr:
      return CurveCircuit::Hdr10ToSdr;
    case Route::HdrToHdr10:
      return CurveCircuit::Hdr10Native;
  }
  return std::nullopt;
}

enum class Result { Ok, Invalid, DuplicateName, Conflict, StorageError };

struct Point
{
  float sourceNits, outputNits;
};

enum class RangeType
{
  Below, Around, Above, LowShelf, HighShelf, Expansion, Compressor, Offset, ShadowCompressor, ShadowLift
};
inline bool IsRangeCompressor(RangeType type)
{
  return type == RangeType::Compressor || type == RangeType::ShadowCompressor;
}
enum class RangeShape { Standard, Progressive, Late };
enum class BaseCurve
{
  Neutral, HdrToSdr, SdrToHdr, HdrPeakExpansion, HdrCompressor,
  ConversionIdentity, SdrReference, SdrBrightRoom, SdrSoftExpansion, SdrExtendedExpansion,
  Bt2408, Bt2446A, Bt2446AInverse, DynamicCompression, LibplaceboCompression,
};
constexpr unsigned PROFILE_SCHEMA_MAX = 14;
inline constexpr size_t MAX_TONAL_RANGES = 4;
struct TonalRange
{
  RangeType type;
  float anchorNits, gainStops, widthStops;
  RangeShape shape;
  bool enabled;
  std::string name{};
  float parameter{}; // Expansion curvature, ratio, offset, or shadow lift strength.
  float blackLiftNits{};
  bool operator==(const TonalRange&) const = default;
};

inline bool ValidBandName(std::string_view name)
{
  size_t characters = 0;
  for (const unsigned char byte : name)
  {
    if (byte < 32 || byte == 127)
      return false;
    if ((byte & 0xC0) != 0x80 && ++characters > 25)
      return false;
  }
  return name.size() <= 100;
}

inline auto RangeKey(const TonalRange& range)
{
  return std::tuple{range.type, range.anchorNits, range.widthStops, range.shape, range.parameter,
                    range.blackLiftNits};
}

struct EffectiveRanges
{
  std::array<TonalRange, MAX_TONAL_RANGES> rows{};
  size_t count{};
};

inline EffectiveRanges ResolveRangeGains(const std::vector<TonalRange>& authored)
{
  EffectiveRanges ranges;
  if (authored.size() > MAX_TONAL_RANGES)
    return ranges;
  double offset = 0;
  for (const auto& row : authored)
  {
    if (!row.enabled)
      continue;
    if (row.type == RangeType::Offset)
    {
      offset += row.parameter;
      continue;
    }
    const bool shadowLift = row.type == RangeType::ShadowLift;
    if (shadowLift ? !row.parameter && !row.blackLiftNits :
        IsRangeCompressor(row.type) ? row.parameter == 1 : !row.gainStops)
      continue;
    const bool legacy = row.type == RangeType::Below || row.type == RangeType::Above;
    ranges.rows[ranges.count++] = {row.type, row.anchorNits, row.gainStops,
        legacy ? 0 : row.widthStops, legacy ? row.shape : RangeShape::Standard,
        true, {}, row.parameter, row.blackLiftNits};
  }
  std::sort(ranges.rows.begin(), ranges.rows.begin() + ranges.count,
            [](const TonalRange& a, const TonalRange& b) {
              return std::tuple{RangeKey(a), a.gainStops} < std::tuple{RangeKey(b), b.gainStops};
            });
  size_t merged = 0;
  for (size_t i = 0; i < ranges.count;)
  {
    auto range = ranges.rows[i++];
    double gain = range.gainStops;
    while (i < ranges.count && range.type < RangeType::Expansion &&
           RangeKey(range) == RangeKey(ranges.rows[i]))
      gain += ranges.rows[i++].gainStops;
    if (gain != 0 || IsRangeCompressor(range.type) || range.type == RangeType::ShadowLift)
    {
      range.gainStops = static_cast<float>(gain);
      ranges.rows[merged++] = range;
    }
  }
  if (offset)
    ranges.rows[merged++] = {RangeType::Offset, 0, 0, 0, RangeShape::Standard, true, {},
                             static_cast<float>(offset)};
  ranges.count = merged;
  return ranges;
}

enum class ShadowPreset { Default, Open, Deep, Custom };
enum class HighlightPreset { Default, Soft, Detail, Custom };
struct SourceCompressor : pl_cb1_compressor
{
  bool operator==(const SourceCompressor& other) const
  {
    return threshold_nits == other.threshold_nits && ratio == other.ratio &&
           knee_stops == other.knee_stops;
  }
};

struct AdvancedSettings
{
  float sourcePeakNits{}, referenceWhiteNits{};
  ShadowPreset shadowPreset{ShadowPreset::Default};
  float shadowTransition{};
  bool shadowRelative{true};
  float shadowStrength{};
  HighlightPreset highlightPreset{HighlightPreset::Default};
  float highlightTransition{};
  bool highlightRelative{true};
  float highlightStrength{};

  std::optional<std::vector<TonalRange>> tonalRanges;
  bool autoPeak{};
  BaseCurve baseCurve{BaseCurve::Neutral};
  bool conversionPreset{};
  float peakRollOffNits{}, expansionStartNits{};
  SourceCompressor compressor{};
  float dynamicThresholdNits{}, dynamicStrength{};
  // Playback evidence for Studio sampling, never serialised with the profile.
  std::optional<float> previewDynamicSceneNits{};
  float previewDynamicFallbackNits{}, previewDynamicAverageNits{};

  bool Active() const
  {
    return tonalRanges ? peakRollOffNits > 0 || expansionStartNits > 0 ||
                         ResolveRangeGains(*tonalRanges).count != 0 :
                        shadowStrength != 0 || highlightStrength != 0;
  }
  bool operator==(const AdvancedSettings&) const = default;
};

inline AdvancedSettings MakeAdvancedPreset(ShadowPreset shadow, HighlightPreset highlight)
{
  AdvancedSettings settings;
  settings.shadowPreset = shadow;
  if (shadow == ShadowPreset::Open || shadow == ShadowPreset::Deep)
  {
    settings.shadowTransition = .1f;
    settings.shadowStrength = shadow == ShadowPreset::Open ? .35f : -.35f;
  }
  settings.highlightPreset = highlight;
  if (highlight == HighlightPreset::Soft || highlight == HighlightPreset::Detail)
  {
    settings.highlightTransition = highlight == HighlightPreset::Soft ? .65f : .5f;
    settings.highlightStrength = highlight == HighlightPreset::Soft ? .35f : .65f;
  }
  return settings;
}

struct QuickPreview
{
  std::vector<std::array<float,2>> points;
  std::vector<std::array<float,2>> basePoints;
  std::vector<std::array<float,2>> sourcePoints, outputPoints;
  float resolvedPeak{}, gainScale{1};
  float sourcePeak{}, rollOffStart{};
  bool representative{}, noHighlightHeadroom{};
  float shadowMinimum{}, shadowMaximum{};
  float highlightMinimum{}, highlightMaximum{};
  float shadowEnd{}, highlightStart{};
};

struct Curve
{
  uint64_t id{0}, revision{0};
  std::string name;
  Route route{Route::SdrToSdr};
  float targetNits{100};
  float whiteNits{}, blackNits{-1}, gamma{};
  int gamut{};
  std::vector<Point> points;
  bool curveEnabled{true};
  Processing::Tweaks tweaks{};
  std::shared_ptr<const Processing::Lut1D> lut;
  std::optional<AdvancedSettings> advanced;
};

inline bool HasConversionPreset(const Curve& curve)
{
  return curve.advanced && curve.advanced->conversionPreset;
}

inline float FixedBasePeak(BaseCurve base)
{
  switch (base)
  {
    case BaseCurve::Bt2446A:
    case BaseCurve::SdrReference: return 100;
    case BaseCurve::SdrBrightRoom: return 200;
    case BaseCurve::SdrSoftExpansion: return 600;
    case BaseCurve::Bt2408: return 203;
    case BaseCurve::Bt2446AInverse:
    case BaseCurve::SdrExtendedExpansion: return 1000;
    default: return 0;
  }
}

inline pl_cb1_hdr_mapping StandardConversionBase(const Curve& curve)
{
  if (!HasConversionPreset(curve))
    return {};
  switch (curve.advanced->baseCurve)
  {
    case BaseCurve::Bt2408: return {0, 203, 0, {}, PL_CB1_BASE_BT2408};
    case BaseCurve::Bt2446A: return {0, 100, 0, {}, PL_CB1_BASE_BT2446A};
    case BaseCurve::Bt2446AInverse: return {0, 1000, 0, {}, PL_CB1_BASE_BT2446A_INVERSE};
    default: return {};
  }
}

inline bool HasConversionIdentity(const Curve& curve)
{
  return HasConversionPreset(curve) && curve.advanced->baseCurve == BaseCurve::ConversionIdentity;
}

inline bool HasSdrExpansionBase(const Curve& curve)
{
  if (!HasConversionPreset(curve) || curve.route != Route::SdrToHdr10)
    return false;
  const auto base = curve.advanced->baseCurve;
  return base == BaseCurve::SdrToHdr || base == BaseCurve::SdrSoftExpansion ||
      base == BaseCurve::SdrExtendedExpansion;
}

inline float SourceFilterDomain(const Curve& curve, float peak)
{
  return curve.route == Route::HdrToSdr ? 10000 : std::max(PL_CB1_SDR_SUPERWHITE_NITS, peak);
}

inline bool HasPeakExpansion(const Curve& curve)
{
  return HasConversionPreset(curve) && curve.advanced->baseCurve == BaseCurve::HdrPeakExpansion;
}

inline bool HasHdrPeakCompressor(const Curve& curve)
{
  return (curve.route == Route::HdrToHdr10 || curve.route == Route::SdrToSdr) && HasConversionPreset(curve) &&
      curve.advanced->baseCurve == BaseCurve::HdrCompressor;
}

inline bool HasDynamicCompression(const Curve& curve)
{
  return HasConversionPreset(curve) &&
      (curve.advanced->baseCurve == BaseCurve::DynamicCompression ||
       curve.advanced->baseCurve == BaseCurve::LibplaceboCompression);
}

inline bool UsesNativeBaseMapping(const Curve& curve)
{
  return HasPeakExpansion(curve) || HasHdrPeakCompressor(curve) ||
      (HasDynamicCompression(curve) && curve.route != Route::HdrToSdr);
}

inline bool SupportsHdrBaseMapping(CurveCircuit circuit)
{
  const auto* signature = Describe(circuit);
  return signature && (signature->route == Route::HdrToHdr10 || signature->route == Route::SdrToSdr);
}

inline float HdrBaseTarget(const Curve& curve, std::optional<CurveCircuit> circuit, float target)
{
  if (circuit == CurveCircuit::DvToLldv)
    return target;
  if (circuit == CurveCircuit::Hdr10Rendering || circuit == CurveCircuit::DvToHdr10)
    return curve.targetNits;
  return std::min(curve.targetNits, target);
}

inline pl_cb1_hdr_mapping HdrBase(const Curve& curve, float target, float source = 0)
{
  if (HasDynamicCompression(curve))
  {
    const auto& a = *curve.advanced;
    const float fallback = a.previewDynamicFallbackNits > 0 ? a.previewDynamicFallbackNits :
        curve.route == Route::SdrToSdr ? 100.0f : 1000.0f;
    if (a.baseCurve == BaseCurve::LibplaceboCompression)
      return {source, target, 0, {}, PL_CB1_BASE_DYNAMIC_LIBPLACEBO,
          {0, 1, fallback, a.previewDynamicAverageNits}};
    return {source, target, 0, {}, PL_CB1_BASE_DYNAMIC_COMPRESSION,
        {std::min(a.dynamicThresholdNits, target * .99f), a.dynamicStrength, fallback, 0}};
  }
  if (HasPeakExpansion(curve))
  {
    if (curve.route == Route::SdrToSdr)
      source = std::min(100.0f, target * .8f);
    return {source, target, curve.advanced->expansionStartNits, {}, PL_CB1_BASE_HDR};
  }
  if (HasHdrPeakCompressor(curve))
    return {0, target, 0, curve.advanced->compressor, PL_CB1_BASE_HDR};
  return {};
}

inline float ConversionOutputPeak(const Curve& curve, float circuitPeak)
{
  if (!HasConversionPreset(curve) || UsesNativeBaseMapping(curve))
    return circuitPeak;
  if (const float fixed = FixedBasePeak(curve.advanced->baseCurve))
    return fixed;
  return curve.advanced->autoPeak ? circuitPeak : curve.targetNits;
}

inline bool ValidRoute(Route route)
{
  return route >= Route::SdrToSdr && route <= Route::HdrToHdr10;
}

inline float SourcePeak(Route route)
{
  return route == Route::HdrToSdr || route == Route::HdrToHdr10 ? 10000.0f : 100.0f;
}

inline bool ValidTarget(Route route, float targetNits)
{
  const bool hdr = route == Route::SdrToHdr10 || route == Route::HdrToHdr10;
  return ValidRoute(route) && targetNits >= (hdr ? 50 : 20) && targetNits <= (hdr ? 10000 : 500);
}

inline bool ValidProfileTarget(const Curve& curve)
{
  const bool hdr = curve.route == Route::SdrToHdr10 || curve.route == Route::HdrToHdr10;
  if (!ValidTarget(curve.route, curve.targetNits) ||
      !(curve.whiteNits == 0 || (curve.route == Route::SdrToHdr10 &&
          curve.whiteNits >= 20 && curve.whiteNits <= std::min(1000.0f, curve.targetNits))) ||
      !(curve.blackNits == -1 || (curve.blackNits >= 0 && curve.blackNits <= 5)) ||
      !(curve.gamma == 0 || (!hdr && curve.gamma >= 1.8f && curve.gamma <= 2.8f)) ||
      curve.gamut < 0 || curve.gamut > 3 || (!hdr && curve.gamut == 2))
    return false;
  return true;
}

inline bool ValidPoints(const Curve& curve)
{
  if (!curve.curveEnabled || !ValidProfileTarget(curve) || curve.points.size() < 2 || curve.points.size() > 16 ||
      curve.points.front().sourceNits != 0 || curve.points.front().outputNits != 0 ||
      curve.points.back().sourceNits != SourcePeak(curve.route))
    return false;

  float lastSource = -1, lastOutput = 0;
  for (const auto& point : curve.points)
  {
    if (!(point.sourceNits > lastSource && point.sourceNits <= 10000 &&
          point.outputNits >= lastOutput && point.outputNits <= curve.targetNits))
      return false;
    lastSource = point.sourceNits;
    lastOutput = point.outputNits;
  }
  return true;
}

inline std::optional<Processing::LutPrimaries> LutPrimariesForGamut(int gamut)
{
  using Processing::LutPrimaries;
  switch (gamut)
  {
    case 1: return LutPrimaries::Bt709;
    case 2: return LutPrimaries::P3D65;
    case 3: return LutPrimaries::Bt2020;
    default: return {};
  }
}

inline unsigned AdvancedSchema(const Curve& curve)
{
  if (!curve.advanced || !curve.advanced->tonalRanges)
    return 4;
  if (HasDynamicCompression(curve))
    return 14;
  if (curve.advanced->baseCurve >= BaseCurve::ConversionIdentity ||
      (curve.route == Route::SdrToSdr &&
       (curve.advanced->baseCurve == BaseCurve::HdrCompressor || curve.advanced->baseCurve == BaseCurve::HdrPeakExpansion)))
    return 13;
  if (curve.advanced->baseCurve == BaseCurve::HdrCompressor)
    return 12;
  if (HasPeakExpansion(curve) || curve.advanced->expansionStartNits > 0)
    return 11;
  if (curve.advanced->peakRollOffNits > 0 ||
      std::ranges::any_of(*curve.advanced->tonalRanges, [](const TonalRange& range) {
        return range.type == RangeType::ShadowLift;
      }))
    return 10;
  if (curve.advanced->conversionPreset)
    return 9;
  unsigned version = 5;
  for (const TonalRange& range : *curve.advanced->tonalRanges)
  {
    if (range.type == RangeType::ShadowCompressor)
      return 8;
    if (range.type == RangeType::Offset)
      version = 7;
    else if (range.type > RangeType::Above || range.anchorNits >= curve.targetNits ||
             range.anchorNits <= curve.blackNits)
      version = std::max(version, 6u);
  }
  return version;
}

inline bool ValidAdvanced(const Curve& curve)
{
  if (!curve.advanced)
    return true;
  const auto& a = *curve.advanced;
  const auto bounded = [](float v, float min, float max) {
    return std::isfinite(v) && v >= min && v <= max;
  };
  if (a.tonalRanges)
  {
    const float fixed = FixedBasePeak(a.baseCurve);
    const bool sdrFixed = a.baseCurve == BaseCurve::SdrReference ||
        a.baseCurve == BaseCurve::SdrBrightRoom || a.baseCurve == BaseCurve::Bt2446A;
    const bool sameDomain = curve.route == Route::HdrToHdr10 || curve.route == Route::SdrToSdr;
    const bool dynamic = a.baseCurve == BaseCurve::DynamicCompression;
    const bool spline = a.baseCurve == BaseCurve::LibplaceboCompression;
    const bool correctBase = a.baseCurve == BaseCurve::Neutral ||
        ((dynamic || spline) && curve.route != Route::SdrToHdr10 && a.conversionPreset &&
         !a.autoPeak && !curve.lut && a.peakRollOffNits == 0 &&
         bounded(a.dynamicThresholdNits, 0, std::nextafter(curve.targetNits, 0.0f)) &&
         bounded(a.dynamicStrength, 0, 1)) ||
        (a.baseCurve == BaseCurve::ConversionIdentity && a.conversionPreset && !a.autoPeak &&
         (curve.route == Route::SdrToHdr10 || curve.route == Route::HdrToSdr)) ||
        (fixed && a.conversionPreset && !a.autoPeak && curve.targetNits == fixed &&
         (sdrFixed ? curve.route == Route::HdrToSdr : curve.route == Route::SdrToHdr10)) ||
        (a.baseCurve == BaseCurve::HdrToSdr && curve.route == Route::HdrToSdr) ||
        (a.baseCurve == BaseCurve::SdrToHdr && curve.route == Route::SdrToHdr10) ||
        (a.baseCurve == BaseCurve::HdrCompressor && a.conversionPreset &&
         a.compressor.ratio > 0 && (curve.route == Route::HdrToSdr ||
         (sameDomain && !a.autoPeak && !curve.lut && a.peakRollOffNits == 0 &&
          a.compressor.threshold_nits < curve.targetNits))) ||
        (a.baseCurve == BaseCurve::HdrPeakExpansion && sameDomain &&
         a.conversionPreset && !a.autoPeak && !curve.lut && a.peakRollOffNits == 0 &&
         a.expansionStartNits >= 0 && a.expansionStartNits < curve.targetNits);
    if (!correctBase || (!dynamic && (a.dynamicThresholdNits || a.dynamicStrength)) ||
        !pl_cb1_compressor_valid(a.compressor) ||
        (a.baseCurve != BaseCurve::HdrCompressor && a.compressor.ratio != 0) ||
        (a.baseCurve != BaseCurve::HdrPeakExpansion && a.expansionStartNits != 0) ||
        (a.conversionPreset && a.baseCurve == BaseCurve::Neutral) || a.shadowStrength != 0 || a.highlightStrength != 0 ||
        a.tonalRanges->size() > MAX_TONAL_RANGES ||
        !bounded(a.peakRollOffNits, 0, 10000) ||
        std::ranges::count(*a.tonalRanges, RangeType::ShadowLift, &TonalRange::type) > 1 ||
        !std::ranges::all_of(*a.tonalRanges, [&](const TonalRange& range) {
          if (range.type == RangeType::ShadowLift)
            return bounded(range.anchorNits, .01f, 10000) && range.gainStops == 0 &&
                range.widthStops == 0 && range.shape == RangeShape::Standard &&
                ValidBandName(range.name) && bounded(range.parameter, 0, 2) &&
                bounded(range.blackLiftNits, 0, std::min(.5f, static_cast<float>(.08 * range.anchorNits)));
          if (range.blackLiftNits != 0)
            return false;
          if (range.type == RangeType::Offset)
            return range.anchorNits == 0 && range.gainStops == 0 && range.widthStops == 0 &&
                   range.shape == RangeShape::Standard && ValidBandName(range.name) &&
                   bounded(range.parameter, -1000, 1000);
          const bool compressor = IsRangeCompressor(range.type);
          const bool expansion = range.type == RangeType::Expansion;
          const bool modern = range.type > RangeType::Above;
          const bool legacy = range.type == RangeType::Below || range.type == RangeType::Above;
          const float minimumWidth = modern && !expansion ? .1f :
                                     range.type == RangeType::Around ? .25f : 0.0f;
          return range.type >= RangeType::Below && range.type <= RangeType::ShadowCompressor &&
                 range.shape >= RangeShape::Standard && range.shape <= RangeShape::Late &&
                 bounded(range.anchorNits,
                         expansion || range.type == RangeType::Compressor ? 0.0f : .01f, 10000) &&
                 (!legacy || fixed || a.baseCurve == BaseCurve::ConversionIdentity ||
                  (range.anchorNits < curve.targetNits && range.anchorNits > curve.blackNits)) &&
                 ValidBandName(range.name) &&
                 bounded(range.gainStops, compressor || expansion ? 0 : -4, compressor ? 0 : 4) &&
                 bounded(range.widthStops, minimumWidth, expansion ? 0 : 8) &&
                 (compressor ? bounded(range.parameter, 1, 16) :
                  expansion ? bounded(range.parameter, .25f, 4) : range.parameter == 0);
        }))
      return false;
  }
  else if (a.autoPeak || a.baseCurve != BaseCurve::Neutral || a.conversionPreset ||
           a.peakRollOffNits != 0 || a.expansionStartNits != 0 || a.compressor != SourceCompressor{} ||
           a.dynamicThresholdNits || a.dynamicStrength)
    return false;

  return !curve.curveEnabled && curve.points.empty() &&
      curve.tweaks.Get(Processing::Tweak::Mapping) == 0 &&
      bounded(a.sourcePeakNits, 0, SourcePeak(curve.route)) &&
      bounded(a.referenceWhiteNits, 0, FixedBasePeak(a.baseCurve) ?
          (curve.route == Route::HdrToSdr ? 500 : 10000) : curve.targetNits) &&
      a.shadowPreset >= ShadowPreset::Default && a.shadowPreset <= ShadowPreset::Custom &&
      a.highlightPreset >= HighlightPreset::Default && a.highlightPreset <= HighlightPreset::Custom &&
      bounded(a.shadowStrength, -1, 1) && bounded(a.highlightStrength, 0, 1) &&
      bounded(a.shadowTransition, 0, a.shadowRelative ? 1 : curve.targetNits) &&
      bounded(a.highlightTransition, 0, a.highlightRelative ? 1 : curve.targetNits) &&
      (a.shadowPreset != ShadowPreset::Default || a.shadowStrength == 0) &&
      (a.shadowPreset != ShadowPreset::Open || a.shadowStrength >= 0) &&
      (a.shadowPreset != ShadowPreset::Deep || a.shadowStrength <= 0) &&
      (a.highlightPreset != HighlightPreset::Default || a.highlightStrength == 0) &&
      (!a.highlightRelative || a.highlightStrength == 0 || a.highlightTransition < 1);
}

inline bool ValidProfile(const Curve& curve)
{
  if (!ValidAdvanced(curve))
    return false;
  if (curve.curveEnabled && curve.tweaks.Get(Processing::Tweak::Mapping) != 0)
    return false;
  if (curve.lut)
  {
    const auto primaries = LutPrimariesForGamut(curve.gamut);
    if (!curve.lut->Matches({curve.route, primaries.value_or(curve.lut->Contract().primaries),
                             Processing::LutTransfer::Linear, curve.targetNits,
                             curve.lut->Contract().xy}))
      return false;
  }
  return ValidProfileTarget(curve) && (curve.curveEnabled ? ValidPoints(curve) : curve.points.empty());
}

inline bool FitsTarget(const Curve& curve, Route route, float peak)
{
  return curve.route == route && ValidPoints(curve) && ValidTarget(route, peak) &&
         curve.points.back().outputNits <= peak;
}

// Unlike curve-only editor checks, an active calibration has to agree with the
// actual target primaries and peak. A neutral LUT introduces no such restriction.
inline bool FitsProfileTarget(const Curve& profile, Route route, float peak,
                              std::optional<Processing::LutPrimaries> primaries = {},
                              Processing::LutXY xy = {})
{
  return ValidProfile(profile) && profile.route == route && ValidTarget(route, peak) &&
         (!profile.curveEnabled || profile.points.back().outputNits <= peak) &&
         (!profile.lut || profile.lut->Identity() ||
          (primaries && profile.lut->Matches({route, *primaries, Processing::LutTransfer::Linear, peak, xy})));
}

// Called after acceptance in the editor. The original curve remains in the snapshot.
inline bool Adapt(Curve& draft, Route route, float targetNits)
{
  if (!ValidPoints(draft) || !ValidTarget(route, targetNits))
    return false;
  if (draft.route == route && draft.targetNits == targetNits)
    return true;
  // Do not adapt display calibration to an undeclared target or route.
  if (draft.lut)
    return false;
  Curve adapted = draft;
  const double sourceScale = static_cast<double>(SourcePeak(route)) / static_cast<double>(SourcePeak(draft.route));
  const double outputScale = static_cast<double>(targetNits) / static_cast<double>(draft.targetNits);
  for (auto& point : adapted.points)
  {
    point.sourceNits = static_cast<float>(static_cast<double>(point.sourceNits) * sourceScale);
    point.outputNits = static_cast<float>(static_cast<double>(point.outputNits) * outputScale);
  }
  adapted.targetNits = targetNits;
  adapted.route = route;
  if (route == Route::SdrToHdr10)
    adapted.whiteNits = std::min(adapted.whiteNits, targetNits);
  else
    adapted.whiteNits = 0;
  if (route == Route::SdrToHdr10 || route == Route::HdrToHdr10)
    adapted.gamma = 0;
  else if (adapted.gamut == 2)
    adapted.gamut = 0;
  adapted.id = adapted.revision = 0;
  if (!ValidPoints(adapted))
    return false;
  draft = std::move(adapted);
  return true;
}

#if defined(CB1_ENABLE_ADAPTIVE_PRESET_LAB)
inline constexpr bool AdaptivePresetLab = true;
#else
inline constexpr bool AdaptivePresetLab = false;
#endif
enum class CB1BuiltInPreset { None, Adaptive };
struct PresetChoice
{
  CB1BuiltInPreset preset{};
  uint64_t id{}, revision{};
  bool operator==(const PresetChoice&) const = default;
  bool adaptive() const { return preset==CB1BuiltInPreset::Adaptive; }
  bool none() const { return !adaptive() && !id; }
  static PresetChoice Adaptive() { return {CB1BuiltInPreset::Adaptive}; }
  static PresetChoice User(uint64_t id,uint64_t revision) { return {CB1BuiltInPreset::None,id,revision}; }
  bool Valid() const { return adaptive() ? !id && !revision : bool(id)==bool(revision); }
};
inline bool OffersAdaptivePreset(CurveCircuit circuit)
{
  return circuit==CurveCircuit::DvToDvReference || circuit==CurveCircuit::Hdr10ToDv;
}
struct StoredPreset
{
  uint64_t assigned{}, revision{};
  std::optional<PresetChoice> recipe;
  bool operator==(const StoredPreset&) const = default;
};

struct Snapshot
{
  std::vector<Curve> curves;
  std::array<uint64_t, CIRCUITS.size()> assignments{};
  std::map<std::string, uint64_t> unknownAssignments;
  std::map<std::string, bool> adaptivePresets;
  uint64_t lastId{};
  unsigned schema{2};

  const Curve* Find(uint64_t id) const
  {
    const auto it = std::find_if(curves.begin(), curves.end(),
                                 [id](const Curve& c) { return c.id == id; });
    return it != curves.end() ? &*it : nullptr;
  }

  const Curve* Assigned(CurveCircuit circuit) const
  {
    const auto* signature = Describe(circuit);
    if (!signature)
      return nullptr;
    const auto* curve = Find(assignments[signature - CIRCUITS.data()]);
    return curve && curve->route == signature->route ? curve : nullptr;
  }

  // The original four route slots migrate to the corresponding managed circuits.
  const Curve* Assigned(Route route) const
  {
    const auto circuit = ManagedCircuit(route);
    return circuit ? Assigned(*circuit) : nullptr;
  }
};

enum class ProfileStatus { None, Bypassed, Unsupported, Ready };
struct ProfileAdmission
{
  ProfileStatus status{ProfileStatus::None};
  uint64_t rememberedId{};
  const Curve* active{};
};
inline ProfileAdmission ResolveProfile(const Snapshot& snapshot, CurveCircuit circuit, bool enabled,
                                       const Processing::Capabilities& capabilities)
{
  const auto* profile=snapshot.Assigned(circuit);
  if (!profile) return {};
  if (!enabled) return {ProfileStatus::Bypassed,profile->id,nullptr};
  if (!ValidProfile(*profile) || (profile->curveEnabled && !capabilities.curve) ||
      (profile->advanced && !capabilities.advanced) ||
      !capabilities.Supports(profile->tweaks) ||
      (profile->lut && !profile->lut->Identity() && !capabilities.lut))
    return {ProfileStatus::Unsupported,profile->id,nullptr};
  return {ProfileStatus::Ready,profile->id,profile};
}

// Import only explicitly selected settings. Display target, profile identity,
// assignment and all unselected values belong to the destination.
inline bool ImportSettings(Curve& draft, const Curve& from, const std::vector<std::string>& elements)
{
  if (!ValidProfile(from) || elements.empty())
    return false;
  Curve next = draft;
  for (const auto& key : elements)
  {
    if (key == "lut")
    {
      next.lut = from.lut;
      continue;
    }
    if (key == "advanced" || key.starts_with("quick."))
    {
      if (!from.advanced || next.curveEnabled || next.tweaks.Get(Processing::Tweak::Mapping) != 0)
        return false;
      if (!next.advanced)
        next.advanced.emplace();
      const auto& src = *from.advanced;
      auto& dst = *next.advanced;
      if (key == "advanced")
        dst = src;
      else if (key == "quick.ranges")
      {
        if (!src.tonalRanges)
          return {};
        dst = src;
      }
      else if (key == "quick.shadows")
      {
        dst.shadowPreset = src.shadowPreset;
        dst.shadowTransition = src.shadowTransition;
        dst.shadowRelative = src.shadowRelative;
        dst.shadowStrength = src.shadowStrength;
      }
      else if (key == "quick.highlights")
      {
        dst.highlightPreset = src.highlightPreset;
        dst.highlightTransition = src.highlightTransition;
        dst.highlightRelative = src.highlightRelative;
        dst.highlightStrength = src.highlightStrength;
      }
      else if (key == "quick.references")
      {
        dst.sourcePeakNits = src.sourcePeakNits;
        dst.referenceWhiteNits = src.referenceWhiteNits;
      }
      else if (key == "quick.sourcePeakNits") dst.sourcePeakNits = src.sourcePeakNits;
      else if (key == "quick.referenceWhiteNits") dst.referenceWhiteNits = src.referenceWhiteNits;
      else if (key == "quick.shadowPreset") dst.shadowPreset = src.shadowPreset;
      else if (key == "quick.shadowTransition") dst.shadowTransition = src.shadowTransition;
      else if (key == "quick.shadowRelative") dst.shadowRelative = src.shadowRelative;
      else if (key == "quick.shadowStrength") dst.shadowStrength = src.shadowStrength;
      else if (key == "quick.highlightPreset") dst.highlightPreset = src.highlightPreset;
      else if (key == "quick.highlightTransition") dst.highlightTransition = src.highlightTransition;
      else if (key == "quick.highlightRelative") dst.highlightRelative = src.highlightRelative;
      else if (key == "quick.highlightStrength") dst.highlightStrength = src.highlightStrength;
      else return false;
      continue;
    }

    bool found = false;
    for (const auto& d : Processing::DESCRIPTORS)
      if (d.id != Processing::Tweak::Mapping &&
          (key == d.key || (key == "luminance" && d.stage == Processing::Stage::Luminance) ||
           (key == "color" && d.stage == Processing::Stage::Color) ||
           (key == "calibration" && d.stage == Processing::Stage::Calibration)))
      {
        next.tweaks.Set(d.id, from.tweaks.Get(d.id));
        found = true;
      }
    if (!found) return false;
  }
  if (!ValidProfile(next))
    return false;
  draft = std::move(next);
  return true;
}

namespace detail
{
using Json = nlohmann::json;
inline constexpr std::array SHADOW_PRESETS{"default", "open", "deep", "custom"};
inline constexpr std::array HIGHLIGHT_PRESETS{"default", "soft", "detail", "custom"};

template<typename Enum, size_t N>
inline std::optional<Enum> ReadPreset(const Json& value, const std::array<const char*, N>& names)
{
  if (value.is_string())
    for (size_t i = 0; i < N; ++i)
      if (value == names[i]) return static_cast<Enum>(i);
  return {};
}

inline constexpr std::array RANGE_TYPES{
    "below", "around", "above", "lowShelf", "highShelf", "expansion", "compressor", "offset",
    "shadowCompressor", "shadowLift"};
inline constexpr std::array RANGE_SHAPES{"standard", "progressive", "late"};
inline constexpr std::array BASE_CURVES{"neutral", "hdr-to-sdr", "sdr-to-hdr",
    "hdr-peak-expansion", "hdr-compressor", "conversion-identity", "sdr-reference",
    "sdr-bright-room", "sdr-soft-expansion", "sdr-extended-expansion",
    "bt2408", "bt2446-a", "bt2446-a-inverse", "dynamic-compression", "libplacebo-compression"};

inline Json EncodeAdvanced(const AdvancedSettings& a)
{
  Json out = {{"sourcePeakNits", a.sourcePeakNits}, {"referenceWhiteNits", a.referenceWhiteNits},
          {"shadowPreset", SHADOW_PRESETS[static_cast<size_t>(a.shadowPreset)]},
          {"shadowTransition", a.shadowTransition}, {"shadowRelative", a.shadowRelative},
          {"shadowStrength", a.shadowStrength},
          {"highlightPreset", HIGHLIGHT_PRESETS[static_cast<size_t>(a.highlightPreset)]},
          {"highlightTransition", a.highlightTransition}, {"highlightRelative", a.highlightRelative},
          {"highlightStrength", a.highlightStrength}};
  if (a.tonalRanges)
  {
    out["tonalRanges"] = Json::array();
    for (const auto& range : *a.tonalRanges)
    {
      Json row = {{"type", RANGE_TYPES[static_cast<size_t>(range.type)]},
          {"anchorNits", range.anchorNits}, {"gainStops", range.gainStops},
          {"widthStops", range.widthStops}, {"shape", RANGE_SHAPES[static_cast<size_t>(range.shape)]},
          {"enabled", range.enabled}};
      if (!range.name.empty())
        row["name"] = range.name;
      if (IsRangeCompressor(range.type))
        row["ratio"] = range.parameter;
      else if (range.type == RangeType::Expansion)
        row["curvature"] = range.parameter;
      else if (range.type == RangeType::Offset)
        row["offsetNits"] = range.parameter;
      else if (range.type == RangeType::ShadowLift)
      {
        row["strength"] = range.parameter;
        row["blackLiftNits"] = range.blackLiftNits;
      }
      out["tonalRanges"].push_back(std::move(row));
    }
    out["autoPeak"] = a.autoPeak;
    if (a.baseCurve != BaseCurve::Neutral)
      out["baseCurve"] = BASE_CURVES[static_cast<size_t>(a.baseCurve)];
    if (a.conversionPreset)
      out["conversionPreset"] = true;
    if (a.peakRollOffNits > 0)
      out["peakRollOffNits"] = a.peakRollOffNits;
    if (a.baseCurve == BaseCurve::HdrPeakExpansion)
      out["expansionStartNits"] = a.expansionStartNits;
    if (a.baseCurve == BaseCurve::DynamicCompression)
      out["dynamicCompression"] = {{"thresholdNits", a.dynamicThresholdNits},
                                   {"strength", a.dynamicStrength}};
    if (a.compressor.ratio)
      out["compressor"] = {{"thresholdNits", a.compressor.threshold_nits},
          {"ratio", a.compressor.ratio}, {"kneeStops", a.compressor.knee_stops}};
  }
  return out;
}

inline std::optional<AdvancedSettings> DecodeAdvanced(const Json& value)
{
  if (!value.is_object())
    return {};
  const bool ranges = value.contains("tonalRanges");
  const bool peak = value.contains("autoPeak");
  const bool base = value.contains("baseCurve");
  const bool preset = value.contains("conversionPreset");
  const bool rollOff = value.contains("peakRollOffNits");
  const bool expansionStart = value.contains("expansionStartNits");
  const bool compressor = value.contains("compressor");
  const bool dynamic = value.contains("dynamicCompression");
  if (value.size() != 10u + ranges + peak + base + preset + rollOff + expansionStart + compressor + dynamic ||
      (!ranges && (peak || base || preset || rollOff || expansionStart || compressor || dynamic)) ||
      (rollOff && !value["peakRollOffNits"].is_number()) ||
      (expansionStart && (!value["expansionStartNits"].is_number() ||
                         value["expansionStartNits"].get<float>() < 0)) ||
      (preset && (!base || !peak || !value["conversionPreset"].is_boolean() ||
                  !value["conversionPreset"].get<bool>())) ||
      (peak && !value["autoPeak"].is_boolean()))
    return {};
  for (const char* key : {"sourcePeakNits", "referenceWhiteNits", "shadowTransition", "shadowStrength",
                         "highlightTransition", "highlightStrength"})
    if (!value.contains(key) || !value[key].is_number()) return {};
  if (!value.contains("shadowRelative") || !value["shadowRelative"].is_boolean() ||
      !value.contains("highlightRelative") || !value["highlightRelative"].is_boolean() ||
      !value.contains("shadowPreset") || !value.contains("highlightPreset"))
    return {};
  const auto shadow = ReadPreset<ShadowPreset>(value["shadowPreset"], SHADOW_PRESETS);
  const auto highlight = ReadPreset<HighlightPreset>(value["highlightPreset"], HIGHLIGHT_PRESETS);
  if (!shadow || !highlight) return {};
  AdvancedSettings result{value["sourcePeakNits"].get<float>(), value["referenceWhiteNits"].get<float>(),
      *shadow, value["shadowTransition"].get<float>(), value["shadowRelative"].get<bool>(),
      value["shadowStrength"].get<float>(), *highlight, value["highlightTransition"].get<float>(),
      value["highlightRelative"].get<bool>(), value["highlightStrength"].get<float>(), {}, false,
      BaseCurve::Neutral};
  if (!ranges)
    return result;
  const auto& rows = value["tonalRanges"];
  if (!rows.is_array() || rows.size() > MAX_TONAL_RANGES)
    return {};
  if (base)
  {
    const auto decoded = ReadPreset<BaseCurve>(value["baseCurve"], BASE_CURVES);
    if (!decoded)
      return {};
    result.baseCurve = *decoded;
  }
  result.autoPeak = peak && value["autoPeak"].get<bool>();
  result.conversionPreset = preset;
  result.peakRollOffNits = rollOff ? value["peakRollOffNits"].get<float>() : 0;
  if ((result.baseCurve == BaseCurve::HdrPeakExpansion) != expansionStart)
    return {};
  result.expansionStartNits = expansionStart ? value["expansionStartNits"].get<float>() : 0;
  if (compressor)
  {
    const auto& c = value["compressor"];
    if (!c.is_object() || c.size() != 3 || !c.contains("thresholdNits") ||
        !c["thresholdNits"].is_number() || !c.contains("ratio") || !c["ratio"].is_number() ||
        !c.contains("kneeStops") || !c["kneeStops"].is_number())
      return {};
    result.compressor = {c["thresholdNits"].get<float>(), c["ratio"].get<float>(), c["kneeStops"].get<float>()};
    if (!pl_cb1_compressor_valid(result.compressor) || !result.compressor.ratio)
      return {};
  }
  if ((result.baseCurve == BaseCurve::DynamicCompression) != dynamic)
    return {};
  if (dynamic)
  {
    const auto& d = value["dynamicCompression"];
    if (!d.is_object() || d.size() != 2 || !d.contains("thresholdNits") ||
        !d["thresholdNits"].is_number() || !d.contains("strength") || !d["strength"].is_number())
      return {};
    result.dynamicThresholdNits = d["thresholdNits"].get<float>();
    result.dynamicStrength = d["strength"].get<float>();
  }
  result.tonalRanges.emplace();
  for (const auto& row : rows)
  {
    if (!row.is_object() ||
        !row.contains("type") || !row.contains("shape") ||
        !row.contains("enabled") || !row["enabled"].is_boolean() ||
        (row.contains("name") && (!row["name"].is_string() ||
                                 !ValidBandName(row["name"].get_ref<const std::string&>()))))
      return {};
    for (const char* key : {"anchorNits", "gainStops", "widthStops"})
      if (!row.contains(key) || !row[key].is_number())
        return {};
    const auto type = ReadPreset<RangeType>(row["type"], RANGE_TYPES);
    const auto shape = ReadPreset<RangeShape>(row["shape"], RANGE_SHAPES);
    if (!type || !shape)
      return {};
    const bool shadowLift = *type == RangeType::ShadowLift;
    const char* parameter = shadowLift ? "strength" : IsRangeCompressor(*type) ? "ratio" :
                            *type == RangeType::Expansion ? "curvature" :
                            *type == RangeType::Offset ? "offsetNits" : nullptr;
    if (row.size() != 6u + row.contains("name") + bool(parameter) + shadowLift ||
        (parameter && (!row.contains(parameter) || !row[parameter].is_number())) ||
        (shadowLift && (!row.contains("blackLiftNits") || !row["blackLiftNits"].is_number())))
      return {};
    result.tonalRanges->push_back({*type, row["anchorNits"].get<float>(),
        row["gainStops"].get<float>(), row["widthStops"].get<float>(), *shape,
        row["enabled"].get<bool>(), row.value("name", std::string{}),
        parameter ? row[parameter].get<float>() : 0.0f,
        shadowLift ? row["blackLiftNits"].get<float>() : 0.0f});
  }
  return result;
}

// PCRE2 is already linked by Kodi. UTF mode uses Unicode case pairs independently
// of the GUI locale. Literal patterns keep punctuation in curve names literal.
class NamePattern
{
public:
  explicit NamePattern(const std::string& pattern, uint32_t options)
    : m_code(nullptr, pcre2_code_free_8), m_match(nullptr, pcre2_match_data_free_8)
  {
    int error;
    PCRE2_SIZE offset;
    m_code.reset(pcre2_compile_8(reinterpret_cast<PCRE2_SPTR8>(pattern.data()), pattern.size(),
                                 PCRE2_UTF | options, &error, &offset, nullptr));
    if (m_code)
      m_match.reset(pcre2_match_data_create_from_pattern_8(m_code.get(), nullptr));
  }

  bool Match(const std::string& value, std::string* capture = nullptr) const
  {
    if (!m_match || pcre2_match_8(m_code.get(), reinterpret_cast<PCRE2_SPTR8>(value.data()),
                                  value.size(), 0, PCRE2_ANCHORED | PCRE2_ENDANCHORED,
                                  m_match.get(), nullptr) < 1)
      return false;
    if (capture)
    {
      const auto* range = pcre2_get_ovector_pointer_8(m_match.get());
      *capture = value.substr(range[2], range[3] - range[2]);
    }
    return true;
  }

private:
  std::unique_ptr<pcre2_code_8, decltype(&pcre2_code_free_8)> m_code;
  std::unique_ptr<pcre2_match_data_8, decltype(&pcre2_match_data_free_8)> m_match;
};

inline bool TrimName(std::string& name)
{
  const NamePattern trim(R"(\s*([^\p{Cc}]*?)\s*)", PCRE2_UCP);
  return trim.Match(name, &name) && !name.empty();
}

inline bool Duplicate(const Snapshot& snapshot, const std::string& name, uint64_t except)
{
  const NamePattern literal(name, PCRE2_LITERAL | PCRE2_CASELESS);
  return std::any_of(snapshot.curves.begin(), snapshot.curves.end(), [&](const Curve& other) {
    return other.id != except && literal.Match(other.name);
  });
}

inline bool Decode(const Json& doc, Snapshot& state)
{
  const auto& version = doc.at("version");
  if (!version.is_number_unsigned() || version < 1 || version > PROFILE_SCHEMA_MAX ||
      !doc.at("curves").is_array())
    return false;
  state.schema=version.get<unsigned>();
  for (const auto& row : doc.at("curves"))
  {
    if (!row.at("id").is_number_unsigned() || !row.at("revision").is_number_unsigned() ||
        !row.at("route").is_number_unsigned() || row.at("route") > 3 ||
        !row.at("targetNits").is_number() || !row.at("points").is_array() || row.at("points").size() > 16)
      return false;
    Curve curve;
    curve.id = row.at("id").get<uint64_t>();
    curve.revision = row.at("revision").get<uint64_t>();
    curve.name = row.at("name").get<std::string>();
    curve.route = static_cast<Route>(row.at("route").get<unsigned>());
    curve.targetNits = row.at("targetNits").get<float>();
    curve.whiteNits = row.value("whiteNits", 0.0f);
    curve.blackNits = row.value("blackNits", -1.0f);
    curve.gamma = row.value("gamma", 0.0f);
    curve.gamut = row.value("gamut", 0);
    if ((version < 3 && row.contains("lut")) ||
        (version < 4 && (row.contains("advanced") || row.contains("clf"))) ||
        (row.contains("lut") && row.contains("clf")))
      return false;
    if (version >= 3)
    {
      if (row.contains("curveEnabled") && !row.at("curveEnabled").is_boolean()) return false;
      curve.curveEnabled=row.value("curveEnabled",true);
      if (const auto values=row.find("tweaks");values!=row.end())
      {
        if (!values->is_object()) return false;
        for (const auto& [key,value]:values->items())
          if (!value.is_number() || !curve.tweaks.Set(key,value.get<float>())) return false;
      }
      if (const auto lut = row.find("lut"); lut != row.end())
      {
        curve.lut = Processing::Lut1D::Decode(*lut);
        if (!curve.lut) return false;
      }
    }
    if (const auto clf = row.find("clf"); clf != row.end())
    {
      if (!clf->is_object() || clf->size()!=2 || !clf->contains("contract") ||
          !clf->contains("xml") || !clf->at("xml").is_string()) return false;
      const auto contract=Processing::Lut1D::DecodeContract(clf->at("contract"));
      if (!contract) return false;
      curve.lut=Processing::Clf::ImportLut(clf->at("xml").get_ref<const std::string&>(),*contract);
      if (!curve.lut) return false;
    }
    if (const auto advanced = row.find("advanced"); advanced != row.end())
    {
      curve.advanced = DecodeAdvanced(*advanced);
      if (!curve.advanced || version < AdvancedSchema(curve)) return false;
    }
    for (const auto& point : row.at("points"))
    {
      if (!point.is_array() || point.size() != 2 || !point[0].is_number() || !point[1].is_number())
        return false;
      curve.points.push_back({point.at(0).get<float>(), point.at(1).get<float>()});
    }
    if (!curve.id || !curve.revision || state.Find(curve.id) || !ValidProfile(curve) ||
        !TrimName(curve.name) || Duplicate(state, curve.name, 0))
      return false;
    state.lastId = std::max(state.lastId, curve.id);
    state.curves.push_back(std::move(curve));
  }
  if (const auto saved = doc.find("lastId"); saved != doc.end())
  {
    if (!saved->is_number_unsigned())
      return false;
    state.lastId = std::max(state.lastId, saved->get<uint64_t>());
  }
  const auto& assignments = doc.at("assignments");
  if (version == 1)
  {
    constexpr std::array legacyRoutes{
        Route::SdrToSdr, Route::SdrToHdr10, Route::HdrToSdr, Route::HdrToHdr10};
    if (!assignments.is_array() || assignments.size() != legacyRoutes.size())
      return false;
    for (size_t i = 0; i < legacyRoutes.size(); ++i)
    {
      if (!assignments[i].is_number_unsigned())
        return false;
      const auto* signature = Describe(*ManagedCircuit(legacyRoutes[i]));
      const auto* curve = state.Find(assignments[i].get<uint64_t>());
      if (curve && curve->route == signature->route)
        state.assignments[signature - CIRCUITS.data()] = curve->id;
    }
    return true;
  }
  if (const auto found=doc.find("adaptivePresets"); found!=doc.end())
  {
    if (!found->is_object()) return false;
    for (const auto& [key, value] : found->items())
    {
      if (!value.is_boolean()) return false;
      state.adaptivePresets.emplace(key,value.get<bool>());
    }
  }
  if (!assignments.is_object())
    return false;
  for (const auto& [key, id] : assignments.items())
  {
    if (!id.is_number_unsigned())
      return false;
    const auto value = id.get<uint64_t>();
    // A configured replacement (including explicit no profile) takes precedence.
    const std::string_view replacement = key == "hdr10-rendering" ? "hdr10-native" :
        key == "sdr-expanded-hdr10" ? "sdr-hdr10" : "";
    if (!replacement.empty() && assignments.contains(std::string(replacement)))
      continue;
    const std::string_view canonical = replacement.empty() ? std::string_view(key) : replacement;
    const auto circuit = std::find_if(CIRCUITS.begin(), CIRCUITS.end(),
                                      [&](const auto& entry) { return canonical == entry.key; });
    if (circuit == CIRCUITS.end())
    {
      state.unknownAssignments.emplace(key, value);
      state.lastId = std::max(state.lastId, value);
      continue;
    }
    const auto* curve = state.Find(value);
    if (curve && curve->route == circuit->route)
      state.assignments[circuit - CIRCUITS.begin()] = curve->id;
  }
  return true;
}

inline Json Encode(const Snapshot& state)
{
  auto curves = Json::array();
  unsigned version=std::max(state.schema,2u);
  for (const auto& curve : state.curves)
  {
    auto points = Json::array();
    for (const auto& point : curve.points)
      points.push_back({point.sourceNits, point.outputNits});
    Json row={{"id", curve.id}, {"revision", curve.revision}, {"name", curve.name},
                      {"route", static_cast<unsigned>(curve.route)}, {"targetNits", curve.targetNits},
                      {"whiteNits", curve.whiteNits}, {"blackNits", curve.blackNits},
                      {"gamma", curve.gamma}, {"gamut", curve.gamut}, {"points", std::move(points)}};
    if (!curve.curveEnabled || !curve.tweaks.Neutral())
    {
      version=std::max(version,3u);
      row["curveEnabled"]=curve.curveEnabled;
      auto values=Json::object();
      for (const auto& d:Processing::DESCRIPTORS)
        if (curve.tweaks.Get(d.id)!=d.neutral) values[std::string(d.key)]=curve.tweaks.Get(d.id);
      row["tweaks"]=std::move(values);
    }
    if (curve.lut)
    {
      if (curve.lut->ClfAsset())
      {
        version = std::max(version, 4u);
        // CLF is the only persisted representation of new CLF assets. The
        // normalized sample table exists solely on the immutable runtime LUT.
        row["clf"] = {{"contract",Processing::Lut1D::EncodeContract(curve.lut->Contract())},
                      {"xml",Processing::Clf::ExportLut(*curve.lut)}};
      }
      else
      {
        version = std::max(version,3u);
        row["lut"] = curve.lut->Encode();
      }
    }
    if (curve.advanced)
    {
      version = std::max(version, AdvancedSchema(curve));
      row["advanced"] = EncodeAdvanced(*curve.advanced);
    }
    curves.push_back(std::move(row));
  }
  Json assignments = state.unknownAssignments;
  for (size_t i = 0; i < state.assignments.size(); ++i)
    if (state.assignments[i])
      assignments[CIRCUITS[i].key] = state.assignments[i];
  Json doc={{"version", version}, {"curves", std::move(curves)}, {"assignments", std::move(assignments)},
          {"lastId", state.lastId}};
  if (!state.adaptivePresets.empty()) doc["adaptivePresets"]=state.adaptivePresets;
  return doc;
}

class ProfileLock
{
public:
  explicit ProfileLock(const std::string& path)
    : m_fd(open((path + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600)) {}
  ~ProfileLock() { if (m_fd >= 0) close(m_fd); }
  ProfileLock(const ProfileLock&) = delete;
  ProfileLock& operator=(const ProfileLock&) = delete;
  bool Acquire() const
  {
    if (m_fd < 0)
      return false;
    while (flock(m_fd, LOCK_EX) != 0)
      if (errno != EINTR)
        return false;
    return true;
  }

private:
  const int m_fd;
};

// The temporary file lives beside the destination on the profile filesystem.
inline bool Replace(const std::string& path, const std::string& contents)
{
  std::string temp = path + ".XXXXXX";
  const int fd = mkstemp(temp.data());
  if (fd == -1)
    return false;
  size_t done = 0;
  while (done < contents.size())
  {
    const ssize_t count = write(fd, contents.data() + done, contents.size() - done);
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      break;
    done += static_cast<size_t>(count);
  }
  const bool flushed = done == contents.size() && fsync(fd) == 0;
  if (close(fd) == 0 && flushed && rename(temp.c_str(), path.c_str()) == 0)
    return true;
  unlink(temp.c_str());
  return false;
}
} // namespace detail

class Library
{
public:
  // Caller resolves special://profile before constructing the store.
  explicit Library(std::string path) : m_path(std::move(path)) {}
  const std::string& Path() const { return m_path; }

  bool Read(Snapshot& state) const
  {
    state = {};
    std::unique_ptr<FILE, int (*)(FILE*)> file(fopen(m_path.c_str(), "rb"), fclose);
    if (!file)
      return errno == ENOENT;
    try
    {
      Snapshot next;
      const auto doc = detail::Json::parse(file.get());
      if (ferror(file.get()) || !detail::Decode(doc, next))
        return false;
      state = std::move(next);
      return true;
    }
    catch (const detail::Json::exception&)
    {
      return false;
    }
  }

  Result SaveNew(Curve& draft) const { return Save(draft, true); }
  Result SaveChanges(Curve& draft) const { return Save(draft, false); }

  Result Delete(uint64_t id, uint64_t revision) const
  {
    return Update([&](Snapshot& next) {
      const auto* curve = next.Find(id);
      if (!curve || curve->revision != revision)
        return Result::Conflict;
      next.curves.erase(next.curves.begin() + (curve - next.curves.data()));
      std::replace(next.assignments.begin(), next.assignments.end(), id, uint64_t{0});
      std::erase_if(next.unknownAssignments, [id](const auto& entry) { return entry.second == id; });
      return Result::Ok;
    });
  }

  Result Assign(CurveCircuit circuit, uint64_t id) const
  {
    return AssignImpl(circuit,id,std::nullopt,std::nullopt);
  }
  Result AssignChecked(CurveCircuit circuit,uint64_t id,uint64_t revision,uint64_t expected) const
  {
    return AssignImpl(circuit,id,revision,expected);
  }

  std::optional<StoredPreset> ReadPreset(CurveCircuit circuit) const
  {
    Snapshot snapshot;
    if (!OffersAdaptivePreset(circuit) || !Read(snapshot)) return {};
    StoredPreset result;
    if (const auto* c=snapshot.Assigned(circuit))
    {
      result.assigned=c->id;
      result.revision=c->revision;
    }
    const auto item=snapshot.adaptivePresets.find(Describe(circuit)->key);
    if (item!=snapshot.adaptivePresets.end())
      result.recipe=item->second ? PresetChoice::Adaptive() : PresetChoice::User(result.assigned,result.revision);
    return result;
  }
  Result SavePreset(CurveCircuit circuit,PresetChoice choice,
                    std::optional<StoredPreset> expected = {}) const
  {
    if (!OffersAdaptivePreset(circuit) || !choice.Valid()) return Result::Invalid;
    return Update([&](Snapshot& next) {
      const auto* signature=Describe(circuit);
      if (expected)
      {
        StoredPreset current;
        if (const auto* profile=next.Assigned(circuit))
        {
          current.assigned=profile->id;
          current.revision=profile->revision;
        }
        const auto recipe=next.adaptivePresets.find(signature->key);
        if (recipe!=next.adaptivePresets.end())
          current.recipe=recipe->second ? PresetChoice::Adaptive() : PresetChoice::User(current.assigned,current.revision);
        if (current!=*expected) return Result::Conflict;
      }
      if (choice.id)
      {
        const auto* curve=next.Find(choice.id);
        if (!curve || curve->revision!=choice.revision) return Result::Conflict;
        if (curve->route!=signature->route) return Result::Invalid;
      }
      // Selecting Adaptive preserves the previously assigned user curve.
      if (!choice.adaptive()) next.assignments[signature-CIRCUITS.data()]=choice.id;
      next.adaptivePresets[signature->key]=choice.adaptive();
      return Result::Ok;
    });
  }

  Result Assign(Route route, uint64_t id) const
  {
    const auto circuit = ManagedCircuit(route);
    return circuit ? Assign(*circuit, id) : Result::Invalid;
  }

private:
  Result AssignImpl(CurveCircuit circuit,uint64_t id,std::optional<uint64_t> revision,
                    std::optional<uint64_t> expected) const
  {
    return Update([&](Snapshot& next) {
      const auto* signature=Describe(circuit);
      const auto* profile=next.Find(id);
      if (!signature || RetiredPlaybackCircuit(circuit) ||
          (id && (!profile || profile->route!=signature->route)))
        return Result::Invalid;
      auto& assigned=next.assignments[signature-CIRCUITS.data()];
      if ((expected && assigned!=*expected) || (revision && (profile ? profile->revision : 0)!=*revision))
        return Result::Conflict;
      assigned=id;
      return Result::Ok;
    });
  }
  template<typename Change>
  Result Update(Change change) const
  {
    detail::ProfileLock lock(m_path);
    Snapshot next;
    if (!lock.Acquire() || !Read(next))
      return Result::StorageError;
    const Result result = change(next);
    if (result != Result::Ok)
      return result;
    return detail::Replace(m_path, detail::Encode(next).dump()) ? Result::Ok : Result::StorageError;
  }

  Result Save(Curve& draft, bool create) const
  {
    Curve edited = draft;
    if (!ValidProfile(edited) || !detail::TrimName(edited.name))
      return Result::Invalid;
    const Result result = Update([&](Snapshot& next) {
      const Curve* old = next.Find(edited.id);
      if (!create && (!old || old->revision != edited.revision || old->route != edited.route ||
                      (old->targetNits != edited.targetNits &&
                       (!old->advanced || !edited.advanced))))
        return Result::Conflict;
      if (detail::Duplicate(next, edited.name, create ? 0 : edited.id))
        return Result::DuplicateName;
      if (create)
      {
        if (next.lastId == std::numeric_limits<uint64_t>::max())
          return Result::Conflict;
        edited.id = ++next.lastId;
        edited.revision = 1;
        next.curves.push_back(edited);
      }
      else
      {
        if (edited.revision == std::numeric_limits<uint64_t>::max())
          return Result::Conflict;
        ++edited.revision;
        next.curves[old - next.curves.data()] = edited;
      }
      return Result::Ok;
    });
    if (result == Result::Ok)
      draft = std::move(edited);
    return result;
  }

  std::string m_path;
};
} // namespace CB1::ToneCurves
