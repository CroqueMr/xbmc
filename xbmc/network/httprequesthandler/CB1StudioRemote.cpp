/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "CB1StudioRemote.h"
#include "cores/VideoPlayer/OmniphonyControl.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"

#include "ServiceBroker.h"
#include "PlayListPlayer.h"
#include "playlists/PlayList.h"
#include "FileItem.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationVolumeHandling.h"
#include "dialogs/GUIDialogKeyboardGeneric.h"
#include "dialogs/GUIDialogPlayerProcessInfo.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "utils/Variant.h"

#include <map>

#if defined(TARGET_LINUX)
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace CB1::Studio
{
namespace
{
Json Failure(const char* reason)
{
  return {{"ok", false}, {"version", 1}, {"reason", reason}};
}

bool TextAllowed(CGUIWindowManager& windows)
{
  const auto keyboard = windows.GetWindow<CGUIDialogKeyboardGeneric>(WINDOW_DIALOG_KEYBOARD);
  return keyboard && windows.GetActiveWindowOrDialog() == WINDOW_DIALOG_KEYBOARD &&
         !keyboard->IsInputHidden();
}

CGUIDialogSelect* ActiveQuickSwitch(CGUIWindowManager& windows)
{
  if (windows.GetActiveWindowOrDialog() != WINDOW_DIALOG_SELECT)
    return nullptr;

  auto* dialog = windows.GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
  return dialog && dialog->GetProperty("CB1.PlaybackModes").asBoolean() ? dialog : nullptr;
}

void PostAction(int action)
{
  // Dispatch a semantic action rather than a key that user keymaps could reinterpret.
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTION, WINDOW_INVALID, -1,
                                             static_cast<void*>(new CAction(action)));
}
} // namespace

Json RemoteState(Json player)
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto volume = components.GetComponent<CApplicationVolumeHandling>();
  const auto app = components.GetComponent<CApplicationPlayer>();
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || !volume || !app)
    return Failure("remote-unavailable");

  auto& windows = gui->GetWindowManager();
  std::string overlay;
  if (player.value("playing", false))
  {
    if (player.value("music", false))
    {
      auto& queue = CServiceBroker::GetPlaylistPlayer();
      constexpr auto music = KODI::PLAYLIST::Id::TYPE_MUSIC;
      player["shuffled"] = queue.IsShuffled(music);
      player["repeat"] = static_cast<int>(queue.GetRepeat(music));
      const int index = queue.GetCurrentItemIdx();
      player["position"] = index;
      player["queue"] = Json::array();
      const auto& tracks = queue.GetPlaylist(music);
      player["total"] = tracks.size();
      for (int i = std::max(0, index - 12); i < tracks.size() && i < index + 36; ++i)
        if (const auto& track = tracks[i])
          player["queue"].push_back({{"index",i},{"label",track->GetLabel().substr(0,180)}});
    }
    const auto settings = app->GetVideoSettings();
    player["subtitleDelay"] = settings.m_SubtitleDelay;
    player["audioDelay"] = settings.m_AudioDelay;
    const auto* panel = windows.GetWindow<CGUIDialogPlayerProcessInfo>(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
    if (ActiveQuickSwitch(windows))
      overlay = "quick";
    else if (panel && panel->IsActive())
      overlay = panel->ExpandedScope() ? "omniphony" : panel->AudioScope() ? "compact" :
                panel->GetProperty("DV.Analyzer").asBoolean() ? "analyzer" : "info";
    if (app->PlaybackOpenSerial() != player.at("serial").get<uint64_t>())
      return Failure("stale-player");
  }
  return {{"version", 1}, {"ok", true}, {"player", std::move(player)},
          {"analyzer", DVBRIDGE::EnhancedInfoEnabled()},
          {"omniphony", DVBRIDGE::EnhancedInfoEnabled() && !KODI::AUDIO::OMNIPHONY::Version().empty()},
          {"keyboard", TextAllowed(windows)}, {"overlay", overlay},
          {"passthrough", app->HasAudio() && app->IsPassthrough()},
          {"volume", volume->GetVolumePercent()}, {"muted", volume->IsMuted()}};
}

Json RemoteAction(const Json& request)
{
  static const std::map<std::string, int> navigation{
      {"up", ACTION_MOVE_UP}, {"down", ACTION_MOVE_DOWN}, {"left", ACTION_MOVE_LEFT},
      {"right", ACTION_MOVE_RIGHT}, {"ok", ACTION_SELECT_ITEM}, {"back", ACTION_NAV_BACK},
      {"context", ACTION_CONTEXT_MENU}};
  static const std::map<std::string, int> playback{
      {"quick", ACTION_PLAYBACK_MODE_MENU}, {"audioEarlier", ACTION_AUDIO_DELAY_MIN},
      {"audioLater", ACTION_AUDIO_DELAY_PLUS}, {"subsEarlier", ACTION_SUBTITLE_DELAY_MIN},
      {"subsLater", ACTION_SUBTITLE_DELAY_PLUS}};

  auto& components = CServiceBroker::GetAppComponents();
  const auto power = components.GetComponent<CApplicationPowerHandling>();
  const auto volume = components.GetComponent<CApplicationVolumeHandling>();
  const auto player = components.GetComponent<CApplicationPlayer>();
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || !power || !volume || !player)
    return Failure("remote-unavailable");
  auto& windows = gui->GetWindowManager();
  auto action = request.value("action", std::string{});
  const auto value = request.value("value", Json{});
  const Json accepted{{"version", 1}, {"ok", true}};
  if (action == "standby")
  {
    if (player->IsPlaying())
    {
      if (!request.contains("serial") || request["serial"] != player->PlaybackOpenSerial())
        return Failure("stale-player");
      if (!player->IsPausedPlayback())
      {
        if (!player->CanPause() || player->IsInMenu())
          return Failure("cannot-pause");
        CServiceBroker::GetAppMessenger()->SendMsg(TMSG_MEDIA_PAUSE);
      }
    }
    // Leave the network and the Studio listener up for the next wake request.
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_ACTIVATESCREENSAVER);
    return accepted;
  }
  if (action == "wake" || action == "home" || navigation.contains(action))
  {
    power->ResetScreenSaver();
    power->ResetSystemIdleTimer();
    power->WakeUpScreenSaverAndDPMS();
    if (action == "home")
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTIVATE_WINDOW, WINDOW_HOME, 0);
    else if (action != "wake")
      PostAction(navigation.at(action));
    return accepted;
  }
  if (action == "volume" || action == "mute")
  {
    if (player->HasAudio() && player->IsPassthrough())
      return Failure("passthrough");
    if (action == "volume" && value.is_number_integer() && value >= 0 && value <= 100)
      volume->SetVolume(value.get<float>());
    else if (action == "mute" && value.is_boolean())
      volume->SetMute(value.get<bool>());
    else
      return Failure("invalid-request");
    return accepted;
  }
  if (action == "text")
  {
    if (!TextAllowed(windows) || !value.is_string() || value.get_ref<const std::string&>().size() > 1024 ||
        !CGUIKeyboardFactory::SendTextToActiveKeyboard(value.get<std::string>(), true))
      return Failure("keyboard-unavailable");
    return accepted;
  }
  if (player->IsPlayingAudio() && player->GetCurrentPlayer()=="PAPlayer")
  {
    if (!request.contains("serial") || request["serial"] != player->PlaybackOpenSerial())
      return Failure("stale-player");
    if (action == "quick" || (action == "overlay" && (value == "quick" || value == "closed")))
    {
      if (auto* dialog = ActiveQuickSwitch(windows))
      {
        if (value == "closed" || action == "quick")
          dialog->Close();
      }
      else if (value != "closed")
        PostAction(ACTION_PLAYBACK_MODE_MENU);
      return accepted;
    }
    auto& queue = CServiceBroker::GetPlaylistPlayer();
    constexpr auto music = KODI::PLAYLIST::Id::TYPE_MUSIC;
    if (queue.GetCurrentPlaylist() != music)
      return Failure("stale-player");
    if (action == "previous" || action == "next")
      PostAction(action == "previous" ? ACTION_PREV_ITEM : ACTION_NEXT_ITEM);
    else if (action == "shuffle" && value.is_boolean())
      queue.SetShuffle(music, value.get<bool>());
    else if (action == "repeat" && value.is_number_integer() && value >= 0 && value <= 2)
      queue.SetRepeat(music, static_cast<KODI::PLAYLIST::RepeatState>(value.get<int>()));
    else if (action == "song" && value.is_number_integer() && value >= 0 &&
             value < queue.GetPlaylist(music).size())
      queue.Play(value.get<int>(), "PAPlayer");
    else
      return Failure("invalid-request");
    return accepted;
  }
  if (!player->IsPlayingVideo() || player->CurvePreviewToken() ||
      !request.contains("serial") || request["serial"] != player->PlaybackOpenSerial())
    return Failure("stale-player");
  if (action == "audioReset" || action == "subsReset")
  {
    if (action == "audioReset")
      player->SetAVDelay(0.0f);
    else
      player->SetSubTitleDelay(0.0f);
    return accepted;
  }
  if (action == "chapter")
  {
    if (!value.is_number_integer() || value < 1 || value > player->GetChapterCount() ||
        player->IsInMenu() || !player->CanSeek())
      return Failure("invalid-position");
    player->SeekChapter(value.get<int>());
    return accepted;
  }
  // CB1 Remote sends a destination. Retrying the same request must not
  // open a closed overlay or toggle an already-visible one.
  const bool direct = action == "overlay";
  if (direct)
  {
    if (!value.is_string())
      return Failure("invalid-request");
    action = value.get<std::string>();
    if (action != "info" && action != "analyzer" && action != "compact" &&
        action != "omniphony" && action != "quick" && action != "closed")
      return Failure("invalid-request");
  }
  if (direct || action == "info" || action == "analyzer" || action == "omniphony" || action == "quick")
  {
    auto* panel = windows.GetWindow<CGUIDialogPlayerProcessInfo>(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
    if (!panel)
      return Failure("remote-unavailable");
    if (action == "closed")
    {
      if (auto* quick = ActiveQuickSwitch(windows))
        quick->Close();
      if (panel->IsActive())
        panel->Close();
      return accepted;
    }
    const bool audio = action == "omniphony" || action == "compact";
    const bool expanded = action == "omniphony";
    if (((action == "analyzer" || audio) && !DVBRIDGE::EnhancedInfoEnabled()) ||
        (audio && KODI::AUDIO::OMNIPHONY::Version().empty()))
      return Failure("analyzer-unavailable");
    if (auto* quick = ActiveQuickSwitch(windows))
    {
      if (action == "quick")
      {
        if (!direct)
          quick->OnAction(CAction(ACTION_PLAYBACK_MODE_MENU));
        return accepted;
      }
      panel->TransitionFrom(*quick);
      quick->Close(true);
    }
    const bool analyzer = action == "analyzer" || audio;
    const bool same = panel->GetProperty("DV.Analyzer").asBoolean() == analyzer &&
                      panel->AudioScope() == audio && panel->ExpandedScope() == expanded;
    if (direct && action != "quick" && same && panel->IsActive())
      return accepted;
    if (panel->IsActive() &&
        (action == "quick" || same))
    {
      if (action == "quick")
      {
        panel->TransitionToQuickSwitch();
        panel->Close(true);
      }
      else
      {
        panel->Close();
        return accepted;
      }
    }
    if (action != "quick")
    {
      if (!panel->IsActive())
        panel->Open(false);
      if (!panel->ShowScope(analyzer, audio, expanded))
        return Failure("analyzer-unavailable");
      return accepted;
    }
  }
  if (!playback.contains(action))
    return Failure("invalid-request");
  PostAction(playback.at(action));
  return accepted;
}

Json RemoteService(const Json& request)
{
#if defined(TARGET_LINUX)
  // The local add-on owns the library and webOS connection. Never hold the GUI
  // thread while waiting for the TV, discovery or the video database.
  const auto payload = request.dump();
  if (payload.size() > 4096)
    return Failure("invalid-request");
  const auto path = CSpecialProtocol::TranslatePath("special://temp/cb1-remote.sock");
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (path.empty() || path.size() >= sizeof(address.sun_path))
    return Failure("service-unavailable");
  std::copy(path.begin(), path.end(), address.sun_path);
  const int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return Failure("remote-unavailable");
  const timeval limit{4, 0};
  std::string reply;
  char chunk[49152];
  ssize_t size = -1;
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) == 0 &&
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) == 0 &&
      connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
      send(fd, payload.data(), payload.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(payload.size()))
  {
    while ((size = recv(fd, chunk, sizeof(chunk), MSG_TRUNC)) > 0 &&
           static_cast<size_t>(size) <= sizeof(chunk) && reply.size() + size <= 1024 * 1024)
      reply.append(chunk, size);
  }
  close(fd);
  if (size == 0 && !reply.empty())
  {
    auto result = Json::parse(reply, nullptr, false);
    if (result.is_object())
      return result;
  }
#endif
  return Failure("service-unavailable");
}
} // namespace CB1::Studio
