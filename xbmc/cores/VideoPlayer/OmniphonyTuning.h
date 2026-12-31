/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "OmniphonyRoom.h"

namespace KODI::AUDIO::OMNIPHONY::TUNING
{
using ROOM::Json;
namespace fs = std::filesystem;

// Headphones have two rendered channels. Stereo keeps Kodi's 5.1 downmix.
constexpr int STEREO = 20;
inline std::vector<std::string> Names(int n)
{
  return n == STEREO ? std::vector<std::string>{"FL", "FR"} : ROOM::Names(n);
}

inline Json Processing(int n)
{
  Json p{{"master",0.}, {"automatic",false}, {"ceiling",-1.},
         {"dialnorm",false}, {"drc","Off"}, {"weight",100}};
  if (n == 2)
    p.update(Json{{"lfe",10.},{"air",true},{"equalize",true},{"reflectionLevel",50},
                  {"width",4.},{"depth",5.},{"height",2.7},{"wall",6000},
                  {"reverbLevel",25},{"predelay",20},{"low",1.},{"high",1.},
                  {"brirLevel",0.},{"smoothing",20},{"invert",false}});
  else if (n == STEREO)
    p["linked"]=true;
  else
    p.update(Json{{"perSpeaker",false},{"crossover","lr4"},{"transition",50},
                  {"phantom","off"},{"surround","side"},{"distance","none"},
                  {"diffuse",false},{"threshold",1.},{"curve",1.}});
  return p;
}

// Keep the user's choices and the renderer's native configuration in the
// same atomic file. The API accepts typed controls, never arbitrary YAML,
// plugin names, file paths or OSC addresses.
inline fs::path Path(const std::string& base, int n)
{
  return fs::path(base) / "omniphony" /
         (n == STEREO ? "stereo.yaml" : n == 2 ? "headphones.yaml" : n == 6 ? "speakers-51.yaml" : "speakers-71.yaml");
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
    for (const auto& channel : Names(n))
      controls[channel] = {{"gain",0.}, {"delay",0.}, {"cutoff",0}};
  }
  return {{"revision",0u}, {"controls",controls}, {"processing",Processing(n)}};
}

inline bool In(const Json& value, double minimum, double maximum)
{
  return value.is_number() && value.get<double>() >= minimum && value.get<double>() <= maximum;
}

inline bool Configure(Json& render, const Json& p, int n)
{
  const auto defaults = Processing(n);
  if (!p.is_object() || p.size()!=defaults.size())
    return false;
  for (const auto& [key, value] : defaults.items())
    if (!p.contains(key) || (value.is_boolean() && !p.at(key).is_boolean()))
      return false;
  const auto number = [&](const char* key, double lo, double hi) { return In(p.at(key),lo,hi); };
  const auto ratio = [&](const char* key) { return p.at(key).get<double>()/100.; };
  if (!number("master",-24,12) || !number("ceiling",-12,0) || !number("weight",0,100) ||
      (p["drc"]!="Off" && p["drc"]!="standard/line" && p["drc"]!="heavy/RF"))
    return false;
  render = {{"osc",false},{"master_gain",p["master"]},{"auto_gain",p["automatic"]},
            {"auto_gain_ceiling_db",p["ceiling"]},{"use_loudness",p["dialnorm"]},
            {"drc_mode",p["drc"]},{"drc_weight",ratio("weight")},
            {"binaural",{{"output_mode",n==2 ? "binaural" : "speaker"}}}};
  if (n==STEREO)
    return true;
  if (n==2)
  {
    if (!number("lfe",-20,15) || !number("reflectionLevel",0,100) || !number("wall",1000,20000) ||
        !number("width",1,20) || !number("depth",1,20) || !number("height",1,20) ||
        !number("reverbLevel",0,100) || !number("predelay",0,100) || !number("low",.25,4) ||
        !number("high",.25,4) || !number("brirLevel",-30,6) || !number("smoothing",0,99))
      return false;
    render["binaural_lfe_gain_db"]=p["lfe"];
    auto& b=render["binaural"];
    b["air_absorption"]=p["air"];
    b["diffuse_field_eq"]=p["equalize"];
    b["brir_room_level_db"]=p["brirLevel"];
    if (p["smoothing"]!=20 || p["invert"]==true)
      b["head_tracking"]={{"smoothing",ratio("smoothing")},{"invert",p["invert"]}};
    b["reflections"]={{"level",ratio("reflectionLevel")},{"wall_cutoff_hz",p["wall"]},
                      {"room_width_m",p["width"]},{"room_depth_m",p["depth"]},{"room_height_m",p["height"]}};
    b["reverb"]={{"level",ratio("reverbLevel")},{"predelay_ms",p["predelay"]},
                 {"rt60_low_ratio",p["low"]},{"rt60_high_ratio",p["high"]}};
    return true;
  }
  if (!number("transition",5,200) || !number("threshold",.1,10) || !number("curve",.1,8) ||
      (p["crossover"]!="lr4" && p["crossover"]!="fir") ||
      (p["surround"]!="side" && p["surround"]!="back") ||
      (p["phantom"]!="off" && p["phantom"]!="broadband" && p["phantom"]!="spectral") ||
      (p["distance"]!="none" && p["distance"]!="linear" && p["distance"]!="quadratic" &&
       p["distance"]!="inverse-square"))
    return false;
  render.update(Json{{"crossover_type",p["crossover"]},{"crossover_fir_transition_ratio",ratio("transition")},
                     {"synthetic_objects_enabled",p["phantom"]!="off"},{"phantom_extract_mode",p["phantom"]},
                     {"surround_placement",p["surround"]},{"vbap_distance_model",p["distance"]},
                     {"distance_diffuse",p["diffuse"]},{"distance_diffuse_threshold",p["threshold"]},
                     {"distance_diffuse_curve",p["curve"]}});
  return true;
}

inline Json Compile(const Json& input, const std::string& base, int n)
{
  if (base.empty() || (n != 2 && n != 6 && n != 8 && n != STEREO) ||
      !input.is_object() || input.size()!=(input.contains("processing") ? 3u : 2u) ||
      !input.contains("revision") || !input.at("revision").is_number_unsigned() ||
      input.at("revision").get<uint64_t>() > 9007199254740990ULL ||
      !input.contains("controls") || !input.at("controls").is_object())
    return {};
  const auto& c = input.at("controls");
  Json result{{"cb1",input}};
  const bool extended = input.contains("processing");
  if (extended && !Configure(result["render"],input.at("processing"),n))
    return {};
  if (n==STEREO)
  {
    if (!extended || c.size()!=2 || !c.contains("FL") || !c.contains("FR"))
      return {};
    for (const auto& row : c)
      if (!row.is_object() || row.size()!=3 || !row.contains("gain") || !row.contains("delay") ||
          !row.contains("cutoff") || row["cutoff"]!=0 || !In(row["gain"],-24,0) || !In(row["delay"],0,50))
        return {};
    if (input["processing"]["linked"]==true && c["FL"]!=c["FR"])
      return {};
    return result;
  }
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
    result["render"]["osc"]=false;
    if (extended)
      result["render"]["binaural"].update(binaural,true);
    else
      result["render"]["binaural"]=std::move(binaural);
    return result;
  }

  const auto names = ROOM::Names(n);
  if (names.size()!=c.size())
    return {};
  result["name"] = n==6 ? "Kodi 5.1" : "Kodi 7.1";
  result["radius_m"] = 1.;
  const bool individual=extended && input["processing"]["perSpeaker"]==true;
  bool reference = false;
  double radius=1.;
  if (!c.contains("LFE") || !c.at("LFE").contains("cutoff"))
    return {};
  for (const auto& name : names)
  {
    if (!c.contains(name) || !c[name].is_object())
      return {};
    if (!c[name].contains("xyz"))
      continue;
    const auto& xyz=c[name]["xyz"];
    if (!extended || name=="LFE" || !xyz.is_array() || xyz.size()!=3)
      return {};
    double squared=0;
    for (const auto& coord : xyz)
    {
      if (!In(coord,-15,15))
        return {};
      const auto m=coord.get<double>();
      radius=std::max(radius,std::abs(m));
      squared+=m*m;
    }
    if (squared<.01 || squared>225.00001)
      return {};
  }
  result["radius_m"]=radius;
  for (const auto& name : names)
  {
    if (!c.contains(name))
      return {};
    const auto& row=c.at(name);
    if (!row.is_object() || row.size()!=(row.contains("xyz") ? 4u : 3u) || !row.contains("gain") || !row.contains("delay") ||
        !row.contains("cutoff") || !In(row.at("gain"),-24,0) || !In(row.at("delay"),0,50) ||
        !(row.at("cutoff")==0 || In(row.at("cutoff"),30,200)))
      return {};
    if ((!individual && row.at("cutoff") != c.at("LFE").at("cutoff")) ||
        (individual && row.at("cutoff")!=0 && c.at("LFE").at("cutoff")==0))
      return {};
    reference |= row.at("delay")==0;
    const bool sub = name=="LFE";
    const int x = name=="C" ? 0 : name[1]=='L' ? -1 : 1;
    const int y = name[0]=='B' ? -1 : name[0]=='S' ? 0 : 1;
    Json speaker{{"name",name}, {"coord_mode","cartesian"}, {"x",x}, {"y",y},
                 {"z",sub ? -1 : 0}, {"spatialize",!sub || row.at("cutoff")!=0},
                 {"delay_ms",row.at("delay")}, {"gain_db",row.at("gain")}};
    if (row.contains("xyz"))
      for (size_t i=0;i<3;++i)
        speaker[std::array{"x","y","z"}[i]]=row["xyz"][i].get<double>()/radius;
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
  if (base.empty() || (n!=2 && n!=6 && n!=8 && n!=STEREO))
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
  if (!value.contains("processing"))
    value["processing"]=Processing(n);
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
  if (!value.contains("processing") || !Compile(value,base,n).is_object() || !Ready(base,n,value))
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
  if (!value.is_object() || !value.contains("controls") || !value.contains("revision") ||
      value.at("controls")!=Default(channels).at("controls"))
    return false;
  if (channels!=6 && channels!=8)
    return true;
  const auto& p=value.at("processing");
  return p["phantom"]=="off" && p["surround"]=="side" && p["distance"]=="none" && p["diffuse"]==false;
}
}
