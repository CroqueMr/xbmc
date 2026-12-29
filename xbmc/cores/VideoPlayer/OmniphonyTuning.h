/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "OmniphonyRoom.h"

namespace KODI::AUDIO::OMNIPHONY::TUNING
{
using ROOM::Json;
namespace fs = std::filesystem;

// Keep the user's choices and the renderer's native configuration in the
// same atomic file. The API accepts typed controls, never arbitrary YAML,
// plugin names, file paths or OSC addresses.
inline fs::path Path(const std::string& base, int n)
{
  return fs::path(base) / "omniphony" /
         (n == 2 ? "headphones.yaml" : n == 6 ? "speakers-51.yaml" : "speakers-71.yaml");
}

inline Json Default(int n)
{
  Json controls = Json::object();
  if (n == 2)
  {
    controls = {{"mode","direct"}, {"source","saf"}, {"radius",87.5},
                {"reflections",false}, {"reverb",false}, {"decay",0.5},
                {"left",0.}, {"right",0.}, {"tracking","off"}};
  }
  else
  {
    for (const auto& channel : ROOM::Names(n))
      controls[channel] = {{"gain",0.}, {"delay",0.}, {"cutoff",0}};
  }
  return {{"revision",0u}, {"controls",controls}};
}

inline bool In(const Json& value, double minimum, double maximum)
{
  return value.is_number() && value.get<double>() >= minimum && value.get<double>() <= maximum;
}

inline Json Compile(const Json& input, const std::string& base, int n)
{
  if (base.empty() || (n != 2 && n != 6 && n != 8) || !input.is_object() || input.size()!=2 ||
      !input.contains("revision") || !input.at("revision").is_number_unsigned() ||
      input.at("revision").get<uint64_t>() > 9007199254740990ULL ||
      !input.contains("controls") || !input.at("controls").is_object())
    return {};
  const auto& c = input.at("controls");
  Json result{{"cb1",input}};
  if (n == 2)
  {
    for (const auto* key : {"mode","source","radius","reflections","reverb","decay","left","right"})
      if (!c.contains(key))
        return {};
    const bool tracking = c.contains("tracking");
    if (tracking && c.at("tracking")!="off" && c.at("tracking")!="nx" && c.at("tracking")!="sony")
      return {};
    if (c.size()!=(tracking ? 9u : 8u) || (c.at("mode")!="direct" && c.at("mode")!="cascaded") ||
        !In(c.at("radius"),60,120) || !In(c.at("left"),-24,0) || !In(c.at("right"),-24,0) ||
        !In(c.at("decay"),.1,3.) || !c.at("reflections").is_boolean() ||
        !c.at("reverb").is_boolean())
      return {};
    const auto& src = c.at("source");
    if (src!="synthetic" && src!="saf" && src!="sofa" && src!="brir")
      return {};
    const bool room = src=="brir";
    if (room && (c.at("mode")!="cascaded" || c.at("reflections")==true || c.at("reverb")==true))
      return {};
    const auto gain = [&](const char* key) { return std::pow(10.,c.at(key).get<double>()/20.); };
    Json binaural{{"output_mode","binaural"}, {"mode",c.at("mode")}, {"hrir_source",src},
                  {"head_radius_m",c.at("radius").get<double>()/1000.},
                  {"ear_gains",{gain("left"),gain("right")}},
                  {"reflections",{{"enabled",!room && c.at("reflections").get<bool>()}}},
                  {"reverb",{{"enabled",!room && c.at("reverb").get<bool>()},
                             {"rt60_s",c.at("decay")}}}};
    // Keep the sensor preference in cb1 only. Probing a decoder must not
    // start a Bluetooth device or claim the local tracker port.
    if (src=="sofa" || room)
    {
      const auto path = Path(base,n).parent_path() / (room ? "room.sofa" : "headphones.sofa");
      binaural[room ? "brir_sofa_path" : "hrtf_sofa_path"] = path.string();
    }
    result["render"] = {{"osc",false},{"binaural",std::move(binaural)}};
    return result;
  }

  const auto names = ROOM::Names(n);
  if (names.size()!=c.size())
    return {};
  result["name"] = n==6 ? "Kodi 5.1" : "Kodi 7.1";
  result["radius_m"] = 1.;
  bool reference = false;
  if (!c.contains("LFE") || !c.at("LFE").contains("cutoff"))
    return {};
  for (const auto& name : names)
  {
    if (!c.contains(name))
      return {};
    const auto& row=c.at(name);
    if (!row.is_object() || row.size()!=3 || !row.contains("gain") || !row.contains("delay") ||
        !row.contains("cutoff") || !In(row.at("gain"),-24,0) || !In(row.at("delay"),0,50) ||
        !(row.at("cutoff")==0 || In(row.at("cutoff"),30,200)))
      return {};
    if (row.at("cutoff") != c.at("LFE").at("cutoff"))
      return {};
    reference |= row.at("delay")==0;
    const bool sub = name=="LFE";
    const int x = name=="C" ? 0 : name[1]=='L' ? -1 : 1;
    const int y = name[0]=='B' ? -1 : name[0]=='S' ? 0 : 1;
    Json speaker{{"name",name}, {"coord_mode","cartesian"}, {"x",x}, {"y",y},
                 {"z",sub ? -1 : 0}, {"spatialize",!sub || row.at("cutoff")!=0},
                 {"delay_ms",row.at("delay")}, {"gain_db",row.at("gain")}};
    if (row.at("cutoff")!=0)
      speaker[sub ? "freq_high" : "freq_low"] = row.at("cutoff");
    result["speakers"].push_back(std::move(speaker));
  }
  return reference ? result : Json{};
}

inline bool HasFile(const std::string& base, bool room)
{
  std::error_code ec;
  const auto path=Path(base,2).parent_path()/(room ? "room.sofa" : "headphones.sofa");
  return fs::is_regular_file(path,ec) && !fs::is_symlink(path,ec) && !ec && fs::file_size(path,ec)>0 && !ec;
}

inline Json Load(const std::string& base, int n)
{
  if (base.empty() || (n!=2 && n!=6 && n!=8))
    return {};
  std::error_code ec;
  const auto path = Path(base,n);
  if (!fs::exists(path,ec) && !ec)
    return Default(n);
  if (!fs::is_regular_file(path,ec) || fs::file_size(path,ec)>32768 || ec)
    return {};
  std::ifstream in(path);
  const Json data = Json::parse(in,nullptr,false);
  if (!data.is_object() || !data.contains("cb1") || data!=Compile(data.at("cb1"),base,n))
    return {};
  auto value = data.at("cb1");
  // Check legacy files against their original schema before supplying defaults.
  if (n==2 && !value.at("controls").contains("tracking"))
    value["controls"]["tracking"]="off";
  return value;
}

inline bool Ready(const std::string& base, int n, const Json& value)
{
  if (!value.is_object())
    return false;
  if (n!=2)
    return true;
  const auto& source = value.at("controls").at("source");
  return (source!="sofa" || HasFile(base,false)) && (source!="brir" || HasFile(base,true));
}

inline bool Store(const std::string& base, int n, Json value)
{
  if (!Compile(value,base,n).is_object() || !Ready(base,n,value))
    return false;
  std::lock_guard lock(ROOM::writeLock);
  const auto old=Load(base,n);
  if (!old.is_object() || old.at("revision")!=value.at("revision"))
    return false;
  value["revision"]=old["revision"].get<uint64_t>()+1;
  const auto data=Compile(value,base,n);
  if (!data.is_object())
    return false;
  const auto path=Path(base,n);
  std::error_code ec;
  fs::create_directories(path.parent_path(),ec);
  if (ec)
    return false;
  const auto pending=path.string()+".pending";
  std::ofstream out(pending,std::ios::binary|std::ios::trunc);
  out<<data.dump();
  out.close();
  if (!out)
    return false;
  fs::rename(pending,path,ec);
  return !ec;
}

inline bool Flat(const Json& value, int channels)
{
  return value.is_object() && value.contains("controls") && value.contains("revision") &&
         value.at("controls")==Default(channels).at("controls");
}
}
