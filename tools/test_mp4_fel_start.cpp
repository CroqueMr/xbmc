// SPDX-License-Identifier: GPL-2.0-or-later
#include "cores/VideoPlayer/DVDDemuxers/BlurayDovi.h"

#include <cassert>
#include <string_view>

namespace
{
using namespace std::string_view_literals;

// Synthetic black 64x64 HEVC, x265 bframes=2:b-adapt=0:b-pyramid=0.
// Decode order POC 0, 3, 1, 2, 6, 4, 5, 7.
constexpr std::string_view FRAMES[] = {
    "\x00\x00\x00\x01\x40\x01\x0c\x01\xff\xff\x01\x60\x00\x00\x03\x00\x90\x00\x00\x03"
    "\x00\x00\x03\x00\x1e\x91\x10\x09\x00\x00\x00\x01\x42\x01\x01\x01\x60\x00\x00\x03"
    "\x00\x90\x00\x00\x03\x00\x00\x03\x00\x1e\xa0\x20\x81\x05\x96\x44\x49\x24\xca\xf0"
    "\x16\x80\x80\x00\x00\x03\x00\x80\x00\x00\x0c\x84\x00\x00\x00\x01\x44\x01\xc1\x72"
    "\xb4\x22\x40\x00\x00\x00\x01\x28\x01\xaf\x1d\x80\xf7\x02\x09\xff\xfd\x72\xa3\xec"
    "\xcf"sv,
    "\x00\x00\x00\x01\x02\x01\xd0\x19\x5f\x84\x31\x8e\x40\xfa\x84"sv,
    "\x00\x00\x00\x01\x00\x01\xe0\x24\xb5\xe1\x85\x30\xc8\x20"sv,
    "\x00\x00\x00\x01\x00\x01\xe0\x44\x97\xe1\x85\x10\xc8\x20"sv,
    "\x00\x00\x00\x01\x02\x01\xd0\x31\xdd\xfd\x44\x30\x63\xb0\xfa\x84"sv,
    "\x00\x00\x00\x01\x00\x01\xe0\x86\xb7\x5f\x51\x85\x30\xc8\x20"sv,
    "\x00\x00\x00\x01\x00\x01\xe0\xa6\x95\xff\x51\x85\x10\xc8\x20"sv,
    "\x00\x00\x00\x01\x02\x01\xd0\x38\x9d\xdf\xdc\x43\x01\x8e\x40\xfa\x84"sv};

constexpr int64_t START = 125;
constexpr int64_t STEP = 40;

bool Push(CBlurayDovi& join, bool enhancement, int index, int pts, int frame, int delta = 0)
{
  const auto data = FRAMES[frame];
  std::vector<uint8_t> bytes(data.begin(), data.end());
  if (enhancement)
    bytes.insert(bytes.end(), {0, 0, 0, 1, 0x7c, 1, static_cast<uint8_t>(0x80 + index)});
  AVPacket packet{};
  packet.data = bytes.data();
  packet.size = bytes.size();
  packet.dts = START + index * STEP;
  packet.pts = START + pts * STEP + delta;
  packet.duration = STEP;
  return join.Push(&packet, enhancement);
}

void Take(CBlurayDovi& join, int index, int pts, bool end = false)
{
  AVPacket packet{};
  assert(join.Take(&packet, end) == 0);
  const auto& timing = join.Timing();
  assert(timing.presentable && timing.enhancement);
  assert(packet.dts == START + index * STEP && packet.pts == START + pts * STEP);
  assert(timing.basePts == packet.pts && timing.enhancementPts == packet.pts);
  assert(timing.enhancement->pts == packet.pts && timing.enhancement->dts == packet.dts);
  assert(packet.data[packet.size - 1] == 0x80 + index);
  av_packet_unref(&packet);
}
}

int main()
{
  CBlurayDovi join;
  AVCodecParameters codec{};
  codec.codec_type = AVMEDIA_TYPE_VIDEO;
  codec.codec_id = AV_CODEC_ID_HEVC;
  assert(join.Configure(&codec, &codec, {1, 1000}, {1, 1000}));
  AVPacket out{};
  constexpr int pts[] = {0, 1, 2, 3, 7, 5};
  auto queue = [&](bool wait = false, int mismatch = -1) {
    for (int i = 0; i < 6; ++i)
    {
      assert(Push(join, false, i, pts[i], i));
      if (wait)
        assert(join.Take(&out) == AVERROR(EAGAIN));
      assert(Push(join, true, i, pts[i], i == mismatch ? 7 : i));
      if (wait && i < 5)
        assert(join.Take(&out) == AVERROR(EAGAIN));
    }
  };

  queue(); // Other containers retain their timestamps.
  Take(join, 0, 0);
  Take(join, 1, 1);
  join.SetMp4Start(START);
  for (bool seek : {false, true})
  {
    join.Reset(seek);
    queue(true);
    for (int i = 0; i < 6; ++i)
      Take(join, i, i == 1 ? 4 : pts[i]);
    assert(!join.Pending());
  }

  // A rounded reference outside the two boundaries must not change the repair.
  join.Reset();
  for (int i = 0; i < 6; ++i)
    for (bool el : {false, true})
      assert(Push(join, el, i, pts[i], i, i == 4 ? -1 : 0));
  Take(join, 0, 0);
  Take(join, 1, 4);

  join.Reset();
  for (int i = 0; i < 5; ++i)
    for (bool el : {false, true})
      assert(Push(join, el, i, pts[i], i));
  assert(join.Take(&out) == AVERROR(EAGAIN));
  Take(join, 0, 0, true); // EOF before the right neighbour.
  Take(join, 1, 1, true);

  join.Reset();
  for (int i = 0; i < 6; ++i)
    for (bool el : {false, true})
      assert(Push(join, el, i, pts[i], i == 1 ? 7 : i));
  Take(join, 0, 0);
  Take(join, 1, 1);

  for (int mismatch : {1, 4})
  {
    join.Reset();
    queue(false, mismatch); // Matching layer timestamps alone cannot establish picture order.
    Take(join, 0, 0);
    Take(join, 1, 1);
  }

  join.Reset();
  for (bool el : {false, true})
  {
    assert(Push(join, el, 0, 0, 0));
    assert(Push(join, el, 1, 4, 1));
  }
  Take(join, 0, 0);
  Take(join, 1, 4);

  join.Reset();
  queue();
  assert(Push(join, false, 6, 4, 6)); // A queued BL already owns the proposed slot.
  Take(join, 0, 0);
  Take(join, 1, 1);

  join.Reset();
  for (int i = 0; i < 8; ++i)
  {
    assert(Push(join, true, i, i, i));
    assert(Push(join, false, i, i, i));
  }
  Take(join, 0, 0);
  Take(join, 1, 1);

  join.Reset();
  assert(Push(join, false, 0, 0, 0));
  assert(!Push(join, false, 0, 0, 0));
  assert(join.LastError() == "duplicate-layer-pts"sv);
  assert(Push(join, true, 0, 0, 0));
  Take(join, 0, 0, true);
}
