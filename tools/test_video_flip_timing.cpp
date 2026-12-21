/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "windowing/gbm/VideoFlipTiming.h"

#include <cassert>
#include <cmath>

using KODI::WINDOWING::GBM::CVideoFlipTiming;

namespace
{
constexpr uint64_t T = 16666667;
constexpr uint64_t START = 1000000000;
constexpr double PICTURE = 1000000.0 / 24;

void Expect(double ms, unsigned ticks)
{
  assert(std::abs(ms - ticks * T / 1e6) < 0.001);
}

// At 24 fps on 60 Hz, a costly new picture consumes two refreshes and a
// repeated flip one. Only the previous flip's completion is known at submit.
void TestCadence()
{
  CVideoFlipTiming timing;
  uint64_t stamp = START;
  double pts = 0;
  bool pending = false;
  for (int i = 0; i < 90; ++i)
  {
    const bool fresh = i % 3 != 2;
    if (i > 18 && fresh)
      Expect(timing.EstimateMs(T, stamp + 100000), pending ? 4 : 3);
    stamp += (pending ? 2 : 1) * T;
    if (fresh)
      pts += PICTURE;
    timing.Submitted(T, true, stamp, pts, 1, 23);
    pending = fresh;
  }
  Expect(timing.EstimateMs(T, stamp), 3);
  Expect(timing.EstimateMs(T, stamp + 8 * T), 2);
  assert(timing.EstimateMs(T * 2, stamp) < 0);
  const auto checkReset = [&](uint64_t time, double next, uint64_t stream, int scaler)
  {
    auto switched = timing;
    switched.Submitted(T, true, time, next, stream, scaler);
    Expect(switched.EstimateMs(T, stamp + T), 2);
  };
  checkReset(0, pts + PICTURE, 1, 23);             // No usable fence
  checkReset(stamp, pts + PICTURE, 1, 23);         // Stale fence
  checkReset(stamp + T, 0, 1, 23);                 // Backward seek
  checkReset(stamp + T, pts + 500000, 1, 23);     // Forward seek
  checkReset(stamp + T, pts + PICTURE, 2, 23);    // New stream
  checkReset(stamp + T, pts + PICTURE, 1, 24);    // New scaler

  // A transient overload cannot leave a permanent lead on a lighter workload.
  for (int i = 0; i < 16; ++i)
  {
    stamp += (i < 8 ? 3 : 1 + i % 2) * T;
    pts += PICTURE;
    timing.Submitted(T, true, stamp, pts, 1, 23);
    assert(timing.EstimateMs(T, stamp) < 4.1 * T / 1e6);
  }
  Expect(timing.EstimateMs(T, stamp), 2);
  timing.Reset();
  assert(timing.EstimateMs(T, stamp) < 0);
}

void TestSaturatedQueue()
{
  CVideoFlipTiming timing;
  // At 25p50 with a two-refresh renderer there is no repeat to absorb a
  // two-slot change of lead. Advancing by a full source frame drops a picture.
  constexpr uint64_t period = 20000000;
  for (int i = 0; i < 30; ++i)
    timing.Submitted(period, true, START + i * 2 * period, i * 40000, 1, 23);
  assert(timing.EstimateMs(period, START + 58 * period) == 60.0f);
}

void TestOrdinary()
{
  CVideoFlipTiming timing;
  uint64_t stamp = START;
  for (int i = 0; i < 90; ++i)
  {
    stamp += (i % 13 == 0 ? 2 : 1) * T;
    timing.Submitted(T, true, stamp, i * PICTURE, 1, 24);
    Expect(timing.EstimateMs(T, stamp), 2);
  }
  timing.Submitted(T, false, 0, 90 * PICTURE, 1, 24);
  Expect(timing.EstimateMs(T, stamp), 1);
  timing.Submitted(T, true, 0, 91 * PICTURE, 1, 24);
  Expect(timing.EstimateMs(T, stamp), 2);
}
} // namespace

int main()
{
  TestCadence();
  TestOrdinary();
  TestSaturatedQueue();
}
