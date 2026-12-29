/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1PeakExpansion.h"
#include "CB1ToneCurveChoices.h"
#include "CB1ToneCurveLibrary.h"
#include <libplacebo/cb1_processing.h>
#include <algorithm>
#include <cmath>
#include <numeric>

extern "C"
{
float dvbridge_sample_sdr_expansion(float source_nits, float target_nits);
float dvbridge_sample_conversion(float source_nits, float source_peak,
                                 float output_peak, float output_black,
                                 float sdr_white, bool source_hdr);
}

namespace CB1::ToneCurves
{
enum class AdvancedResolution { Ready, NoHighlightHeadroom, Invalid };

// The derivative of the sum of the stop gains is quadratic between band
// breakpoints. Bound the total gain once in that space so the curve never
// reverses, even if a narrow band lies between two LUT samples.
inline float MonotoneGainScale(const pl_cb1_quick_tone& tone)
{
  std::array<double, 4 * PL_CB1_TONAL_RANGES> knots{};
  size_t count = 0;
  for (size_t i = 0; i < tone.range_count; ++i)
  {
    const auto& range = tone.ranges[i];
    if (range.kind > PL_CB1_TONAL_SHELF)
      continue;
    knots[count++] = range.left;
    knots[count++] = range.center;
    knots[count++] = range.right;
    if (range.kind == PL_CB1_TONAL_SHELF)
      knots[count++] = range.parameter;
  }
  std::sort(knots.begin(), knots.begin() + count);
  double minimum = 0;
  const auto slope = [&](double x) {
    double sum = 0;
    for (size_t i = 0; i < tone.range_count; ++i)
    {
      const auto& r = tone.ranges[i];
      const double plateau = r.kind == PL_CB1_TONAL_SHELF ? r.parameter : r.center;
      if (r.kind > PL_CB1_TONAL_SHELF || x <= r.left || x >= r.right ||
          (x >= r.center && x <= plateau))
        continue;
      const bool rising = x < r.center;
      const double width = rising ? r.center - r.left : r.right - plateau;
      const double t = (x - (rising ? r.left : plateau)) / width;
      sum += (rising ? 1 : -1) * r.gain_stops * 6 * t * (1 - t) / width;
    }
    return sum;
  };
  for (size_t i = 1; i < count; ++i)
  {
    if (knots[i - 1] == knots[i])
      continue;
    const double a = slope(knots[i - 1]), c = slope(knots[i]);
    const double b = slope(std::midpoint(knots[i - 1], knots[i]));
    minimum = std::min({minimum, a, b, c});
    const double quadratic = 2 * (a + c - 2 * b);
    const double linear = c - a - quadratic;
    if (quadratic > 0)
    {
      const double t = -linear / (2 * quadratic);
      if (t > 0 && t < 1)
        minimum = std::min(minimum, a + t * (linear + t * quadratic));
    }
  }
  // Leave enough positive slope for single-precision LUT construction.
  return minimum < -.98 ? static_cast<float>(-.98 / minimum) : 1;
}

inline AdvancedResolution ResolveTonalRanges(const AdvancedSettings& settings, float peak,
    float black, float white, float domain, pl_cb1_quick_tone& result, float* scale = nullptr)
{
  static_assert(MAX_TONAL_RANGES == PL_CB1_TONAL_RANGES);
  result = {};
  if (scale)
    *scale = 1;
  if (!std::isfinite(peak) || !std::isfinite(black) || !std::isfinite(domain) ||
      domain <= 0 || domain > 10000 || peak > domain || peak <= black || black < 0 ||
      !std::isfinite(white) || white <= black)
    return AdvancedResolution::Invalid;

  const auto canonical = ResolveRangeGains(*settings.tonalRanges);
  const float rollOff = settings.peakRollOffNits > black && settings.peakRollOffNits < peak ?
      settings.peakRollOffNits : 0;
  if (!canonical.count && !rollOff)
    return AdvancedResolution::Ready;

  struct Cache
  {
    EffectiveRanges ranges;
    float peak{}, black{}, white{}, domain{}, rollOff{}, scale{};
    pl_cb1_quick_tone tone{};
  };
  thread_local Cache cache;
  if (cache.peak == peak && cache.black == black && cache.white == white &&
      cache.domain == domain && cache.rollOff == rollOff && cache.ranges.count == canonical.count &&
      std::equal(canonical.rows.begin(), canonical.rows.begin() + canonical.count,
                 cache.ranges.rows.begin()))
  {
    result = cache.tone;
    if (scale)
      *scale = cache.scale;
    return AdvancedResolution::Ready;
  }

  pl_cb1_quick_tone tone{};
  tone.black_nits = black;
  tone.white_nits = std::min(white, peak);
  tone.peak_nits = peak;
  tone.domain_nits = domain;
  tone.peak_rolloff_start_nits = rollOff;
  const float floor = std::log2(std::max(.0001f, black));
  const float ceiling = std::log2(peak);
  for (size_t i = 0; i < canonical.count; ++i)
  {
    const auto& authored = canonical.rows[i];
    if (authored.type == RangeType::Offset)
    {
      tone.ranges[tone.range_count++] = {0, 0, 0, authored.parameter, 0, PL_CB1_TONAL_OFFSET};
      continue;
    }
    if (authored.anchorNits == 0 && authored.type == RangeType::Expansion)
    {
      tone.ranges[tone.range_count++] = {0, 1, peak, authored.gainStops,
                                        authored.parameter, PL_CB1_TONAL_EXPANSION};
      continue;
    }
    if (authored.anchorNits == 0 && authored.type == RangeType::Compressor)
    {
      tone.ranges[tone.range_count++] = {0, 1, 0, 1 - 1 / authored.parameter,
                                        authored.widthStops, PL_CB1_TONAL_COMPRESSOR};
      continue;
    }
    if (authored.anchorNits <= std::max(.0001f, black) || authored.anchorNits >= peak)
    {
      if ((authored.type == RangeType::Below || authored.type == RangeType::Above) &&
          !FixedBasePeak(settings.baseCurve) && settings.baseCurve != BaseCurve::ConversionIdentity)
        return AdvancedResolution::Invalid;
      continue;
    }
    if (authored.type == RangeType::ShadowLift)
    {
      const float lift = std::min(authored.blackLiftNits, static_cast<float>(.08 * (authored.anchorNits - black)));
      tone.ranges[tone.range_count++] = {authored.anchorNits, 0, 0, authored.parameter, lift,
                                        PL_CB1_TONAL_SHADOW_LIFT};
      continue;
    }
    const float anchor = std::log2(authored.anchorNits);
    const float bend = authored.shape == RangeShape::Progressive ? .35f :
                       authored.shape == RangeShape::Late ? .65f : .5f;
    float left = std::max(floor, anchor - authored.widthStops);
    float right = std::min(ceiling, anchor + authored.widthStops);
    float center = anchor;
    float parameter = 0;
    auto kind = PL_CB1_TONAL_BAND;
    if (authored.type == RangeType::Expansion)
    {
      if (anchor < ceiling)
        tone.ranges[tone.range_count++] = {anchor, 0, ceiling, authored.gainStops,
                                          authored.parameter, PL_CB1_TONAL_EXPANSION};
      continue;
    }
    if (IsRangeCompressor(authored.type))
    {
      const bool shadows = authored.type == RangeType::ShadowCompressor;
      const float threshold = shadows ? std::log2(authored.anchorNits - black) : anchor;
      const float headroom = shadows ? std::log2(peak - black) - threshold : anchor - floor;
      const float knee = std::min(authored.widthStops, 2 * headroom);
      if (knee > 0)
        tone.ranges[tone.range_count++] = {threshold, 0, 0, 1 - 1 / authored.parameter, knee,
            shadows ? PL_CB1_TONAL_SHADOW_COMPRESSOR : PL_CB1_TONAL_COMPRESSOR};
      continue;
    }
    if (authored.type == RangeType::Below)
    {
      left = floor;
      right = anchor;
      center = std::lerp(left, right, bend);
    }
    else if (authored.type == RangeType::Above)
    {
      left = anchor;
      right = ceiling;
      center = std::lerp(left, right, bend);
    }
    else if (authored.type == RangeType::LowShelf)
    {
      left = floor;
      center = std::midpoint(floor, anchor);
      parameter = anchor;
      kind = PL_CB1_TONAL_SHELF;
    }
    else if (authored.type == RangeType::HighShelf)
    {
      left = anchor;
      right = ceiling;
      center = std::min(anchor + authored.widthStops, std::midpoint(anchor, ceiling));
      parameter = std::max(center, ceiling - authored.widthStops);
      kind = PL_CB1_TONAL_SHELF;
    }
    if (!(left < center && center < right))
      continue;
    if (kind == PL_CB1_TONAL_SHELF && parameter >= right)
      continue;
    tone.ranges[tone.range_count++] = {left, center, right, authored.gainStops, parameter, kind};
  }
  // Width can clip at both output anchors, producing identical resolved
  // shapes from distinct authored bands. Fold them before enabling the LUT.
  const auto key = [](const auto& range) {
    return std::tuple{range.kind, range.left, range.center, range.right, range.parameter};
  };
  std::sort(tone.ranges, tone.ranges + tone.range_count, [&](const auto& a, const auto& b) {
    return std::tuple{a.kind == PL_CB1_TONAL_OFFSET, a.gain_stops == 0, key(a), a.gain_stops} <
           std::tuple{b.kind == PL_CB1_TONAL_OFFSET, b.gain_stops == 0, key(b), b.gain_stops};
  });
  unsigned merged = 0;
  for (unsigned i = 0; i < tone.range_count;)
  {
    auto range = tone.ranges[i++];
    double total = range.gain_stops;
    while (i < tone.range_count && range.kind <= PL_CB1_TONAL_SHELF &&
           key(range) == key(tone.ranges[i]))
      total += tone.ranges[i++].gain_stops;
    if (total || (range.kind == PL_CB1_TONAL_SHADOW_LIFT && range.parameter > 0))
    {
      range.gain_stops = static_cast<float>(total);
      tone.ranges[merged++] = range;
    }
  }
  std::fill(tone.ranges + merged, tone.ranges + tone.range_count, pl_cb1_tonal_range{});
  tone.range_count = merged;
  const float gain = MonotoneGainScale(tone);
  for (size_t i = 0; i < tone.range_count; ++i)
    if (tone.ranges[i].kind <= PL_CB1_TONAL_SHELF)
      tone.ranges[i].gain_stops *= gain;
  if (!tone.range_count && !rollOff)
    tone = {};
  cache = {canonical, peak, black, white, domain, rollOff, gain, tone};
  result = tone;
  if (scale)
    *scale = gain;
  return AdvancedResolution::Ready;
}

inline float TonalRangePeak(const AdvancedSettings& settings, float fallback, float domain)
{
  // 10000 nits is also the full PQ carrier. It does not by itself establish
  // a display or mastering target. Keep the authored peak on that carrier.
  return settings.autoPeak && (settings.conversionPreset || domain < 10000) ? domain : fallback;
}

// Resolve author-relative anchors against the actual output owner. Source peak
// is a reference for editing, never a replacement for source metadata.
inline AdvancedResolution ResolveAdvancedQuick(const AdvancedSettings& settings, float peak,
                                                float black, float inheritedWhite,
                                                pl_cb1_quick_tone& result, float domain=0)
{
  if (!domain) domain=peak;
  if (settings.tonalRanges)
    return ResolveTonalRanges(settings, TonalRangePeak(settings, peak, domain), black,
                              inheritedWhite, domain, result);
  const float s = settings.shadowStrength, h = settings.highlightStrength;
  if (!std::isfinite(s) || !std::isfinite(h) || std::abs(s)>1 || h<0 || h>1 ||
      (settings.shadowPreset==ShadowPreset::Default && s!=0) ||
      (settings.shadowPreset==ShadowPreset::Open && s<0) ||
      (settings.shadowPreset==ShadowPreset::Deep && s>0) ||
      (settings.highlightPreset==HighlightPreset::Default && h!=0))
    return AdvancedResolution::Invalid;
  result = {};
  if (!s && !h)
    return AdvancedResolution::Ready;
  const float white = settings.referenceWhiteNits ? settings.referenceWhiteNits :
      std::min(inheritedWhite,peak);
  if (!std::isfinite(peak) || !std::isfinite(black) || !std::isfinite(white) ||
      peak<=0 || !std::isfinite(domain) || domain>10000 || peak>domain ||
      black<0 || white<=black || white>peak)
    return AdvancedResolution::Invalid;
  pl_cb1_quick_tone q{};
  q.black_nits=black;
  q.white_nits=white;
  q.peak_nits=peak;
  q.domain_nits=domain;
  const auto transition = [](float value, bool relative, float low, float high, float automatic) {
    if (!std::isfinite(value) || value<0 || (relative && value>1))
      return -1.0f;
    if (!value)
      return low+automatic*(high-low);
    return relative ? low+value*(high-low) : value;
  };
  if (s)
  {
    q.shadow_end_nits=transition(settings.shadowTransition,settings.shadowRelative,black,white,.1f);
    if (q.shadow_end_nits<=black || q.shadow_end_nits>white)
      return AdvancedResolution::Invalid;
    q.shadow_strength=s;
  }
  if (h && white<peak)
  {
    const float automatic=settings.highlightPreset==HighlightPreset::Detail ? .5f : .65f;
    q.highlight_start_nits=transition(settings.highlightTransition,settings.highlightRelative,white,peak,automatic);
    if (q.highlight_start_nits<white || q.highlight_start_nits>=peak)
      return AdvancedResolution::Invalid;
    q.highlight_strength=h;
  }
  result=q;
  return h && white==peak ? AdvancedResolution::NoHighlightHeadroom : AdvancedResolution::Ready;
}
// The caller owns the output target snapshot. Never derive it from a
// different circuit's preferences or query an independently changing EDID.
inline AdvancedResolution AdvancedTargetStatus(const Curve& profile, float target,
    float black, float white, pl_cb1_quick_tone* resolved = nullptr,
    std::optional<CurveCircuit> circuit = {})
{
  if (resolved) *resolved = {};
  if (!profile.advanced || !profile.advanced->Active())
    return AdvancedResolution::Ready;
  if (!std::isfinite(target) || target <= 0)
    return AdvancedResolution::Invalid;
  target = HdrProfileOutputDomain(profile, circuit, target);
  const float baseTarget = HdrBaseTarget(profile, circuit, target);
  if (!pl_cb1_hdr_mapping_valid(HdrBase(profile, baseTarget)))
    return AdvancedResolution::Invalid;
  pl_cb1_quick_tone quick{};
  if (HasConversionIdentity(profile))
  {
    const float domain = SourceFilterDomain(profile, target);
    const auto status = ResolveTonalRanges(*profile.advanced, domain, 0,
                                         std::min(white, domain), domain, quick);
    if (status == AdvancedResolution::Invalid || !pl_cb1_quick_tone_valid(&quick))
      return AdvancedResolution::Invalid;
    if (resolved) *resolved = quick;
    return status;
  }
  const bool sdrLldv = circuit == CurveCircuit::SdrToLldv;
  const float peak = sdrLldv ? ConversionOutputPeak(profile, target, circuit) : profile.targetNits;
  if (!peak)
    return AdvancedResolution::Invalid;
  const auto status = UsesNativeBaseMapping(profile) || (sdrLldv && profile.advanced->tonalRanges) ?
      ResolveTonalRanges(*profile.advanced, sdrLldv ? peak : baseTarget,
                         black, sdrLldv ? std::min(white, peak) : white, target, quick) :
      ResolveAdvancedQuick(*profile.advanced, peak, black, sdrLldv ? std::min(white, peak) : white, quick, target);
  if (status == AdvancedResolution::Invalid || !pl_cb1_quick_tone_valid(&quick))
    return AdvancedResolution::Invalid;
  if (resolved) *resolved = quick;
  return status;
}

inline bool AdvancedTargetUsable(const Curve& profile, AdvancedResolution status)
{
  return status == AdvancedResolution::Ready ||
      (status == AdvancedResolution::NoHighlightHeadroom &&
       (profile.advanced->shadowStrength || !profile.tweaks.EffectiveNeutral() ||
        (profile.lut && !profile.lut->Identity())));
}

// Preview exactly the relative post-mapping correction. Do not present this
// as the principal tone mapper or infer source metadata from an author anchor.
inline float SampleNativeBaseLuma(const pl_cb1_hdr_mapping& base,
                                  const pl_cb1_processing* processing, float x, float domain,
                                  const pl_cb1_adaptive_curve* adaptive = nullptr)
{
  if (!pl_cb1_hdr_mapping_active(base))
    return pl_cb1_processing_luma(processing, x);
  const float mapped = (adaptive ? pl_cb1_adaptive_sample(adaptive, x * domain) :
                                    pl_cb1_hdr_mapping_sample(base, x * domain)) / domain;
  const float adjusted = pl_cb1_processing_luma(processing, mapped);
  return pl_cb1_mapping_limits_output(base) ? std::min(base.target_peak / domain, adjusted) : adjusted;
}

inline float SampleNativeBaseLuma(const NativeBaseMapping& base,
                                  const pl_cb1_processing* processing, float x)
{
  return SampleNativeBaseLuma(base.expansion.start ? base.expansion.Mapping() :
      base.compressor.Mapping(), processing, x, 10000);
}

inline std::optional<QuickPreview> SampleAdvancedQuick(const Curve& draft, float black,
                                                       float white, size_t count,
                                                       float domain = 0,
                                                       std::optional<CurveCircuit> circuit = {})
{
  if (!domain)
    domain = draft.targetNits;
  if (draft.advanced && draft.advanced->tonalRanges)
  {
    if (!ValidProfile(draft) || count < 2 || count > 4096)
      return {};
    const bool hdrExpansion = HasPeakExpansion(draft);
    const bool nativeBase = UsesNativeBaseMapping(draft);
    const bool sdrLldv = circuit == CurveCircuit::SdrToLldv;
    const float lldvPeak = sdrLldv ? ConversionOutputPeak(draft, domain, circuit) : 0;
    if (sdrLldv && !lldvPeak)
      return {};
    if (!sdrLldv)
      domain = nativeBase && !circuit ?
          (HasDynamicBase(draft) && draft.route == Route::SdrToSdr ? 100.0f : 10000.0f) :
          ConversionOutputPeak(draft, domain);
    domain = HdrProfileOutputDomain(draft, circuit, domain);
    QuickPreview preview;
    preview.resolvedPeak = sdrLldv ? lldvPeak : nativeBase ? HdrBaseTarget(draft, circuit, domain) :
        TonalRangePeak(*draft.advanced, draft.targetNits, domain);
    const bool identity = HasConversionIdentity(draft);
    const float filterDomain = identity ? SourceFilterDomain(draft, domain) : domain;
    if (FixedBasePeak(draft.advanced->baseCurve) && draft.route == Route::HdrToSdr)
      black = 0;
    pl_cb1_quick_tone tone{};
    if (ResolveTonalRanges(*draft.advanced, identity ? filterDomain : preview.resolvedPeak,
                          identity ? 0 : black,
                          std::min(white, sdrLldv && !identity ? lldvPeak : filterDomain), filterDomain,
                          tone, &preview.gainScale) != AdvancedResolution::Ready)
      return {};
    const auto& advanced = *draft.advanced;
    const bool conversion = advanced.baseCurve != BaseCurve::Neutral;
    const bool hdrToSdr = draft.route == Route::HdrToSdr;
    const bool hdrToHdr = draft.route == Route::HdrToHdr10;
    const bool hdrSource = hdrToSdr || hdrToHdr;
    const auto standardBase = StandardConversionBase(draft);
    const bool standard = standardBase.mode != PL_CB1_BASE_HDR;
    const bool dynamic = HasDynamicBase(draft);
    const bool fixedST = HasSt2094Base(draft);
    const float scenePeak = advanced.previewDynamicSceneNits.value_or(advanced.sourcePeakNits);
    const bool expansion = HasSdrExpansionBase(draft) || (!identity &&
        (circuit == CurveCircuit::SdrExpansionHdr10 || circuit == CurveCircuit::SdrExpansionDv));
    const bool nativeHdr = hdrToHdr && circuit &&
        (IsNativeCurveCircuit(*circuit) || *circuit == CurveCircuit::DvToDvMaster ||
         *circuit == CurveCircuit::DvToDvReference);
    const bool compressor = advanced.baseCurve == BaseCurve::HdrCompressor;
    // The expansion's SDR reference spans nominal white through 109% super-white.
    const float sdrReferencePeak = expansion || identity || standard ? PL_CB1_SDR_SUPERWHITE_NITS : 100.0f;
    const float sourcePeak = hdrSource ?
        (UsesHlgReference(circuit) ? 1000 :
         ResolveExpansionSource(dynamic ?
             (scenePeak > 0 ? scenePeak : advanced.previewDynamicFallbackNits) : advanced.sourcePeakNits)) :
        (standard || fixedST ? 100 : sdrReferencePeak);
    const float sourceDomain = hdrSource ? SourcePeak(draft.route) :
        dynamic ? std::max(PL_CB1_SDR_SUPERWHITE_NITS, scenePeak) : sdrReferencePeak;
    auto hdrMapping = standard ? standardBase : HdrBase(draft, preview.resolvedPeak,
        dynamic ? scenePeak : sourcePeak);
    if (sdrLldv && HasSdrExpansionBase(draft))
      hdrMapping = {0, lldvPeak, 0, {}, PL_CB1_BASE_SDR_EXPANSION};
    if (!pl_cb1_hdr_mapping_valid(hdrMapping))
      return {};
    const bool mapped = pl_cb1_hdr_mapping_active(hdrMapping);
    preview.rollOffStart = tone.peak_rolloff_start_nits;
    pl_cb1_processing processing{};
    processing.quick = tone;
    // The enabled limiter sees the luminance controls as well as the bands.
    if (preview.rollOffStart || nativeBase)
    {
      static_assert(Processing::COUNT == PL_CB1_TWEAK_COUNT);
      for (const auto& descriptor : Processing::DESCRIPTORS)
      {
        if (descriptor.stage != Processing::Stage::Luminance ||
            !draft.tweaks.Effective(descriptor.id))
          continue;
        const auto i = static_cast<size_t>(descriptor.id);
        processing.mask |= uint64_t{1} << i;
        processing.values[i] = draft.tweaks.Get(descriptor.id);
      }
    }
    preview.sourcePeak = dynamic && scenePeak > 0 ? scenePeak : sourcePeak;
    preview.representative = pl_cb1_mastered_base(hdrMapping.mode) ?
        hdrSource && advanced.sourcePeakNits <= 0 && !UsesHlgReference(circuit) :
        dynamic ? scenePeak <= 0 :
        hdrExpansion ? (hdrSource && !advanced.sourcePeakNits) || !mapped :
        !standard && !compressor && !expansion && !identity && !nativeHdr && draft.route != Route::SdrToSdr;
    const bool filters = pl_cb1_processing_quick_active(&processing) || processing.mask;
    const auto outputFilter = [&](float nits) {
      const float value = filters ? pl_cb1_processing_luma(&processing, nits / domain) * domain : nits;
      return mapped && pl_cb1_mapping_limits_output(hdrMapping) ?
          std::min(value, hdrMapping.target_peak) : value;
    };
    preview.basePoints.reserve(count);
    preview.sourcePoints.reserve(count);
    preview.outputPoints.reserve(count);
    // Keep the measured peak as a knot so interpolation cannot hide the target.
    const size_t peakIndex = HasDynamicExpansion(draft) && count > 2 &&
        scenePeak > 0 && scenePeak < sourceDomain ?
        std::clamp<size_t>(std::lround((count - 1) * std::pow(scenePeak / sourceDomain, .25f)),
                           1, count - 2) : count;
    for (size_t i = 0; i < count; ++i)
    {
      const float t = static_cast<float>(i) / static_cast<float>(count - 1);
      const float u = t * t * t * t;
      const float x = i == peakIndex ? scenePeak : u * sourceDomain;
      const float displayInput = u * filterDomain;
      if (identity)
      {
        const auto limit = [&](float nits) { return std::clamp(nits, black, sdrLldv ? lldvPeak : domain); };
        preview.basePoints.push_back({x, limit(x)});
        preview.sourcePoints.push_back({x, limit(pl_cb1_source_tone_nits(&tone, x))});
        preview.outputPoints.push_back({displayInput, pl_cb1_source_tone_nits(&tone, displayInput)});
        continue;
      }
      float y;
      if (pl_cb1_mastered_base(hdrMapping.mode))
        y = pl_cb1_mastered_mapping_sample(hdrMapping, x, black);
      else if (mapped)
        y = std::max(black, pl_cb1_hdr_mapping_sample(hdrMapping, x));
      else if (compressor && hdrToSdr)
        y = pl_cb1_compressor_sample(advanced.compressor, x, black, domain);
      else if (nativeHdr)
        y = x;
      else if (draft.route == Route::SdrToSdr)
        y = std::lerp(black, domain, x / 100);
      else if (expansion)
        y = dvbridge_sample_sdr_expansion(x, domain);
      else
        y = dvbridge_sample_conversion(x, sourcePeak, domain, black, std::min(white, domain), hdrSource);
      preview.basePoints.push_back({x, y});
      preview.sourcePoints.push_back({x, outputFilter(y)});
      preview.outputPoints.push_back({displayInput, outputFilter(displayInput)});
    }
    preview.points = conversion ? preview.sourcePoints : preview.outputPoints;
    return preview;
  }
  const float peak = draft.targetNits;
  if (!draft.advanced || !ValidProfile(draft) || count < 2 || count > 4096 ||
      !std::isfinite(domain) || domain < peak || domain > 10000 ||
      !std::isfinite(black) || !std::isfinite(white) || black < 0)
    return {};
  const float effectiveWhite = draft.advanced->referenceWhiteNits ?
      draft.advanced->referenceWhiteNits : std::min(white, peak);
  if (effectiveWhite <= black || effectiveWhite > peak)
    return {};
  pl_cb1_quick_tone quick{};
  const auto resolved = ResolveAdvancedQuick(*draft.advanced, peak, black, white, quick, domain);
  if (resolved == AdvancedResolution::Invalid || !pl_cb1_quick_tone_valid(&quick))
    return {};
  QuickPreview preview;
  preview.noHighlightHeadroom = effectiveWhite >= peak;
  preview.shadowMinimum = std::nextafter(black, effectiveWhite);
  preview.shadowMaximum = effectiveWhite;
  preview.highlightMinimum = effectiveWhite;
  preview.highlightMaximum = std::nextafter(peak, effectiveWhite);
  preview.shadowEnd = quick.shadow_strength ? quick.shadow_end_nits : 0;
  preview.highlightStart = quick.highlight_strength ? quick.highlight_start_nits : 0;
  preview.points.reserve(count);
  for (size_t i=0;i<count;++i)
  {
    // A denser dark-region grid exposes shadow shape without requiring
    // thousands of points. Both axes are actual nits, never PQ code values.
    const float t = static_cast<float>(i)/static_cast<float>(count-1);
    const float x = t*t;
    preview.points.push_back({x * domain, pl_cb1_quick_tone_sample(&quick, x) * domain});
  }
  return preview;
}
}
