/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace KODI::AUDIO::OMNIPHONY
{
// Combine PCM energy over all samples and preserve even a very short
// peak. Never associate one object's peak with another object or pose.
template<class Frame>
void MergePeaks(Frame& kept, const Frame& next, uint64_t previous, uint32_t samples)
{
  const double energy = double(kept.rms) * double(kept.rms) * previous +
                        double(next.rms) * double(next.rms) * samples;
  kept.rms = static_cast<float>(std::sqrt(energy / (previous + samples)));
  for (size_t i = 0; i < kept.levels.size(); ++i)
    kept.levels[i] = std::max(kept.levels[i], next.levels[i]);
  const auto audible = [](const auto& object)
  {
    return !object.muted && object.peak > .00001f && object.gain_db > -128.f;
  };
  kept.audible = 0;
  for (uint32_t i = 0; i < std::min(kept.count, next.count); ++i)
  {
    auto& object = kept.objects[i];
    const auto& candidate = next.objects[i];
    if (object.id != candidate.id)
      continue;
    // A larger pre-mute signal must not hide a short audible transient.
    if (audible(candidate) != audible(object) ? audible(candidate) : candidate.peak > object.peak)
      object = candidate;
  }
  for (uint32_t i = 0; i < kept.count; ++i)
  {
    const auto& object = kept.objects[i];
    if (audible(object))
      ++kept.audible;
  }
}

// The sink already knows how much PCM is still queued. Advance only on
// accepted frames so pause, buffering and playback speed need no wall clock.
template<class Frame>
class MeterQueue
{
public:
  void Clear()
  {
    m_first = 0;
    m_count = 0;
    m_received = 0;
  }

  bool Empty() const { return m_count == 0; }

  using Accumulate = void (*)(Frame&, const Frame&, uint64_t, uint32_t);
  const Frame* Submit(const Frame& frame, uint32_t samples, uint32_t rate, double delay,
                      Accumulate accumulate = nullptr)
  {
    if (!rate || !samples || !std::isfinite(delay) || delay < 0 || delay > 1)
    {
      Clear();
      return nullptr;
    }

    // Sub-millisecond decoder packets would otherwise evict the entire
    // presentation window. Retain at most one snapshot per 10 ms bucket.
    const auto bucket = m_received / std::max<uint32_t>(rate / 100, 1);
    if (!m_count || At(m_count - 1).bucket != bucket)
    {
      if (m_count == m_pending.size())
        Pop();
      At(m_count++) = {bucket, m_received, frame};
    }
    else if (accumulate)
    {
      Block& existing = At(m_count - 1);
      accumulate(existing.frame, frame, m_received - existing.sample, samples);
    }
    m_received += samples;
    return Advance(rate, delay);
  }

  const Frame* Advance(uint32_t rate, double delay)
  {
    if (!rate || !std::isfinite(delay) || delay < 0 || delay > 1)
    {
      Clear();
      return nullptr;
    }
    const auto queued = static_cast<uint64_t>(std::llround(delay * rate));
    if (queued > m_received)
      return nullptr;

    const auto played = m_received - queued;
    const Frame* latest = nullptr;
    while (m_count && At(0).sample <= played)
    {
      latest = &At(0).frame;
      Pop();
    }
    return latest;
  }

private:
  struct Block
  {
    uint64_t bucket;
    uint64_t sample;
    Frame frame;
  };
  Block& At(size_t i) { return m_pending[(m_first + i) % m_pending.size()]; }
  void Pop()
  {
    m_first = (m_first + 1) % m_pending.size();
    --m_count;
  }
  std::array<Block, 128> m_pending;
  size_t m_first{}, m_count{};
  uint64_t m_received{};
};
}
