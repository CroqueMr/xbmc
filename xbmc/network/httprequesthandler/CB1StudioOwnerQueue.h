/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace CB1::Studio
{
// Only one web command can wait for the native owner. A stopped HTTP service
// must never join a worker that is waiting indefinitely for the GUI thread.
class OwnerQueue
{
  using Json = nlohmann::json;
  struct Request
  {
    std::function<Json()> work;
    Json result;
    bool running{false};
    bool done{false};
    bool revoked{false};
  };

public:
  bool HasPending() const { return m_ready.load(std::memory_order_acquire); }

  void SetAccess(bool allowed)
  {
    std::lock_guard lock(m_mutex);
    m_allowed = allowed;
    if (!allowed && m_waiting)
    {
      ++m_accessEpoch;
      m_changed.notify_all();
    }
    if (!allowed && m_request)
    {
      if (m_request->running)
      {
        m_request->revoked = true;
        m_changed.notify_all();
      }
      else
        Finish(m_request, Error("studio-disabled"));
    }
  }

  Json Submit(std::function<Json()> work)
  {
    std::unique_lock lock(m_mutex);
    if (!m_allowed)
      return Error("studio-disabled");
    if (m_waiting || (m_request && m_request->revoked))
      return Error("owner-busy");
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    if (m_request)
    {
      // Give one competing client time for a GUI poll to finish. Only the
      // admitted request can run, and the original deadline still applies.
      const auto epoch = m_accessEpoch;
      m_waiting = true;
      m_changed.wait_for(lock, std::chrono::milliseconds(100),
                         [&] { return !m_request || epoch != m_accessEpoch; });
      m_waiting = false;
      if (epoch != m_accessEpoch)
        return Error("studio-disabled");
      if (m_request)
        return Error("owner-busy");
      if (std::chrono::steady_clock::now() >= deadline)
        return Error("owner-timeout");
    }
    auto request = std::make_shared<Request>();
    request->work = std::move(work);
    m_request = request;
    m_ready.store(true, std::memory_order_release);
    if (!m_changed.wait_until(lock, deadline, [&] { return request->done || request->revoked; }))
    {
      if (request->running)
        m_changed.wait(lock, [&] { return request->done || request->revoked; });
      else
        Finish(request, Error("owner-timeout"));
    }
    return request->revoked ? Error("studio-disabled") : request->result;
  }

  void Process()
  {
    if (!HasPending())
      return;
    std::unique_lock lock(m_mutex);
    if (!m_request || !m_allowed || m_request->running)
      return;
    auto request = m_request;
    m_ready.store(false, std::memory_order_release);
    request->running = true;
    lock.unlock();
    Json result;
    try
    {
      result = request->work();
    }
    catch (...)
    {
      result = Error("owner-command-failed");
    }
    lock.lock();
    Finish(request, std::move(result));
  }

private:
  static Json Error(const char* reason)
  {
    return {{"version", 1}, {"ok", false}, {"reason", reason}};
  }

  // Hold the mutex, retain ownership even if removing the shared slot.
  void Finish(std::shared_ptr<Request> request, Json result)
  {
    request->result = std::move(result);
    request->done = true;
    m_request.reset();
    m_ready.store(false, std::memory_order_release);
    m_changed.notify_all();
  }
  std::mutex m_mutex;
  std::condition_variable m_changed;
  std::shared_ptr<Request> m_request;
  std::atomic_bool m_ready{false};
  bool m_allowed{false};
  bool m_waiting{false};
  std::uint64_t m_accessEpoch{0};
};
}
