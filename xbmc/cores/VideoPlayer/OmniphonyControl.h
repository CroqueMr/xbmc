/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "DVDCodecs/Audio/OmniphonyRuntime.h"
#ifdef CB1_HAS_OMNIPHONY
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>

namespace KODI::AUDIO::OMNIPHONY
{
constexpr auto SETTING = "audiooutput.omniphony";
enum Mode : int { KODI_AUDIO, SPEAKERS, BINAURAL };
struct Snapshot
{
  uint64_t serial{}, generation{}, sequence{}, correction{};
  float rms{};
  int requested{}, active{};
  bool virtualSpeakers{};
  uint32_t rate{}, latency{}, channels{}, count{}, audible{};
  std::array<OrenderObject,128> objects{};
  std::array<float, 8> levels{};
  std::array<uint8_t, 8> labels{};
  std::string reason;
};
struct Signal
{
  std::string input, output;
  bool switchable{};
};
Signal GetSignal(uint64_t serial);
int DefaultMode();
std::string SpeakerDevice(int channels);
bool SaveDefault(int mode);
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
void Publish(uint64_t track, const Snapshot& frame);
}
#endif
