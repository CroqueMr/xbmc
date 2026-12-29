/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace KODI::AUDIO::OMNIPHONY
{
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

  const Frame* Submit(const Frame& frame, uint32_t samples, uint32_t rate, double delay)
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
    m_received += samples;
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
