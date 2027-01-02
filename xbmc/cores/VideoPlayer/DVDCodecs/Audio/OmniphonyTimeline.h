/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>

namespace KODI::AUDIO::OMNIPHONY
{
// A decoder may hold a packet (JOC) or emit several per call. Follow the
// input clock, but let a timestamp gap reach the corresponding output block
// only after the buffered samples before it have played. Units are us.
class Timeline
{
public:
  void Observe(double pts, double duration, double consumed)
  {
    if (std::isfinite(pts))
    {
      if (!m_anchor)
        m_anchor = pts - (m_known ? m_elapsed : consumed);
      else if (m_expected && std::abs(pts - *m_expected) > 2000.)
        m_gaps.push_back({m_known ? m_elapsed : consumed, pts - *m_expected});
      m_expected = pts;
    }
    if (duration > 0 && std::isfinite(duration))
    {
      m_elapsed += duration;
      if (m_expected)
        *m_expected += duration;
    }
    else
    {
      m_known = false;
      m_expected.reset();
    }
  }

  // DTS core decodes synchronously. Compare against the decoded sample clock
  // so sub-threshold Matroska rounding cannot accumulate across packets.
  void ObserveDTSCore(double pts, double consumed)
  {
    if (!std::isfinite(pts))
      return;
    const double origin = pts - consumed;
    if (!m_anchor)
      m_anchor = origin;
    else if (m_dtsOrigin && std::abs(origin - *m_dtsOrigin) > 2000.)
      m_gaps.push_back({consumed, origin - *m_dtsOrigin});
    else
      return;
    m_dtsOrigin = origin;
  }

  // Split a delayed block at the input boundary, within half a sample.
  size_t Limit(uint64_t sample, size_t frames, unsigned rate) const
  {
    if (m_gaps.empty())
      return frames;
    const auto boundary = static_cast<uint64_t>(std::llround(m_gaps.front().first * rate / 1e6));
    return boundary <= sample ? frames : std::min(frames, size_t(boundary-sample));
  }

  double At(double position, double missing, double halfSample = 0.)
  {
    if (!m_anchor)
      return missing;
    while (!m_gaps.empty() && m_gaps.front().first <= position + halfSample)
    {
      *m_anchor += m_gaps.front().second;
      m_gaps.pop_front();
    }
    return *m_anchor + position;
  }

private:
  std::optional<double> m_anchor, m_expected, m_dtsOrigin;
  std::deque<std::pair<double, double>> m_gaps;
  double m_elapsed{};
  bool m_known{true};
};
}
