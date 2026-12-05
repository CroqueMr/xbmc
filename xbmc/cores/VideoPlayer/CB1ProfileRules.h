/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ToneCurveChoices.h"

#include <charconv>
#include <cmath>
#include <functional>

namespace CB1::ToneCurves
{
// An absent ID means the existing static assignment. ID zero explicitly bypasses it.
using ProfileRuleAction = std::optional<uint64_t>;
struct PeakBand
{
  unsigned maxNits{};
  ProfileRuleAction profile;
};
struct ProfileRules
{
  bool byPeak{};
  uint64_t revision{};
  std::vector<PeakBand> bands;
  ProfileRuleAction above, unknown;
};
using ProfileRuleMap = std::map<std::string, ProfileRules>;

inline constexpr bool PeakRulesSupported(CurveSource source)
{
  return source == CurveSource::Hdr10 || source == CurveSource::Hdr10Plus || source == CurveSource::Dv;
}
inline constexpr bool PeakRulesSupported(CurveCircuit circuit)
{
  return std::ranges::any_of(PLAYBACK_CHOICES, [circuit](const auto& choice) {
    return choice.circuit == circuit && PeakRulesSupported(choice.source);
  });
}
inline bool ValidPeakRules(const ProfileRules& rules)
{
  if (rules.bands.size() > 16) return false;
  unsigned previous = 0;
  for (const auto& band : rules.bands)
  {
    if (band.maxNits <= previous || band.maxNits > 10000) return false;
    previous = band.maxNits;
  }
  return true;
}
inline std::optional<double> ValidMasteringPeak(double peak)
{
  return std::isfinite(peak) && peak > 0 && peak <= 10000 ? std::optional<double>(peak) : std::nullopt;
}
inline std::optional<double> DeclaredMasteringPeak(bool hasLuminance, int numerator, int denominator)
{
  return hasLuminance && numerator > 0 && denominator > 0 ?
      ValidMasteringPeak(static_cast<double>(numerator) / denominator) : std::nullopt;
}
inline ProfileRuleAction PeakAction(const ProfileRules& rules, std::optional<double> peak)
{
  if (!rules.byPeak) return {};
  if (!peak || !ValidMasteringPeak(*peak)) return rules.unknown;
  for (const auto& band : rules.bands)
    if (*peak <= band.maxNits) return band.profile;
  return rules.above;
}
inline uint64_t PeakProfile(const Snapshot& snapshot, CurveCircuit circuit, const ProfileRules& rules,
                           std::optional<double> peak)
{
  const auto* signature = Describe(circuit);
  if (!signature) return 0;
  const auto action = PeakAction(rules, peak);
  if (!action) return snapshot.assignments[signature - CIRCUITS.data()];
  const auto* profile = snapshot.Find(*action);
  return profile && profile->route == signature->route ? profile->id : 0;
}

namespace detail
{
inline bool ReadRuleNumber(const Json& value, uint64_t& number)
{
  if (value.is_number_unsigned()) { number = value.get<uint64_t>(); return true; }
  if (value.is_number_integer() && value.get<int64_t>() >= 0)
  { number = value.get<uint64_t>(); return true; }
  if (!value.is_string()) return false;
  const auto& text = value.get_ref<const std::string&>();
  if (text.empty() || text.size() > 20 || (text.size() > 1 && text[0] == '0')) return false;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
  return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size();
}
inline bool ReadRuleAction(const Json& value, ProfileRuleAction& action)
{
  if (value == "static") { action.reset(); return true; }
  uint64_t id{};
  if (!value.is_string() || !ReadRuleNumber(value, id)) return false;
  action = id;
  return true;
}
inline Json RuleActionJson(const ProfileRuleAction& action)
{
  return action ? Json(std::to_string(*action)) : Json("static");
}
inline Json EncodeProfileRules(const ProfileRules& rules)
{
  Json bands = Json::array();
  for (const auto& band : rules.bands)
    bands.push_back({{"maxNits",band.maxNits},{"profile",RuleActionJson(band.profile)}});
  return {{"mode",rules.byPeak ? "peak" : "static"},{"revision",std::to_string(rules.revision)},
          {"bands",std::move(bands)},{"above",RuleActionJson(rules.above)},
          {"unknown",RuleActionJson(rules.unknown)}};
}
inline bool DecodeProfileRules(const Json& row, ProfileRules& rules)
{
  if (!row.is_object() || row.size()!=5 || !row.contains("mode") ||
      (row["mode"]!="static" && row["mode"]!="peak") || !row.contains("revision") ||
      !row.contains("bands") || !row["bands"].is_array() || row["bands"].size()>16 ||
      !row.contains("above") || !row.contains("unknown")) return false;
  ProfileRules parsed;
  parsed.byPeak = row["mode"]=="peak";
  if (!ReadRuleNumber(row["revision"],parsed.revision) ||
      !ReadRuleAction(row["above"],parsed.above) || !ReadRuleAction(row["unknown"],parsed.unknown)) return false;
  for (const auto& band : row["bands"])
  {
    uint64_t max{};
    PeakBand entry;
    if (!band.is_object() || band.size()!=2 || !band.contains("maxNits") ||
        !band["maxNits"].is_number_integer() || !ReadRuleNumber(band["maxNits"],max) || max>10000 ||
        !band.contains("profile") || !ReadRuleAction(band["profile"],entry.profile)) return false;
    entry.maxNits = static_cast<unsigned>(max);
    parsed.bands.push_back(entry);
  }
  if (!ValidPeakRules(parsed)) return false;
  rules = std::move(parsed);
  return true;
}
} // namespace detail

// Keep the v4 profile file untouched so previous builds can still edit static assignments.
class ProfileRuleStore
{
public:
  explicit ProfileRuleStore(const Library& library) : m_library(library) {}
  bool Read(ProfileRuleMap& rules) const
  {
    rules.clear();
    const auto path = m_library.Path() + ".rules.json";
    std::unique_ptr<FILE, int (*)(FILE*)> file(fopen(path.c_str(), "rb"), fclose);
    if (!file) return errno == ENOENT;
    try
    {
      const auto doc = detail::Json::parse(file.get());
      if (ferror(file.get()) || !doc.is_object() || doc.size()!=2 || !doc.contains("version") ||
          !doc["version"].is_number_integer() || doc["version"]!=1 || !doc.contains("circuits") ||
          !doc["circuits"].is_object() || doc["circuits"].size()>128) return false;
      ProfileRuleMap parsed;
      for (const auto& [key, row] : doc["circuits"].items())
      {
        ProfileRules entry;
        if (!detail::DecodeProfileRules(row,entry)) return false;
        parsed.emplace(key,std::move(entry));
      }
      auto retired = parsed.extract("hdr10-rendering");
      if (!retired.empty())
        parsed.try_emplace("hdr10-native", std::move(retired.mapped()));
      rules = std::move(parsed);
      return true;
    }
    catch (const detail::Json::exception&) { return false; }
  }

  const char* Save(CurveCircuit circuit, ProfileRules rules,
                   const std::function<const char*(const Curve&)>& validate = {}) const
  {
    if (!PeakRulesSupported(circuit) || !ValidPeakRules(rules)) return "invalid-rule";
    detail::ProfileLock lock(m_library.Path());
    ProfileRuleMap stored;
    Snapshot snapshot;
    if (!lock.Acquire() || !Read(stored) || !m_library.Read(snapshot)) return "storage-error";
    const auto* signature = Describe(circuit);
    auto& previous = stored[signature->key];
    if (rules.revision != previous.revision || rules.revision == std::numeric_limits<uint64_t>::max())
      return "conflict";
    const auto check = [&](const ProfileRuleAction& action) -> const char* {
      if (!action || !*action) return nullptr;
      const auto* profile = snapshot.Find(*action);
      if (!profile || profile->route!=signature->route) return "unsupported-profile";
      return validate ? validate(*profile) : nullptr;
    };
    if (rules.byPeak)
    {
      for (const auto& band : rules.bands)
        if (const char* reason=check(band.profile)) return reason;
      if (const char* reason=check(rules.above)) return reason;
      if (const char* reason=check(rules.unknown)) return reason;
    }
    ++rules.revision;
    previous = std::move(rules);
    detail::Json circuits = detail::Json::object();
    for (const auto& [key, entry] : stored) circuits[key] = detail::EncodeProfileRules(entry);
    return detail::Replace(m_library.Path()+".rules.json",detail::Json{{"version",1},{"circuits",std::move(circuits)}}.dump())
        ? nullptr : "storage-error";
  }
private:
  const Library& m_library;
};
} // namespace CB1::ToneCurves
