/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "utils/Base64.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <vector>

namespace KODI::AUDIO::OMNIPHONY::ROOM
{
using Json = nlohmann::json;
constexpr unsigned MAX_BYTES{1900000};
inline std::mutex writeLock;

struct Bank
{
  std::vector<std::vector<float>> fir;
  uint32_t rate{};
  uint32_t tailFrames{};
  bool aligned{};
  uint64_t revision{};
  std::string device;
};

// ALSA appends the IEC 60958 sample frequency to the opened HDMI device.
// Keep the card, port and other channel status bytes part of its identity.
inline bool SameDevice(std::string_view saved, std::string_view current)
{
  if (saved.empty() || current.empty())
    return false;
  if (saved == current)
    return true;
  constexpr std::string_view field = ",AES3=0x";
  const auto pos = saved.rfind(field);
  return saved.starts_with("ALSA:") && pos != std::string_view::npos &&
         saved.size() == pos + field.size() + 2 && current.size() == saved.size() &&
         saved.substr(0, saved.size() - 2) == current.substr(0, current.size() - 2) &&
         saved.find_first_not_of("0123456789abcdefABCDEF", saved.size() - 2) == std::string_view::npos &&
         current.find_first_not_of("0123456789abcdefABCDEF", current.size() - 2) == std::string_view::npos;
}

inline std::vector<std::string> Names(int channels)
{
  if (channels == 2)
    return {"FL","FR"};
  if (channels == 3)
    return {"FL","FR","LFE"};
  if (channels == 6)
    return {"FL","FR","C","LFE","SL","SR"};
  if (channels == 8)
    return {"FL","FR","C","LFE","BL","BR","SL","SR"};
  return {};
}

// No client-supplied paths. Each entry is one little-endian float32 impulse,
// not a recording. Missing channels are explicit identities. Generic x86_64.
inline bool Decode(const Json& value, int channels, Bank& bank)
{
  const bool aligned = value.contains("alignment");
  if (!value.is_object() || value.size()!=(aligned ? 5 : 4) || !value.contains("device") ||
      !value.at("device").is_string() || value.at("device").get_ref<const std::string&>().size()>512 || !value.contains("rate") ||
      !value.at("rate").is_number_integer() || value.at("rate") < 32000 ||
      value.at("rate") > 192000 || !value.contains("revision") ||
      !value.at("revision").is_number_unsigned() || !value.contains("filters") ||
      !value.at("filters").is_object())
    return false;
  const auto names = Names(channels);
  if (names.empty())
    return false;
  const auto& filters = value.at("filters");
  Bank next;
  next.device = value.at("device").get<std::string>();
  next.rate = value.at("rate").get<uint32_t>();
  next.revision = value.at("revision").get<uint64_t>();
  if (next.revision > 9007199254740990ULL)
    return false;
  if (!filters.empty())
    next.fir.resize(channels);
  for (const auto& [name, data] : filters.items())
  {
    auto entry = std::find(names.begin(), names.end(), name);
    if (entry == names.end() || !data.is_string())
      return false;
    const auto& encoded = data.get_ref<const std::string&>();
    if (encoded.empty() || encoded.size()>MAX_BYTES || encoded.size()%4)
      return false;
    const auto raw = Base64::Decode(encoded);
    if (raw.empty() || raw.size()%sizeof(float) || raw.size()>next.rate*3/2*sizeof(float) ||
        Base64::Encode(raw) != encoded)
      return false;
    auto& taps = next.fir[entry - names.begin()];
    taps.resize(raw.size()/sizeof(float));
    std::memcpy(taps.data(), raw.data(), raw.size());
    double power = 0;
    for (float v : taps)
    {
      if (!std::isfinite(v) || std::abs(v)>4.f)
        return false;
      power += static_cast<double>(v)*static_cast<double>(v);
    }
    const auto peak = std::max_element(taps.begin(),taps.end(),[](float a,float b) {
      return std::abs(a) < std::abs(b);
    });
    // These are minimum-phase correction responses, not delay lines.
    if (power < 1e-12 || power > 16. || std::distance(taps.begin(),peak)>next.rate/1000)
      return false;
  }
  // Keep the measured alignment and FIR in the same revision and sink
  // binding. A profile proposal never changes the global speaker trims.
  if (aligned)
  {
    const auto& targets = value.at("alignment");
    if (next.device.empty() || next.rate != 48000 || !targets.is_object() ||
        targets.empty() || targets.size() != filters.size())
      return false;
    for (const auto& [id, settings] : targets.items())
    {
      if (id == "LFE" || !filters.contains(id) || !settings.is_object() ||
          settings.size() != 2 || !settings.contains("gain_db") ||
          !settings.contains("delay_ms") || !settings.at("gain_db").is_number() ||
          !settings.at("delay_ms").is_number())
        return false;
      const double db = settings.at("gain_db").get<double>();
      const double ms = settings.at("delay_ms").get<double>();
      if (!std::isfinite(db) || !std::isfinite(ms) || db < -24 || db > 0 || ms < 0 || ms > 50)
        return false;
      auto& taps = next.fir[std::find(names.begin(), names.end(), id) - names.begin()];
      const auto frames = static_cast<uint32_t>(std::lround(48. * ms));
      if (taps.size()+frames > 72000)
        return false;
      const float gain = static_cast<float>(std::pow(10., db/20.));
      for (float& tap : taps)
        tap *= gain;
      taps.insert(taps.begin(), frames, 0.f);
      next.tailFrames = std::max(next.tailFrames,frames);
    }
    next.aligned = true;
  }
  bank = std::move(next);
  return true;
}

inline std::filesystem::path Path(const std::string& profile, int channels)
{
  return std::filesystem::path(profile) / "omniphony" / (channels == 2 ? "2.0.json" : channels == 3 ? "2.1.json" :
                                                        channels == 6 ? "5.1.json" : "7.1.json");
}

inline Json Load(const std::string& profile, int channels)
{
  if (profile.empty() || Names(channels).empty())
    return {};
  const auto path = Path(profile,channels);
  std::error_code ec;
  if (!std::filesystem::exists(path,ec) && !ec)
    return {{"rate",48000},{"revision",0u},{"filters",Json::object()},{"device",""}};
  std::ifstream in(path,std::ios::binary|std::ios::ate);
  if (!in || in.tellg()<=0 || in.tellg()>MAX_BYTES)
    return {};
  std::string data(static_cast<size_t>(in.tellg()),'\0');
  if (!in.seekg(0).read(data.data(),data.size()))
    return {};
  return Json::parse(data,nullptr,false);
}

inline bool StoreLocked(const std::string& profile, int channels, Json value)
{
  Bank bank;
  if (!Decode(value,channels,bank) || profile.empty())
    return false;
  const auto old = Load(profile,channels);
  if (!old.is_object() || !old.contains("revision") || old.at("revision")!=bank.revision)
    return false;
  value["revision"] = bank.revision + 1;
  std::string data = value.dump();
  if (data.size()>MAX_BYTES)
    return false;
  const auto path = Path(profile,channels);
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(),ec);
  if (ec)
    return false;
  const auto pending = path.string()+".pending";
  std::ofstream out(pending,std::ios::binary|std::ios::trunc);
  out.write(data.data(),data.size());
  out.close();
  if (!out)
    return false;
  std::filesystem::rename(pending,path,ec);
  return !ec;
}

inline bool Store(const std::string& profile, int channels, Json value)
{
  if (value.contains("alignment"))
    return false;
  std::lock_guard lock(writeLock);
  return StoreLocked(profile, channels, std::move(value));
}
}
