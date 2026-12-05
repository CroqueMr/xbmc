/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <atomic>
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

  bool SetSourceRate(uint64_t token, int rate, int scale)
  {
    std::lock_guard lock(m_mutex);
    if (!token || token != m_token)
      return false;
    const auto cadence = rate <= 0 || scale <= 0 ? Cadence::Unknown :
        rate > 30LL * scale ? Cadence::Above30 : Cadence::AtMost30;
    m_cadence.store(cadence, std::memory_order_relaxed);
    return true;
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
    if (m_method.load(std::memory_order_relaxed) != INHERIT)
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

  int Fallback() const
  {
    const int method = m_method.load(std::memory_order_relaxed);
    return method == INHERIT ? m_fallback.load(std::memory_order_relaxed) : method;
  }

private:
  enum class Cadence { Unknown, AtMost30, Above30 };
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
