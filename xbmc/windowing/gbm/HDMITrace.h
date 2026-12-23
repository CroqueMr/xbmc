// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace KODI::WINDOWING::GBM
{
class CDRMUtils;
enum class GuiOutputFormat;

// One sequence per playback, independent of seeks, mode changes and retries.
class CHDMITrace
{
public:
  enum class Phase { None, Before, Video, Stop, Home1, Home5, Timeout, Hotplug, Audio, Settled };

  void Presented() { m_presented = true; }
  void Report(CDRMUtils* drm, Phase phase, uint64_t now, GuiOutputFormat menu,
              GuiOutputFormat requested) noexcept;
  bool Stopping() const { return m_phase == Phase::Stop || m_phase == Phase::Home1; }
  bool Pending(uint64_t playback) const
  {
    return playback != m_generation || (m_phase == Phase::Before && m_presented) || Stopping();
  }

  Phase Poll(uint64_t playback, uint64_t now, bool home)
  {
    if (playback && playback != m_generation)
    {
      *this = {};
      m_generation = playback;
      return m_phase = Phase::Before;
    }
    if (m_phase == Phase::Before && playback && m_presented)
      return m_phase = Phase::Video;
    if (playback || !m_generation)
      return Phase::None;
    if (!Stopping())
    {
      m_stop = now;
      return m_phase = Phase::Stop;
    }

    if (!home)
    {
      m_home = 0;
      return now - m_stop >= 5000 ? Phase::Timeout : Phase::None;
    }
    if (!m_home)
      m_home = now;
    if (now - m_home >= 5000)
      return Phase::Home5;
    if (now - m_home >= 1000 && m_phase == Phase::Stop)
      return m_phase = Phase::Home1;
    return Phase::None;
  }

  uint64_t Elapsed(uint64_t now) const { return m_home ? now - m_home : now - m_stop; }

private:
  Phase m_phase{Phase::None};
  uint64_t m_generation{};
  uint64_t m_stop{};
  uint64_t m_home{};
  bool m_presented{};
  uint32_t m_connector{};
  uint64_t m_edid{};
};
} // namespace KODI::WINDOWING::GBM
