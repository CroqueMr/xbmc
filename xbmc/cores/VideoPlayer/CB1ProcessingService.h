/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ProfileRules.h"

#include <functional>
#include <initializer_list>

namespace CB1::Processing
{
using Json = nlohmann::json;

enum class SessionOperation { Apply, Cancel, Receipt, State };
enum class SessionState { Unavailable, Pending, Configured, Presented, Refused, Obsolete };

struct SessionRequest
{
  SessionOperation operation{};
  ToneCurves::CurveCircuit circuit{};
  bool enabled{};
  uint64_t id{}, profileRevision{}, generation{}, revision{};
  std::array<uint64_t,3> lldvTarget{}; // Connector, EDID generation, transport bit.
};

struct SessionReceipt
{
  SessionState state{SessionState::Unavailable};
  uint64_t generation{}, revision{}, requestedId{}, effectiveId{};
  std::string reason;
  std::optional<bool> enabled{};
  std::optional<ToneCurves::CurveCircuit> circuit{};
  uint64_t effectiveProfileRevision{}, rememberedId{};
  std::array<uint64_t,3> lldvTarget{};
};

// Revision is the current selection on Apply and the transaction token on
// Cancel/Receipt. Only the playback owner may configure or acknowledge a frame.
using SessionHandler = std::function<SessionReceipt(const SessionRequest&)>;
using CapabilityProvider = std::function<std::optional<Capabilities>(ToneCurves::CurveCircuit)>;
using TargetValidator = std::function<std::optional<bool>(ToneCurves::CurveCircuit, const ToneCurves::Curve&)>;
using AssignmentValidator = std::function<const char*(ToneCurves::CurveCircuit, const ToneCurves::Curve&,
    const std::array<uint64_t,3>&)>;

using QuickPreview = ToneCurves::QuickPreview;
using PreviewSampler = std::function<std::optional<QuickPreview>(
    const ToneCurves::Curve&, float, float, size_t, float, std::optional<ToneCurves::CurveCircuit>)>;

class Service
{
public:
  explicit Service(const ToneCurves::Library& library, CapabilityProvider capabilities = {},
                   SessionHandler session = {}, TargetValidator target = {}, PreviewSampler preview = {},
                   AssignmentValidator assignment = {})
    : m_library(library), m_capabilities(std::move(capabilities)), m_session(std::move(session)),
      m_target(std::move(target)), m_preview(std::move(preview)), m_assignment(std::move(assignment)) {}

  // Trust comes from the local caller, never from a request field.
  Json Handle(const Json& request, bool trustedLocal = false) const
  {
    if (!trustedLocal) return Error("local-only");
    try
    {
      if (!request.is_object() || !request.contains("version") || !Unsigned(request["version"]))
        return Error("invalid-request");
      if (request["version"] != 1) return Error("unsupported-version");
      if (!request.contains("op") || !request["op"].is_string()) return Error("invalid-request");
      return Dispatch(request, request["op"].get<std::string>());
    }
    catch (const Json::exception&)
    {
      return Error("invalid-request");
    }
  }

private:
  static Json Okay() { return {{"version", 1}, {"ok", true}}; }
  static Json Error(const char* reason) { return {{"version", 1}, {"ok", false}, {"reason", reason}}; }

  static bool Unsigned(const Json& value)
  {
    return value.is_number_unsigned() || (value.is_number_integer() && value.get<int64_t>() >= 0);
  }

  static bool ReadLldvTarget(const Json& value,std::array<uint64_t,3>& target)
  {
    if (!value.is_array() || value.size() != target.size()) return false;
    for (size_t i=0; i<target.size(); ++i)
    {
      if (!Unsigned(value[i]) || value[i] == 0) return false;
      target[i] = value[i].get<uint64_t>();
    }
    return true;
  }

  static bool Fields(const Json& object, std::initializer_list<std::string_view> required,
                     std::initializer_list<std::string_view> optional = {})
  {
    if (!object.is_object()) return false;
    for (const auto key : required)
      if (!object.contains(std::string(key))) return false;
    for (const auto& [key, value] : object.items())
      if (std::find(required.begin(), required.end(), key) == required.end() &&
          std::find(optional.begin(), optional.end(), key) == optional.end())
        return false;
    return true;
  }

  static bool RequestFields(const Json& request, std::initializer_list<std::string_view> fields)
  {
    if (request.size() != fields.size() + 2) return false;
    for (auto key : fields)
      if (!request.contains(std::string(key))) return false;
    return true;
  }

  static bool ValidName(const Json& name)
  {
    return name.is_string() && !name.get_ref<const std::string&>().empty() &&
        name.get_ref<const std::string&>().size() <= 256;
  }

  static bool Visible(ToneCurves::CurveCircuit circuit)
  {
    return ToneCurves::VisibleCurve(circuit).has_value() &&
        (!ToneCurves::IsGeneratedDVCurveCircuit(circuit) || ToneCurves::GeneratedLabCurve(circuit).has_value());
  }

  static const ToneCurves::CircuitSignature* Circuit(const Json& key)
  {
    if (!key.is_string()) return nullptr;
    for (const auto& circuit : ToneCurves::CIRCUITS)
      if (key == circuit.key && Visible(circuit.circuit)) return &circuit;
    return nullptr;
  }

  static Json StoreResult(ToneCurves::Result result)
  {
    switch (result)
    {
      case ToneCurves::Result::Ok: return Okay();
      case ToneCurves::Result::Invalid: return Error("invalid-profile");
      case ToneCurves::Result::DuplicateName: return Error("duplicate-name");
      case ToneCurves::Result::Conflict: return Error("conflict");
      case ToneCurves::Result::StorageError: return Error("storage-error");
    }
    return Error("storage-error");
  }

  static Json ProfileRow(Json row)
  {
    if (!row.contains("curveEnabled")) row["curveEnabled"] = true;
    if (!row.contains("tweaks")) row["tweaks"] = Json::object();
    return row;
  }

public:
  static Json Saved(ToneCurves::Result result, const ToneCurves::Curve& profile)
  {
    auto response = StoreResult(result);
    if (result == ToneCurves::Result::Ok)
    {
      ToneCurves::Snapshot single;
      single.curves.push_back(profile);
      response["profile"] = ProfileRow(ToneCurves::detail::Encode(single)["curves"][0]);
    }
    return response;
  }

  // Decode via the existing persisted profile schema after checking the API's
  // narrower field types; clients cannot provide identities or unknown fields.
  static const char* ReadDraft(Json row, ToneCurves::Curve& profile)
  {
    if (!Fields(row, {"name", "route", "targetNits", "curveEnabled", "points", "tweaks"},
                {"whiteNits", "blackNits", "gamma", "gamut", "lut", "advanced", "clf"}) ||
        !ValidName(row["name"]) || !Unsigned(row["route"]) || row["route"] > 3 ||
        !row["targetNits"].is_number() || !row["curveEnabled"].is_boolean() ||
        !row["points"].is_array() || !row["tweaks"].is_object())
      return "invalid-request";
    for (const char* key : {"whiteNits", "blackNits", "gamma"})
      if (row.contains(key) && !row[key].is_number()) return "invalid-request";
    if (row.contains("gamut") && (!Unsigned(row["gamut"]) || row["gamut"] > 3))
      return "invalid-request";
    row["route"] = row["route"].get<uint64_t>();
    row["id"] = uint64_t{1};
    row["revision"] = uint64_t{1};
    ToneCurves::Snapshot decoded;
    Json doc = {{"version", row.contains("advanced") ? ToneCurves::PROFILE_SCHEMA_MAX : row.contains("clf") ? 4u : 3u}, {"curves", Json::array({row})}, {"assignments", Json::object()}};
    if (!ToneCurves::detail::Decode(doc, decoded)) return "invalid-profile";
    profile = std::move(decoded.curves.front());
    profile.id = profile.revision = 0;
    return nullptr;
  }

private:
  std::optional<Capabilities> Capability(ToneCurves::CurveCircuit circuit) const
  {
    return m_capabilities ? m_capabilities(circuit) : std::nullopt;
  }

  static bool NeutralProfile(const ToneCurves::Curve& profile)
  {
    return !ToneCurves::HasConversionPreset(profile) && !profile.curveEnabled &&
        profile.tweaks.EffectiveNeutral() &&
        (!profile.advanced || !profile.advanced->Active()) && (!profile.lut || profile.lut->Identity());
  }

  const char* TargetRefusal(ToneCurves::CurveCircuit circuit, const ToneCurves::Curve& profile) const
  {
    // Relative-only adjustments are portable. Quick and a non-neutral
    // calibration asset need an actual output target before admission.
    const bool needsTarget = ToneCurves::HasConversionPreset(profile) ||
        (profile.advanced && profile.advanced->Active()) ||
        (profile.lut && !profile.lut->Identity());
    const auto target = m_target ? m_target(circuit, profile) :
        needsTarget ? std::optional<bool>{} : std::optional<bool>{true};
    if (!target) return "target-unavailable";
    return *target ? nullptr : "target-mismatch";
  }

  static const char* Admission(ToneCurves::ProfileStatus status)
  {
    switch (status)
    {
      case ToneCurves::ProfileStatus::None: return "none";
      case ToneCurves::ProfileStatus::Bypassed: return "bypassed";
      case ToneCurves::ProfileStatus::Unsupported: return "unsupported";
      case ToneCurves::ProfileStatus::Ready: return "ready";
    }
    return "unsupported";
  }

  static const char* State(SessionState state)
  {
    switch (state)
    {
      case SessionState::Unavailable: return "unavailable";
      case SessionState::Pending: return "pending";
      case SessionState::Configured: return "configured";
      case SessionState::Presented: return "presented";
      case SessionState::Refused: return "refused";
      case SessionState::Obsolete: return "obsolete";
    }
    return "unavailable";
  }

  Json Session(const SessionRequest& request) const
  {
    SessionReceipt receipt = m_session ? m_session(request) :
        SessionReceipt{SessionState::Unavailable, request.generation, request.revision, 0, 0, "session-unavailable"};
    if (request.operation != SessionOperation::State && receipt.state != SessionState::Unavailable &&
        receipt.state != SessionState::Obsolete &&
        (receipt.generation != request.generation ||
         (request.operation == SessionOperation::Apply ? receipt.revision < request.revision :
          receipt.revision != request.revision)))
      receipt = {SessionState::Obsolete, request.generation, request.revision, 0, 0, "stale-receipt"};
    if (receipt.state == SessionState::Obsolete || receipt.state == SessionState::Unavailable)
    {
      receipt.requestedId = receipt.effectiveId = receipt.effectiveProfileRevision = receipt.rememberedId = 0;
      receipt.enabled.reset();
      receipt.circuit.reset();
      receipt.lldvTarget = {};
    }
    Json response = {{"version", 1}, {"ok", receipt.state != SessionState::Unavailable},
            {"state", State(receipt.state)}, {"generation", receipt.generation},
            {"revision", receipt.revision}, {"requestedId", receipt.requestedId}, {"rememberedId", receipt.rememberedId},
            {"effectiveId", receipt.effectiveId}, {"effectiveProfileRevision", receipt.effectiveProfileRevision},
            {"enabled", receipt.enabled ? Json(*receipt.enabled) : Json()},
            {"circuit", receipt.circuit && ToneCurves::Describe(*receipt.circuit) ?
                Json(ToneCurves::Describe(*receipt.circuit)->key) : Json()},
            {"reason", receipt.reason}};
    if (receipt.lldvTarget[0])
      response["lldvTarget"] = receipt.lldvTarget;
    return response;
  }

  Json Dispatch(const Json& request, const std::string& op) const
  {
    using namespace ToneCurves;
    if (op == "list")
    {
      if (!RequestFields(request, {})) return Error("invalid-request");
      Snapshot snapshot;
      if (!m_library.Read(snapshot)) return Error("storage-error");
      auto response = Okay();
      response["storageVersion"] = snapshot.schema;
      response["profiles"] = Json::array();
      const auto encoded = ToneCurves::detail::Encode(snapshot);
      for (const auto& row : encoded["curves"])
        response["profiles"].push_back(ProfileRow(row));
      auto assignments = Json::object();
      for (const auto& circuit : CIRCUITS)
        if (Visible(circuit.circuit))
          assignments[circuit.key] = snapshot.assignments[&circuit - CIRCUITS.data()];
      response["assignments"] = std::move(assignments);
      ProfileRuleMap rules;
      response["profileRulesError"] = !ProfileRuleStore(m_library).Read(rules);
      response["profileRules"] = Json::object();
      if (!response["profileRulesError"].get<bool>())
        for (const auto& circuit : CIRCUITS)
          if (Visible(circuit.circuit) && PeakRulesSupported(circuit.circuit))
            response["profileRules"][circuit.key] = detail::EncodeProfileRules(rules[circuit.key]);
      return response;
    }
    if (op == "advancedPreset")
    {
      if (!RequestFields(request, {"shadowPreset", "highlightPreset"}))
        return Error("invalid-request");
      const auto shadow = ToneCurves::detail::ReadPreset<ShadowPreset>(request["shadowPreset"], ToneCurves::detail::SHADOW_PRESETS);
      const auto highlight = ToneCurves::detail::ReadPreset<HighlightPreset>(request["highlightPreset"], ToneCurves::detail::HIGHLIGHT_PRESETS);
      if (!shadow || !highlight) return Error("invalid-request");
      auto response = Okay();
      response["advanced"] = ToneCurves::detail::EncodeAdvanced(MakeAdvancedPreset(*shadow,*highlight));
      return response;
    }
    if (op == "importSettings")
    {
      if (!RequestFields(request, {"profile", "sourceId", "sourceRevision", "elements"}) ||
          !Unsigned(request["sourceId"]) || !Unsigned(request["sourceRevision"]) ||
          request["sourceId"] == 0 || request["sourceRevision"] == 0 ||
          !request["elements"].is_array() || request["elements"].size() > 64)
        return Error("invalid-request");
      Curve draft;
      if (const char* error = ReadDraft(request["profile"], draft)) return Error(error);
      Snapshot snapshot;
      if (!m_library.Read(snapshot)) return Error("storage-error");
      const auto* source = snapshot.Find(request["sourceId"].get<uint64_t>());
      if (!source || source->revision != request["sourceRevision"]) return Error("conflict");
      std::vector<std::string> elements;
      for (const auto& element : request["elements"])
      {
        if (!element.is_string()) return Error("invalid-request");
        elements.push_back(element.get<std::string>());
      }
      if (!ImportSettings(draft,*source,elements)) return Error("incompatible-settings");
      Snapshot single;
      single.curves.push_back(draft);
      auto response = Okay();
      auto row = ProfileRow(ToneCurves::detail::Encode(single)["curves"][0]);
      row.erase("id");
      row.erase("revision");
      response["profile"] = std::move(row);
      return response;
    }
    if (op == "previewQuick")
    {
      if (!Fields(request, {"op","version","profile","blackNits","inheritedWhiteNits","samples"},
                         {"domainNits", "circuit", "sourcePeakNits", "dynamicPeakNits"}) ||
          (request.contains("domainNits") && !request["domainNits"].is_number()) ||
          (request.contains("circuit") && !request["circuit"].is_string()) ||
          (request.contains("sourcePeakNits") && !request["sourcePeakNits"].is_number()) ||
          !request["blackNits"].is_number() || !request["inheritedWhiteNits"].is_number() ||
          !Unsigned(request["samples"]) || request["samples"] < 2 || request["samples"] > 4096)
        return Error("invalid-request");
      if (!m_preview) return Error("preview-unavailable");
      Curve draft;
      if (const char* error = ReadDraft(request["profile"],draft)) return Error(error);
      if (!draft.advanced) return Error("invalid-profile");
      const auto black = request["blackNits"].get<float>();
      const auto white = request["inheritedWhiteNits"].get<float>();
      const auto domain = ToneCurves::ConversionOutputPeak(
          draft, request.value("domainNits", draft.targetNits));
      if (!std::isfinite(domain) || domain <= 0 || domain > 10000 ||
          (domain < draft.targetNits && !draft.advanced->autoPeak && !UsesNativeBaseMapping(draft)))
        return Error("invalid-target");
      std::optional<ToneCurves::CurveCircuit> circuit;
      if (request.contains("circuit"))
      {
        const auto* signature = Circuit(request["circuit"]);
        if (!signature || signature->route != draft.route)
          return Error("target-mismatch");
        circuit = signature->circuit;
      }
      if (request.contains("dynamicPeakNits"))
      {
        const auto& peaks = request["dynamicPeakNits"];
        if (!ToneCurves::HasDynamicCompression(draft) || !peaks.is_array() ||
            (peaks.size() != 2 && peaks.size() != 3) ||
            !std::ranges::all_of(peaks, [](const auto& value) { return value.is_number(); }))
          return Error("invalid-source-peak");
        const auto scene = peaks[0].get<float>();
        const auto fallback = peaks[1].get<float>();
        const auto average = peaks.size() == 3 ? peaks[2].get<float>() : 0.0f;
        if (!std::isfinite(scene) || scene < -1 || scene > 10000 ||
            !std::isfinite(fallback) || fallback <= 0 || fallback > 10000 ||
            !std::isfinite(average) || average < 0 || average > 10000)
          return Error("invalid-source-peak");
        draft.advanced->sourcePeakNits = std::clamp(scene, 0.0f, ToneCurves::SourcePeak(draft.route));
        draft.advanced->previewDynamicFallbackNits = fallback;
        draft.advanced->previewDynamicAverageNits = std::min(average, draft.advanced->sourcePeakNits);
      }
      else if (request.contains("sourcePeakNits") && !ToneCurves::HasDynamicCompression(draft) &&
          (draft.route == ToneCurves::Route::HdrToSdr || draft.route == ToneCurves::Route::HdrToHdr10))
      {
        const auto nits = request["sourcePeakNits"].get<float>();
        if (!std::isfinite(nits) || nits <= 0 || nits > 10000)
          return Error("invalid-source-peak");
        draft.advanced->sourcePeakNits = nits;
      }
      const auto preview = m_preview(draft, black, white, request["samples"].get<size_t>(), domain, circuit);
      if (!preview) return Error("invalid-target");
      auto response = Okay();
      response["scope"] = "post-mapping-luminance";
      response["status"] = preview->noHighlightHeadroom ? "no-highlight-headroom" : "ready";
      response["points"] = preview->points;
      if (preview->resolvedPeak > 0)
      {
        response["resolvedPeakNits"] = preview->resolvedPeak;
        response["gainScale"] = preview->gainScale;
        response["rolloffStartNits"] = preview->rollOffStart;
        response["bases"] = Json::array();
        const auto addBase = [&](const char* key, const char* label) {
          response["bases"].push_back({{"key", key}, {"label", label}, {"enabled", true}});
        };
        if (draft.route == ToneCurves::Route::HdrToSdr)
        {
          addBase("bt2446-a", "BT.2446 A");
          addBase("sdr-reference", "CB1 SDR Reference");
          addBase("sdr-bright-room", "CB1 SDR Bright Room");
          addBase("hdr-to-sdr", "CB1 Custom SDR Conversion");
          addBase("conversion-identity", "None");
        }
        if (draft.route == ToneCurves::Route::SdrToHdr10)
        {
          addBase("bt2408", "BT.2408 Direct Mapping");
          addBase("sdr-soft-expansion", "CB1 Soft Expansion");
          addBase("bt2446-a-inverse", "BT.2446 A Inverse");
          addBase("sdr-extended-expansion", "CB1 Extended Expansion");
          addBase("sdr-to-hdr", "CB1 Custom Expansion");
          addBase("conversion-identity", "None");
        }
        if (draft.route == ToneCurves::Route::HdrToHdr10 || draft.route == ToneCurves::Route::SdrToSdr)
        {
          const bool supported = !circuit || ToneCurves::SupportsHdrBaseMapping(*circuit);
          const char* reason = supported ? "" : "Requires a compatible playback circuit.";
          response["bases"].push_back({{"key", "hdr-peak-expansion"}, {"label", "CB1 Custom Expansion"},
              {"enabled", supported}, {"reason", reason}});
          response["bases"].push_back({{"key", "hdr-compressor"}, {"label", "CB1 Custom Compression"},
              {"enabled", supported}, {"reason", reason}});
        }
        if (draft.route != ToneCurves::Route::SdrToHdr10)
        {
          addBase("libplacebo-compression", "Libplacebo Compression");
          addBase("dynamic-compression", "CB1 Compression");
        }
        if (!preview->sourcePoints.empty())
        {
          if (draft.advanced->baseCurve != ToneCurves::BaseCurve::Neutral)
            response["scope"] = "source-to-output-luminance";
          response["basePoints"] = preview->basePoints;
          response["sourcePoints"] = preview->sourcePoints;
          response["outputPoints"] = preview->outputPoints;
          response["sourcePeakNits"] = preview->sourcePeak;
          response["representative"] = preview->representative;
        }
      }
      response["limits"] = {
          {"shadows", {{"minimum",preview->shadowMinimum},{"maximum",preview->shadowMaximum}}},
          {"highlights", {{"minimum",preview->highlightMinimum},{"maximum",preview->highlightMaximum}}}};
      if (preview->shadowEnd > 0) response["shadowEndNits"] = preview->shadowEnd;
      if (preview->highlightStart > 0) response["highlightStartNits"] = preview->highlightStart;
      return response;
    }
    if (op == "importClf")
    {
      if (!RequestFields(request, {"profile","contract","clf"}) || !request["clf"].is_string())
        return Error("invalid-request");
      const auto contract = Lut1D::DecodeContract(request["contract"]);
      if (!contract) return Error("invalid-contract");
      Curve draft;
      if (const char* error = ReadDraft(request["profile"],draft)) return Error(error);
      if (draft.route != contract->route || draft.targetNits != contract->targetNits ||
          LutPrimariesForGamut(draft.gamut).value_or(contract->primaries) != contract->primaries)
        return Error("target-mismatch");
      draft.lut = Clf::ImportLut(request["clf"].get_ref<const std::string&>(),*contract);
      if (!draft.lut) return Error("unsupported-clf");
      if (!ValidProfile(draft)) return Error("target-mismatch");
      Snapshot single;
      single.curves.push_back(draft);
      auto response = Okay();
      auto row = ProfileRow(ToneCurves::detail::Encode(single)["curves"][0]);
      row.erase("id");
      row.erase("revision");
      response["profile"] = std::move(row);
      return response;
    }
    if (op == "exportClf")
    {
      if (!RequestFields(request, {"id","profileRevision","kind","contract"}) ||
          !Unsigned(request["id"]) || !Unsigned(request["profileRevision"]) ||
          !request["kind"].is_string() || request["id"] == 0 || request["profileRevision"] == 0)
        return Error("invalid-request");
      const auto contract = Lut1D::DecodeContract(request["contract"]);
      if (!contract) return Error("invalid-contract");
      Snapshot snapshot;
      if (!m_library.Read(snapshot)) return Error("storage-error");
      const auto* profile = snapshot.Find(request["id"].get<uint64_t>());
      if (!profile || profile->revision != request["profileRevision"]) return Error("conflict");
      if (profile->route != contract->route || profile->targetNits != contract->targetNits ||
          LutPrimariesForGamut(profile->gamut).value_or(contract->primaries) != contract->primaries ||
          (profile->lut && !profile->lut->Matches(*contract)))
        return Error("target-mismatch");
      auto response = Okay();
      if (request["kind"] == "lut")
      {
        if (!profile->lut) return Error("no-lut");
        response["clf"] = Clf::ExportLut(*profile->lut);
      }
      else if (request["kind"] == "calibration")
      {
        response["clf"] = Clf::ExportCalibration(profile->tweaks,profile->lut.get());
      }
      else return Error("invalid-request");
      if (response["clf"].get_ref<const std::string&>().empty()) return Error("unsupported-clf");
      response["contract"] = Lut1D::EncodeContract(*contract);
      return response;
    }
    if (op == "create" || op == "update")
    {
      if (!RequestFields(request, op == "create" ? std::initializer_list<std::string_view>{"profile"} :
          std::initializer_list<std::string_view>{"profile", "id", "profileRevision"}))
        return Error("invalid-request");
      Curve profile;
      if (const char* error = ReadDraft(request["profile"], profile)) return Error(error);
      if (op == "create") return Saved(m_library.SaveNew(profile), profile);
      if (!Unsigned(request["id"]) || !Unsigned(request["profileRevision"]) ||
          request["id"] == 0 || request["profileRevision"] == 0)
        return Error("invalid-request");
      profile.id = request["id"].get<uint64_t>();
      profile.revision = request["profileRevision"].get<uint64_t>();
      return Saved(m_library.SaveChanges(profile), profile);
    }
    if (op == "duplicate" || op == "delete")
    {
      if (!RequestFields(request, op == "delete" ? std::initializer_list<std::string_view>{"id", "profileRevision"} :
          std::initializer_list<std::string_view>{"id", "profileRevision", "name"}) ||
          !Unsigned(request["id"]) || !Unsigned(request["profileRevision"]) ||
          request["id"] == 0 || request["profileRevision"] == 0)
        return Error("invalid-request");
      const auto id = request["id"].get<uint64_t>(), revision = request["profileRevision"].get<uint64_t>();
      if (op == "delete") return StoreResult(m_library.Delete(id, revision));
      if (!ValidName(request["name"])) return Error("invalid-request");
      Snapshot snapshot;
      if (!m_library.Read(snapshot)) return Error("storage-error");
      const auto* original = snapshot.Find(id);
      if (!original || original->revision != revision) return Error("conflict");
      Curve profile = *original;
      profile.name = request["name"].get<std::string>();
      return Saved(m_library.SaveNew(profile), profile);
    }
    if (op == "state")
    {
      if (!RequestFields(request, {})) return Error("invalid-request");
      SessionRequest command;
      command.operation = SessionOperation::State;
      return Session(command);
    }
    if (op == "receipt" || op == "cancel")
    {
      if (!RequestFields(request, {"generation", "revision"}) || !Unsigned(request["generation"]) ||
          !Unsigned(request["revision"]) || request["generation"] == 0 || request["revision"] == 0)
        return Error("invalid-request");
      SessionRequest command;
      command.operation = op == "receipt" ? SessionOperation::Receipt : SessionOperation::Cancel;
      command.generation = request["generation"].get<uint64_t>();
      command.revision = request["revision"].get<uint64_t>();
      return Session(command);
    }
    if (op != "capabilities" && op != "assign" && op != "saveProfileRules" && op != "resolve" && op != "validate" && op != "apply")
      return Error("unsupported-operation");
    if (!request.contains("circuit") || !request["circuit"].is_string()) return Error("invalid-request");
    const auto* signature = Circuit(request["circuit"]);
    if (!signature) return Error("unsupported-circuit");
    const auto circuit = signature->circuit;
    if (op == "capabilities")
    {
      if (!RequestFields(request, {"circuit"})) return Error("invalid-request");
      const auto caps = Capability(circuit);
      auto response = Okay();
      response["available"] = caps.has_value();
      response["curve"] = caps && caps->curve;
      response["lut"] = caps && caps->lut;
      response["advanced"] = caps && caps->advanced;
      response["tweaks"] = Json::object();
      for (const auto& d : DESCRIPTORS)
      {
        auto& row = response["tweaks"][std::string(d.key)];
        row = {{"supported", caps && caps->tweaks.test(static_cast<size_t>(d.id))},
               {"units", std::string(d.units)}, {"minimum", d.minimum}, {"maximum", d.maximum},
               {"neutral", d.neutral}, {"discrete", d.discrete}, {"owner", "CB1"},
               {"stage", d.stage == Stage::Luminance ? "luminance" :
                         d.stage == Stage::Color ? "color" : "calibration"}};
        const auto driver = Driver(d.id);
        if (driver != Tweak::Count)
          row["requiresNonNeutral"] = DESCRIPTORS[static_cast<size_t>(driver)].key;
      }
      return response;
    }
    if (op == "saveProfileRules")
    {
      if (!PeakRulesSupported(circuit)) return Error("unsupported-circuit");
      const bool hasTarget = request.contains("lldvTarget");
      if (!(hasTarget ? RequestFields(request,{"circuit","revision","mode","bands","above","unknown","lldvTarget"}) :
                        RequestFields(request,{"circuit","revision","mode","bands","above","unknown"})))
        return Error("invalid-request");
      ProfileRules rules;
      if (!detail::DecodeProfileRules({{"revision",request["revision"]},{"mode",request["mode"]},
          {"bands",request["bands"]},{"above",request["above"]},{"unknown",request["unknown"]}},rules))
        return Error("invalid-rule");
      std::array<uint64_t,3> target{};
      if (hasTarget && (circuit != CurveCircuit::DvToLldv || !ReadLldvTarget(request["lldvTarget"],target)))
        return Error("invalid-request");
      const auto validator = [&](const Curve& profile) -> const char* {
        if (circuit == CurveCircuit::DvToLldv && !hasTarget) return "target-unavailable";
        return m_assignment ? m_assignment(circuit,profile,target) : nullptr;
      };
      if (const char* reason=ProfileRuleStore(m_library).Save(circuit,std::move(rules),validator))
        return Error(reason);
      return Okay();
    }
    if (op == "assign")
    {
      if (!request.contains("id") || !Unsigned(request["id"])) return Error("invalid-request");
      const bool bound = circuit == CurveCircuit::DvToLldv && request["id"] != 0;
      if (!(bound ? RequestFields(request, {"circuit","id","profileRevision","expectedId","lldvTarget"}) :
               RequestFields(request, {"circuit","id","profileRevision","expectedId"})) ||
          !Unsigned(request["profileRevision"]) || !Unsigned(request["expectedId"]) ||
          (request["id"] == 0) != (request["profileRevision"] == 0))
        return Error("invalid-request");
      std::array<uint64_t,3> target{};
      if (bound && !ReadLldvTarget(request["lldvTarget"],target)) return Error("invalid-request");
      const auto id = request["id"].get<uint64_t>(), revision = request["profileRevision"].get<uint64_t>();
      if (id && m_assignment)
      {
        Snapshot snapshot;
        if (!m_library.Read(snapshot)) return Error("storage-error");
        const auto* profile = snapshot.Find(id);
        if (!profile || profile->revision != revision) return Error("conflict");
        if (const char* reason = m_assignment(circuit, *profile, target)) return Error(reason);
      }
      return StoreResult(m_library.AssignChecked(circuit, id, revision, request["expectedId"].get<uint64_t>()));
    }
    Snapshot snapshot;
    if (op == "resolve")
    {
      if (!RequestFields(request, {"circuit", "enabled"}) || !request["enabled"].is_boolean())
        return Error("invalid-request");
      if (!m_library.Read(snapshot)) return Error("storage-error");
      const auto caps = Capability(circuit);
      const bool enabled = request["enabled"].get<bool>();
      const auto result = ResolveProfile(snapshot, circuit, enabled, caps.value_or(Capabilities{}));
      auto response = Okay();
      const auto* remembered = snapshot.Assigned(circuit);
      const bool neutral = enabled && remembered && NeutralProfile(*remembered);
      const bool available = !enabled || !result.rememberedId || caps.has_value();
      const char* refusal = !neutral && available && result.active ? TargetRefusal(circuit, *result.active) : nullptr;
      const bool ready = !neutral && available && result.active && !refusal;
      response["status"] = neutral ? "neutral" : !available ? "unavailable" :
          refusal ? (std::string_view(refusal) == "target-unavailable" ? "unavailable" : "unsupported") :
          Admission(result.status);
      response["reason"] = refusal ? refusal : !available && !neutral ? "capability-unavailable" : "";
      response["rememberedId"] = result.rememberedId;
      response["requestedId"] = enabled ? result.rememberedId : 0;
      response["candidateId"] = ready ? result.active->id : 0;
      return response;
    }
    const bool apply = op == "apply";
    const bool lldvApply = apply && circuit == CurveCircuit::DvToLldv;
    const bool fields = lldvApply ?
        RequestFields(request, {"circuit","enabled","id","profileRevision","generation","revision","lldvTarget"}) :
        RequestFields(request, apply ?
        std::initializer_list<std::string_view>{"circuit", "enabled", "id", "profileRevision", "generation", "revision"} :
        std::initializer_list<std::string_view>{"circuit", "enabled", "id", "profileRevision"});
    if (!fields || !request["enabled"].is_boolean() || !Unsigned(request["id"]) || !Unsigned(request["profileRevision"]) ||
        (request["id"] == 0) != (request["profileRevision"] == 0) ||
        (apply && (!Unsigned(request["generation"]) || !Unsigned(request["revision"]) ||
                   request["generation"] == 0 || request["revision"] == 0)))
      return Error("invalid-request");
    std::array<uint64_t,3> target{};
    if (lldvApply)
    {
      if (!ReadLldvTarget(request["lldvTarget"], target)) return Error("invalid-request");
    }
    if (!m_library.Read(snapshot)) return Error("storage-error");
    const auto id = request["id"].get<uint64_t>(), revision = request["profileRevision"].get<uint64_t>();
    const bool enabled = request["enabled"].get<bool>();
    const char* status = !enabled ? "bypassed" : "none";
    const char* refusal = nullptr;
    if (id)
    {
      const auto* profile = snapshot.Find(id);
      if (!profile || profile->revision != revision) return Error("conflict");
      if (profile->route != signature->route) return Error("invalid-profile");
      if (enabled)
      {
        const auto caps = Capability(circuit);
        if (NeutralProfile(*profile))
        {
          status = "neutral";
          refusal = "neutral-profile";
        }
        else if (!caps)
        {
          status = "unavailable";
          refusal = "capability-unavailable";
        }
        else if ((profile->curveEnabled && !caps->curve) || !caps->Supports(profile->tweaks) ||
                 (profile->advanced && !caps->advanced) ||
                 (profile->lut && !profile->lut->Identity() && !caps->lut))
        {
          status = "unsupported";
          refusal = "unsupported-profile";
        }
        else if ((refusal = TargetRefusal(circuit, *profile)))
          status = std::string_view(refusal) == "target-unavailable" ? "unavailable" : "unsupported";
        else
          status = "ready";
      }
    }
    if (!apply)
      return {{"version", 1}, {"ok", true}, {"status", status},
              {"requestedId", enabled ? id : 0}, {"candidateId", enabled && !refusal ? id : 0},
              {"reason", refusal ? refusal : ""}};
    if (refusal) return Error(refusal);
    return Session({SessionOperation::Apply, circuit, enabled, id, revision,
                    request["generation"].get<uint64_t>(), request["revision"].get<uint64_t>(),target});
  }

  const ToneCurves::Library& m_library;
  CapabilityProvider m_capabilities;
  SessionHandler m_session;
  TargetValidator m_target;
  PreviewSampler m_preview;
  AssignmentValidator m_assignment;
};
}
