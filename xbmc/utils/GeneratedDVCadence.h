/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "DVBridgePresentation.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

namespace CB1
{
struct CadenceTiming
{
  uint64_t previous{}, ready{}, submitted{}, presented{};
};

// Render-thread owned. The caller binds one instance to one immutable activation.
struct GeneratedDVCadence
{
  enum class Event { Pending, Admit, Refuse };
  uint64_t period{}, deadline{}, picture{}, frontier{}, previousFlip{}, pairs{}, resumed{};
  int64_t minimum{std::numeric_limits<int64_t>::max()};
  const char* reason{};
  bool confirmed{}, paused{};
  std::optional<double> lastClock, heldPts;
  uint64_t due{}, released{};
  bool ClockRegressed(double clockUs) const
  {
    return lastClock && (*lastClock - clockUs) * 1000 > period;
  }
  // Only a head actually held across a backwards A/V correction breaks cadence.
  bool Schedule(double clockUs, double head, double remainingUs, bool queued, uint64_t anchor)
  {
    if (heldPts && *heldPts != head)
      heldPts.reset();
    // At resume an empty queue can leave the next PTS a refresh ahead of audio.
    // Require a live receipt and a scheduler hold before the first proven pair.
    const bool firstWait = resumed && !pairs && !confirmed && !queued && !heldPts &&
                           anchor && anchor == previousFlip;
    if (remainingUs > 0 && (ClockRegressed(clockUs) || firstWait) &&
        remainingUs * 1000 < 72 * period)
    {
      heldPts = head;
      // The pending page drains while we wait. Resume on the first refresh
      // where this picture is due, even if the last KMS receipt has aged out.
      const auto remaining = static_cast<uint64_t>(remainingUs * 1000);
      due = anchor ? anchor + ((remaining + period - 1) / period) * period
                   : DVBRIDGE::MonotonicNowNs() + remaining;
      if (queued)
        due += period;
    }
    lastClock = clockUs;
    released = 0;
    if (!heldPts || remainingUs > 0)
      return false;
    if (DVBRIDGE::MonotonicNowNs() < due)
      return true;
    released = due;
    return false;
  }
  uint64_t TakeRelease(double pts)
  {
    if (!released || !heldPts || *heldPts != pts)
      return 0;
    heldPts.reset();
    return released;
  }
  void Begin(uint64_t now, uint64_t framePeriod)
  {
    *this = {};
    period = framePeriod;
    if (period < 1000000 || period > 100000000) reason = "period";
    deadline = now + 72 * period;
  }
  Event Refuse(const char* why) { reason=why; return Event::Refuse; }
  Event Tick(uint64_t now)
  {
    if (reason) return Event::Refuse;
    if (!paused && now >= deadline) return Refuse("receipt-timeout");
    return Event::Pending;
  }
  void Pause(uint64_t)
  {
    paused = true;
    lastClock.reset();
    heldPts.reset();
    due = released = 0;
    pairs = previousFlip = picture = frontier = 0;
    confirmed = false;
    minimum=std::numeric_limits<int64_t>::max();
  }
  void Resume(uint64_t now)
  {
    if (paused && !reason)
    {
      Begin(now,period);
      resumed = now;
    }
  }
  Event Observe(uint64_t current, uint64_t analyzed, uint64_t requiredLead,
                CadenceTiming time, uint64_t now, bool terminal = false, uint64_t release = 0)
  {
    if (Tick(now)==Event::Refuse) return Event::Refuse;
    if (paused) return Event::Pending;
    if ((!requiredLead && !terminal) || analyzed < current || analyzed-current < requiredLead)
      return Refuse("analysis-lead");
    const bool valid = time.presented && time.ready && time.submitted &&
        time.ready<=time.presented && time.submitted<=time.presented;
    const bool adjacent = picture && current>picture && current-picture==1 &&
        previousFlip && time.previous==previousFlip && time.presented>time.previous;
    if (adjacent && analyzed < frontier) return Refuse("analysis-regressed");
    picture=current;
    frontier=analyzed;
    // A page submitted while caching can complete after the clock restarts.
    previousFlip=valid && time.submitted >= resumed ? time.presented : 0;
    if (!valid || !adjacent)
    {
      pairs=0;
      minimum=std::numeric_limits<int64_t>::max();
      return Event::Pending;
    }
    // A held page cannot prove continuous throughput. Still veto late work
    // after selection, then require a fresh run against the original deadline.
    const bool held = release > time.previous && release <= time.submitted;
    const auto start = held ? release : time.previous;
    const auto measured=DVBRIDGE::PresentationHeadroom(start,time.ready,time.submitted,time.presented,period);
    if (!measured) return Refuse("presentation-interval");
    const int64_t margin=*measured;
    minimum=std::min(minimum,margin);
    if (margin < static_cast<int64_t>((period+4)/5)) return Refuse("margin");
    if (time.presented-start > period+period/2) return Refuse("presentation-interval");
    if (held)
    {
      pairs=0;
      minimum=std::numeric_limits<int64_t>::max();
      return Event::Pending;
    }
    ++pairs;
    if (pairs>=24)
    {
      deadline=now+72*period;
      if (!confirmed)
      {
        confirmed=true;
        return Event::Admit;
      }
    }
    return Event::Pending;
  }
};
} // namespace CB1
