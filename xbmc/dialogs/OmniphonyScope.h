/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "cores/VideoPlayer/OmniphonyControl.h"

#ifdef CB1_HAS_OMNIPHONY
#include <cmath>
#include <deque>
#include <numbers>
#include <vector>

namespace KODI::AUDIO::OMNIPHONY
{
struct Position
{
  float x, y, z;
};

// The renderer rotates the room into head space. Display the inverse so
// the listener turns in the room while objects keep their ADM positions.
struct ListenerAxes
{
  Position right, front, up;
};

inline ListenerAxes ListenerOrientation(const std::array<float, 4>& head)
{
  const auto [w, x, y, z] = head;
  return {{1 - 2 * (y*y + z*z), 2 * (x*y - w*z), 2 * (x*z + w*y)},
          {2 * (x*y + w*z), 1 - 2 * (x*x + z*z), 2 * (y*z - w*x)},
          {2 * (x*z - w*y), 2 * (y*z + w*x), 1 - 2 * (x*x + y*y)}};
}

inline Snapshot ReadScope()
{
  auto scene = Read(true);
  // A centred pose is valid tracking too. Do not infer sensor state from its angles.
  const auto [w, x, y, z] = scene.head;
  const float norm = w * w + x * x + y * y + z * z;
  scene.headTracked = scene.active == BINAURAL && scene.gainValid &&
                      std::abs(norm - 1.f) < .001f &&
                      TrackingState(scene.serial, scene.generation) == 2;
  if (!scene.headTracked)
    scene.head = {1, 0, 0, 0};
  return scene;
}

inline Position Coordinates(const OrenderObject& object)
{
  if (!std::isfinite(object.x + object.y + object.z))
    return {};
  if (!object.polar)
    return {object.x, object.y, object.z};
  constexpr float degree = std::numbers::pi_v<float> / 180.f;
  const float horizontal = object.z * std::cos(object.y * degree);
  return {horizontal * std::sin(object.x * degree), horizontal * std::cos(object.x * degree),
          object.z * std::sin(object.y * degree)};
}

inline constexpr std::array<const char*, 16> channels{
    "L", "R", "C", "LFE", "SL", "SR", "TFL", "TFR", "", "", "TBL", "TBR", "Lw", "Rw", "BL", "BR"};

inline constexpr std::array<uint32_t, 8> colours{
    0xff69caff, 0xffd4afff, 0xffffbe71, 0xff69f4bd, 0xfffa908d, 0xfff1d371, 0xff60dfeb, 0xff99a8ff};

inline bool Audible(const OrenderObject& object)
{
  return object.muted == 0 && object.peak > .00001f && object.gain_db > -128.f;
}

inline float Level(float amp)
{
  return std::clamp(20.f * std::log10(std::max(.001f, amp)), -60.f, 0.f);
}

struct History
{
  struct Peak
  {
    unsigned time{};
    float value{};

    void Update(unsigned now, float sample)
    {
      if (sample >= value || now - time >= 500)
        *this = {now, sample};
    }
  };

  struct Trail
  {
    uint32_t id{};
    unsigned sampled{};
    Peak peak;
    std::array<Position, 48> path{};
    size_t size{};

    void Update(unsigned time, const OrenderObject& object)
    {
      if (!Audible(object))
      {
        size = 0;
        return;
      }
      if (!size || id != object.id)
      {
        id = object.id;
        peak = {};
        size = 0;
      }
      peak.Update(time, object.peak);
      if (!size || time - sampled >= 70)
      {
        if (size == path.size())
        {
          std::move(path.begin() + 1, path.end(), path.begin());
          --size;
        }
        path[size++] = Coordinates(object);
        sampled = time;
      }
    }
  };

  uint64_t generation{}, sequence{};
  uint32_t objectSlots{};
  struct Point { unsigned time; float peak, rms, mixPeak, mixRms; };
  std::deque<Point> points;
  std::array<Trail, std::tuple_size_v<decltype(Snapshot::objects)>> trails{};
  std::array<Peak, std::tuple_size_v<decltype(Snapshot::levels)>> peaks{};
  std::array<Peak, 2> mixPeaks{};

  void Update(const Snapshot& frame, unsigned time)
  {
    if (frame.generation != generation || frame.sequence < sequence || !frame.active)
    {
      points.clear();
      objectSlots = 0;
    }
    if (frame.active && (frame.sequence != sequence || points.empty()))
    {
      // Keep the room and meter grid still when objects fall silent.
      objectSlots = std::max(objectSlots, frame.count);
      if (points.empty() || time - points.back().time >= 300)
      {
        for (auto& trail : trails)
          trail.size = 0;
        peaks = {};
        mixPeaks = {};
      }
      for (size_t i = 0; i < frame.count; ++i)
        trails[i].Update(time, frame.objects[i]);
      for (size_t i = frame.count; i < trails.size(); ++i)
        trails[i].size = 0;
      for (size_t i = 0; i < frame.channels; ++i)
        peaks[i].Update(time, frame.levels[i]);
      const float peak = *std::max_element(frame.levels.begin(), frame.levels.end());
      const bool mix = frame.stereo && frame.stereo->blocks.load();
      float mixPeak = peak;
      if (mix)
      {
        mixPeak = 0;
        for (size_t i = 0; i < mixPeaks.size(); ++i)
        {
          const float level = frame.stereo->channel[i].peak.load();
          mixPeaks[i].Update(time, level);
          mixPeak = std::max(mixPeak, level);
        }
      }
      else
        mixPeaks = {};
      points.push_back({time, peak, frame.rms, mixPeak, mix ? frame.stereo->rms.load() : frame.rms});
      while (time - points.front().time > 10000 || points.size() > 400)
        points.pop_front();
    }
    generation = frame.generation;
    sequence = frame.sequence;
  }
};
}
#endif
