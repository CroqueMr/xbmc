/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1StudioProtocol.h"

#include <cmath>
#include <mutex>
#include <string>
#include <vector>

namespace CB1::Studio
{
inline bool ValidSettingValue(const Json& item, const Json& value)
{
  const auto kind=item.value("kind",std::string{});
  if (kind=="boolean") return value.is_boolean();
  if (kind=="path") return value.is_string() && value.get_ref<const std::string&>().size()<=4096;
  if (kind=="choice")
  {
    if (!value.is_number_integer() && !value.is_string()) return false;
    for (const auto& option:item["options"])
      if (option.value("enabled",false) && option["value"]==value) return true;
    return false;
  }
  if (kind!="number" || !value.is_number() ||
      (item.value("integer",false) && !value.is_number_integer()))
    return false;
  const double v=value.get<double>();
  const double min=item["minimum"].get<double>(), max=item["maximum"].get<double>();
  const double step=item["step"].get<double>();
  if (!std::isfinite(v) || v<min || v>max) return false;
  if (step<=0) return true;
  const double count=(v-min)/step;
  return std::isfinite(count) && std::abs(count-std::round(count))<1e-5;
}

struct SettingWrite
{
  std::string id;
  Json value;
  Json expected{};
};

// Restore only the settings in this native action, including callback-owned
// companions. Do not hold the output mutex across persistence or unrelated
// setters (processing enable itself re-enters that owner).
template<class Get,class Set,class Save>
std::string PersistSettings(const std::vector<SettingWrite>& writes,
                            const std::vector<std::string>& companions,
                            Get get, Set set, Save save, std::mutex* composite=nullptr)
{
  std::unique_lock<std::mutex> lock;
  if (composite) lock=std::unique_lock<std::mutex>(*composite);
  std::vector<SettingWrite> before;
  for (const auto& write:writes)
  {
    auto current=get(write.id);
    if (!write.expected.is_null() && current!=write.expected) return "stale-value";
    before.push_back({write.id,std::move(current)});
  }
  for (const auto& id:companions) before.push_back({id,get(id)});
  for (const auto& prior:before)
    if (prior.value.is_null()) return "setting-unavailable";
  // Keep a post-write journal. A separate Kodi client may change values
  // while Save runs; never reverse an action whose ownership has changed.
  // Composite and callback-linked settings are one logical action.
  auto owned=before;
  const auto observeCompanions=[&] {
    for (size_t i=writes.size();i<owned.size();++i) owned[i].value=get(owned[i].id);
  };
  const auto restore=[&](const std::string& reason) {
    for (const auto& entry:owned)
      if (get(entry.id)!=entry.value) return std::string("rollback-conflict");
    bool restored=true;
    for (size_t i=0;i<before.size();++i)
    {
      const auto& prior=before[i];
      const auto actual=get(prior.id);
      if (actual!=owned[i].value) return std::string("rollback-conflict");
      if (actual==prior.value) continue;
      if (!set(prior.id,prior.value) || get(prior.id)!=prior.value) restored=false;
      // Native callbacks may update the explicitly journaled companions.
      if (i<writes.size()) observeCompanions();
    }
    return restored ? reason : std::string("rollback-failed");
  };
  bool changed=false;
  for (size_t i=0;i<writes.size();++i)
  {
    const auto& write=writes[i];
    const auto current=get(write.id);
    if (current!=owned[i].value) return restore("stale-value");
    if (current==write.value) continue;
    changed=true;
    const bool accepted=set(write.id,write.value);
    const auto actual=get(write.id);
    if (actual==write.value) owned[i].value=actual;
    observeCompanions();
    if (!accepted || actual!=write.value)
      return restore("setting-refused");
  }
  if (lock.owns_lock()) lock.unlock();
  if (!changed || save()) return {};
  if (composite) lock.lock();
  return restore("save-failed");
}
}