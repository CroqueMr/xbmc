/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "DVBridgePresentation.h"

#include <algorithm>
#include <cstdint>
#include <limits>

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
  uint64_t period{}, deadline{}, picture{}, frontier{}, previousFlip{}, pairs{};
  int64_t minimum{std::numeric_limits<int64_t>::max()};
  const char* reason{};
  bool confirmed{}, paused{};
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
    pairs = previousFlip = picture = frontier = 0;
    confirmed = false;
    minimum=std::numeric_limits<int64_t>::max();
  }
  void Resume(uint64_t now) { if (paused && !reason) Begin(now,period); }
  Event Observe(uint64_t current, uint64_t analyzed, uint64_t requiredLead,
                CadenceTiming time, uint64_t now, bool terminal = false)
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
    previousFlip=valid ? time.presented : 0;
    if (!valid || !adjacent)
    {
      pairs=0;
      minimum=std::numeric_limits<int64_t>::max();
      return Event::Pending;
    }
    const auto measured=DVBRIDGE::PresentationHeadroom(time.previous,time.ready,time.submitted,time.presented,period);
    if (!measured) return Refuse("presentation-interval");
    const int64_t margin=*measured;
    minimum=std::min(minimum,margin);
    if (margin < static_cast<int64_t>((period+4)/5)) return Refuse("margin");
    if (time.presented-time.previous > period+period/2) return Refuse("presentation-interval");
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
