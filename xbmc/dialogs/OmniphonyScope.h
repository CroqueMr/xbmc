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

inline constexpr std::array<uint32_t, 10> colours{
    0xff6acbff, 0xffcca2ff, 0xffffbc63, 0xff64efbc, 0xffff8c84,
    0xffffdb6e, 0xff4fe2ee, 0xff99a1ff, 0xffff9ddb, 0xffbeed82};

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
  uint64_t generation{}, sequence{};
  struct Point { unsigned time; float peak, rms; };
  std::deque<Point> points;

  void Update(const Snapshot& frame, unsigned time)
  {
    if (frame.generation != generation || frame.sequence < sequence || !frame.active)
      points.clear();
    if (frame.active && (frame.sequence != sequence || points.empty()))
    {
      points.push_back({time, *std::max_element(frame.levels.begin(), frame.levels.end()), frame.rms});
      while (time - points.front().time > 5000 || points.size() > 200)
        points.pop_front();
    }
    generation = frame.generation;
    sequence = frame.sequence;
  }
};
}
#endif
