/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace AE::Measurement
{
// Issuing a sweep is an exclusive, short-lived lease. A user or route
// change invalidates both an armed confirmation and any running sweep.
inline std::atomic<uint64_t> epoch{};
inline std::atomic<bool> reserved{};
inline std::atomic<bool> running{};
inline std::mutex lock;
inline std::condition_variable available;

inline void Invalidate()
{
  epoch.fetch_add(1);
}

inline bool YieldToPlayback()
{
  Invalidate();
  if (!reserved)
    return true;
  std::unique_lock guard(lock);
  return available.wait_for(guard, std::chrono::seconds(2), [] { return !reserved; });
}

struct Lease
{
  Lease() : held(!reserved.exchange(true)) {}
  Lease(const Lease&) = delete;
  ~Lease()
  {
    if (held)
    {
      std::lock_guard guard(lock);
      running = false;
      reserved = false;
      available.notify_all();
    }
  }
  const bool held;
};
}
