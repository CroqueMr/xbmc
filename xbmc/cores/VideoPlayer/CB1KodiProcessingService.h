/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ProcessingService.h"
#include "CB1AdvancedTone.h"
#include "CB1ProcessingTarget.h"
#include "CB1ToneCurveRuntime.h"
#include "cores/DataCacheCore.h"
#include <charconv>

namespace CB1::Processing
{
using ActiveCircuit = std::function<std::optional<ToneCurves::CurveCircuit>(
    const DVBRIDGE::OutputPreferences&)>;
using CircuitAvailable = std::function<bool(ToneCurves::CurveCircuit)>;
using CircuitPresented = std::function<bool(ToneCurves::CurveCircuit, const VideoProcessingInfo&)>;
using CircuitTarget = std::function<ProfileTarget(ToneCurves::CurveCircuit, const DVBRIDGE::OutputPreferences&)>;

// The existing output selector and frame receipt remain the transaction owner.
// This adapter cannot switch routes, transports, Adaptive recipes or global
// bypass. Those changes need their native Kodi setting/Quick Switch owners.
class KodiProcessingSession
{
public:
  KodiProcessingSession(const ToneCurves::Library& library, ActiveCircuit active,
                        CircuitAvailable available, CircuitPresented presented, CircuitTarget target)
    : m_library(library), m_activeCircuit(std::move(active)), m_available(std::move(available)),
      m_presented(std::move(presented)), m_target(std::move(target)) {}

  SessionReceipt Handle(const SessionRequest& request) const
  {
    auto& cache = CServiceBroker::GetDataCacheCore();
    const auto generation = cache.GetVideoProcessingGeneration();
    if (!generation)
      return {SessionState::Unavailable, request.generation, request.revision, 0, 0, "no-playback"};
    if (request.operation != SessionOperation::State && request.generation != generation)
      return Obsolete(request);
    if (request.operation == SessionOperation::Apply)
      return Apply(request);
    auto state = Read(request);
    if (request.operation != SessionOperation::Cancel || state.state != SessionState::Pending)
      return state;
    if (!DVBRIDGE::FinishCurveSwitch(request.generation, request.revision, false))
      return Read(request);
    state.state = SessionState::Refused;
    state.reason = "cancelled";
    DVBRIDGE::FrameOutputSettings();
    return state;
  }

  Json HandleLive(const Json& request) const
  {
    using namespace ToneCurves;
    using namespace DVBRIDGE;
    using Clock = CB1::Studio::LiveEdit::Clock;
    const auto error = [](const char* reason) {
      const std::string_view text(reason);
      const char* state = text.starts_with("stale-") ? "obsolete" :
          text == "no-active-circuit" ? "unavailable" : "refused";
      return Json{{"version",1},{"ok",false},{"state",state},{"reason",reason}};
    };
    try
    {
      if (!request.is_object() || request.value("version",0) != 1)
        return error("invalid-request");
      const auto op = request.value("op",std::string{});
      if (op == "liveSave")
        return SaveLive(request);
      const bool start = op == "liveStart", update = op == "liveUpdate";
      const bool compare = op == "liveCompare", restore = op == "liveRestore";
      if (!start && !update && !compare && !restore && op != "liveReceipt")
        return error("unsupported-operation");
      const auto integer = [&](const char* key) {
        return LiveInteger(request,key).value_or(0);
      };
      if (request.size() != (start ? 6 : update || compare ? 5 : restore ? 4 : 3))
        return error("invalid-request");
      Curve profile;
      if (start || update)
      {
        if (const char* reason = Service::ReadDraft(request.at("profile"),profile))
          return error(reason);
        if (profile.curveEnabled)
          return error("legacy-curve-read-only");
      }
      if (compare && !request.at("adjusted").is_boolean())
        return error("invalid-request");

      auto& cache = CServiceBroker::GetDataCacheCore();
      const auto prefs = FrameOutputSettings();
      const auto generation = cache.GetVideoProcessingGeneration();
      const auto video = cache.GetVideoProcessingInfo();
      const auto circuit = m_activeCircuit(prefs);
      if (!generation || !circuit)
        return error("no-active-circuit");
      const bool supported = VisibleCurve(circuit).has_value() &&
          !IsGeneratedDVCurveCircuit(*circuit) && !IsHDR10PlusOutputCurve(*circuit) &&
          !(AdaptivePresetLab && *circuit == CurveCircuit::DvToDvReference);
      const auto target = m_target(*circuit,prefs);
      const bool available = supported && m_available(*circuit);
      const bool presented = video.informationGeneration == generation && video.output.stream &&
          video.output.picture && video.output.revision && m_presented(*circuit,video);
      const auto now = Clock::now();

      // No lock is held while reading the profile library, player or target.
      const auto epoch = studioStoreEpoch.load(std::memory_order_relaxed);
      const auto before = start ? Read({SessionOperation::State}) : SessionReceipt{};
      const auto admits = [&](const Curve& curve) {
        return curve.route == Describe(*circuit)->route &&
            (NeutralProcessingProfile(*circuit,curve) || SupportsProcessing(*circuit,curve)) &&
            MatchesTarget(*circuit,curve,target,video).value_or(false);
      };
      const auto neutralOnTarget = [&](const Curve& curve) {
        if (HasConversionPreset(curve))
          return false;
        if (NeutralProcessingProfile(*circuit, curve))
          return true;
        if (!curve.advanced || !curve.advanced->tonalRanges ||
            !curve.tweaks.EffectiveNeutral() || (curve.lut && !curve.lut->Identity()))
          return false;
        pl_cb1_quick_tone quick{};
        return AdvancedTargetStatus(curve, target.peak, target.black, std::min(203.0f, target.peak),
                                    &quick) == AdvancedResolution::Ready && !quick.range_count &&
            !quick.peak_rolloff_start_nits;
      };
      std::lock_guard lock(OutputSettingsMutex());
      if (!studioEdit.AccessAllowed())
        return error("studio-disabled");
      if (cache.GetVideoProcessingGeneration() != generation || frameOutputRevision != prefs.revision ||
          epoch != studioStoreEpoch.load(std::memory_order_relaxed))
        return error("stale-selection");
      if (start)
      {
        if (integer("generation") != generation || integer("revision") != prefs.revision ||
            request.at("circuit") != Describe(*circuit)->key ||
            before.generation != generation || before.revision != prefs.revision)
          return error("stale-selection");
        if (!prefs.processingTweaks || RunningCurves::Get().LocalPreviewActive())
          return error("native-owner-unavailable");
        if (studioEdit.Active())
          return error("live-edit-busy");
        if (!available || !activeOutputSelectors || pendingCurveSwitch ||
            before.state != SessionState::Presented || !presented || !admits(profile))
          return error("target-or-capability");
        studioBaseline = prefs;
        studioBaseline.studioDraft = {};
        studioTarget = target;
        studioLldvTarget = LldvTargetToken(target);
        studioBaselineStoreEpoch = epoch;
        const bool neutral = neutralOnTarget(profile);
        if (!studioEdit.Begin(NextRevision(),studioOwnerEpoch,generation,
            static_cast<size_t>(*circuit),before.effectiveId,before.effectiveProfileRevision,
            std::make_shared<const Curve>(std::move(profile)),now,neutral))
          return error("live-edit-busy");
        studioWakeRequested.store(true,std::memory_order_relaxed);
      }
      else
      {
        const auto token = integer("token");
        if (!token || studioEdit.token != token)
          return error("stale-token");
        if (studioEdit.Active() &&
            (studioEdit.circuit != static_cast<size_t>(*circuit) || target != studioTarget ||
             !prefs.processingTweaks || !available || pendingCurveSwitch ||
             RunningCurves::Get().LocalPreviewActive()))
          studioEdit.Obsolete();
        if (studioEdit.Active())
        {
          if (studioEdit.suspended && presented && video.output.selectionRevision == prefs.revision &&
              video.output.toneCurveId == studioEdit.originalId &&
              video.output.toneCurveRevision == studioEdit.originalRevision &&
              studioEdit.draft && admits(*studioEdit.draft) &&
              studioEdit.Resume(generation,NextRevision()))
            studioWakeRequested.store(true,std::memory_order_relaxed);

          if (!studioEdit.suspended && video.output.selectionRevision == studioEdit.revision &&
              video.informationGeneration == generation && video.output.stream && video.output.picture)
          {
            if (!presented || !studioEdit.Presented(generation,video.output.stream,
                video.output.selectionRevision,video.output.toneCurveId,
                video.output.toneCurveRevision,video.output.picture))
              studioEdit.Refuse();
          }
        }
        if (update || compare || restore)
        {
          const auto seq = integer("seq");
          if (!seq || !studioEdit.Active())
            return error("stale-token");
          if (update && !admits(profile))
            return error("target-or-capability");
          bool accepted;
          if (update)
          {
            const bool neutral = neutralOnTarget(profile);
            accepted = studioEdit.Revise(token,seq,NextRevision(),
                std::make_shared<const Curve>(std::move(profile)),now,neutral);
          }
          else if (compare)
            accepted = studioEdit.Compare(token,seq,NextRevision(),
                request.at("adjusted").get<bool>(),now);
          else
            accepted = studioEdit.Restore(token,seq,NextRevision(),now);
          if (!accepted)
            return error("stale-sequence");
          studioWakeRequested.store(true,std::memory_order_relaxed);
        }
        else
          studioEdit.Touch(token,now);
      }
      const auto& edit=studioEdit;
      const char* state = edit.obsolete ? "obsolete" : edit.refused ? "refused" :
          edit.presented ? "presented" : "pending";
      const char* reason = edit.obsolete ? "native-owner-changed" : edit.refused ? "profile-not-presented" :
          edit.suspended ? "awaiting-new-generation" : edit.presented ? "" : "awaiting-frame";
      return Json{{"version",1},{"ok",!edit.obsolete && !edit.refused},{"state",state},{"reason",reason},
          {"token",std::to_string(edit.token)},{"seq",std::to_string(edit.sequence)},
          {"generation",std::to_string(edit.generation)},{"revision",std::to_string(edit.revision)},
          {"picture",std::to_string(edit.presented)},{"stream",std::to_string(edit.presentedStream)},
          {"profileId",std::to_string(edit.presentedProfileId)},
          {"profileRevision",std::to_string(edit.presentedProfileRevision)},{"adjusted",edit.adjusted},
          {"restoring",edit.restoring},{"finished",edit.finished}};
    }
    catch (const Json::exception&)
    {
      return error("invalid-request");
    }
  }

  // A static capability bit is not enough to admit a target-bound LUT.
  std::optional<bool> TargetMatches(ToneCurves::CurveCircuit circuit,
                                    const ToneCurves::Curve& profile) const
  {
    auto& cache = CServiceBroker::GetDataCacheCore();
    const auto generation = cache.GetVideoProcessingGeneration();
    const auto published = DVBRIDGE::InspectOutputSettings();
    if (!published)
      return {};
    const auto& prefs = *published;
    const auto video = cache.GetVideoProcessingInfo();
    if (!generation || video.informationGeneration != generation || m_activeCircuit(prefs) != circuit ||
        !m_presented(circuit, video) || !m_available(circuit))
      return {};
    return MatchesTarget(circuit, profile, m_target(circuit, prefs), video);
  }

private:
  static std::optional<uint64_t> LiveInteger(const Json& request, const char* key)
  {
    const auto& value = request.at(key);
    if (value.is_number_unsigned() || (value.is_number_integer() && value.get<int64_t>() >= 0))
      return value.get<uint64_t>();
    if (value.is_string())
    {
      const auto& text = value.get_ref<const std::string&>();
      uint64_t number{};
      const auto [last, err] = std::from_chars(text.data(),text.data()+text.size(),number);
      if (err == std::errc{} && last == text.data()+text.size())
        return number;
    }
    return {};
  }

  Json SaveLive(const Json& request) const
  {
    using namespace DVBRIDGE;
    using namespace ToneCurves;
    const auto error = [](const char* reason) {
      return Json{{"version",1},{"ok",false},{"reason",reason}};
    };
    const auto token = LiveInteger(request,"token");
    const auto sequence = LiveInteger(request,"seq");
    const bool update = request.contains("id");
    const bool rename = request.contains("name");
    if (!token || !*token || !sequence || request.contains("profileRevision") != update ||
        request.size() != 4 + (update ? 2u : 0u) + (rename ? 1u : 0u))
      return error("invalid-request");
    const auto id = update ? LiveInteger(request,"id") : std::optional<uint64_t>{0};
    const auto rev = update ? LiveInteger(request,"profileRevision") : std::optional<uint64_t>{0};
    if (!id || !rev || (update && (!*id || !*rev)) ||
        (rename && (!request["name"].is_string() || request["name"].get_ref<const std::string&>().empty() ||
                    request["name"].get_ref<const std::string&>().size() > 256)))
      return error("invalid-request");
    auto& cache = CServiceBroker::GetDataCacheCore();
    const auto prefs = FrameOutputSettings();
    const auto circuit = m_activeCircuit(prefs);
    if (!circuit || !m_available(*circuit))
      return error("no-active-circuit");
    const auto target = m_target(*circuit,prefs);
    const auto video = cache.GetVideoProcessingInfo();
    const auto generation = cache.GetVideoProcessingGeneration();
    CB1::Studio::FrameDraft frozen;
    uint64_t epoch{};
    {
      std::lock_guard lock(OutputSettingsMutex());
      if (!studioEdit.AccessAllowed())
        return error("studio-disabled");
      if (!studioEdit.Active() || studioEdit.token != *token || studioEdit.sequence != *sequence ||
          studioEdit.generation != generation || studioEdit.circuit != static_cast<size_t>(*circuit) ||
          video.informationGeneration != generation || frameOutputRevision != prefs.revision ||
          studioEdit.revision != prefs.revision || target != studioTarget || pendingCurveSwitch ||
          !activeOutputSelectors || !m_presented(*circuit,video) ||
          !studioEdit.Presented(generation,video.output.stream,video.output.selectionRevision,
              video.output.toneCurveId,video.output.toneCurveRevision,video.output.picture))
        return error("draft-not-presented");
      epoch = studioStoreEpoch.load(std::memory_order_relaxed);
      if (epoch != studioBaselineStoreEpoch)
        return error("stale-selection");
      frozen = studioEdit.FreezeSave(*token,*sequence);
      if (!frozen.profile)
        return error("draft-not-presented");
    }
    Curve profile = *frozen.profile;
    profile.id = *id;
    profile.revision = *rev;
    if (rename)
      profile.name = request["name"].get<std::string>();

    // The native profile library performs the atomic write and CAS. Rendering
    // continues on the immutable frozen draft while storage is in flight.
    const auto saved = update ? m_library.SaveChanges(profile) : m_library.SaveNew(profile);
    if (saved != Result::Ok)
    {
      std::lock_guard lock(OutputSettingsMutex());
      studioEdit.EndSave(*token);
      return Service::Saved(saved,profile);
    }

    const auto current = FrameOutputSettings();
    const auto active = m_activeCircuit(current);
    const auto fresh = active ? m_target(*active,current) : ProfileTarget{};
    bool apply = false;
    uint64_t transferredOwner{};
    {
      std::lock_guard lock(OutputSettingsMutex());
      apply = studioEdit.OwnsSave(*token,frozen) && active == circuit && fresh == target &&
          cache.GetVideoProcessingGeneration() == generation && frameOutputRevision == current.revision &&
          current.revision == frozen.revision && current.processingTweaks && activeOutputSelectors &&
          !pendingCurveSwitch && epoch == studioStoreEpoch.load(std::memory_order_relaxed) &&
          !RunningCurves::Get().LocalPreviewActive() && SupportsProcessing(*circuit,profile);
      studioEdit.EndSave(*token);
      // Invalidate before publishing a selector for the new revision.
      RunningCurves::Get().Invalidate();
      if (apply)
      {
        BeginCurveSwitch(generation,profile.id,profile.revision,false,
            target.transport.connectorId,target.transport.edidGeneration,false,CurveRecipe::Unspecified,
            target.transport.connectorId ? LldvTransportBit(target.transport) : 0);
        if (pendingCurveSwitch)
        {
          activeOutputSelectors->curveChoices[static_cast<size_t>(*circuit)] = profile.id;
          transferredOwner = studioOwnerEpoch;
        }
        else
          apply = false;
      }
      else if (studioEdit.token == *token)
        studioEdit.Obsolete();
      studioWakeRequested.store(true,std::memory_order_relaxed);
    }
    const auto next = FrameOutputSettings();
    {
      std::lock_guard lock(OutputSettingsMutex());
      apply = apply && next.revision > frozen.revision && next.processingTweaks &&
          studioOwnerEpoch == transferredOwner && frameOutputRevision == next.revision &&
          next.curveChoices[static_cast<size_t>(*circuit)] == profile.id &&
          cache.GetVideoProcessingGeneration() == generation;
    }
    auto response = Service::Saved(saved,profile);
    response["saved"] = true;
    response["applyState"] = apply ? "pending" : "saved-not-applied";
    response["generation"] = std::to_string(generation);
    response["revision"] = std::to_string(next.revision);
    return response;
  }

  static std::optional<bool> MatchesTarget(ToneCurves::CurveCircuit circuit,
      const ToneCurves::Curve& profile, const ProfileTarget& target,
      const VideoProcessingInfo& video)
  {
    using namespace ToneCurves;
    const auto route = Describe(circuit)->route;
    if (!ValidTarget(route, target.peak)) return {};
    const bool targetHdr = route == Route::HdrToHdr10 || route == Route::SdrToHdr10;
    const bool expert = circuit == CurveCircuit::DvToHdr10Calibrated;
    const bool lldv = circuit == CurveCircuit::DvToLldv;
    if ((lldv && !LldvTargetPresented(target, video.output)) ||
        (expert && !CalibratedTargetPresented(target, video.output)))
      return {};
    const bool signalDomain = IsNativeCurveCircuit(circuit) ||
        circuit == CurveCircuit::DvToDvMaster || circuit == CurveCircuit::DvToDvReference ||
        IsGeneratedDVCurveCircuit(circuit) || IsHDR10PlusOutputCurve(circuit);
    if (profile.lut && !profile.lut->Identity() && !signalDomain &&
        ((!HasConversionPreset(profile) && video.output.target != target.peak) ||
         ((!targetHdr || expert) && (!video.output.gamut || video.output.gamut != target.gamut))))
      return {};
    const float peak = ConversionOutputPeak(profile, target.peak);
    return FitsProfileTarget(profile, route, peak, target.primaries, target.xy) &&
        AdvancedTargetUsable(profile, AdvancedTargetStatus(profile, peak, target.black,
            std::min(203.0f, peak), nullptr, circuit));
  }

  static SessionReceipt Obsolete(const SessionRequest& request)
  {
    return {SessionState::Obsolete, request.generation, request.revision, 0, 0, "stale-selection"};
  }

  SessionReceipt Read(const SessionRequest& request) const
  {
    auto& cache = CServiceBroker::GetDataCacheCore();
    const auto generation = cache.GetVideoProcessingGeneration();
    const auto published = DVBRIDGE::InspectOutputSettings();
    if (!published)
      return {SessionState::Unavailable,generation,0,0,0,"no-active-selector"};
    const auto& prefs = *published;
    const auto circuit = m_activeCircuit(prefs);
    if (!generation || !circuit)
      return {SessionState::Unavailable, generation, prefs.revision, 0, 0, "no-active-circuit"};
    const auto video = cache.GetVideoProcessingInfo();
    bool currentFrame = video.informationGeneration == generation && video.output.picture &&
        video.output.stream && video.output.revision && video.output.selectionRevision &&
        m_presented(*circuit, video);
    std::array<uint64_t,3> lldvTarget{};
    if (currentFrame && *circuit == ToneCurves::CurveCircuit::DvToLldv)
    {
      const auto target = m_target(*circuit,prefs);
      currentFrame = LldvTargetPresented(target,video.output);
      if (currentFrame) lldvTarget = LldvTargetToken(target);
    }
    else if (currentFrame && *circuit == ToneCurves::CurveCircuit::DvToHdr10Calibrated)
      currentFrame = CalibratedTargetPresented(m_target(*circuit, prefs), video.output);
    SessionReceipt result{SessionState::Configured, generation, prefs.revision, 0,
        currentFrame ? video.output.toneCurveId : 0, ""};
    result.lldvTarget = lldvTarget;
    result.enabled = prefs.processingTweaks;
    result.circuit = circuit;
    result.effectiveProfileRevision = currentFrame ? video.output.toneCurveRevision : 0;
    {
      std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
      if (cache.GetVideoProcessingGeneration() != generation || DVBRIDGE::frameOutputRevision != prefs.revision)
        return Obsolete(request);
      if (request.operation != SessionOperation::State &&
          (request.generation != generation || request.revision != prefs.revision))
        return Obsolete(request);
      if (!DVBRIDGE::activeOutputSelectors)
        return {SessionState::Unavailable, generation, prefs.revision, 0, 0, "no-active-selector"};
      result.rememberedId = DVBRIDGE::activeOutputSelectors->curveChoices[static_cast<size_t>(*circuit)];
      result.requestedId = prefs.processingTweaks ? result.rememberedId : 0;
      if (DVBRIDGE::pendingCurveSwitch && (!DVBRIDGE::pendingCurveSwitch->revision ||
          DVBRIDGE::pendingCurveSwitch->revision == prefs.revision))
      {
        result.state = SessionState::Pending;
        result.reason = "awaiting-frame";
        return result;
      }
    }
    // A finished selector transaction is not, by itself, a physical receipt.
    // The native cache can publish its accepted frame after the transaction ends.
    if (!currentFrame || video.output.selectionRevision != prefs.revision)
    {
      result.state = SessionState::Pending;
      result.reason = "awaiting-physical-receipt";
    }
    else if (result.effectiveId != result.requestedId)
    {
      result.state = SessionState::Refused;
      result.reason = "profile-not-presented";
    }
    else if (result.requestedId)
    {
      if (!ToneCurves::RunningCurves::Get().ProfileRevisionMatches(
          result.requestedId,result.effectiveProfileRevision))
      {
        result.state = SessionState::Pending;
        result.reason = "awaiting-profile-revision";
      }
      else
        result.state = SessionState::Presented;
    }
    else
      result.state = SessionState::Presented;
    return result;
  }

  SessionReceipt Apply(const SessionRequest& request) const
  {
    auto& cache = CServiceBroker::GetDataCacheCore();
    const auto prefs = DVBRIDGE::FrameOutputSettings();
    if (request.revision != prefs.revision || request.generation != cache.GetVideoProcessingGeneration())
      return Obsolete(request);
    auto before = Read({SessionOperation::State});
    if (before.generation != request.generation || before.revision != request.revision)
      return Obsolete(request);
    // A native picker can supersede the volatile override without first
    // waiting for the old saved profile to be drawn again.
    bool supersedesStudio = false;
    {
      const auto actual = cache.GetVideoProcessingInfo();
      std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
      const auto& edit = DVBRIDGE::studioEdit;
      if (edit.Active() && edit.generation == request.generation &&
          edit.circuit == static_cast<size_t>(request.circuit) &&
          actual.informationGeneration == request.generation &&
          DVBRIDGE::frameOutputRevision == request.revision && before.circuit == request.circuit &&
          m_presented(request.circuit,actual))
      {
        supersedesStudio = true;
        before.state = SessionState::Presented;
        before.effectiveId = edit.originalId;
        before.effectiveProfileRevision = edit.originalRevision;
        before.lldvTarget = DVBRIDGE::studioLldvTarget;
      }
    }
    const auto refuse = [&](const char* reason) {
      before.state = SessionState::Refused;
      before.generation = request.generation;
      before.revision = request.revision;
      before.rememberedId = request.id;
      before.requestedId = request.enabled ? request.id : 0;
      before.reason = reason;
      return before;
    };
    if (!before.circuit || *before.circuit != request.circuit)
      return refuse("circuit-change-requires-picker");
    if (ToneCurves::IsGeneratedDVCurveCircuit(request.circuit) ||
        ToneCurves::IsHDR10PlusOutputCurve(request.circuit) ||
        (ToneCurves::AdaptivePresetLab && request.circuit == ToneCurves::CurveCircuit::DvToDvReference))
      return refuse("specialized-profile-selection-requires-picker");
    if (before.enabled != request.enabled)
      return refuse("bypass-change-requires-setting");
    if (before.state == SessionState::Pending)
      return refuse("switch-pending");
    if ((before.state != SessionState::Presented && before.state != SessionState::Refused) || !m_available(request.circuit))
      return refuse("circuit-unavailable");
    const bool lldv = request.circuit == ToneCurves::CurveCircuit::DvToLldv;
    if (lldv && before.lldvTarget != request.lldvTarget)
      return refuse("target-changed");
    if (!supersedesStudio && before.state == SessionState::Presented && before.rememberedId == request.id &&
        (!request.enabled || before.effectiveProfileRevision == request.profileRevision))
      return before;
    // Admission and the pending transport token must come from the same
    // target read, including a request to remove the currently active profile.
    const auto video = cache.GetVideoProcessingInfo();
    const bool expert = request.circuit == ToneCurves::CurveCircuit::DvToHdr10Calibrated;
    const auto target = (request.id || lldv || expert) ? m_target(request.circuit, prefs) : ProfileTarget{};
    if ((lldv || expert) && (video.informationGeneration != request.generation ||
        video.output.selectionRevision != request.revision ||
        (lldv && (!LldvTargetPresented(target,video.output) ||
                 LldvTargetToken(target) != request.lldvTarget)) ||
        (expert && !CalibratedTargetPresented(target,video.output))))
      return refuse("target-changed");
    if (request.id)
    {
      ToneCurves::Snapshot snapshot;
      if (!m_library.Read(snapshot)) return refuse("storage-error");
      const auto* profile = snapshot.Find(request.id);
      if (!profile || profile->revision != request.profileRevision) return refuse("profile-changed");
      if (request.enabled && (!ToneCurves::SupportsProcessing(request.circuit, *profile) ||
                              !MatchesTarget(request.circuit, *profile,target,video).value_or(false)))
        return refuse("target-or-capability");
    }

    {
      std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
      if (cache.GetVideoProcessingGeneration() != request.generation ||
          DVBRIDGE::frameOutputRevision != request.revision || !DVBRIDGE::activeOutputSelectors ||
          DVBRIDGE::ProcessingTweaksEnabled() != request.enabled || DVBRIDGE::pendingCurveSwitch)
        return Obsolete(request);
      auto& active = *DVBRIDGE::activeOutputSelectors;
      DVBRIDGE::BeginCurveSwitch(request.generation, request.enabled ? request.id : 0,
                                request.enabled ? request.profileRevision : 0, false,
                                target.transport.connectorId, target.transport.edidGeneration,
                                false, DVBRIDGE::CurveRecipe::Unspecified,
                                lldv ? DVBRIDGE::LldvTransportBit(target.transport) : 0);
      if (!DVBRIDGE::pendingCurveSwitch)
        return refuse("switch-unavailable");
      active.curveChoices[static_cast<size_t>(request.circuit)] = request.id;
    }
    // FrameOutputSettings arms the existing switch and assigns its revision.
    // A concurrent picker may supersede it; never attribute that receipt to us.
    const auto next = DVBRIDGE::FrameOutputSettings();
    if (next.revision <= request.revision ||
        next.processingTweaks != request.enabled ||
        (request.enabled && next.curveChoices[static_cast<size_t>(request.circuit)] != request.id))
      return Obsolete(request);
    auto receipt = Read({SessionOperation::Receipt, request.circuit, request.enabled, request.id,
                        request.profileRevision, request.generation, next.revision});
    if (receipt.circuit != request.circuit || receipt.rememberedId != request.id)
      return Obsolete(request);
    return receipt;
  }

  inline static ProfileTarget studioTarget;
  const ToneCurves::Library& m_library;
  ActiveCircuit m_activeCircuit;
  CircuitAvailable m_available;
  CircuitPresented m_presented;
  CircuitTarget m_target;
};

inline Json HandleKodiProcessingRequest(const Json& request, bool trustedLocal,
                                        ActiveCircuit active, CircuitAvailable available,
                                        CircuitPresented presented, CircuitTarget target,
                                        AssignmentValidator assignment = {})
{
  const ToneCurves::Library library(ToneCurves::ProfileFile());
  const KodiProcessingSession session(library, std::move(active), available,
                                      std::move(presented), std::move(target));
  if (request.is_object() && request.contains("op") && request["op"].is_string() &&
      request["op"].get_ref<const std::string&>().starts_with("live"))
    return trustedLocal ? session.HandleLive(request) :
        Json{{"version",1},{"ok",false},{"reason","local-only"}};
  const Service service(library, [&](ToneCurves::CurveCircuit circuit) -> std::optional<Capabilities> {
    if (!available(circuit)) return std::nullopt;
    return ToneCurves::ProcessingCapabilities(circuit);
  }, [&](const SessionRequest& command) { return session.Handle(command); },
  [&](ToneCurves::CurveCircuit circuit, const ToneCurves::Curve& profile) {
    return session.TargetMatches(circuit, profile);
  }, ToneCurves::SampleAdvancedQuick, std::move(assignment));
  auto result = service.Handle(request, trustedLocal);
  if (result.value("ok", false))
  {
    const auto op = request.value("op", std::string{});
    if (op == "state")
    {
      std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
      result["liveActive"] = DVBRIDGE::studioEdit.Active();
      if (DVBRIDGE::studioEdit.Active())
      {
        result["state"] = "configured";
        result["reason"] = "live-edit-active";
      }
    }
    if (op == "create" || op == "update" || op == "duplicate" || op == "delete" || op == "assign")
      ToneCurves::RunningCurves::Get().Invalidate();
  }
  return result;
}
}
