/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "OmniphonyControl.h"
#ifdef CB1_HAS_OMNIPHONY
#include "ServiceBroker.h"
#include "OmniphonyTuning.h"
#include "filesystem/SpecialProtocol.h"
#include "cores/VideoSettings.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEAudioSourceInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"

namespace KODI::AUDIO::OMNIPHONY
{
namespace
{
std::mutex g_mutex;
Snapshot g_state;
std::atomic<uint64_t> g_musicSerial{};
std::weak_ptr<OrenderTracking> g_tracking;
bool g_trackerUnavailable{};
GainSettings g_gain;
std::atomic<uint64_t> g_gainTrack{};
int g_route{};
uint64_t g_track{}, g_generation{}, g_lastSegment{};
std::atomic<int> g_pending{-1};
std::atomic<int64_t> g_monitorUntil{0};
std::atomic<uint64_t> g_monitorEpoch{0};

// Native playback keeps its decoder and sink when the observer changes.
void SetNativeMode(int mode)
{
  const auto serial = g_state.serial;
  g_state = {};
  g_state.serial = serial;
  g_state.active = g_state.requested = mode;
  g_state.generation = ++g_generation;
  g_monitorEpoch.store(mode == MONITOR ? g_generation : 0);
}
int64_t Now()
{
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}
}

void PumpDiagnostics(bool final)
{
#if ORENDER_ABI_MINOR >= 15
  // The renderer log is process-wide. The playback worker owns polling,
  // never the sink callback. Bound the work even during a warning storm.
  static std::mutex guard;
  static uint64_t cursor{};
  static int64_t next{};
  std::unique_lock lock(guard, std::try_to_lock);
  if (!lock || (!final && Now() < next))
    return;
  next = Now() + 1000;
  const auto& api = Library();
  if (!api.Compatible() || !api.read_log)
    return;
  for (int i = 0; i < (final ? 64 : 16); ++i)
  {
    char message[640]{};
    const int level = api.read_log(&cursor, message, sizeof(message));
    if (level <= 0)
      break;
    for (char& ch : message)
    {
      if (!ch)
        break;
      if (static_cast<unsigned char>(ch) < 32)
        ch = ' ';
    }
    const auto severity = level == 1 ? LOGERROR : level == 2 ? LOGWARNING :
                          level == 3 ? LOGINFO : LOGDEBUG;
    CLog::Log(severity, "CB1 Omniphony: {}", message);
  }
#endif
}

Signal GetSignal(uint64_t serial)
{
  Signal signal;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || !serial || player->PlaybackOpenSerial() != serial || !player->HasAudio())
    return {};
  const int track = player->GetAudioStream();
  if (track < 0)
    return {};
  AudioStreamInfo info;
  player->GetAudioStreamInfo(track, info);
  signal.rate = info.samplerate;
  signal.bits = info.bitspersample;
  signal.input = AE::SourceTitle(info.source);
  if (signal.input.empty())
    signal.input = info.codecName;
  signal.switchable = (player->IsPlayingVideo() || MusicSerial() == serial) && !player->IsInMenu() && player->CanSeek();
  AE::SinkInfo sink;
  auto* engine = CServiceBroker::GetActiveAE();
  if (engine && engine->GetCurrentSinkInfo(sink) &&
      player->IsPassthrough() == (sink.mode == AE::SinkMode::Passthrough))
  {
    const auto& format = sink.format;
    signal.passthrough = sink.mode == AE::SinkMode::Passthrough;
    signal.stereoMix = sink.mode == AE::SinkMode::PCM && format.m_channelLayout.Count()==2;
    if (sink.mode == AE::SinkMode::PCM)
      signal.output = "PCM " + AE::FormatChannels(CAEUtil::GetAVChannelLayout(format.m_channelLayout),
                                                  format.m_channelLayout.Count());
    else if (sink.mode == AE::SinkMode::Passthrough)
      signal.output = AE::PassthroughTitle(info.source, format);
    else
      signal.output = AE::SinkCodec(format);
  }
  if (player->PlaybackOpenSerial() != serial || player->GetAudioStream() != track)
    return {};
  signal.centre = player->GetVideoSettings().m_CenterMixLevel;
  return signal;
}

std::string SpeakerDevice(int channels)
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto layout = settings->GetInt(CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  if (!((layout == AE_CH_LAYOUT_2_0 && channels == 2) ||
        (layout == AE_CH_LAYOUT_2_1 && channels == 3) ||
        (layout == AE_CH_LAYOUT_5_1 && channels == 6) ||
        (layout == AE_CH_LAYOUT_7_1 && channels == 8)))
    return {};
  auto* engine = CServiceBroker::GetActiveAE();
  AE::SinkInfo sink;
  if (!engine || !engine->GetCurrentSinkInfo(sink) || sink.mode != AE::SinkMode::PCM ||
      sink.device.empty() || sink.device == "Default")
    return {};
  const auto& map = sink.format.m_channelLayout;
  if (map.Count() != static_cast<unsigned>(channels) &&
      !(channels == 3 && map.Count() == 4 && map.HasChannel(AE_CH_FC)))
    return {};
  if (channels <= 3)
    return map.HasChannel(AE_CH_FL) && map.HasChannel(AE_CH_FR) &&
           (channels == 2 || map.HasChannel(AE_CH_LFE)) ? sink.device : std::string{};
  for (auto channel : {AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE})
    if (!map.HasChannel(channel))
      return {};
  const bool side = map.HasChannel(AE_CH_SL) && map.HasChannel(AE_CH_SR);
  const bool rear = map.HasChannel(AE_CH_BL) && map.HasChannel(AE_CH_BR);
  if (channels == 6 ? !(side || rear) : !(side && rear))
    return {};
  return sink.device;
}

int DefaultMode(bool music)
{
  const int mode = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(music ? MUSIC_SETTING : SETTING);
  return mode >= KODI_AUDIO && mode <= MONITOR ? mode : KODI_AUDIO;
}

bool SaveDefault(int mode, bool music)
{
  const auto key = music ? MUSIC_SETTING : SETTING;
  if (Busy() || mode < 0 || mode > MONITOR || (mode != 0 && !Library().Compatible()))
    return false;
  auto s = CServiceBroker::GetSettingsComponent()->GetSettings();
  const int old = s->GetInt(key);
  if (!s->SetInt(key, mode))
    return false;
  if (!s->Save())
  {
    s->SetInt(key, old);
    CLog::Log(LOGERROR, "CB1 Omniphony: failed to save audio default");
    return false;
  }
  CLog::Log(LOGINFO, "CB1 Omniphony: saved audio default {}", mode);
  return true;
}

bool Choose(int mode, uint64_t serial)
{
  const auto app = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (mode < 0 || mode > MONITOR || !app || !serial || app->PlaybackOpenSerial() != serial ||
      (!app->IsPlayingVideo() && serial != MusicSerial()) || !app->HasAudio() || app->IsInMenu() || !app->CanSeek() ||
      (mode != 0 && !Library().Compatible()))
    return false;
  std::lock_guard lock(g_mutex);
  if (serial != g_state.serial)
    return false;
  if (serial != MusicSerial() && g_pending.load() < 0 && Native(mode) && Native(g_state.active) &&
      g_state.active == g_state.requested && g_state.generation)
  {
    if (mode != g_state.active)
      SetNativeMode(mode);
    return true;
  }
  g_pending.store(mode);
  return true;
}

uint64_t MusicSerial()
{
  return g_musicSerial.load();
}

uint64_t BeginMusic()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const auto serial = player ? player->PlaybackOpenSerial() : 0;
  if (!serial)
    return 0;
  const int selected = DefaultMode(true);
  std::lock_guard lock(g_mutex);
  ++g_track;
  g_state = {};
  g_state.serial = serial;
  g_state.requested = selected;
  g_musicSerial.store(serial);
  g_pending.store(-1);
  g_monitorEpoch.store(0);
  return serial;
}

uint64_t MusicTrack(uint64_t serial, int requested, int active, std::string reason)
{
  std::lock_guard lock(g_mutex);
  if (!serial || serial != MusicSerial() || g_state.serial != serial)
    return 0;
  g_state = {};
  g_state.serial = serial;
  g_state.requested = requested;
  g_state.active = active;
  g_state.reason = std::move(reason);
  g_state.generation = ++g_generation;
  g_monitorEpoch.store(active == MONITOR ? g_generation : 0);
  return ++g_track;
}

void Begin(uint64_t serial)
{
  const int selected = DefaultMode();
  std::lock_guard lock(g_mutex);
  if (serial && g_state.serial == serial)
    return;
  g_musicSerial.store(0);
  ++g_track;
  g_state = {};
  g_state.serial = serial;
  g_state.requested = selected;
  g_monitorEpoch.store(0);
  g_pending.store(-1);
}

void End(uint64_t serial)
{
  std::lock_guard lock(g_mutex);
  if (g_state.serial == serial)
  {
    g_musicSerial.store(0);
    ++g_track;
    g_state = {};
    g_pending.store(-1);
    g_monitorUntil.store(0);
    g_monitorEpoch.store(0);
  }
}

bool Busy()
{
  std::lock_guard lock(g_mutex);
  return g_pending.load() >= 0 ||
         (g_state.generation && g_state.active != g_state.requested && g_state.reason.empty());
}

bool HasChange()
{
  return g_pending.load() >= 0;
}

int PeekChange(uint64_t serial)
{
  std::lock_guard lock(g_mutex);
  if (!serial || serial != g_state.serial)
    return -1;
  const int mode = g_pending.load();
  if (mode == g_state.requested && mode == g_state.active)
    g_pending.store(-1);
  return g_pending.load();
}

int TakeChange(uint64_t serial)
{
  if (g_pending.load() < 0)
    return -1;
  std::lock_guard lock(g_mutex);
  if (!serial || serial != g_state.serial)
    return -1;
  const int mode = g_pending.exchange(-1);
  return mode == g_state.requested && mode == g_state.active ? -1 : mode;
}

bool ApplyChange(uint64_t serial, int mode)
{
  std::lock_guard lock(g_mutex);
  if (!serial || serial != g_state.serial || mode < KODI_AUDIO || mode > MONITOR)
    return false;
  g_state.requested = mode;
  if (g_state.active == MONITOR)
    g_monitorEpoch.store(mode == MONITOR ? g_state.generation : 0);
  return true;
}

int Requested()
{
  std::lock_guard lock(g_mutex);
  return g_state.requested;
}

Snapshot Read(bool monitor)
{
  std::unique_lock lock(g_mutex);
  if (monitor)
  {
    const auto now = Now();
    if (g_monitorUntil.exchange(now + 1500) <= now && g_state.active == MONITOR &&
        g_state.requested == MONITOR)
      SetNativeMode(MONITOR);
  }
  if (!monitor || g_state.active != MONITOR || g_state.referenceMix || g_state.room ||
      (g_state.channels != 6 && g_state.channels != 8))
    return g_state;

  // Fetch the physical room once per PCM output, never in the AudioEngine callback.
  auto scene = g_state;
  lock.unlock();
  const auto base = CSpecialProtocol::TranslatePath("special://profile/");
  auto room = TUNING::PhysicalLayout(TUNING::Load(base, scene.channels), scene.channels);
  if (room && scene.channels == 6 &&
      std::find(scene.labels.begin(), scene.labels.begin() + 6, 14) != scene.labels.begin() + 6)
    for (auto& s : room->speakers)
      if (s.label == 4 || s.label == 5)
        s.label += 10;
  scene.room = std::move(room);
  lock.lock();
  if (g_state.generation == scene.generation && g_state.channels == scene.channels &&
      g_state.labels == scene.labels && !g_state.referenceMix)
    g_state.room = scene.room;
  return g_state;
}

bool Monitoring()
{
  return Now() < g_monitorUntil.load();
}

uint64_t MonitorEpoch()
{
  const auto epoch = g_monitorEpoch.load();
  return epoch && Monitoring() ? epoch : 0;
}

void ResetMonitor()
{
  if (g_monitorEpoch.load())
  {
    std::lock_guard lock(g_mutex);
    if (g_state.active == MONITOR && g_state.requested == MONITOR)
      SetNativeMode(MONITOR);
  }
}

void PublishMonitor(const Snapshot& frame)
{
  std::unique_lock lock(g_mutex, std::try_to_lock);
  if (!lock || !frame.generation || frame.generation != MonitorEpoch())
    return;
  const auto serial = g_state.serial;
  const auto sequence = g_state.sequence;
  const auto room = !frame.referenceMix && !g_state.referenceMix &&
      frame.channels == g_state.channels && frame.labels == g_state.labels ? g_state.room : frame.room;
  g_state = frame;
  g_state.room = room;
  g_state.serial = serial;
  g_state.active = g_state.requested = MONITOR;
  g_state.sequence = sequence + 1;
}

int TrackingState(uint64_t serial, uint64_t generation)
{
  std::lock_guard lock(g_mutex);
  if (g_state.active == BINAURAL && serial && serial == g_state.serial &&
      generation == g_state.generation)
  {
    if (g_trackerUnavailable)
      return -1;
#if ORENDER_ABI_MINOR >= 17
    if (const auto tracker = g_tracking.lock())
      return Library().tracking_state(tracker.get());
#endif
  }
  return 0;
}

bool Recenter(uint64_t serial, uint64_t generation)
{
#if ORENDER_ABI_MINOR >= 17
  std::lock_guard lock(g_mutex);
  if (!g_trackerUnavailable && g_state.active == BINAURAL && g_state.requested == BINAURAL &&
      serial && serial == g_state.serial && generation == g_state.generation &&
      g_pending.load() < 0)
    if (const auto tracker = g_tracking.lock())
      return Library().tracking_recenter(tracker.get()) == 1;
#endif
  return false;
}

void QueueGain(int route, const GainSettings& gain)
{
  std::lock_guard lock(g_mutex);
  if (!g_state.active || g_state.route != route || gain.revision <= g_state.gain.revision ||
      (g_gainTrack.load() == g_track && gain.revision <= g_gain.revision))
    return;
  g_gain = gain;
  g_route = route;
  g_gainTrack.store(g_track);
}

bool PendingGain(uint64_t track, int route, GainSettings& gain)
{
  if (!track || g_gainTrack.load(std::memory_order_relaxed) != track)
    return false;
  std::unique_lock lock(g_mutex, std::try_to_lock);
  if (!lock || g_gainTrack.load() != track || track != g_track || route != g_route)
    return false;
  gain = g_gain;
  g_gainTrack.store(0);
  return true;
}

uint64_t OpenTrack(int mode, std::string reason, const Tracker& tracker, bool unavailable)
{
  std::lock_guard lock(g_mutex);
  const uint64_t serial = g_state.serial;
  const int requested = g_state.requested;
  g_state = {};
  g_state.serial = serial;
  g_state.requested = requested;
  g_state.generation = ++g_generation;
  g_lastSegment = 0;
  if (mode == KODI_AUDIO && requested == MONITOR && reason.empty())
    mode = MONITOR;
  g_monitorEpoch.store(mode == MONITOR ? g_generation : 0);
  g_state.active = mode;
  g_tracking = tracker;
  g_trackerUnavailable = unavailable;
  g_state.reason = std::move(reason);
  return ++g_track;
}

void Fallback(uint64_t track, std::string reason)
{
  std::lock_guard lock(g_mutex);
  if (track != g_track)
    return;
  g_monitorEpoch.store(0);
  const auto serial = g_state.serial;
  const int requested = g_state.requested;
  g_state = {};
  g_state.serial = serial;
  g_state.requested = requested;
  g_state.reason = std::move(reason);
  g_state.generation = ++g_generation;
}

void Publish(uint64_t track, const Snapshot& frame)
{
  std::unique_lock lock(g_mutex, std::try_to_lock);
  if (!lock || track != g_track)
    return;
  const auto serial = g_state.serial;
  const auto requested = g_state.requested;
  g_state = frame;
  if (g_lastSegment != frame.generation)
  {
    g_lastSegment = frame.generation;
    ++g_generation;
  }
  g_state.generation = g_generation;
  g_state.serial = serial;
  g_state.requested = requested;
}
}
#endif
