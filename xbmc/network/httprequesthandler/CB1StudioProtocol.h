/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
namespace CB1::Studio
{
using Json = nlohmann::json;
inline bool OriginMatches(std::string_view host, std::string_view origin)
{
  if (host.empty() || host.size()>255 || std::any_of(host.begin(),host.end(),[](unsigned char c){
        return !((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='.' || c=='-' || c==':' || c=='[' || c==']');
      })) return false;
  return (origin.starts_with("http://") && origin.substr(7)==host) ||
         (origin.starts_with("https://") && origin.substr(8)==host);
}
inline constexpr std::array<std::string_view,26> SERVICE_OPERATIONS{
  "list","profile","advancedPreset","importSettings","previewQuick","importClf","exportClf",
  "create","update","duplicate","delete","capabilities","assign","saveProfileRules","resolve","validate","state","apply","receipt","cancel",
  "liveStart","liveUpdate","liveCompare","liveRestore","liveReceipt","liveSave"};
inline constexpr std::array<std::string_view,29> STUDIO_OPERATIONS{
  "remoteState","remoteAction","remoteService","studioState","catalogue","capture","videoAnalyzer","playback","bypass","logRead","logDownload","sharePrepare","shareCreate","settingsRead","settingsApply","buildInfo","omniMeasure","omniStatus","omniLevels","omniSet","omniRecenter","omniRoom","omniSaveRoom","omniTuning","omniSaveTuning","omniLayouts","omniSaveReference","circuitChoices","circuitSwitch"};
inline bool RemoteOperation(std::string_view op)
{
  return op == "remoteState" || op == "remoteAction" || op == "remoteService" || op == "playback";
}
inline bool ServiceOperation(std::string_view op)
{ return std::find(SERVICE_OPERATIONS.begin(),SERVICE_OPERATIONS.end(),op)!=SERVICE_OPERATIONS.end(); }
inline bool AllowedOperation(std::string_view op)
{ return ServiceOperation(op) || std::find(STUDIO_OPERATIONS.begin(),STUDIO_OPERATIONS.end(),op)!=STUDIO_OPERATIONS.end(); }
inline bool Identifier(std::string_view key)
{
  constexpr std::array<std::string_view,18> keys{"id","revision","profileRevision","expectedId","generation","picture","selectionRevision","stream","seq","requestedId","effectiveId","effectiveProfileRevision","rememberedId","connectorId","sourceId","sourceRevision","candidateId","serial"};
  return std::find(keys.begin(),keys.end(),key)!=keys.end();
}
inline bool DecodeIdentifier(Json& v)
{
  if(v.is_number_unsigned()) return true;
  if(v.is_number_integer()) return v.get<int64_t>()>=0;
  if(!v.is_string()) return false;
  const auto& s=v.get_ref<const std::string&>();
  uint64_t n{};
  if(s.empty() || s.size()>20 || (s.size()>1 && s[0]=='0')) return false;
  const auto parsed=std::from_chars(s.data(),s.data()+s.size(),n);
  if(parsed.ec!=std::errc{} || parsed.ptr!=s.data()+s.size()) return false;
  v=n; return true;
}
inline bool DecodeIdentifiers(Json& object)
{
  if(object.is_array())
  {
    for(auto& v:object) if(!DecodeIdentifiers(v)) return false;
  }
  else if(object.is_object())
  {
    for(auto it=object.begin();it!=object.end();++it)
    {
      if(Identifier(it.key())) { if(!DecodeIdentifier(it.value())) return false; }
      else if(it.key()=="lldvTarget")
      {
        if(!it->is_array() || it->size()!=3) return false;
        for(auto& v:*it) if(!DecodeIdentifier(v)) return false;
      }
      else if(!DecodeIdentifiers(it.value())) return false;
    }
  }
  return true;
}
enum class AnalyzerRgb { None, Input, Output, Both, Invalid };

inline AnalyzerRgb RequestedAnalyzerRgb(const Json& request)
{
  const auto bank = request.find("rgb");
  if (bank == request.end())
    return AnalyzerRgb::None;
  if (*bank == "input")
    return AnalyzerRgb::Input;
  if (*bank == "output")
    return AnalyzerRgb::Output;
  if (*bank == "both")
    return AnalyzerRgb::Both;
  return AnalyzerRgb::Invalid;
}

inline bool DecodeRequestIdentifiers(Json& request)
{
  // These operations use a bounded symbolic setting identifier, never a
  // profile ID. Keep the existing numeric identifier contract everywhere else.
  const auto op=request.value("op",std::string{});
  if (op=="settingsRead" || op=="buildInfo") return request.size()==2;
  if (op=="omniMeasure")
  {
    if (!request.contains("action") || !request.at("action").is_string())
      return false;
    const auto& action=request.at("action");
    if (action=="scan" || action=="resume")
      return request.size()==3;
    if (!request.contains("job") || !request.at("job").is_string() ||
        request.at("job").get_ref<const std::string&>().size()>20)
      return false;
    if (action=="poll" || action=="cancel" || action=="done")
      return request.size()==4;
    if (action=="prepare")
      return request.size()==7 && request.contains("input") && request.at("input").is_string() &&
             request.at("input").get_ref<const std::string&>().size()<=256 &&
             request.contains("channel") && request.at("channel").is_number_integer() &&
             request.at("channel")>=1 && request.at("channel")<=64 &&
             request.contains("channels") && request.at("channels").is_number_integer() &&
             (request.at("channels")==2 || request.at("channels")==3 ||
              request.at("channels")==6 || request.at("channels")==8);
    return (action=="start" || action=="apply" || action=="restore") && request.size()==5 &&
           request.contains("confirmed") && request.at("confirmed")==true;
  }
  if (op=="omniStatus" || op=="omniLevels" || op=="omniLayouts")
    return request.size() == 2;
  if (op=="omniSaveReference")
    return request.size()==3 && request.contains("tuning") && request.at("tuning").is_object() &&
           request.at("tuning").contains("revision") &&
           DecodeIdentifier(request.at("tuning").at("revision"));
  if (op=="omniTuning" || op=="omniSaveTuning")
    return request.contains("channels") && request.at("channels").is_number_integer() &&
           (request.at("channels")==20 || request.at("channels")==2 || request.at("channels")==6 || request.at("channels")==8) &&
           (op=="omniTuning" ? request.size()==3 : request.size()==4 &&
            request.contains("tuning") && request.at("tuning").is_object() &&
            request.at("tuning").contains("revision") &&
            DecodeIdentifier(request.at("tuning").at("revision")));
  if (op=="omniRoom" || op=="omniSaveRoom")
    return request.contains("channels") && request.at("channels").is_number_integer() &&
           (request.at("channels")==2 || request.at("channels")==3 ||
              request.at("channels")==6 || request.at("channels")==8) &&
           (op=="omniRoom" ? request.size()==3 : request.size()==4 &&
            request.contains("bank") && request.at("bank").is_object() &&
            request.at("bank").contains("revision") &&
            DecodeIdentifier(request.at("bank").at("revision")));
  if (op=="omniRecenter")
    return request.size()==4 && request.contains("serial") && request.contains("generation") &&
           DecodeIdentifier(request["serial"]) && request["serial"] != 0 &&
           DecodeIdentifier(request["generation"]) && request["generation"] != 0;
  if (op=="omniSet")
  {
    if (request.size()==6 && request.contains("scope") && request["scope"]=="centre")
      return request.contains("centre") && request["centre"].is_number_integer() &&
             request["centre"]>=-10 && request["centre"]<=30 &&
             request.contains("serial") && DecodeIdentifier(request["serial"]) && request["serial"]!=0 &&
             request.contains("generation") && DecodeIdentifier(request["generation"]) && request["generation"]!=0;
    if (request.size() != 5 || !request.contains("mode") || !request["mode"].is_number_integer() ||
        request["mode"] < 0 || request["mode"] > 3 || !request.contains("scope"))
      return false;
    if (request["scope"] == "default" || request["scope"] == "musicDefault")
      return request.contains("expected") && request["expected"].is_number_integer() &&
             request["expected"] >= 0 && request["expected"] <= 3;
    return (request["scope"] == "movie" || request["scope"] == "music") && request.contains("serial") &&
           DecodeIdentifier(request["serial"]) && request["serial"] != 0;
  }
  if (op=="videoAnalyzer")
  {
    if (!request.contains("seq") || !DecodeIdentifier(request["seq"]))
      return false;
    const bool rgb = request.contains("rgb");
    const bool picture = request.contains("picture");
    const bool freeze = request.contains("freeze");
    if (RequestedAnalyzerRgb(request) == AnalyzerRgb::Invalid)
      return false;
    if (picture && !DecodeIdentifier(request["picture"]))
      return false;
    return (!freeze || (picture && request["freeze"].is_boolean())) &&
           request.size() == 3u + rgb + picture + freeze;
  }
  if (op=="settingsApply")
    return request.size()==6 && request.contains("id") && request["id"].is_string() &&
           request["id"].get_ref<const std::string&>().size()<=64 &&
           request.contains("value") && request.contains("expected") &&
           request.contains("context") && request["context"].is_string();
  return DecodeIdentifiers(request);
}
inline void EncodeIdentifier(Json& v)
{
  if(v.is_number_unsigned() || (v.is_number_integer() && v.get<int64_t>()>=0)) v=std::to_string(v.get<uint64_t>());
}
inline void EncodeIdentifiers(Json& object)
{
  if(object.is_array()) { for(auto& v:object) EncodeIdentifiers(v); }
  else if(object.is_object())
  {
    for(auto it=object.begin();it!=object.end();++it)
    {
      if(Identifier(it.key())) EncodeIdentifier(it.value());
      else if(it.key()=="assignments" && it->is_object()) { for(auto& v:*it) EncodeIdentifier(v); }
      else if((it.key()=="lldvTarget" || it.key()=="defaultLldvTarget") && it->is_array()) { for(auto& v:*it) EncodeIdentifier(v); }
      else EncodeIdentifiers(it.value());
    }
  }
}
}
