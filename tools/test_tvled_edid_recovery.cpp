/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "windowing/gbm/TVLedEdidRecovery.h"

#include <cassert>
#include <vector>

int main()
{
  using Recovery = KODI::WINDOWING::GBM::CTVLedEdidRecovery;
  using Result = Recovery::Result;
  const std::vector<uint8_t> edid{0x12, 0x34};
  const Recovery::Owner film{3, 5, 7};
  const Recovery::Owner first{4, 5, 8};
  const Recovery::Owner last{9, 5, 13};
  // Same route and video capability data, with a different audio receiver mode.
  std::vector<uint8_t> sink(256);
  for (int i = 1; i < 7; ++i)
    sink[i] = 0xff;
  sink[126] = 1;
  sink[127] = 5;
  sink[128] = 2;
  sink[129] = 3;
  sink[130] = 14;
  sink[132] = 0x23;
  sink[133] = 0x09;
  sink[134] = 7;
  sink[135] = 1;
  sink[136] = 0x83;
  sink[137] = 1;
  sink[140] = 0x41;
  sink[141] = 16;
  const auto checksum = [](auto& data) {
    data[255] = 0;
    for (int i = 128; i < 255; ++i)
      data[255] -= data[i];
  };
  checksum(sink);
  auto audio = sink;
  audio[134] = 4;
  audio[137] = 7;
  checksum(audio);
  Recovery receiver;
  receiver.Track(film, 534, 30, sink, 1000);
  assert(receiver.Begin(Recovery::Cause::RejectedTest, film, 1010));
  assert(receiver.Inspect(534, 31, audio, true, 1020) == Result::Ready);
  assert(receiver.Inspect(535, 31, audio, true, 1020) == Result::Failed);
  ++audio.back();
  assert(receiver.Inspect(534, 31, audio, true, 1020) == Result::Failed);
  for (int pos : {129, 130, 131, 132, 136, 141, 200})
  {
    auto other = audio;
    ++other[pos];
    checksum(other);
    assert(receiver.Inspect(534, 31, other, true, 1020) == Result::Failed);
  }
  Recovery link;
  link.Track(film, 534, 30, edid, 1000);
  link.FirstPresented(film, 1100);

  // A new picture generation can reuse the same stream and HDMI mode.
  for (const Recovery::Owner current : {Recovery::Owner{3, 5, 8}, {4, 5, 7}, {3, 6, 7}})
  {
    Recovery paused;
    paused.Track(film, 534, 30, edid, 1000);
    paused.FirstPresented(film, 1100);
    paused.Track(current, 534, 30, edid, 2000);
    assert(!paused.UpdatePause(current, true, 2010));
    paused.FirstPresented(film, 2020);
    assert(paused.NeedsFirstFrame());
    paused.FirstPresented(current, 2030);
    assert(!paused.NeedsFirstFrame());

    // Power-off and wake both withdraw the EDID without an intervening frame.
    for (uint64_t loss : {100000, 133650})
    {
      assert(paused.PublishedLoss(534, edid, loss));
      assert(!paused.BeginHandoff(current, loss + 33));
      assert(paused.UpdatePause(current, true, loss + 45));
      assert(paused.Inspect(534, 0, {}, false, loss + 46) == Result::Waiting);
      assert(paused.Inspect(534, 31, edid, true, loss + (loss == 100000 ? 492 : 3004)) ==
             Result::Ready);
      paused.Finish();
    }
    paused.Stop(true);
    assert(!paused.NeedsFirstFrame());
    assert(!paused.UpdatePause(current, true, 140000));
  }

  // The first loss cleared without a seek. It must not consume the next one.
  assert(link.PublishedLoss(534, edid, 2000));
  assert(!link.BeginHandoff(first, 3800));
  assert(link.PublishedLoss(534, edid, 5000));
  assert(link.BeginHandoff(first, 5020));
  assert(link.Inspect(534, 0, {}, false, 5021) == Result::Waiting);
  for (uint64_t i = 1; i <= 5; ++i)
  {
    const Recovery::Owner current{first.stream + i, film.policy, first.generation + i};
    assert(!link.DeferStaleHandoff(current, current.generation, 5020 + i * 120));
    assert(link.DeferStaleHandoff(first, current.generation, 5021 + i * 120));
    assert(link.Matches(current));
  }
  assert(link.Matches(last));
  assert(link.Inspect(534, 31, edid, true, 5840) == Result::Ready);
  assert(link.Inspect(535, 31, edid, true, 5840) == Result::Failed);
  assert(link.Inspect(534, 31, {0x56}, true, 5840) == Result::Failed);
  assert(link.Inspect(534, 31, edid, true, 6800) == Result::Failed);

  // The handoff clears the old admission even if the HDMI mode is unchanged.
  link = {};
  link.Track(last, 534, 31, edid, 7000);
  assert(link.NeedsFirstFrame());
  link.FirstPresented(first, 7010);
  assert(link.NeedsFirstFrame());
  link.FirstPresented(last, 7020);
  assert(!link.NeedsFirstFrame());
  link.Stop(true);
  assert(link.TakeStopCheck(8000) == 0);
  assert(link.TakeStopCheck(8999) == 0);
  assert(link.TakeStopCheck(9000) == 534);
  assert(link.TakeStopCheck(9001) == 0);

  // A new playback must cancel a pending GUI probe, including an SDR successor.
  link.Track(film, 534, 32, edid, 10000);
  link.FirstPresented(film, 10100);
  link.Stop(true);
  assert(link.TakeStopCheck(10200) == 0);
  link.CancelStopCheck();
  assert(link.TakeStopCheck(11200) == 0);
}
