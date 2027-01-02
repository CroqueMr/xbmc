/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "HTTPStudioHandler.h"
#include "CB1StudioProtocol.h"
#if defined(HAVE_DVBRIDGE) && defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
#include "dialogs/CB1BootTargets.h"
#include <netinet/in.h>
#endif
#include <algorithm>
#include <atomic>
#include "ServiceBroker.h"
#include "rendering/RenderSystem.h"
#include "utils/CPUInfo.h"
#include "filesystem/File.h"
#include "network/WebServer.h"
#include "network/httprequesthandler/HTTPRequestHandlerUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#if defined(HAVE_DVBRIDGE)
#include "dialogs/DVPlaybackModes.h"
#include "CB1StudioLogs.h"
#include "CB1StudioRemote.h"
#include "CB1StudioSystem.h"
#include "CB1StudioOwnerQueue.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "cores/DataCacheCore.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioSourceInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoSourceSideData.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVStreamTelemetry.h"
#include "windowing/WinSystem.h"
#include "windowing/GraphicContext.h"
#ifdef HAVE_GBM
#include "windowing/gbm/WinSystemGbm.h"
#include "utils/StringUtils.h"
#endif
#include "cores/VideoPlayer/CB1ToneCurveRuntime.h"
#include "cores/VideoPlayer/VideoRenderers/ExternalUpscaler.h"
#include "dialogs/OmniphonyScope.h"
#include "cores/VideoSettings.h"
#include "cores/VideoPlayer/OmniphonyTuning.h"
#include "cores/VideoPlayer/OmniphonyCalibration.h"
#include "filesystem/SpecialProtocol.h"
#include "cb1_circuit.h"
#include "messaging/ApplicationMessenger.h"
#include "powermanagement/PowerManager.h"
#include <filesystem>
#include "resources/ResourcesComponent.h"
#include "resources/LocalizeStrings.h"
#include <cmath>
#include <functional>
#include "cores/VideoPlayer/CB1ToneCurveChoices.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "rendering/capture/CaptureService.h"
#include "rendering/capture/StudioVideoAnalyzer.h"
#include "rendering/capture/CaptureConvert.h"
#include "GUIInfoManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/FFmpegImage.h"
#include "guilib/TextureFormats.h"
#include "utils/Base64.h"
#include "utils/SystemInfo.h"
#include <memory>
#include <vector>
#endif
namespace
{
using CB1::Studio::AnalyzerRgb;
using CB1::Studio::Json;
std::atomic<uint64_t> studioAccessEpoch{1};
bool ValidLocale(std::string_view locale)
{
  if (locale == "sr_rs@latin")
    return true;
  const auto separator = locale.find('_');
  const bool languageOnly = separator == std::string_view::npos && (locale.size() == 2 || locale.size() == 3);
  const bool region = (separator == 2 || separator == 3) && locale.size() == separator + 3 &&
      locale.find('_', separator + 1) == std::string_view::npos;
  return (languageOnly || region) && std::all_of(locale.begin(), locale.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || c == '_';
  });
}
constexpr std::string_view LOCALE_PREFIX = "/cb1/locales/";
bool LocaleAsset(std::string_view path)
{
  return path.starts_with(LOCALE_PREFIX) && path.ends_with(".po") &&
      ValidLocale(path.substr(LOCALE_PREFIX.size(), path.size() - LOCALE_PREFIX.size() - 3));
}
bool IsStudioAsset(const std::string& path)
{
  return path == "/cb1" || path == "/cb1/" || path == "/cb1/index.html" ||
      path == "/cb1/remote" || path == "/cb1/remote/" || path == "/cb1/remote.js" ||
      path == "/cb1/remote.css" || path == "/cb1/layout.css" || path == "/cb1/theme.css" ||
      path == "/cb1/studio.js" || path == "/cb1/studio.css" ||
      path == "/cb1/studio-room.js" || path == "/cb1/studio-audio.js" || path == "/cb1/studio-language.js" || path == "/cb1/studio-analyzer.js" || LocaleAsset(path);
}
Json Error(const char* reason) { return {{"version",1},{"ok",false},{"reason",reason}}; }
#if defined(HAVE_DVBRIDGE)
constexpr std::string_view REMOTE_API = "/cb1/remote/api";

bool LocalRemotePeer(const HTTPRequest& request)
{
#if defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
  const auto* info = MHD_get_connection_info(request.connection, MHD_CONNECTION_INFO_CLIENT_ADDRESS);
  if (!info || !info->client_addr)
    return false;

  const auto* peer = info->client_addr;
  const auto localV4 = [](const unsigned char* ip) {
    return ip[0] == 127 || ip[0] == 10 || (ip[0] == 192 && ip[1] == 168) ||
           (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) || (ip[0] == 169 && ip[1] == 254);
  };
  if (peer->sa_family == AF_INET)
    return localV4(reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in*>(peer)->sin_addr));
  if (peer->sa_family == AF_INET6)
  {
    const auto& ip = reinterpret_cast<const sockaddr_in6*>(peer)->sin6_addr;
    if (IN6_IS_ADDR_V4MAPPED(&ip))
      return localV4(ip.s6_addr + 12);
    return IN6_IS_ADDR_LOOPBACK(&ip) || IN6_IS_ADDR_LINKLOCAL(&ip) || (ip.s6_addr[0] & 0xfe) == 0xfc;
  }
#endif
  return false;
}

std::string StudioCookie(const HTTPRequest& request, std::string_view token, unsigned lifetime)
{
  std::string cookie = "cb1_session=" + std::string(token) +
      "; Path=/cb1; HttpOnly; SameSite=Strict; Max-Age=" + std::to_string(lifetime);
  const auto* tls = MHD_get_connection_info(request.connection, MHD_CONNECTION_INFO_GNUTLS_SESSION);
  if (tls && tls->tls_session)
    cookie += "; Secure";
  return cookie;
}

std::string StudioLanguage()
{
  constexpr std::string_view prefix = "resource.language.";
  auto language = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(CSettings::SETTING_LOCALE_LANGUAGE);
  if (language.starts_with(prefix))
    language.erase(0, prefix.size());
  return ValidLocale(language) ? language : "en_gb";
}

Json BuildInfo()
{
  const auto cpu = CCPUInfo::GetCPUInfo();
  const auto* renderer = CServiceBroker::GetRenderSystem();
  std::string graphicsDriver;
#ifdef HAVE_GBM
  if (const auto* window=dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
  {
    if (const auto drm=window->GetDrm())
    {
      if (const auto version=drmGetVersion(drm->GetFileDescriptor()))
      {
        if (version->name)
          graphicsDriver=StringUtils::Format("{} {}.{}.{}", version->name, version->version_major,
                                             version->version_minor, version->version_patchlevel);
        drmFreeVersion(version);
      }
    }
  }
#endif
  return {{"version",1},{"ok",true},{"buildName",CSysInfo::GetOsReleaseValue("VERSION")},
          {"cpu",cpu ? cpu->GetCPUModel() : std::string{}},
          {"gpu",renderer ? renderer->GetRenderRenderer() : std::string{}},
          {"graphicsDriver",graphicsDriver},
          {"graphicsApi",renderer ? renderer->GetRenderVersionString() : std::string{}},
          {"system",CSysInfo::GetOsReleaseValue("NAME")},
          {"systemVersion",CSysInfo::GetOsReleaseValue("VERSION_ID")},
          {"revision",CSysInfo::GetOsReleaseValue("BUILD_ID")},
          {"platform",CSysInfo::GetOsReleaseValue("DISTRO_ARCH")},
          {"kodiVersion",CSysInfo::GetVersionShort()},
          {"kernel",CSysInfo::GetKernelVersionFull()},{"cb1Engine",cb1_engine_version()},
          {"nscale",KODI::VIDEO::UPSCALER::ExternalNScaleVersion(KODI::VIDEO::UPSCALER::EXTERNAL_FIRST)},
          {"nscaleFast",KODI::VIDEO::UPSCALER::ExternalNScaleVersion(KODI::VIDEO::UPSCALER::EXTERNAL_LAST)},
          {"omniphony",KODI::AUDIO::OMNIPHONY::Version()}};
}

Json Capture(bool framePeak, bool fastPreview)
{
  using namespace KODI::RENDERING::CAPTURE;
  const auto service=CServiceBroker::GetCaptureService();
  if(!service) return Error("capture-unavailable");
  CaptureResult result;
  const auto status=service->CaptureStudio(result,framePeak,fastPreview);
  if(status!=StudioCaptureStatus::OK) return Error(status==StudioCaptureStatus::BUSY?"capture-busy":"capture-unavailable");
  if (!result.width || !result.height || result.width > StudioCaptureWidth ||
      result.height > StudioCaptureHeight || !result.identity.Valid())
    return Error("capture-unavailable");
  std::vector<uint8_t> bytes(static_cast<size_t>(result.width)*result.height*4);
  if(!CaptureCopyBGRA8(result,result.width,result.height,bytes.data())) return Error("capture-unavailable");
  CFFmpegImage encoder("image/jpeg", 2);
  unsigned char* encoded = nullptr;
  unsigned int size = 0;
  if (!encoder.CreateThumbnailFromSurface(bytes.data(), result.width, result.height,
                                         XB_FMT_A8R8G8B8, result.width * 4, "studio.jpg", encoded, size))
    return Error("capture-unavailable");
  if(!size || size>1024*1024) return Error("capture-unavailable");
  const auto& id=result.identity;
  Json response={{"version",1},{"ok",true},{"width",result.width},{"height",result.height},
    {"generation",id.generation},{"stream",id.stream},{"picture",id.picture},{"selectionRevision",id.selectionRevision},
    {"id",id.profileId},{"profileRevision",id.profileRevision},
    {"image","data:image/jpeg;base64,"+Base64::Encode(reinterpret_cast<const char*>(encoded),static_cast<unsigned int>(size))}};
  if (result.studioSrgb)
    response["gpuPreview"] = true;
  if(framePeak && std::isfinite(result.frameSourcePeakNits) && result.frameSourcePeakNits>=0)
    response["frameSourcePeakNits"]=result.frameSourcePeakNits;
  if(framePeak && std::isfinite(result.frameInputPeakNits) && result.frameInputPeakNits>=0)
    response["frameInputPeakNits"]=result.frameInputPeakNits;
  if(framePeak && std::isfinite(result.frameOutputPeakNits) && result.frameOutputPeakNits>=0)
    response["frameOutputPeakNits"]=result.frameOutputPeakNits;
  if (framePeak && result.dynamicPeak[1] > 0)
    response["dynamicPeakNits"] = result.dynamicPeak;
  return response;
}
Json PlayerState(bool remote = false, uint64_t transportSerial = 0)
{
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (player && player->IsPlayingAudio() && player->GetCurrentPlayer()=="PAPlayer")
  {
    // Studio's video controls must remain idle while PAPlayer owns playback.
    if (!remote)
      return {{"playing",false},{"music",true}};
    const auto serial = player->PlaybackOpenSerial();
    const int track = player->GetAudioStream();
    AudioStreamInfo info;
    player->GetAudioStreamInfo(track, info);
    std::string title;
    if (auto* gui = CServiceBroker::GetGUI())
      title = gui->GetInfoManager().GetLabel(PLAYER_TITLE, WINDOW_FULLSCREEN_VIDEO);
    Json audio = Json::array();
    if (track >= 0)
      audio.push_back({{"index",track},{"codec",info.codecName},{"name",info.codecName},
                       {"channels",info.channels},{"sampleRate",info.samplerate}});
    if (serial != player->PlaybackOpenSerial())
      return {{"playing",false}};
    return {{"playing",true},{"music",true},{"serial",serial},{"title",title},
            {"audio",audio},{"currentAudio",track},{"chapters",Json::array()},
            {"subtitles",Json::array()},{"paused",player->IsPausedPlayback()},
            {"time",player->GetTime()/1000.0},{"duration",player->GetTotalTime()/1000.0},
            {"canPause",player->CanPause()},{"canSeek",player->CanSeek()}};
  }
  if(!player || !player->IsPlayingVideo() || player->GetCurrentPlayer()!="VideoPlayer" || player->CurvePreviewToken())
    return {{"playing",false}};
  const auto serial=player->PlaybackOpenSerial();
  if (remote && transportSerial && transportSerial == serial)
  {
    // A transport refresh does not need to enumerate tracks and chapters again.
    const bool menu = player->IsInMenu();
    return {{"playing",true},{"serial",serial},{"transportOnly",true},
            {"paused",player->IsPausedPlayback()},{"time",player->GetTime()/1000.0},
            {"duration",player->GetTotalTime()/1000.0},{"canPause",!menu && player->CanPause()},
            {"canSeek",!menu && player->CanSeek()}};
  }
  Json audio=Json::array(),subs=Json::array();
  for(int i=0;i<std::min(64,player->GetAudioStreamCount());++i)
  {
    AudioStreamInfo info;player->GetAudioStreamInfo(i,info);
    audio.push_back({{"index",i},{"name",info.name.empty()?"Audio "+std::to_string(i+1)+" "+info.codecName:info.name}});
    if (remote)
      audio.back().update({{"language",info.language.AsBcp47()},{"channels", info.channels},{"codec",info.codecName}});
  }
  for(int i=0;i<std::min(128,player->GetSubtitleCount());++i)
  {
    SubtitleStreamInfo info;player->GetSubtitleStreamInfo(i,info);
    subs.push_back({{"index",i},{"name",info.name.empty()?"Subtitle "+std::to_string(i+1):info.name}});
    if (remote)
      subs.back().update({{"language",info.language.AsBcp47()},{"codec",info.codecName},
                         {"forced",(info.flags & StreamFlags::FLAG_FORCED)!=0},
                         {"sdh",(info.flags & StreamFlags::FLAG_HEARING_IMPAIRED)!=0}});
  }
  const bool menu=player->IsInMenu();
  Json state={{"playing",true},{"serial",serial},{"paused",player->IsPausedPlayback()},{"time",player->GetTime()/1000.0},
     {"duration",player->GetTotalTime()/1000.0},{"canPause",!menu&&player->CanPause()},{"canSeek",!menu&&player->CanSeek()},
     {"audio",audio},{"subtitles",subs},{"currentAudio",player->GetAudioStream()},{"currentSubtitle",player->GetSubtitle()},
     {"subtitleEnabled",player->GetSubtitleVisible()}};
  auto& chapters = state["chapters"] = Json::array();
  const int count = std::clamp(player->GetChapterCount(), 0, 256);
  for (int i = 1; i <= count; ++i)
  {
    std::string name;
    player->GetChapterName(name, i);
    const auto seconds = player->GetChapterPos(i);
    if (seconds >= 0)
      chapters.push_back({{"index", i}, {"name", name}, {"time", seconds}});
  }
  if (auto* gui = CServiceBroker::GetGUI())
    state["title"] = gui->GetInfoManager().GetLabel(PLAYER_TITLE, WINDOW_FULLSCREEN_VIDEO);
  if(serial!=player->PlaybackOpenSerial() || !player->IsPlayingVideo())return {{"playing",false}};
  return state;
}
CB1::Studio::OwnerQueue studioOwnerQueue;
Json OnNativeOwner(std::function<Json()> fn)
{
  return studioOwnerQueue.Submit(std::move(fn));
}
Json PlaybackCommand(const Json& request)
{
  if(!request.contains("serial") || !request["serial"].is_number_integer() || !request.contains("action") || !request["action"].is_string())return Error("invalid-request");
  const auto player=CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool music = player && player->IsPlayingAudio() && player->GetCurrentPlayer()=="PAPlayer";
  if(!player || (!music && (!player->IsPlayingVideo() || player->GetCurrentPlayer()!="VideoPlayer")) || player->CurvePreviewToken() ||
     player->PlaybackOpenSerial()!=request["serial"].get<uint64_t>())return Error("stale-player");
  if(player->IsInMenu())return Error("disc-menu-active");
  const auto action=request["action"].get<std::string>();
  const auto value=request.value("value",Json());
  if (music && action!="play" && action!="pause" && action!="stop" &&
      action!="relative" && action!="seek")
    return Error("unsupported-operation");
  if(action=="play" || action=="pause")
  {
    if(!player->CanPause())return Error("cannot-pause");
    if(player->IsPausedPlayback()==(action=="play"))CServiceBroker::GetAppMessenger()->SendMsg(TMSG_MEDIA_PAUSE);
    else if(action=="play" && player->GetPlaySpeed()!=1)player->SetPlaySpeed(1);
  }
  else if(action=="seek" || action=="relative")
  {
    if(!player->CanSeek() || !value.is_number())return Error("cannot-seek");
    const double seconds=value.get<double>();
    if(!std::isfinite(seconds))return Error("invalid-position");
    const int64_t total=player->GetTotalTime();
    if(total<=0)return Error("cannot-seek");
    if(action=="relative" && std::abs(seconds)>10)return Error("invalid-position");
    if(action=="seek" && (seconds<0 || seconds>total/1000.0))return Error("invalid-position");
    const auto ms=static_cast<int64_t>(seconds*1000);
    player->SeekTime(action=="relative"?std::clamp(player->GetTime()+ms,int64_t(0),total):ms);
  }
  else if(action=="stop")CServiceBroker::GetAppMessenger()->SendMsg(TMSG_MEDIA_STOP,1);
  else if(action=="audio" || action=="subtitle")
  {
    if(!value.is_number_integer())return Error("invalid-track");
    const int64_t track=value.get<int64_t>();
    if(track<0 || track>=(action=="audio"?player->GetAudioStreamCount():player->GetSubtitleCount()))return Error("invalid-track");
    if(action=="audio")player->SetAudioStream(static_cast<int>(track));
    else {player->SetSubtitle(static_cast<int>(track));player->SetSubtitleVisible(true);}
  }
  else if(action=="subtitleEnabled")
  {
    if(!value.is_boolean())return Error("invalid-request");
    player->SetSubtitleVisible(value.get<bool>());
  }
  else return Error("unsupported-operation");
  return {{"version",1},{"ok",true},{"player",PlayerState()}};
}
// Observing the accepted picture is independent of permission to edit its circuit.
Json ObservationState(const Json& playback, const Json& player)
{
  if (!player.value("playing",false)) return {{"state","unavailable"}};
  if (playback.value("state",std::string{})=="presented") return playback;
  const auto reason=playback.value("reason",std::string{});
  const bool readOnly=reason=="no-active-circuit";
  const bool live=reason=="live-edit-active";
  auto& cache=CServiceBroker::GetDataCacheCore();
  const auto generation=cache.GetVideoProcessingGeneration();
  const auto prefs=DVBRIDGE::InspectOutputSettings();
  const auto info=cache.GetVideoProcessingInfo();
  const auto& output=info.output;
  const bool hlgFallback=info.outputType==VideoOutputType::SDR &&
      output.nativeCurveCircuit==static_cast<int>(CB1::ToneCurves::CurveCircuit::HlgNative) &&
      playback.value("state",std::string{})=="configured";
  if (!readOnly && !hlgFallback && !live) return playback;
  if (!prefs || !generation || info.informationGeneration!=generation ||
      !output.stream || !output.picture || !output.revision || !output.selectionRevision ||
      output.selectionRevision!=prefs->revision)
    return {{"state","pending"}};
  if (live)
  {
    std::lock_guard lock(DVBRIDGE::OutputSettingsMutex());
    const auto& edit=DVBRIDGE::studioEdit;
    if (!edit.presented || edit.presentedStream!=output.stream ||
        DVBRIDGE::frameOutputRevision!=prefs->revision ||
        prefs->studioDraft.revision!=output.selectionRevision ||
        edit.Expired(CB1::Studio::LiveEdit::Clock::now()) ||
        !edit.MatchesPresentation(generation,output.stream,output.selectionRevision,
                                  output.toneCurveId,output.toneCurveRevision,output.picture))
      return {{"state","pending"}};
  }
  else if (output.toneCurveId || output.toneCurveRevision)
    return {{"state","pending"}};
  if (generation!=cache.GetVideoProcessingGeneration())
    return {{"state","pending"}};
  return {{"state","presented"},{"generation",generation},{"stream",output.stream},
    {"picture",output.picture},{"revision",output.selectionRevision},
    {"effectiveId",output.toneCurveId},{"effectiveProfileRevision",output.toneCurveRevision}};
}
const char* StudioGamut(int primaries)
{
  switch (primaries)
  {
    case AVCOL_PRI_BT709: return "BT.709";
    case AVCOL_PRI_BT2020: return "BT.2020";
    case AVCOL_PRI_SMPTE432: return "P3-D65";
    default: return "";
  }
}

Json StudioVideoInfo(const Json& player, const Json& observation)
{
  if (!player.value("playing", false))
    return nullptr;
  const auto videoPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto info = cache.GetVideoProcessingInfo();
  const auto& output = info.output;
  // A reconstructed stereo picture or HLG base may have no curve receipt.
  const bool withoutReceipt = info.profile == 20 && !output.flags && !output.stream;
  const auto generation = cache.GetVideoProcessingGeneration();
  if (!videoPlayer || !generation || generation != info.informationGeneration || !info.outputType)
    return nullptr;
  if (!withoutReceipt &&
      (observation.value("state", std::string{}) != "presented" ||
       generation != observation.value("generation", uint64_t{}) || !output.stream ||
       (observation.contains("stream") && output.stream != observation.value("stream", uint64_t{})) ||
       output.selectionRevision != observation.value("revision", uint64_t{})))
    return nullptr;

  VideoStreamInfo stream;
  videoPlayer->GetVideoStreamInfo(CURRENT_STREAM, stream);
  if (!stream.valid)
    return nullptr;
  const auto sideData = cache.GetVideoSourceSideDataSnapshot();
  const auto source = sideData && sideData->Generation() == generation ?
      sideData->PrimaryType(stream.hdrType) : stream.hdrType;
  const char* inputFormat = "";
  switch (source)
  {
    case StreamHdrType::HDR_TYPE_DOLBYVISION: inputFormat = "Dolby Vision"; break;
    case StreamHdrType::HDR_TYPE_HDR10: inputFormat = "HDR10"; break;
    case StreamHdrType::HDR_TYPE_HDR10PLUS: inputFormat = "HDR10+"; break;
    case StreamHdrType::HDR_TYPE_HLG: inputFormat = "HLG"; break;
    case StreamHdrType::HDR_TYPE_NONE: inputFormat = "SDR"; break;
    default: break;
  }
  const bool dv = source == StreamHdrType::HDR_TYPE_DOLBYVISION;
  if (info.profile == 20 && !dv)
    return nullptr;
  const bool iptSource = dv && (info.profile == 5 ||
      ((info.profile == 10 || info.profile == 20) && !info.compatibility));
  const auto sourceGamut = iptSource || info.tags.primariesGuessed ? "" : StudioGamut(info.tags.primaries);
  const char* transfer = iptSource ? "IPT-PQc2" : info.tags.transfer == AVCOL_TRC_SMPTE2084 ? "PQ" :
      info.tags.transfer == AVCOL_TRC_ARIB_STD_B67 ? "HLG" : "";
  Json input = {{"format", inputFormat}, {"profile", dv ? info.profile : 0},
      {"compatibility", info.compatibility}, {"profileDetail", dv ? info.DolbyProfile() : ""},
      {"enhancement", dv ? (info.fel ? "FEL" : info.tags.enhancement) : ""}, {"width", stream.width},
      {"height", stream.height}, {"fps", stream.fpsRate && stream.fpsScale ?
          double(stream.fpsRate) / stream.fpsScale : cache.GetVideoFps()},
      {"codec", stream.codecName}, {"bits", info.sourceBits}, {"gamut", sourceGamut},
      {"transfer", transfer}};
  if (dv && info.profile == 20)
  {
    // A native HLG receipt confirms presentation but cannot edit a Dolby circuit.
    input["readOnly"] = !output.flags || info.packedViews;
    input["multiview"] = info.multiview;
    input["packedViews"] = info.packedViews;
    if (info.multiview && !info.packedViews)
      input["eye"] = info.rightEye ? "R" : "L";
  }

  const char* outputFormat = "";
  const char* outputGamut = "";
  const char* tunnel = "";
  switch (*info.outputType)
  {
    case VideoOutputType::DolbyVision:
      outputFormat = output.lldv ? "Dolby Vision LLDV" :
          (output.flags & CDVPlaybackInfo::HDMI) ? "Dolby Vision TV-Led" : "Dolby Vision";
      if (!output.lldv && (output.flags & CDVPlaybackInfo::HDMI))
        tunnel = output.iptTransport ? "IPT-PQc2" : "YCbCr";
      break;
    case VideoOutputType::HDR10: outputFormat = "HDR10"; outputGamut = "BT.2020"; break;
    case VideoOutputType::HDR10Plus: outputFormat = "HDR10+"; outputGamut = "BT.2020"; break;
    case VideoOutputType::HLG:
      outputFormat = "HLG";
      if (source == StreamHdrType::HDR_TYPE_HLG)
        outputGamut = sourceGamut;
      break;
    case VideoOutputType::SDR:
      outputFormat = "SDR";
      if (output.gamut == DVBRIDGE_GAMUT_BT709) outputGamut = "BT.709";
      else if (output.gamut == DVBRIDGE_GAMUT_BT2020) outputGamut = "BT.2020";
      else if (source == StreamHdrType::HDR_TYPE_NONE) outputGamut = sourceGamut;
      break;
  }
  Json signal = {{"format", outputFormat}, {"gamut", outputGamut}};
  if (*info.outputType==VideoOutputType::HDR10 || *info.outputType==VideoOutputType::HDR10Plus ||
      (*info.outputType==VideoOutputType::SDR &&
       (output.gamut==DVBRIDGE_GAMUT_BT709 || output.gamut==DVBRIDGE_GAMUT_BT2020)))
    signal["committedGamut"] = outputGamut;
  if (output.width && output.height && output.refresh > 0)
  {
    signal["width"] = output.width;
    signal["height"] = output.height;
    signal["hz"] = output.refresh;
  }
  else if (auto* window = CServiceBroker::GetWinSystem())
  {
    const auto resolution = window->GetGfxContext().GetResInfo();
    signal["width"] = resolution.iScreenWidth;
    signal["height"] = resolution.iScreenHeight;
    signal["hz"] = resolution.fRefreshRate;
  }
#ifdef HAVE_GBM
  if (const auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbm*>(CServiceBroker::GetWinSystem()))
  {
    using KODI::WINDOWING::GBM::OutputFormatName;
    const auto sample = window->ReadOutputSample(info);
    const auto& link = sample.link;
    signal["connector"] = sample.connection;
    if (sample.refresh > 0)
    {
      signal["width"] = sample.width;
      signal["height"] = sample.height;
      signal["committedHz"] = sample.refresh;
      signal["hz"] = sample.refresh;
      signal["interlaced"] = sample.interlaced;
    }
    if (!sample.connection.empty())
    {
      signal["requestedFormat"] = OutputFormatName(sample.request.format);
      signal["requestedBits"] = sample.request.bits;
      signal["preferred"] = sample.request.preferred;
      signal["minimum"] = sample.minimum;
    }
    if (link.format)
    {
      signal["linkFormat"] = OutputFormatName(link.format);
      signal["linkBits"] = link.bits;
      signal["linkSource"] = link.readBack ? "readback" : "programmed";
      signal["linkGamut"] = sample.ColourSpace();
      signal["linkRange"] = link.range == 1 ? "Limited" : link.range == 2 ? "Full" : "";
      signal["linkEotf"] = link.eotf == 2 ? "PQ" : link.eotf == 3 ? "HLG" : "";
      signal["packed"] = link.packed;
      signal["fallback"] = sample.Fallback();
    }
  }
#endif
  if (output.lldv && output.bits)
    signal["payloadBits"] = output.bits;
  if (*tunnel) signal["tunnel"] = tunnel;
  if (signal.value("packed", false))
    signal["scanout"] = "RGB 4:4:4 / 8-bit";
  else if (output.flags && output.format)
    signal["scanout"] = CDVPlaybackInfo::Transport(output.format);
  if (info.p20FallbackLabel)
    signal["fallbackLabel"] = info.p20FallbackLabel;
  // The snapshot and all player fields must still belong to this playback.
  const auto latest = cache.GetVideoProcessingInfo();
  if (cache.GetVideoProcessingGeneration() != generation || !videoPlayer->IsPlayingVideo() ||
      videoPlayer->PlaybackOpenSerial() != player.value("serial", uint64_t{}) ||
      latest.informationGeneration != generation || latest.outputType != info.outputType ||
      latest.profile != info.profile || latest.compatibility != info.compatibility ||
      latest.multiview != info.multiview || latest.packedViews != info.packedViews ||
      latest.rightEye != info.rightEye || latest.output.flags != output.flags ||
      latest.output.selectionRevision != output.selectionRevision || latest.output.stream != output.stream)
    return nullptr;
  return {{"input", std::move(input)}, {"output", std::move(signal)}};
}

Json StudioAudioOutput(const Json& playback)
{
  if (!playback.value("playing", false))
    return nullptr;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || !player->HasAudio())
    return nullptr;

  const auto serial = playback.value("serial", uint64_t{});
  const int track = player->GetAudioStream();
  if (track < 0)
    return nullptr;

  AE::SinkInfo sink;
  auto* engine = CServiceBroker::GetActiveAE();
  if (!engine || !engine->GetCurrentSinkInfo(sink))
    return nullptr;
  const bool passthrough = player->IsPassthrough();
  if (passthrough != (sink.mode == AE::SinkMode::Passthrough) ||
      player->PlaybackOpenSerial() != serial || player->GetAudioStream() != track)
    return nullptr;

  const auto& format = sink.format;
  if (sink.mode == AE::SinkMode::PCM)
    return {{"mode","PCM"}, {"channels",AE::FormatChannels(
        CAEUtil::GetAVChannelLayout(format.m_channelLayout),format.m_channelLayout.Count())}};

  return {{"mode",passthrough ? "Passthrough" : "Transcoded"},
          {"codec",AE::SinkCodec(format)}};
}

// A negative preference inherits the Kodi value. Apps cannot use this
// read-only endpoint to change a television setting.
int AppAppearance(bool remote, bool borders)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto key = borders ? (remote ? "cb1.mediawindowborders" : "cb1.studiowindowborders")
                           : (remote ? "cb1.mediapalette" : "cb1.studiopalette");
  const int selected = settings->GetInt(key);
  return selected >= 0 ? selected :
    settings->GetInt(borders ? CSettings::SETTING_CB1_WINDOW_BORDERS : CSettings::SETTING_CB1_PALETTE);
}

Json StudioState()
{
  using namespace CB1::ToneCurves;
  const auto s=CDVPlaybackModes::EffectivePlaybackDefaults();
  Json defaults=Json::object();
  const auto put=[&](const char* name,std::optional<CurveCircuit> c) {
    c=VisibleCurve(c); if(c) defaults[name]=Describe(*c)->key; else defaults[name]=nullptr;
  };
  put("SDR",PlaybackCurve(CurveSource::Sdr,int(s.sdrSource)));
  put("Dolby Vision",PlaybackCurve(CurveSource::Dv,int(s.output),s.method));
  put("HDR10",PlaybackCurve(CurveSource::Hdr10,int(s.hdr10Source)));
  put("HDR10+",PlaybackCurve(CurveSource::Hdr10Plus,int(s.hdr10PlusSource)));
  put("HLG",PlaybackCurve(CurveSource::Hlg,int(s.hlgSource)));
  const auto playback=CDVPlaybackModes::HandleProcessingRequest({{"op","state"},{"version",1}},true);
  const auto player=PlayerState();
  const auto observation=ObservationState(playback,player);
  return {{"version",1},{"ok",true},{"palette",AppAppearance(false, false)},{"windowBorders",AppAppearance(false, true)},
          {"omniphony",!KODI::AUDIO::OMNIPHONY::Version().empty()},
          {"enabled",DVBRIDGE::ProcessingTweaksEnabled()},{"defaults",defaults},
          {"playback",playback},{"observation",observation},{"videoInfo",StudioVideoInfo(player,observation)},
          {"player",player},{"audioOutput",StudioAudioOutput(player)},{"display",CDVPlaybackModes::StudioDisplayState()},
          {"target",CDVPlaybackModes::StudioTargetState()}};
}
Json Catalogue(const Json& request,std::string_view op)
{
  Json list=CDVPlaybackModes::HandleProcessingRequest({{"op","list"},{"version",1}},true);
  if(!list.value("ok",false)) return list;
  if(op=="profile")
  {
    if(!request.contains("id")) return Error("invalid-request");
    for(auto& row:list["profiles"]) if(row["id"]==request["id"]) return {{"version",1},{"ok",true},{"profile",row}};
    return Error("not-found");
  }
  for(auto& row:list["profiles"])
  {
    row.erase("clf");row.erase("lut");row.erase("points");row.erase("tweaks");row.erase("advanced");
  }
  using namespace CB1::ToneCurves;
  using namespace CB1::Processing;
  const auto& strings=CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const auto transport = CDVPlaybackModes::DefaultDolbyVisionTransport();
  Json circuits=Json::array();
  for(const auto& c:CIRCUITS)
  {
    if(!list["assignments"].contains(c.key))continue;
    const auto caps=ProcessingCapabilities(c.circuit);
    Json tweaks=Json::array();
    for(const auto& descriptor:DESCRIPTORS)
      if(caps.tweaks.test(static_cast<size_t>(descriptor.id)))tweaks.push_back(descriptor.key);
    std::string label=c.key,source="";
    int labelId=0;
    bool selectable=true;
    for(const auto& choice:PLAYBACK_CHOICES)
      if(choice.circuit==c.circuit && !choice.adaptive)
      {
        label=strings.Get(choice.label);
        labelId=choice.label;
        selectable=DVBRIDGE::AllowsTransport(transport, ChoiceTransport(choice));
        switch(choice.source){case CurveSource::Sdr:source="SDR";break;case CurveSource::Hdr10:source="HDR10";break;
          case CurveSource::Hdr10Plus:source="HDR10+";break;case CurveSource::Hlg:source="HLG";break;case CurveSource::Dv:source="Dolby Vision";break;default:break;}
        break;
      }
    circuits.push_back({{"key",c.key},{"route",static_cast<int>(c.route)},{"label",label},{"labelId",labelId},{"source",source},
      {"selectable",selectable},{"staticTweaks",tweaks},{"advanced",caps.advanced},{"lut",caps.lut},
      {"st2094Base",SupportsSt2094Base(c.circuit)},{"dynamicExpansion",SupportsDynamicExpansion(c.circuit)},
      {"dvMetadata",SupportsDvMetadataAdjustment(c.circuit)}});
  }
  Json descriptors=Json::object();
  for(const auto& d:DESCRIPTORS)
  {
    auto& row=descriptors[std::string(d.key)];
    row={{"units",d.units},{"minimum",d.minimum},{"maximum",d.maximum},{"neutral",d.neutral},{"discrete",d.discrete},
      {"stage",d.stage==Stage::Luminance?"luminance":d.stage==Stage::Color?"color":"calibration"}};
    const auto driver=Driver(d.id);
    if(driver!=Tweak::Count)row["requiresNonNeutral"]=DESCRIPTORS[static_cast<size_t>(driver)].key;
  }
  list["circuits"]=std::move(circuits);list["descriptors"]=std::move(descriptors);
  return list;
}
Json ReadVideoAnalyzer(uint64_t since, uint64_t picture, bool freeze, AnalyzerRgb rgb)
{
  using namespace KODI::RENDERING::CAPTURE;
  const auto stream = DVBRIDGE::StreamTelemetry::Read();
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto info = cache.GetVideoProcessingInfo();
  const auto& f = info.output;
  const AnalyzerKey key{cache.GetVideoProcessingGeneration(),
                        f.stream,f.selectionRevision,f.toneCurveId,f.toneCurveRevision};
  const auto page = VideoAnalyzer().Read(since, StudioVideoAnalyzer::Clock::now(), key, picture,
                                          freeze, rgb != AnalyzerRgb::None);
  auto history = Json::array();
  for (const auto& p : page.history)
    history.push_back({{"picture",std::to_string(p.picture)},{"seconds",p.seconds},{"peak",p.measuredPeak},
                       {"output",p.outputPeak},{"dtm",p.dtmPeak}});
  Json result{{"version",1},{"ok",true},{"seq",page.sequence},{"generation",key.generation},
              {"stream",key.stream},{"selectionRevision",key.selection},{"id",key.curve},
              {"profileRevision",key.revision},{"history",std::move(history)},
              {"dropped",stream.dropped},{"skipped",stream.skipped}};
  const auto scope = [&](const AnalyzerScope& s, AnalyzerRgb signal) {
    Json data{{"peak",s.peak},{"mean",s.mean},{"histogram",s.histogram},
              {"waveform",s.waveform},{"waveformWidth",AnalyzerScope::Columns}};
    if (!s.pqRgb.empty() && (freeze || rgb == AnalyzerRgb::Both || rgb == signal))
    {
      // Packed PQ triplets in raster order as little-endian uint32 values.
      std::string bytes(s.pqRgb.size() * sizeof(uint32_t), '\0');
      size_t offset = 0;
      for (uint32_t pixel : s.pqRgb)
        for (unsigned shift = 0; shift < 32; shift += 8)
          bytes[offset++] = static_cast<char>((pixel >> shift) & 0xffu);
      data["rgbWidth"] = s.rgbWidth;
      data["rgbSamples"] = Base64::Encode(bytes);
      if (std::all_of(s.rgbToXyz.begin(), s.rgbToXyz.end(),
                      [](float value) { return std::isfinite(value); }) &&
          s.rgbToXyz[3] + s.rgbToXyz[4] + s.rgbToXyz[5] > 0)
        data["rgbToXyz"] = s.rgbToXyz;
    }
    return data;
  };
  if (page.scope && page.scope->input)
    result["input"] = scope(*page.scope->input,AnalyzerRgb::Input);
  if (page.scope && page.scope->output)
  {
    result["output"] = scope(*page.scope->output,AnalyzerRgb::Output);
    const float limit = page.scope->outputLimit;
    if (std::isfinite(limit) && limit > 0)
      result["output"]["limit"] = limit;
  }
  if (page.valid)
    result["counts"] = {{"valid",page.valid},{"highlights",page.highlights},{"shadows",page.shadows}};
  if (page.clipping)
  {
    const auto& mask = *page.clipping;
    result["clipping"] = {{"picture",picture},{"width",mask.width},{"height",mask.height},
                          {"valid",mask.valid},{"highlights",mask.highlights},{"shadows",mask.shadows},
                          {"cells",mask.cells}};
  }
  return result;
}

#ifdef CB1_HAS_OMNIPHONY
Json OmniStatus()
{
  using namespace KODI::AUDIO::OMNIPHONY;
  if (!Library().Compatible())
    return Error("audio-unavailable");
  const auto scene = Read();
  const auto signal = GetSignal(scene.serial);
  const int layout = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  const bool music = scene.serial && scene.serial == MusicSerial();
  const int count = layout == AE_CH_LAYOUT_2_0 ? 2 : layout == AE_CH_LAYOUT_2_1 ? 3 :
                    layout == AE_CH_LAYOUT_5_1 ? 6 : layout == AE_CH_LAYOUT_7_1 ? 8 : 0;
  AE::SinkInfo sink;
  auto* engine = CServiceBroker::GetActiveAE();
  const auto sinkRate = engine && engine->GetCurrentSinkInfo(sink) ? sink.format.m_sampleRate : 0;
  return {{"version",1}, {"ok",true}, {"music",music}, {"musicDefault",DefaultMode(true)},
          {"sourceRate",signal.rate},{"sinkRate",sinkRate},{"sourceBits",signal.bits},
          {"serial",scene.serial}, {"active",scene.active},
          {"default",DefaultMode(music)}, {"requested",scene.requested}, {"reason",scene.reason},
          {"passthrough",signal.passthrough},{"stereo",layout == AE_CH_LAYOUT_2_0}, {"route",scene.route},
          {"dolby",scene.dolby},{"centre",signal.centre},
          {"stereoMix",!music && signal.stereoMix && scene.active==SPEAKERS && scene.route==TUNING::STEREO},
          {"renderer",Version()}, {"input",signal.input}, {"output",signal.output},
          {"switchable",signal.switchable && !Busy()}, {"busy",Busy()},
          {"generation",scene.generation}, {"tracking",TrackingState(scene.serial,scene.generation)},
          {"room",scene.correction}, {"renderChannels",scene.channels},
          {"roomDevice",count ? SpeakerDevice(count) : std::string{}},
          {"roomChannels",count}};
}

// No player, audio sink or settings access on the meter sampling thread.
Json OmniLevels()
{
  using namespace KODI::AUDIO::OMNIPHONY;
  const auto scene = ReadScope();
  Json objects = Json::array(), meters = Json::array();
  for (size_t i = 0; i < scene.count; ++i)
  {
    const auto& item = scene.objects[i];
    const auto p = Coordinates(item);
    objects.push_back({{"index",item.id}, {"x",p.x}, {"y",p.y}, {"z",p.z},
                       {"active",Audible(item)}, {"peak",item.peak}, {"gain",item.gain_db}});
  }
  for (size_t i = 0; i < scene.channels; ++i)
    meters.push_back({{"channel",channels.at(scene.labels[i])}, {"peak",scene.levels[i]}});
  return {{"version",1}, {"ok",true}, {"serial",scene.serial}, {"generation",scene.generation},
          {"seq",scene.sequence}, {"active",scene.active}, {"rate",scene.rate},
          {"latency",scene.latency}, {"rms",scene.rms}, {"referenceMix",scene.referenceMix}, {"objects",std::move(objects)},
          {"gain",{{"valid",scene.gainValid},{"master",scene.gain.master},{"effective",scene.effective},
                   {"auto",scene.gain.automatic},{"ceiling",scene.gain.ceiling},{"clips",scene.clips},
                   {"clipChannel",scene.clipChannel>=0 && unsigned(scene.clipChannel)<scene.channels ?
                      channels.at(scene.labels[scene.clipChannel]) : ""},{"dialnorm",scene.dialnorm},
                   {"correction",scene.correctionDb},{"drc",scene.drc},{"weight",scene.weight}}},
          {"head",scene.head}, {"headTracked",scene.headTracked},
          {"virtualSpeakers",scene.active == BINAURAL && scene.room}, {"brir",scene.brir},
          {"geometry",scene.room ? TUNING::Geometry(*scene.room, true) : Json{}},
          {"mix",scene.stereo && scene.stereo->blocks.load() ?
                     Json::array({scene.stereo->channel[0].peak.load(),scene.stereo->channel[1].peak.load(),
                                  scene.stereo->rms.load()}) : Json::array()},
          {"meters",std::move(meters)}, {"audible",scene.audible}};
}

Json OmniSet(const Json& request)
{
  using namespace KODI::AUDIO::OMNIPHONY;
  if (request.at("scope")=="centre")
  {
    const auto scene = Read();
    const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (!player || scene.active!=SPEAKERS || scene.route!=TUNING::STEREO || Busy() ||
        request.at("serial")!=scene.serial || request.at("generation")!=scene.generation ||
        !GetSignal(scene.serial).stereoMix)
      return Error("stale-player");
    auto settings = player->GetVideoSettings();
    settings.m_CenterMixLevel = request.at("centre").get<int>();
    player->SetVideoSettings(settings);
    return OmniStatus();
  }
  const int mode = request.at("mode").get<int>();
  const bool musicDefault = request.at("scope") == "musicDefault";
  if (musicDefault || request.at("scope") == "default")
  {
    if (DefaultMode(musicDefault) != request.at("expected").get<int>())
      return Error("stale-settings");
    if (!SaveDefault(mode, musicDefault))
      return Error("settings-error");
  }
  else if ((request.at("scope") == "music") != (request.at("serial") == MusicSerial()) ||
           !Choose(mode, request.at("serial").get<uint64_t>()))
    return Error("stale-player");
  return OmniStatus();
}
#endif

Json Dispatch(const Json& request)
{
  const auto op=request.value("op",std::string{});
  if (op == "remoteState")
    return OnNativeOwner([serial = request.value("transportOnly", false) ?
                                       request.value("serial", uint64_t{}) : uint64_t{}] {
      auto state = CB1::Studio::RemoteState(PlayerState(true, serial));
      state["palette"] = AppAppearance(true, false);
      state["windowBorders"] = AppAppearance(true, true);
      return state;
    });
  if (op == "remoteAction")
    return OnNativeOwner([request] { return CB1::Studio::RemoteAction(request); });
  if (op == "remoteService")
    return CB1::Studio::RemoteService(request);
  if(op=="studioState")return OnNativeOwner([]{return StudioState();});
  if(op=="circuitChoices" || op=="circuitSwitch")
    return OnNativeOwner([request]{return CDVPlaybackModes::StudioCircuitRequest(request);});
  if(op=="buildInfo")return OnNativeOwner([]{return BuildInfo();});
#ifdef CB1_HAS_OMNIPHONY
  if (op == "omniLayouts" || op == "omniSaveReference")
  {
    using namespace KODI::AUDIO::OMNIPHONY;
    const auto base = CSpecialProtocol::TranslatePath("special://profile/");
    if (op == "omniSaveReference")
    {
      if (!TUNING::Store(base,TUNING::REFERENCE,request.at("tuning")))
        return Error("invalid-or-stale-tuning");
      ResetMonitor();
    }
    Json presets = Json::array();
    for (const auto& layout : Layouts())
      if (layout.speakers.size()>=3)
        presets.push_back(TUNING::Geometry(layout));
    return {{"ok",true},{"version",1},{"presets",presets},
            {"reference",TUNING::Load(base,TUNING::REFERENCE)}};
  }
  if (op == "omniTuning" || op == "omniSaveTuning")
  {
    namespace tune = KODI::AUDIO::OMNIPHONY::TUNING;
    const int n = request.at("channels").get<int>();
    if (n == tune::REFERENCE)
      return Error("invalid-or-stale-tuning");
    const auto base = CSpecialProtocol::TranslatePath("special://profile/");
    if (!KODI::AUDIO::OMNIPHONY::Library().Compatible())
      return Error("audio-unavailable");
    const bool tracker = KODI::AUDIO::OMNIPHONY::Library().TrackerAvailable();
    if (op == "omniSaveTuning" && n == 2 && !tracker &&
        request.at("tuning").at("controls").value("tracking","off") != "off")
      return Error("audio-unavailable");
    if (op == "omniSaveTuning" && !tune::Store(base,n,request.at("tuning")))
      return Error("invalid-or-stale-tuning");
    const auto current = tune::Load(base,n);
    if (!current.is_object())
      return Error("invalid-or-stale-tuning");
    if (op == "omniSaveTuning")
    {
      const auto& p = current.at("processing");
      KODI::AUDIO::OMNIPHONY::QueueGain(n, {current.at("revision").get<uint64_t>(),
          p.at("master").get<float>(), p.at("ceiling").get<float>(), p.at("automatic").get<bool>()});
    }
    return {{"ok",true},{"version",1},{"tuning",current},{"defaults",tune::Default(n)},
            {"tracker",tracker},{"sofa",tune::HasFile(base,false)},{"brir",tune::HasFile(base,true)},
            {"channels",tune::Names(n)}};
  }
  if (op == "omniRoom" || op == "omniSaveRoom")
  {
    namespace room = KODI::AUDIO::OMNIPHONY::ROOM;
    const auto channels = request.at("channels").get<int>();
    const auto base = CSpecialProtocol::TranslatePath("special://profile/");
    if (!KODI::AUDIO::OMNIPHONY::Library().Compatible())
      return Error("audio-unavailable");
    if (op == "omniSaveRoom")
    {
      const auto& bank = request.at("bank");
      const auto device = KODI::AUDIO::OMNIPHONY::SpeakerDevice(channels);
      if (!bank.contains("filters") || !bank.contains("device") ||
          (!bank.at("filters").empty() && (device.empty() || !bank.at("device").is_string() ||
                                         !room::SameDevice(device, bank.at("device").get<std::string>()))) ||
          !room::Store(base, channels, bank))
        return Error("invalid-or-stale-room");
    }
    const auto bank = room::Load(base,channels);
    room::Bank checked;
    if (!room::Decode(bank,channels,checked))
      return Error("invalid-or-stale-room");
    return {{"ok",true},{"version",1},{"bank",bank},{"channels",room::Names(channels)}};
  }
  if (op == "omniStatus")
    return OnNativeOwner(OmniStatus);
  if (op == "omniLevels")
    return OmniLevels();
  if (op == "omniRecenter")
    return OnNativeOwner([request] {
      if (!KODI::AUDIO::OMNIPHONY::Recenter(request.at("serial").get<uint64_t>(),
                                           request.at("generation").get<uint64_t>()))
        return Error("stale-player");
      return OmniStatus();
    });
  if (op == "omniSet")
    return OnNativeOwner([request] { return OmniSet(request); });
#endif
  if(op=="systemStatus")
  {
    auto status=CB1::Studio::SystemStatus();
    status["canRestart"]=CServiceBroker::GetPowerManager().CanReboot();
#if defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
    status["canBootOnce"]=CB1::BootTargets::Available() && status["canRestart"].get<bool>();
#endif
    return status;
  }
  if(op=="systemJob")
  {
#if defined(TARGET_LINUX) && !defined(TARGET_ANDROID)
    if(request["command"]=="boot_targets")
      return CB1::BootTargets::List();
    if(request["command"]=="boot_once")
      return OnNativeOwner([request]{return CB1::BootTargets::Restart(request.at("target").get<std::string>());});
#endif
    if(request["command"]=="confirm" || request["command"]=="restart" || request["command"]=="recover_profile")
      return OnNativeOwner([request]{
        const auto reason=CDVPlaybackModes::StudioSystemBlocked();
        if (!reason.empty())
          return Error(reason.c_str());
        if (request["command"]=="restart" && !CB1::Studio::SystemStatus().value("available",false))
        {
          if (!CServiceBroker::GetPowerManager().CanReboot())
            return Error("system-restart-unavailable");
          std::error_code error;
          constexpr char legacy[]="/storage/.update";
          if ((std::filesystem::exists(legacy,error) && !std::filesystem::is_empty(legacy,error)) || error)
            return Error("system-legacy-update-pending");
          CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RESTART);
          return Json{{"version",1},{"ok",true},{"job",{{"command","restart"},
                     {"running",false},{"result",{{"restarting",true}}}}}};
        }
        return CB1::Studio::StartSystemJob(request);
      });
    return CB1::Studio::StartSystemJob(request);
  }
  if(op=="settingsRead" || op=="settingsApply")
    return OnNativeOwner([request]{return CDVPlaybackModes::StudioSettingsRequest(request);});
  if(op=="videoAnalyzer")return ReadVideoAnalyzer(request["seq"].get<uint64_t>(),
      request.value("picture",uint64_t{}),request.value("freeze",false),CB1::Studio::RequestedAnalyzerRgb(request));
  if (op == "capture")
    return Capture(request.contains("framePeak") && request["framePeak"].is_boolean() &&
                       request["framePeak"].get<bool>(),
                   request.contains("fastPreview") && request["fastPreview"].is_boolean() &&
                       request["fastPreview"].get<bool>());
  if(op=="logRead" || op=="logDownload" || op=="sharePrepare" || op=="shareCreate")return CB1::Studio::HandleStudioLogRequest(request);
  if(op=="playback")return OnNativeOwner([request]{return PlaybackCommand(request);});
  if(op=="bypass")return OnNativeOwner([request]{
    if(!request.contains("enabled") || !request["enabled"].is_boolean())return Error("invalid-request");
    auto result=CDVPlaybackModes::StudioSettingsRequest(request);
    return result.value("ok",false) ? StudioState() : result;
  });
  if(op=="catalogue")return OnNativeOwner([request]{return Catalogue(request,"catalogue");});
  if(op=="profile")return Catalogue(request,op);
  // Admission and receipts use the native window/DRM owner. Pure library and
  // graph operations remain on the HTTP worker; capture also waits off-owner.
  if (op=="state" || op=="capabilities" || op=="resolve" || op=="validate" ||
      op=="assign" || op=="saveProfileRules" || op=="apply" || op=="receipt" || op=="cancel" ||
      op.starts_with("live"))
    return OnNativeOwner([request]{return CDVPlaybackModes::HandleProcessingRequest(request,true);});
  if (op=="update" || op=="delete")
    return OnNativeOwner([request]{
      if (!request.contains("id")) return Error("invalid-request");
      const auto state=CDVPlaybackModes::HandleProcessingRequest({{"op","state"},{"version",1}},true);
      if (state.value("state",std::string{})!="unavailable" &&
          ((state.contains("effectiveId") && state["effectiveId"]==request["id"]) ||
           (state.contains("requestedId") && state["requestedId"]==request["id"])))
        return Error("active-profile-use-live-save");
      return CDVPlaybackModes::HandleProcessingRequest(request,true);
    });
  if(CB1::Studio::ServiceOperation(op))return CDVPlaybackModes::HandleProcessingRequest(request,true);
  return Error("unsupported-operation");
}
#endif
}
void CHTTPStudioHandler::ServiceOwnerCommands()
{
#if defined(HAVE_DVBRIDGE)
  CDVPlaybackModes::ServiceStudioCircuitSwitch();
  studioOwnerQueue.Process();
#endif
}

void CHTTPStudioHandler::SetOwnerAccess(bool allowed)
{
#if defined(HAVE_DVBRIDGE)
  if (!allowed)
  {
    studioAccessEpoch.fetch_add(1, std::memory_order_relaxed);
    KODI::RENDERING::CAPTURE::VideoAnalyzer().Reset();
  }
  studioOwnerQueue.SetAccess(allowed);
#endif
}

uint64_t CHTTPStudioHandler::AccessEpoch()
{
  return studioAccessEpoch.load(std::memory_order_relaxed);
}

bool CHTTPStudioHandler::MatchesPath(const std::string& path)
{ return path=="/cb1" || path.starts_with("/cb1/"); }
bool CHTTPStudioHandler::CanHandleRequest(const HTTPRequest& request) const
{ return MatchesPath(request.pathUrl); }
int CHTTPStudioHandler::Preflight(const HTTPRequest& request)
{
#if !defined(HAVE_DVBRIDGE)
  return MHD_HTTP_NOT_FOUND;
#else
  const auto settings=CServiceBroker::GetSettingsComponent()->GetSettings();
  const bool local = request.webserver->HasLocalStudioListener();
  if (local && (!settings->GetBool("dvbridge.studiolocal") || !LocalRemotePeer(request)))
    return MHD_HTTP_FORBIDDEN;
  if (!settings->GetBool("dvbridge.studio") || (!local && !request.webserver->HasAuthenticatedListener()))
    return MHD_HTTP_NOT_FOUND;
  const auto& path = request.pathUrl;
  if (IsStudioAsset(path))
    return request.method == GET || request.method == HEAD ? MHD_HTTP_OK : MHD_HTTP_METHOD_NOT_ALLOWED;
  if (path != "/cb1/api" && path != REMOTE_API && path != "/cb1/login" && path != "/cb1/logout")
    return MHD_HTTP_NOT_FOUND;
  if (request.method != POST)
    return MHD_HTTP_METHOD_NOT_ALLOWED;
  if (path == REMOTE_API && !LocalRemotePeer(request))
    return MHD_HTTP_FORBIDDEN;
  if (path == REMOTE_API && !request.webserver->HasStudioSession(request))
    return MHD_HTTP_UNAUTHORIZED;
  if (path == "/cb1/api" && !request.webserver->HasStudioSession(request) &&
      !request.webserver->IsAuthenticated(request, true))
    return MHD_HTTP_UNAUTHORIZED;
  const auto header = [&](const char* n) {
    return HTTPRequestHandlerUtils::GetRequestHeaderValue(request.connection, MHD_HEADER_KIND, n);
  };
  if (!CB1::Studio::OriginMatches(header(MHD_HTTP_HEADER_HOST), header("Origin")))
    return MHD_HTTP_FORBIDDEN;
  if (header(MHD_HTTP_HEADER_CONTENT_TYPE) != "application/json")
    return MHD_HTTP_UNSUPPORTED_MEDIA_TYPE;
  const auto length = header(MHD_HTTP_HEADER_CONTENT_LENGTH);
  if (!length.empty())
  {
    size_t count{};
    const auto parsed = std::from_chars(length.data(), length.data() + length.size(), count);
    if (parsed.ec != std::errc{} || parsed.ptr != length.data() + length.size())
      return MHD_HTTP_BAD_REQUEST;
    if (count > (path == "/cb1/api" ? 2u * 1024 * 1024 : 4096u))
      return MHD_HTTP_CONTENT_TOO_LARGE;
  }
  return MHD_HTTP_OK;
#endif
}
MHD_RESULT CHTTPStudioHandler::Reply(std::string response,const char* type,int status)
{
  m_data=std::move(response);m_range.SetData(m_data.data(),m_data.size());
  m_response.type=HTTPMemoryDownloadNoFreeCopy;m_response.status=status;m_response.contentType=type;m_response.totalLength=m_data.size();
  m_response.headers.emplace("Cache-Control","no-store");m_response.headers.emplace("X-Content-Type-Options","nosniff");
  m_response.headers.emplace("Content-Security-Policy","default-src 'self'; img-src 'self' data: https://github.com https://raw.githubusercontent.com https://user-images.githubusercontent.com https://private-user-images.githubusercontent.com https://release-assets.githubusercontent.com https://opengraph.githubassets.com; style-src 'self'; script-src 'self'; frame-ancestors 'none'");
  return MHD_YES;
}
HttpResponseRanges CHTTPStudioHandler::GetResponseData() const { return {m_range}; }
bool CHTTPStudioHandler::appendPostData(const char* data,size_t size)
{
  const size_t maximum = m_request.pathUrl == "/cb1/api" ? 2 * 1024 * 1024 : 4096;
  if(size>maximum-m_body.size())return false;
  m_body.append(data,size);return true;
}
MHD_RESULT CHTTPStudioHandler::HandleRequest()
{
#if !defined(HAVE_DVBRIDGE)
  return Reply("Not found","text/plain",MHD_HTTP_NOT_FOUND);
#else
  const int status = Preflight(m_request);
  if (status != MHD_HTTP_OK)
    return Reply(Error(status == MHD_HTTP_UNAUTHORIZED ? "login-required" : "request-refused").dump(),
                 "application/json", status);
  const auto& path = m_request.pathUrl;
  if (path == "/cb1/logout")
  {
    m_request.webserver->LogoutStudio(m_request);
    m_response.headers.emplace("Set-Cookie", StudioCookie(m_request, "", 0));
    return Reply(R"({"ok":true})", "application/json");
  }
  if (path == "/cb1/login")
  {
    try
    {
      const auto body = Json::parse(m_body);
      const bool local = body == Json{{"local", true}};
      if (local && m_request.webserver->HasLocalStudioListener() &&
          m_request.webserver->HasStudioSession(m_request))
        return Reply(R"({"ok":true})", "application/json");
      if (!local && (!body.is_object() || body.size() != 1 || !body.contains("password") ||
                     !body["password"].is_string()))
        return Reply(Error("invalid-request").dump(), "application/json", MHD_HTTP_BAD_REQUEST);
      const std::string_view password =
          local ? std::string_view{} : body["password"].get_ref<const std::string&>();
      if ((!local && password.empty()) || password.size() > 1024)
        return Reply(Error("invalid-password").dump(), "application/json", MHD_HTTP_UNAUTHORIZED);
      std::string token;
      const int login = m_request.webserver->LoginStudio(password, token, local);
      if (login != MHD_HTTP_OK)
        return Reply(Error(login == MHD_HTTP_TOO_MANY_REQUESTS ? "login-limited" : "invalid-password").dump(),
                     "application/json", login);
      m_response.headers.emplace("Set-Cookie", StudioCookie(m_request, token, 28800));
      return Reply(R"({"ok":true})", "application/json");
    }
    catch (const Json::exception&)
    {
      return Reply(Error("invalid-request").dump(), "application/json", MHD_HTTP_BAD_REQUEST);
    }
  }
  if (path == "/cb1/api" || path == REMOTE_API)
  {
    if(m_request.method!=POST)return Reply("Method not allowed","text/plain",MHD_HTTP_METHOD_NOT_ALLOWED);
    const auto header=[&](const char* n){return HTTPRequestHandlerUtils::GetRequestHeaderValue(m_request.connection,MHD_HEADER_KIND,n);};
    if(!CB1::Studio::OriginMatches(header(MHD_HTTP_HEADER_HOST),header("Origin")))return Reply("Origin refused","text/plain",MHD_HTTP_FORBIDDEN);
    if(header(MHD_HTTP_HEADER_CONTENT_TYPE)!="application/json")return Reply("JSON required","text/plain",MHD_HTTP_UNSUPPORTED_MEDIA_TYPE);
    try
    {
      auto request=Json::parse(m_body);
      if(!request.is_object() || !request.contains("version") || !request["version"].is_number_integer() || request["version"]!=1 ||
         !request.contains("op") || !request["op"].is_string())
        return Reply(Error("invalid-request").dump(),"application/json",MHD_HTTP_BAD_REQUEST);
      const auto& op=request["op"].get_ref<const std::string&>();
      // Remote never inherits Studio privileges, even when both tabs are open.
      if (path == REMOTE_API)
      {
        if (!CB1::Studio::RemoteOperation(op))
          return Reply(Error("request-refused").dump(), "application/json", MHD_HTTP_FORBIDDEN);
      }
      else if (op.starts_with("remote") && !m_request.webserver->HasStudioSession(m_request))
        return Reply(Error("studio-session-required").dump(),"application/json",MHD_HTTP_FORBIDDEN);
      if (CB1::Studio::SystemOperation(op))
      {
        if (!m_request.webserver->HasStudioSession(m_request))
          return Reply(Error("studio-session-required").dump(),"application/json",MHD_HTTP_FORBIDDEN);
        if (!CB1::Studio::ValidSystemRequest(request))
          return Reply(Error("invalid-request").dump(),"application/json",MHD_HTTP_BAD_REQUEST);
      }
      else if (!CB1::Studio::AllowedOperation(op) || !CB1::Studio::DecodeRequestIdentifiers(request))
        return Reply(Error("invalid-request").dump(),"application/json",MHD_HTTP_BAD_REQUEST);
#ifdef CB1_HAS_COMPANION
      if (op=="omniMeasure")
      {
        const auto* cookie=MHD_lookup_connection_value(m_request.connection,MHD_COOKIE_KIND,"cb1_session");
        if (!cookie || !m_request.webserver->HasStudioSession(m_request))
          return Reply(Error("studio-session-required").dump(),"application/json",MHD_HTTP_FORBIDDEN);
        const auto result=OnNativeOwner([request,owner=std::string(cookie)] {
          return KODI::AUDIO::OMNIPHONY::Calibration::Request(request,owner);
        });
        return Reply(result.dump(),"application/json");
      }
#endif
      auto result=Dispatch(request);CB1::Studio::EncodeIdentifiers(result);return Reply(result.dump(),"application/json");
    }
    catch(const Json::exception&){return Reply(Error("invalid-request").dump(),"application/json",MHD_HTTP_BAD_REQUEST);}
  }
  if(m_request.method!=GET && m_request.method!=HEAD)return Reply("Method not allowed","text/plain",MHD_HTTP_METHOD_NOT_ALLOWED);
  std::string asset;const char* type=nullptr;
  if(path=="/cb1" || path=="/cb1/" || path=="/cb1/index.html"){asset="index.html";type="text/html; charset=utf-8";}
  else if(path=="/cb1/remote" || path=="/cb1/remote/"){asset="remote.html";type="text/html; charset=utf-8";}
  else if(path=="/cb1/remote.js"){asset="remote.js";type="text/javascript; charset=utf-8";}
  else if(path=="/cb1/remote.css"){asset="remote.css";type="text/css; charset=utf-8";}
  else if(path=="/cb1/theme.css"){asset="theme.css";type="text/css; charset=utf-8";}
  else if(path=="/cb1/layout.css"){asset="layout.css";type="text/css; charset=utf-8";}
  else if(path=="/cb1/studio.js"){asset="studio.js";type="text/javascript; charset=utf-8";}
  else if(path=="/cb1/studio.css"){asset="studio.css";type="text/css; charset=utf-8";}
  else if(path=="/cb1/studio-analyzer.js"){asset="studio-analyzer.js";type="text/javascript; charset=utf-8";}
  else if(path=="/cb1/studio-room.js"){asset="studio-room.js";type="text/javascript; charset=utf-8";}
  else if(path=="/cb1/studio-audio.js"){asset="studio-audio.js";type="text/javascript; charset=utf-8";}
  else if(path=="/cb1/studio-language.js"){asset="studio-language.js";type="text/javascript; charset=utf-8";}
  else if(LocaleAsset(path)){asset=path.substr(LOCALE_PREFIX.size(),path.size()-LOCALE_PREFIX.size()-3);type="text/plain; charset=utf-8";}
  else return Reply("Not found","text/plain",MHD_HTTP_NOT_FOUND);
  XFILE::CFile file;
  const auto location=LocaleAsset(path)
      ? "special://xbmc/system/cb1/language/resource.language."+asset+"/strings.po"
      : "special://xbmc/system/cb1-studio/"+asset;
  if(!file.Open(location))return Reply("Not found","text/plain",MHD_HTTP_NOT_FOUND);
  const auto len=file.GetLength();
  if(len<0 || len>1024*1024)return Reply("Unavailable","text/plain",MHD_HTTP_INTERNAL_SERVER_ERROR);
  std::string content(static_cast<size_t>(len),'\0');size_t read=0;
  while(read<content.size())
  {
    const auto n=file.Read(content.data()+read,content.size()-read);
    if(n<=0)return Reply("Unavailable","text/plain",MHD_HTTP_INTERNAL_SERVER_ERROR);
    read+=static_cast<size_t>(n);
  }
  if (asset=="index.html" || asset=="remote.html")
  {
    if (m_request.webserver->HasLocalStudioListener())
    {
      if (const auto i = content.find("<html "); i != std::string::npos)
        content.insert(i + 6, "data-local-studio=\"true\" ");
    }
    constexpr std::string_view fallback="data-kodi-language=\"en_gb\"";
    if (const auto i=content.find(fallback); i!=std::string::npos)
      content.replace(i, fallback.size(), "data-kodi-language=\""+StudioLanguage()+"\"");
  }
  return Reply(std::move(content),type);
#endif
}
