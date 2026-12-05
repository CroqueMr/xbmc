/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "cores/VideoPlayer/CB1ProcessingConfig.h"

#include "CB1ProfileRules.h"
#include "CB1AdvancedTone.h"
#include "CB1ToneCurveRoute.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/log.h"
extern "C"
{
#include "dvbridge_render.h"
}
#include <limits>
#include <algorithm>
#include <atomic>
#include <mutex>

namespace CB1::ToneCurves
{
inline Route RenderRoute(bool sourceHdr, bool targetHdr)
{
  if (sourceHdr) return targetHdr ? Route::HdrToHdr10 : Route::HdrToSdr;
  return targetHdr ? Route::SdrToHdr10 : Route::SdrToSdr;
}

inline std::optional<CurveCircuit> GeneratedDVCircuit(bool plus, bool hlg, DVBRIDGE::HDR10SourceMode mode)
{
  if (plus && !hlg && mode == DVBRIDGE::HDR10SourceMode::HDR10PlusDV)
    return PlaybackCurve(CurveSource::Hdr10Plus, static_cast<int>(mode));
  if (plus || mode != DVBRIDGE::HDR10SourceMode::ReferenceDV)
    return std::nullopt;
  return PlaybackCurve(hlg ? CurveSource::Hlg : CurveSource::Hdr10, static_cast<int>(mode));
}

inline bool HasCurveChoice(CurveCircuit circuit, const DVBRIDGE::OutputPreferences& preferences)
{
  const auto* signature = Describe(circuit);
  if (!signature)
    return false;
  const auto slot = signature - CIRCUITS.data();
  const auto& draft = preferences.studioDraft;
  if (draft.profile && draft.circuit == static_cast<size_t>(slot))
    return !draft.neutral;
  return preferences.curveChoices[slot] != 0;
}

inline std::string ProfileFile()
{
  return CSpecialProtocol::TranslatePath("special://profile/cb1-tone-curves.json");
}

// All described non-Adaptive routes share the processing controls.
inline Processing::Capabilities ProcessingCapabilities(CurveCircuit circuit)
{
  Processing::Capabilities caps;
  caps.curve = Describe(circuit) != nullptr;
  if (!caps.curve)
    return caps;
  using T = Processing::Tweak;
  for (const auto& descriptor : Processing::DESCRIPTORS)
    if (descriptor.id != T::Mapping)
      caps.Allow(descriptor.id);
  caps.lut = true;
  caps.advanced = true;
  // A principal mapper needs an actual, admitted source mastering contract.
  if (circuit == CurveCircuit::Hdr10Native || circuit == CurveCircuit::Hdr10Rendering ||
      circuit == CurveCircuit::Hdr10ToDv ||
      circuit == CurveCircuit::Hdr10PlusToDv || circuit == CurveCircuit::DvToDvReference ||
      circuit == CurveCircuit::DvToDvMaster)
    caps.Allow(T::Mapping);
  return caps;
}

inline std::optional<Processing::LutPrimaries> ProcessingPrimaries(
    dvbridge_gamut gamut, bool hdr, std::optional<CurveCircuit> circuit = std::nullopt)
{
  if (circuit == CurveCircuit::DvToLldv)
    return Processing::LutPrimaries::CustomD65;
  // Expert processing uses selected display primaries before BT.2020 encoding.
  // Other managed HDR paths operate in the BT.2020 carrier.
  if ((hdr && circuit != CurveCircuit::DvToHdr10Calibrated) || gamut == DVBRIDGE_GAMUT_BT2020)
    return Processing::LutPrimaries::Bt2020;
  if (gamut == DVBRIDGE_GAMUT_P3_D65)
    return Processing::LutPrimaries::P3D65;
  if (gamut == DVBRIDGE_GAMUT_UNSET || gamut == DVBRIDGE_GAMUT_BT709)
    return Processing::LutPrimaries::Bt709;
  return std::nullopt;
}

// Exact identity is only a no-op for an already reconstructed signal.
// In a managed display conversion equal authored knots can still change its
// principal mapping and must not be treated as raw.
inline bool NeutralProcessingProfile(CurveCircuit circuit, const Curve& profile)
{
  if (HasConversionPreset(profile) || (profile.advanced && profile.advanced->Active()) ||
      !profile.tweaks.EffectiveNeutral() || (profile.lut && !profile.lut->Identity()))
    return false;
  if (!profile.curveEnabled)
    return true;
  const bool signal = IsNativeCurveCircuit(circuit) || IsGeneratedDVCurveCircuit(circuit) ||
      circuit == CurveCircuit::DvToDvMaster || circuit == CurveCircuit::DvToDvReference ||
      circuit == CurveCircuit::DvToHdr10Plus;
  return signal && std::ranges::all_of(profile.points, [](const Point& p) {
    return p.sourceNits == p.outputNits;
  });
}

inline bool SupportsProcessing(CurveCircuit circuit, const Curve& profile)
{
  const auto capabilities = ProcessingCapabilities(circuit);
  if (!ValidProfile(profile))
    return false;
  if (NeutralProcessingProfile(circuit, profile))
    return false;
  if (UsesNativeBaseMapping(profile) && !SupportsHdrBaseMapping(circuit))
    return false;
  return (!profile.advanced || capabilities.advanced) &&
      (!profile.curveEnabled || capabilities.curve) &&
      capabilities.Supports(profile.tweaks) &&
      (!profile.lut || profile.lut->Identity() || capabilities.lut);
}

inline CB1::Processing::Config BaseCurveConfig(bool sourceHdr, bool targetHdr,
                                             const DVBRIDGE::OutputPreferences& prefs)
{
  CB1::Processing::Config config{};
  config.source_hdr = sourceHdr;
  config.output_hdr10 = targetHdr;
  config.target_nits = targetHdr ? prefs.curveHdrPeak :
      (prefs.sdrPreset == 1 ? 200 : prefs.sdrPreset == 2 ? prefs.sdrPeak : 100);
  config.sdr_white_nits = std::min(203.0f, config.target_nits);
  config.sdr_gamma = prefs.sdrPreset == 1 ? 2.2 : prefs.sdrPreset == 2 ? prefs.sdrGamma : 2.4;
  config.black_nits = !targetHdr && prefs.sdrPreset == 2 ? prefs.sdrBlack : 0;
  config.gamut = targetHdr || prefs.sdrBT2020 ? DVBRIDGE_GAMUT_BT2020 : DVBRIDGE_GAMUT_BT709;
  return config;
}

inline bool ApplyCurvePoints(CB1::Processing::Config& config, const Curve& curve,
                            bool adjusted, std::optional<CurveCircuit> circuit = std::nullopt)
{
  config.num_points = 0;
  config.profile_id = config.profile_revision = 0;
  config.processing = {};
  config.processing_target_nits = 0;
  config.conversion_preset = false;
  config.compressor = {};
  config.hdr_mapping = {};
  config.lutOwner.reset();
  const auto route = RenderRoute(config.source_hdr, config.output_hdr10);
  const auto selected = circuit ? circuit : ManagedCircuit(route);
  const float peak = ConversionOutputPeak(curve, config.target_nits);
  if (!selected || !SupportsProcessing(*selected, curve) ||
      !FitsProfileTarget(curve, route, peak,
                        ProcessingPrimaries(config.gamut, config.output_hdr10, selected),
                        config.lldvPrimaries))
    return false;
  if (UsesNativeBaseMapping(curve) && adjusted)
  {
    if (*selected == CurveCircuit::Hdr10Rendering || *selected == CurveCircuit::DvToHdr10)
    {
      config.target_nits = curve.targetNits;
      config.sdr_white_nits = std::min(config.sdr_white_nits, config.target_nits);
    }
    const float target = HdrBaseTarget(curve, selected, config.target_nits);
    config.hdr_mapping = HdrBase(curve, target,
        HasDynamicCompression(curve) ? 0 : curve.advanced->sourcePeakNits);
    if (!pl_cb1_hdr_mapping_valid(config.hdr_mapping))
      return false;
  }
  else if (HasConversionPreset(curve) && adjusted)
  {
    config.conversion_preset = true;
    config.compressor = curve.advanced->compressor;
    config.target_nits = peak;
    if (FixedBasePeak(curve.advanced->baseCurve) && curve.route == Route::HdrToSdr)
    {
      config.black_nits = 0;
      config.sdr_gamma = curve.advanced->baseCurve == BaseCurve::SdrBrightRoom ? 2.2f : 2.4f;
    }
    else if (curve.route == Route::HdrToSdr && curve.gamma)
      config.sdr_gamma = curve.gamma;
    config.sdr_white_nits = std::min(config.sdr_white_nits, peak);
    if (HasConversionIdentity(curve))
      config.hdr_mapping = {0, peak, 0, {}, PL_CB1_BASE_IDENTITY};
    else if (HasSdrExpansionBase(curve) && (*selected == CurveCircuit::SdrToHdr10))
      config.hdr_mapping = {0, peak, 0, {}, PL_CB1_BASE_SDR_EXPANSION};
    else if (HasDynamicCompression(curve))
      config.hdr_mapping = HdrBase(curve, peak);
    else
      config.hdr_mapping = StandardConversionBase(curve);
  }
  pl_cb1_quick_tone quick{};
  if (!AdvancedTargetUsable(curve, AdvancedTargetStatus(curve, config.target_nits,
      config.black_nits, config.sdr_white_nits, &quick, selected)))
    return false;
  if (!adjusted)
    return true;

  if (curve.tweaks.Get(Processing::Tweak::Mapping) != 0 &&
      config.output_hdr10 && config.target_nits == 10000)
    config.processing_target_nits = curve.targetNits;
  config.profile_id = curve.id;
  config.profile_revision = curve.revision;
  config.num_points = curve.curveEnabled ? curve.points.size() : 0;
  for (unsigned i = 0; i < config.num_points; ++i)
    config.points[i] = {curve.points[i].sourceNits, curve.points[i].outputNits};

  static_assert(Processing::COUNT == PL_CB1_TWEAK_COUNT);
  auto& processing = config.processing;
  for (const auto& d : Processing::DESCRIPTORS)
  {
    const auto i = static_cast<size_t>(d.id);
    const auto value = curve.tweaks.Get(d.id);
    if (!curve.tweaks.Effective(d.id))
      continue;
    processing.mask |= uint64_t{1} << i;
    processing.values[i] = value;
  }
  if (curve.lut && !curve.lut->Identity())
  {
    config.lutOwner = curve.lut;
    const auto& lut = *config.lutOwner;
    processing.lut_count = lut.Samples().size();
    static_assert(sizeof(Processing::LutRGB) == 3 * sizeof(float));
    processing.lut = lut.Samples().front().data();
    std::copy(lut.DomainMin().begin(), lut.DomainMin().end(), processing.lut_min);
    std::copy(lut.DomainMax().begin(), lut.DomainMax().end(), processing.lut_max);
  }
  processing.quick = quick;
  processing.profile_id = config.profile_id;
  // GPU cache identity includes the Kodi profile-store snapshot generation.
  // Saved IDs/revisions are only unique within their own profile file.
  processing.profile_revision = config.revision;
  return true;
}

// The editor may deliberately preview a draft's calibration. Playback selects its
// own target before applying any saved points.
inline void SetEditorTarget(CB1::Processing::Config& config, const Curve& draft)
{
  config.target_nits = draft.targetNits;
  config.sdr_white_nits = draft.whiteNits ? draft.whiteNits : std::min(203.0f, config.target_nits);
  if (draft.gamma) config.sdr_gamma = draft.gamma;
  if (draft.blackNits >= 0) config.black_nits = draft.blackNits;
  if (draft.gamut) config.gamut = static_cast<dvbridge_gamut>(draft.gamut);
}

inline float SampleCurve(const Curve& curve, float nits, bool adjusted)
{
  if (!ValidPoints(curve)) return std::numeric_limits<float>::quiet_NaN();
  auto config = BaseCurveConfig(SourcePeak(curve.route) > 100,
      curve.route == Route::SdrToHdr10 || curve.route == Route::HdrToHdr10,
      DVBRIDGE::FrameOutputSettings());
  SetEditorTarget(config, curve);
  if (!ApplyCurvePoints(config, curve, adjusted))
    return std::numeric_limits<float>::quiet_NaN();
  return dvbridge_sample_luminance_curve(&config, nits, adjusted);
}

inline float SampleCurveReference(const Curve& curve, float nits)
{
  return SampleCurve(curve, nits, false);
}

inline float SampleCurveAdjusted(const Curve& curve, float nits)
{
  return SampleCurve(curve, nits, true);
}

class RunningCurves
{
public:
  static RunningCurves& Get()
  {
    static RunningCurves state;
    return state;
  }

  struct ProfileSelection
  {
    DVBRIDGE::CurveChoices ids{};
    std::optional<bool> authored, generated;
  };

  ProfileSelection ProfileDefaults()
  {
    static_assert(CIRCUITS.size() == DVBRIDGE::CURVE_CIRCUIT_COUNT);
    const auto path = ProfileFile();
    std::lock_guard lock(m_mutex);
    RefreshProfile(path);
    ProfileSelection result{m_snapshot.assignments, {}, {}};
    if constexpr (AdaptivePresetLab)
    {
      const auto recipe = [&](CurveCircuit circuit) -> std::optional<bool> {
        const auto it = m_snapshot.adaptivePresets.find(Describe(circuit)->key);
        if (it == m_snapshot.adaptivePresets.end())
          return {};
        return it->second;
      };
      result.authored = recipe(CurveCircuit::DvToDvReference);
      result.generated = recipe(CurveCircuit::Hdr10ToDv);
    }
    return result;
  }

  // This is called at initial stream admission only, never by a renderer or a seek.
  std::optional<DVBRIDGE::CurveChoices> StartupPeakChoices(std::optional<double> peak)
  {
    const auto path = ProfileFile();
    std::lock_guard lock(m_mutex);
    RefreshProfile(path);
    const Library library(path);
    ProfileRuleMap rules;
    if (!ProfileRuleStore(library).Read(rules))
    {
      CLog::Log(LOGWARNING,"CB1 Profile Rules: unable to read rules; retaining static assignments");
      return {};
    }
    auto choices = m_snapshot.assignments;
    bool resolved = false;
    for (const auto& choice : PLAYBACK_CHOICES)
    {
      // HDR10+ and hybrid classification may only be known after decoding.
      // Seed every PQ-family slot; only the selected circuit consumes its slot.
      if (!PeakRulesSupported(choice.source) || !choice.circuit || !VisibleCurve(choice.circuit)) continue;
      const auto* signature = Describe(*choice.circuit);
      const auto rule = rules.find(signature->key);
      if (rule==rules.end() || !rule->second.byPeak) continue;
      const auto requested = PeakAction(rule->second,peak).value_or(choices[signature - CIRCUITS.data()]);
      const auto id = PeakProfile(m_snapshot,*choice.circuit,rule->second,peak);
      const auto* profile = m_snapshot.Find(id);
      const auto selected = profile && SupportsProcessing(*choice.circuit,*profile) ? id : 0;
      choices[signature - CIRCUITS.data()] = selected;
      resolved = true;
      CLog::Log(LOGDEBUG,"CB1 Profile Rules: circuit={} mastering_peak={} requested_profile={} selected_profile={}{}",
                signature->key,peak ? std::to_string(*peak) : "unknown",requested,selected,
                requested && !selected ? " (missing or incompatible profile)" : "");
    }
    return resolved ? std::optional<DVBRIDGE::CurveChoices>(choices) : std::nullopt;
  }

  std::string DefaultProfileName(CurveCircuit circuit)
  {
    const auto path = ProfileFile();
    std::lock_guard lock(m_mutex);
    RefreshProfile(path);
    const auto* profile = m_snapshot.Assigned(circuit);
    return profile ? profile->name : std::string{};
  }

  bool ProfileRevisionMatches(uint64_t id, uint64_t revision)
  {
    const auto path = ProfileFile();
    std::lock_guard lock(m_mutex);
    RefreshProfile(path);
    const auto* profile = m_snapshot.Find(id);
    return profile && profile->revision == revision;
  }

  void Invalidate()
  {
    std::lock_guard lock(m_mutex);
    m_path.clear();
    DVBRIDGE::studioStoreEpoch.fetch_add(1, std::memory_order_relaxed);
    m_revision=DVBRIDGE::NextRevision();
  }

  uint64_t BeginPreview(const Curve& curve, std::string uri, bool adjusted)
  {
    std::lock_guard lock(m_mutex);
    if (m_preview || !ValidPoints(curve))
      return 0;
    DVBRIDGE::studioStoreEpoch.fetch_add(1, std::memory_order_relaxed);
    m_preview = curve;
    m_previewFile = std::move(uri);
    m_adjusted = adjusted;
    m_previewRefused = false;
    m_previewCandidate = m_previewAccepted = {};
    m_revision = DVBRIDGE::NextRevision();
    m_previewToken.store(m_revision);
    return m_revision;
  }

  void EndPreview(uint64_t token)
  {
    std::lock_guard lock(m_mutex);
    if (!token || m_previewToken.load() != token)
      return;
    m_previewToken.store(0);
    m_preview.reset();
    m_previewFile.clear();
    m_revision = DVBRIDGE::NextRevision();
  }

  void RevisePreview(uint64_t token, const Curve& curve, bool adjusted)
  {
    std::lock_guard lock(m_mutex);
    if (!token || m_previewToken.load() != token || curve.route != m_preview->route)
      return;
    m_preview = curve;
    m_adjusted = adjusted;
    m_previewRefused = false;
    m_revision = DVBRIDGE::NextRevision();
  }

  void Presented(std::string_view file,uint64_t revision)
  {
    std::lock_guard lock(m_mutex);
    if (m_preview && m_previewFile == file && !m_previewRefused &&
        revision == m_previewCandidate.revision)
      m_previewAccepted = m_previewCandidate;
  }

  bool RefusePreviewRevision(std::string_view file,uint64_t revision)
  {
    std::lock_guard lock(m_mutex);
    if (!m_preview || m_previewFile != file || !m_previewAccepted.revision)
      return false;
    if (m_previewRefused && revision == m_previewAccepted.revision)
      return true;
    if (revision != m_previewCandidate.revision || revision < m_revision ||
        revision <= m_previewAccepted.revision)
      return false;
    m_previewRefused = true;
    return true;
  }

  void RefusePreview(uint64_t token)
  {
    std::lock_guard lock(m_mutex);
    if (token && m_previewToken.load() == token && m_previewAccepted.revision)
      m_previewRefused = true;
  }

  bool PreviewRefused(std::string_view file)
  {
    std::lock_guard lock(m_mutex);
    return m_preview && m_previewFile == file && m_previewRefused;
  }

  bool PreviewPresented(std::string_view file)
  {
    std::lock_guard lock(m_mutex);
    return m_preview && m_previewFile == file && !m_previewRefused &&
        m_previewAccepted.revision >= m_revision &&
        m_previewAccepted.revision == m_previewCandidate.revision;
  }

  std::string PreviewFile() const
  {
    const uint64_t token = m_previewToken.load();
    if (!token)
      return {};
    const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (!player || player->CurvePreviewToken() != token)
      return {};
    std::lock_guard lock(m_mutex);
    return m_previewToken.load() == token ? m_previewFile : std::string{};
  }

  int PreviewMode(bool hdrSource, std::string_view file)
  {
    if (!m_previewToken.load())
      return 0;
    std::lock_guard lock(m_mutex);
    if (!m_preview || m_previewFile != file || (m_preview->route == Route::HdrToSdr ||
                       m_preview->route == Route::HdrToHdr10) != hdrSource)
      return 0;
    return m_preview->route==Route::SdrToHdr10 || m_preview->route==Route::HdrToHdr10 ?
        CUSTOM_HDR10 : CUSTOM_SDR;
  }

  bool LocalPreviewActive() const { return m_previewToken.load() != 0; }

  // The renderer receives the immutable latest draft with the selector snapshot.
  // A temporary revision is not a profile ID; saved profile identity stays zero.
  static std::optional<CB1::Processing::Config> StudioConfig(
      CurveCircuit circuit, CB1::Processing::Config config,
      const DVBRIDGE::OutputPreferences& preferences, std::string& name)
  {
    const auto& draft = preferences.studioDraft;
    if (!draft.profile || draft.circuit != static_cast<size_t>(circuit) ||
        draft.neutral)
      return std::nullopt;
    config.revision = preferences.revision;
    if (!ApplyCurvePoints(config, *draft.profile, true, circuit) ||
        !dvbridge_curve_controls_validate(&config) ||
        !dvbridge_curve_active(&config))
      return std::nullopt;
    config.profile_id = 0;
    config.profile_revision = draft.revision;
    config.processing.profile_id = 0;
    config.processing.profile_revision = draft.revision;
    name = "Studio draft";
    return config;
  }

  std::optional<CB1::Processing::Config> ConfiguredCurve(
      CurveCircuit circuit, CB1::Processing::Config config,
      const DVBRIDGE::OutputPreferences& preferences, std::string& name, bool principalOnly = false)
  {
    const auto* signature = Describe(circuit);
    if (!signature)
      return std::nullopt;
    if (preferences.studioDraft.profile &&
        preferences.studioDraft.circuit == static_cast<size_t>(circuit))
    {
      if (principalOnly && !preferences.studioDraft.profile->tweaks.Get(Processing::Tweak::Mapping))
        return std::nullopt;
      return StudioConfig(circuit, std::move(config), preferences, name);
    }
    const auto id = preferences.curveChoices[signature - CIRCUITS.data()];
    if (!id)
      return std::nullopt;

    const auto path = ProfileFile();
    std::lock_guard lock(m_mutex);
    RefreshProfile(path);
    config.revision = std::max(m_revision, preferences.revision);
    const auto* curve = m_snapshot.Find(id);
    if (!curve || (principalOnly && !curve->tweaks.Get(Processing::Tweak::Mapping)) ||
        !ApplyCurvePoints(config, *curve, true, circuit) || !dvbridge_curve_controls_validate(&config) ||
        (curve->advanced && !dvbridge_curve_active(&config)))
      return std::nullopt;

    name = curve->name;
    return config;
  }

  CB1::Processing::Config Configuration(bool sourceHdr, bool targetHdr,
                                      const DVBRIDGE::OutputPreferences& preferences, std::string_view file,
                                      std::string* name = nullptr)
  {
    auto config = BaseCurveConfig(sourceHdr, targetHdr, preferences);
    const auto route = RenderRoute(sourceHdr, targetHdr);
    if (preferences.studioDraft.profile)
    {
      const auto circuit = static_cast<CurveCircuit>(preferences.studioDraft.circuit);
      if (const auto* signature = Describe(circuit); signature && signature->route == route)
      {
        config.revision = preferences.revision;
        std::string liveName;
        if (auto live = StudioConfig(circuit, config, preferences, liveName))
        {
          if (name) *name = std::move(liveName);
          return std::move(*live);
        }
        return config;
      }
    }
    if (!preferences.processingTweaks && !m_previewToken.load())
    {
      config.revision = preferences.revision;
      return config;
    }
    std::lock_guard lock(m_mutex);
    if (!preferences.processingTweaks &&
        (!m_preview || m_previewFile != file || m_preview->route != route))
    {
      config.revision = preferences.revision;
      return config;
    }
    RefreshProfile(ProfileFile());
    config.revision = std::max(m_revision, preferences.revision);
    if (m_preview && m_previewFile == file && m_preview->route == route)
    {
      if (m_previewRefused && m_previewAccepted.revision)
        return m_previewAccepted;
      config.revision = std::max(m_revision, preferences.revision);
      auto candidate = config;
      SetEditorTarget(candidate, *m_preview);
      if (!ApplyCurvePoints(candidate, *m_preview, m_adjusted))
      {
        m_previewRefused = true;
        return m_previewAccepted.revision ? m_previewAccepted : config;
      }
      config = std::move(candidate);
      m_previewCandidate = config;
    }
    else if (const auto* curve = m_snapshot.Find(preferences.curveChoices[static_cast<size_t>(route)]))
    {
      if (ApplyCurvePoints(config, *curve, true) && dvbridge_curve_active(&config) && name)
        *name = curve->name;
    }
    return config;
  }

private:
  void RefreshProfile(const std::string& path)
  {
    if (path == m_path)
      return;
    m_snapshot = {};
    Library(path).Read(m_snapshot);
    m_path = path;
    m_revision = DVBRIDGE::NextRevision();
  }

  mutable std::mutex m_mutex;
  std::string m_path;
  Snapshot m_snapshot;
  uint64_t m_revision{};
  CB1::Processing::Config m_previewCandidate{}, m_previewAccepted{};
  std::atomic<uint64_t> m_previewToken{0};
  std::optional<Curve> m_preview;
  std::string m_previewFile;
  bool m_adjusted{}, m_previewRefused{};
};

inline CB1::Processing::Config CurveConfig(bool sourceHdr, bool targetHdr,
                                        const DVBRIDGE::OutputPreferences& preferences, std::string_view file,
                                        std::string* name = nullptr)
{
  return RunningCurves::Get().Configuration(sourceHdr,targetHdr,preferences,file,name);
}
}
