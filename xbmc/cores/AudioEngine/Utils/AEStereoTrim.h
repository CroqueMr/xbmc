/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>

// Owned by one stream. Only the mix thread touches the delay lines.
class CAEStereoTrim
{
public:
  struct Channel
  {
    float gain{1}, delayMs{};
    std::atomic<float> peak{};
  };
  std::array<Channel,2> channel;
  std::atomic<float> rms{};
  std::atomic<unsigned> blocks{};

  void Reset()
  {
    m_rate = 0;
    blocks = 0;
    rms = 0;
    for (auto& ch : channel)
      ch.peak = 0;
  }

  void Apply(float* left, float* right, unsigned stride, unsigned count, unsigned rate)
  {
    if (!count || !rate || rate > 192000)
      return;
    if (m_rate != rate)
    {
      m_rate = rate;
      m_index = {};
      m_filled = {};
    }
    double energy = 0;
    for (size_t i = 0; i < channel.size(); ++i)
    {
      const auto& ch = channel[i];
      const unsigned delay = std::min<unsigned>(m_buffer[i].size(), std::lround(ch.delayMs * rate / 1000));
      float peak = 0;
      float* samples = i ? right : left;
      for (unsigned j = 0; j < count; ++j)
      {
        float sample = samples[j * stride] * ch.gain;
        if (delay)
        {
          auto& index = m_index[i];
          const float previous = m_filled[i] < delay ? 0.f : m_buffer[i][index];
          m_buffer[i][index] = sample;
          if (m_filled[i] < delay)
            ++m_filled[i];
          if (++index == delay)
            index = 0;
          sample = previous;
        }
        samples[j * stride] = sample;
        peak = std::max(peak, std::abs(sample));
        energy += double(sample) * double(sample);
      }
      channel[i].peak.store(peak, std::memory_order_relaxed);
    }
    rms.store(std::sqrt(energy / (2. * count)), std::memory_order_relaxed);
    blocks.fetch_add(1, std::memory_order_release);
  }

private:
  std::array<std::array<float,9600>,2> m_buffer; // 50 ms at 192 kHz
  std::array<unsigned,2> m_index{}, m_filled{};
  unsigned m_rate{};
};
