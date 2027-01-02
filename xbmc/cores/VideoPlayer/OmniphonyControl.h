/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "DVDCodecs/Audio/OmniphonyRuntime.h"
#ifdef CB1_HAS_OMNIPHONY
#include "cores/AudioEngine/Utils/AEStereoTrim.h"
#include "OmniphonyLayout.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>

namespace KODI::AUDIO::OMNIPHONY
{
constexpr auto SETTING = "audiooutput.omniphony";
enum Mode : int { KODI_AUDIO, SPEAKERS, BINAURAL, MONITOR };
constexpr bool Native(int mode) { return mode == KODI_AUDIO || mode == MONITOR; }
constexpr int ModeLabel(int mode) { return mode == MONITOR ? 44859 : 44802 + mode; }
struct GainSettings
{
  uint64_t revision{};
  float master{}, ceiling{-1};
  bool automatic{};
};
struct Snapshot
{
  uint64_t serial{}, generation{}, sequence{}, correction{};
  float rms{};
  std::shared_ptr<CAEStereoTrim> stereo;
  GainSettings gain;
  float effective{}, weight{};
  int route{}, clipChannel{-1}, dialnorm{INT32_MIN}, correctionDb{}, drc{};
  uint32_t clips{};
  bool dolby{}, gainValid{}, headTracked{}, referenceMix{};
  std::array<float,4> head{1,0,0,0};
  int requested{}, active{};
  bool brir{};
  uint32_t rate{}, latency{}, channels{}, count{}, audible{};
  std::array<OrenderObject,128> objects{};
  std::shared_ptr<const SceneLayout> room;
  std::array<float, SceneLayout::MAX_CHANNELS> levels{};
  std::array<uint8_t, SceneLayout::MAX_CHANNELS> labels{};
  std::string reason;
};
struct Signal
{
  std::string input, output;
  bool switchable{}, stereoMix{}, passthrough{};
  int centre{}, rate{}, bits{};
};
Signal GetSignal(uint64_t serial);
void QueueGain(int route, const GainSettings& gain);
bool PendingGain(uint64_t track, int route, GainSettings& gain);
constexpr auto MUSIC_SETTING = "audiooutput.omniphonymusic";
int DefaultMode(bool music = false);
uint64_t MusicSerial();
uint64_t BeginMusic();
uint64_t MusicTrack(uint64_t serial, int requested, int active, std::string reason);
std::string SpeakerDevice(int channels);
bool SaveDefault(int mode, bool music = false);
bool Choose(int mode, uint64_t serial);
void Begin(uint64_t serial);
void End(uint64_t serial);
void PumpDiagnostics(bool final = false);
bool HasChange();
bool Busy();
int PeekChange(uint64_t serial);
int TakeChange(uint64_t serial);
bool ApplyChange(uint64_t serial, int mode);
int Requested();
Snapshot Read(bool monitor = false);
uint64_t OpenTrack(int mode, std::string reason = {}, const Tracker& tracker = {},
                   bool unavailable = false);
int TrackingState(uint64_t serial, uint64_t generation);
bool Recenter(uint64_t serial, uint64_t generation);
void Fallback(uint64_t track, std::string reason);
bool Monitoring();
uint64_t MonitorEpoch();
void ResetMonitor();
void PublishMonitor(const Snapshot& frame);
void Publish(uint64_t track, const Snapshot& frame);
}
#endif
