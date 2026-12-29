/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "AEAudioFormat.h"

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
  // Playback cancels calibration. Allow its in-flight NEWSTREAM (10 s)
  // and FLUSHSTREAM / FREESTREAM (1 s each) to release the device.
  return available.wait_for(guard, std::chrono::seconds(13), [] { return !reserved; });
}

// Only the fully negotiated endpoint may receive measurement audio.
// A sink can wake independently of the AudioEngine statistics snapshot.
struct Endpoint
{
  std::string device;
  AEAudioFormat format;
  uint64_t generation{};
};
inline Endpoint bound;

inline void Arm(const std::string& device,const AEAudioFormat& format,uint64_t generation)
{
  std::lock_guard guard(lock);
  bound={device,format,generation};
  running=true;
}

inline bool Accepts(const std::string& device,const AEAudioFormat& format)
{
  if (!running)
    return true;
  std::lock_guard guard(lock);
  return !running || (bound.generation==epoch && device==bound.device &&
                      format.m_sampleRate==bound.format.m_sampleRate &&
                      format.m_dataFormat==bound.format.m_dataFormat &&
                      format.m_channelLayout==bound.format.m_channelLayout);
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
