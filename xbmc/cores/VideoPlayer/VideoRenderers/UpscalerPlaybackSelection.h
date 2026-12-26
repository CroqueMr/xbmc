/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>

namespace KODI::VIDEO::UPSCALER
{
enum class Rule { Same, Resolution, FrameRate, Folder };

struct Policy
{
  Rule rule{Rule::Same};
  int fallback{-1};
  std::optional<int> lower;
  std::optional<int> upper;
};

class OutputCadence
{
public:
  void Reset()
  {
    m_previous.reset();
    m_previousDropRequested = false;
    ResetWindow();
  }

  std::optional<bool> Observe(double ptsSeconds, bool doubleRate, bool dropRequested = false)
  {
    const double interval = ptsSeconds - m_previous.value_or(ptsSeconds);
    const bool mayHaveDropped = dropRequested || m_previousDropRequested;
    m_previous = ptsSeconds;
    m_previousDropRequested = dropRequested;
    if (!(interval >= 1.0 / 240 && interval <= 0.2) || doubleRate != m_doubleRate ||
        (m_samples && std::abs(interval - m_elapsed / m_samples) > 0.0025))
    {
      m_doubleRate = doubleRate;
      ResetWindow();
      return std::nullopt;
    }

    m_elapsed += interval;
    m_windowMayHaveDropped |= mayHaveDropped;
    // A 30 fps stream at a 1 ms timebase has 33, 33 and 34 ms intervals.
    constexpr int samples = 9;
    if (++m_samples < samples)
      return std::nullopt;

    // Allow one microsecond of rounding across the full window at exactly 30 fps.
    const bool above30 = m_elapsed + 1e-6 < samples * (doubleRate ? 2.0 : 1.0) / 30;
    // A missing second field can look exactly like a switch to progressive video.
    const bool trustCadence = above30 || !m_windowMayHaveDropped;
    ResetWindow();
    if (!trustCadence || m_above30 == above30)
      return std::nullopt;
    m_above30 = above30;
    return above30;
  }

private:
  void ResetWindow()
  {
    m_samples = 0;
    m_elapsed = 0;
    m_windowMayHaveDropped = false;
  }

  std::optional<double> m_previous;
  std::optional<bool> m_above30;
  double m_elapsed{};
  int m_samples{};
  bool m_doubleRate{};
  bool m_previousDropRequested{};
  bool m_windowMayHaveDropped{};
};

// VideoPlayer publishes one policy before opening the stream. Renderers don't take its lock.
class PlaybackSelection
{
public:
  uint64_t BeginPolicy(const Policy& policy)
  {
    std::lock_guard lock(m_mutex);
    m_method.store(INHERIT, std::memory_order_relaxed);
    m_fallback.store(policy.fallback, std::memory_order_relaxed);
    m_lower.store(policy.lower.value_or(INHERIT), std::memory_order_relaxed);
    m_upper.store(policy.upper.value_or(INHERIT), std::memory_order_relaxed);
    m_cadence.store(Cadence::Unknown, std::memory_order_relaxed);
    m_rule.store(policy.rule, std::memory_order_release);
    m_token = ++m_generation;
    return m_token;
  }

  void End(uint64_t token)
  {
    std::lock_guard lock(m_mutex);
    if (token && token == m_token)
    {
      m_method.store(INHERIT, std::memory_order_relaxed);
      m_fallback.store(-1, std::memory_order_relaxed);
      m_rule.store(Rule::Same, std::memory_order_release);
      m_token = 0;
    }
  }

  bool SetSourceRate(uint64_t token, int rate, int scale, bool doubleRate = false)
  {
    const int64_t effectiveRate = doubleRate ? 2LL * rate : rate;
    const auto cadence = rate <= 0 || scale <= 0 ? Cadence::Unknown :
        effectiveRate > 30LL * scale ? Cadence::Above30 : Cadence::AtMost30;
    return SetCadence(token, cadence);
  }

  void SetOutputCadence(uint64_t token, bool above30)
  {
    SetCadence(token, above30 ? Cadence::Above30 : Cadence::AtMost30);
  }

  uint64_t Token() const
  {
    std::lock_guard lock(m_mutex);
    return m_token;
  }
  bool Set(uint64_t token, int method)
  {
    std::lock_guard lock(m_mutex);
    if (!token || token != m_token || method < -1)
      return false;
    m_method.store(method, std::memory_order_relaxed);
    return true;
  }
  std::optional<int> Preferred(bool atLeast1080p) const
  {
    if (HasOverride())
      return std::nullopt;
    const auto rule = m_rule.load(std::memory_order_acquire);
    bool upper = false;
    switch (rule)
    {
      case Rule::Same:
        return std::nullopt;
      case Rule::Resolution:
        upper = atLeast1080p;
        break;
      case Rule::FrameRate:
      {
        const auto cadence = m_cadence.load(std::memory_order_relaxed);
        if (cadence == Cadence::Unknown)
          return std::nullopt;
        upper = cadence == Cadence::Above30;
        break;
      }
      case Rule::Folder:
        break;
    }
    const int method = (upper ? m_upper : m_lower).load(std::memory_order_relaxed);
    return method == INHERIT ? std::nullopt : std::optional{method};
  }

  bool HasOverride() const { return m_method.load(std::memory_order_relaxed) != INHERIT; }

  int Fallback() const
  {
    const int method = m_method.load(std::memory_order_relaxed);
    return method == INHERIT ? m_fallback.load(std::memory_order_relaxed) : method;
  }

private:
  enum class Cadence { Unknown, AtMost30, Above30 };

  bool SetCadence(uint64_t token, Cadence cadence)
  {
    std::lock_guard lock(m_mutex);
    if (!token || token != m_token)
      return false;
    m_cadence.store(cadence, std::memory_order_relaxed);
    return true;
  }

  static constexpr int INHERIT = -2;
  mutable std::mutex m_mutex;
  std::atomic<int> m_method{INHERIT};
  std::atomic<Rule> m_rule{Rule::Same};
  std::atomic<int> m_fallback{-1};
  std::atomic<int> m_lower{INHERIT};
  std::atomic<int> m_upper{INHERIT};
  std::atomic<Cadence> m_cadence{Cadence::Unknown};
  uint64_t m_generation{};
  uint64_t m_token{};
};
} // namespace KODI::VIDEO::UPSCALER
