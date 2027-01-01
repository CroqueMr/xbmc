/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "OmniphonyRoom.h"
#include "OmniphonyLayout.h"

namespace KODI::AUDIO::OMNIPHONY::TUNING
{
using ROOM::Json;
namespace fs = std::filesystem;

// Headphones have two rendered channels. Stereo keeps Kodi's 5.1 downmix.
constexpr int STEREO = 20;
constexpr int REFERENCE = 30;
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
         (n == REFERENCE ? "reference.yaml" : n == STEREO ? "stereo.yaml" : n == 2 ? "headphones.yaml" : n == 6 ? "speakers-51.yaml" : "speakers-71.yaml");
}

inline Json Default(int n)
{
  if (n == REFERENCE)
    return {{"revision",0u}};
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

inline Json Geometry(const SceneLayout& room, bool withModels = false)
{
  Json points = Json::object();
  for (const auto& s : room.speakers)
    points[channels[s.label]] = {s.x,s.y,s.z};
  Json result{{"layout",room.name},{"size",{room.width,room.depth,room.height}},{"positions",points}};
  if (withModels)
    for (const auto& s : room.speakers)
      result["models"][channels[s.label]] = cabinetNames[static_cast<size_t>(s.model)];
  return result;
}

inline std::shared_ptr<SceneLayout> ParseGeometry(const Json& value)
{
  if (!value.is_object() || value.size()!=3 || !value.contains("layout") ||
      !value["layout"].is_string() || !value.contains("size") || !value.contains("positions"))
    return {};
  const auto preset = Preset(value["layout"].get<std::string>());
  const auto& size = value["size"];
  const auto& points = value["positions"];
  if (!preset || preset->speakers.size()<3 || !size.is_array() || size.size()!=3 || !In(size[0],2,20) ||
      !In(size[1],2,20) || !In(size[2],2,8) ||
      !points.is_object() || points.size()!=preset->speakers.size())
    return {};
  auto room = std::make_shared<SceneLayout>(*preset);
  room->width = size[0];
  room->depth = size[1];
  room->height = size[2];
  for (auto& s : room->speakers)
  {
    const auto key = channels[s.label];
    if (!points.contains(key))
      return {};
    const auto& xyz = points[key];
    if (!xyz.is_array() || xyz.size()!=3 ||
        !In(xyz[0],-size[0].get<double>()/2,size[0].get<double>()/2) || !In(xyz[1],-size[1].get<double>()/2,size[1].get<double>()/2) ||
        !In(xyz[2],0,size[2].get<double>()))
      return {};
    s.x = xyz[0];
    s.y = xyz[1];
    s.z = xyz[2];
    // With no surrounds, the virtual stereo pair must fit inside the front arc.
    if ((room->name == "3.0" || room->name == "3.1") && s.label < 2 &&
        (s.y <= 0 || (s.label == 0 ? -s.x : s.x) / room->width + 1e-6f < s.y / room->depth))
      return {};
    if (std::hypot(s.x,s.y,s.z-SceneLayout::EAR)<.1f)
      return {};
    for (const auto& other : room->speakers)
    {
      if (&other == &s)
        break;
      if (std::hypot(s.x-other.x,s.y-other.y,s.z-other.z)<.1f)
        return {};
    }
  }
  return room;
}

// Keep cabinet choices out of the renderer configuration and the FIR alignment check.
inline std::shared_ptr<SceneLayout> DisplayLayout(const Json& value, int n)
{
  const auto* preset = Preset(n == 6 ? "5.1" : "7.1");
  auto layout = value.contains("room") ? ParseGeometry(value["room"])
                                       : std::make_shared<SceneLayout>(*preset);
  if (!layout || n == STEREO || ((n == 6 || n == 8) && layout->name != preset->name))
    return {};
  if (value.contains("models"))
  {
    const auto& models = value["models"];
    if (!models.is_object() || models.size() > layout->speakers.size())
      return {};
    for (const auto& [id, model] : models.items())
    {
      auto speaker = std::find_if(layout->speakers.begin(), layout->speakers.end(),
          [&](const auto& s) { return id == channels[s.label]; });
      if (speaker == layout->speakers.end() || !model.is_string())
        return {};
      const auto it = std::find(cabinetNames.begin(), cabinetNames.end(), model.get<std::string>());
      if (it == cabinetNames.end() || (*it == "subwoofer" && speaker->label != 3))
        return {};
      speaker->model = static_cast<CabinetModel>(it - cabinetNames.begin());
    }
  }
  return layout;
}

inline std::shared_ptr<SceneLayout> PhysicalLayout(const Json& tuning, int n)
{
  auto room = DisplayLayout(tuning, n);
  if (!room || tuning.contains("room") || !tuning.contains("controls"))
    return room;
  // Pre-editor speaker coordinates are relative to the listener, not the floor.
  const auto& controls = tuning.at("controls");
  for (auto& s : room->speakers)
  {
    const auto key = s.label == 0 ? "FL" : s.label == 1 ? "FR" : channels[s.label];
    if (!controls.contains(key) || !controls[key].contains("xyz"))
      continue;
    const auto& pos = controls[key]["xyz"];
    s.x = pos[0];
    s.y = pos[1];
    s.z = std::max(0.f, SceneLayout::EAR + pos[2].get<float>());
    room->width = std::max(room->width, 2 * std::abs(s.x));
    room->depth = std::max(room->depth, 2 * std::abs(s.y));
    room->height = std::max(room->height, s.z);
  }
  return room;
}

inline void RenderLayout(Json& result, const SceneLayout& room)
{
  result["name"] = room.name;
  result["radius_m"] = room.width/2;
  result["render"].update(Json{{"osc",false},{"room_width_m",room.width},
      {"room_front_m",room.depth/2},{"room_rear_m",room.depth/2},
      {"room_height_m",room.height-SceneLayout::EAR},{"room_lower_m",SceneLayout::EAR}});
  for (const auto& s : room.speakers)
    result["speakers"].push_back({{"name",channels[s.label]}, {"coord_mode","cartesian"},
        {"x",2*s.x/room.width}, {"y",2*s.y/room.depth},
        {"z",(s.z-SceneLayout::EAR)/(s.z>SceneLayout::EAR ? room.height-SceneLayout::EAR : SceneLayout::EAR)},
        {"spatialize",s.label!=3}, {"delay_ms",0}});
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
  if (base.empty() || !input.is_object() || !input.contains("revision") ||
      !input.at("revision").is_number_unsigned() || input.at("revision").get<uint64_t>() > 9007199254740990ULL)
    return {};
  Json result{{"cb1",input}};
  const auto extra = input.count("room") + input.count("models");
  const auto display = extra ? DisplayLayout(input,n) : nullptr;
  if (extra && !display)
    return {};
  if (n == REFERENCE)
  {
    if (input.size() != 1 + extra)
      return {};
    if (input.contains("room"))
      RenderLayout(result,*display);
    return result;
  }
  if ((n != 2 && n != 6 && n != 8 && n != STEREO) ||
      input.size()!=(input.contains("processing") ? 3u : 2u) + extra ||
      !input.contains("controls") || !input.at("controls").is_object())
    return {};
  const auto& c = input.at("controls");
  const auto* geometry = input.contains("room") ? display.get() : nullptr;
  if (extra && !input.contains("processing"))
    return {};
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
    if (!room && c.at("mode")=="cascaded" && geometry)
    {
      RenderLayout(result,*geometry);
      binaural["reflections"].update(Json{{"room_width_m",geometry->width},
          {"room_depth_m",geometry->depth},{"room_height_m",geometry->height}});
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
    if (geometry || !extended || name=="LFE" || !xyz.is_array() || xyz.size()!=3)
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
  if (geometry)
  {
    Json layout;
    RenderLayout(layout,*geometry);
    result["render"].update(layout["render"]);
    result["radius_m"]=layout["radius_m"];
    for (auto& out : result["speakers"])
    {
      const auto name = out["name"].get<std::string>();
      const auto key = name=="FL" ? "L" : name=="FR" ? "R" : name;
      for (const auto& s : layout["speakers"])
        if (s["name"]==key)
          for (const auto* axis : {"x","y","z"})
            out[axis]=s[axis];
    }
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
  if (base.empty() || (n!=2 && n!=6 && n!=8 && n!=STEREO && n!=REFERENCE))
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
  if (n == REFERENCE)
    return value;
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
  if ((n != REFERENCE && !value.contains("processing")) || !Compile(value,base,n).is_object() || !Ready(base,n,value))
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
  if (value.contains("room") && channels!=2)
    return false;
  if (channels!=6 && channels!=8)
    return true;
  const auto& p=value.at("processing");
  return p["phantom"]=="off" && p["surround"]=="side" && p["distance"]=="none" && p["diffuse"]==false;
}
}
