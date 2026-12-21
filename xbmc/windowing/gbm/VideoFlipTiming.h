/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <bitset>
#include <cstdint>

namespace KODI::WINDOWING::GBM
{
// The ordinary EGL loop waits for the previous KMS flip before queuing the
// next one. Its fence therefore measures the cost of the previous picture.
class CVideoFlipTiming
{
public:
  void Reset() { *this = {}; }

  void Submitted(uint64_t period, bool queued, uint64_t completed, double pts,
                 uint64_t stream, int scaler)
  {
    if (!queued || !m_queued || period != m_period || stream != m_stream || scaler != m_scaler ||
        pts < m_pts || pts - m_pts >= 250000 || completed <= m_completed ||
        (m_completed && completed - m_completed > 4 * period))
    {
      Reset();
      completed = 0;
    }

    if (m_completed && m_fresh)
    {
      // Longer stalls must not teach the scheduler to skip ahead after recovery.
      const auto ticks = (completed - m_completed + period / 2) / period;
      (m_extraRefresh <<= 1).set(0, ticks == 2);
      (m_onTime <<= 1).set(0, ticks == 1);
    }
    m_fresh = !m_period || pts != m_pts;
    (m_repeats <<= 1).set(0, !m_fresh);
    m_pts = pts;
    m_period = period;
    m_stream = stream;
    m_scaler = scaler;
    m_completed = queued ? completed : 0;
    m_queued = queued;
  }

  float EstimateMs(uint64_t period, uint64_t now) const
  {
    if (!period || period != m_period)
      return -1.0f;
    if (!m_queued)
      return period / 1e6;
    if (!m_completed ||
        std::max(now, m_completed) - std::min(now, m_completed) >= period)
      return 2 * period / 1e6;

    // One flip is pending. Repeating an already scaled picture takes one
    // refresh. Predict the next new picture before Kodi decides to pick it.
    const bool slow = m_extraRefresh.count() >= 6;
    // Without regular repeats the queue is saturated. Adding two slots
    // of lead at once can skip the next picture while catching up.
    const bool spare = m_repeats.count() >= 2;
    const bool extra = slow || (m_extraRefresh.any() && m_onTime.none());
    const int ticks = 2 + extra + (slow && m_fresh && spare);
    // Kodi already aligns the clock phase for matched refresh rates.
    return ticks * period / 1e6;
  }

private:
  std::bitset<8> m_extraRefresh;
  std::bitset<8> m_onTime;
  std::bitset<8> m_repeats;
  uint64_t m_completed{};
  uint64_t m_period{};
  uint64_t m_stream{};
  int m_scaler{};
  double m_pts{};
  bool m_queued{};
  bool m_fresh{};
};
} // namespace KODI::WINDOWING::GBM
