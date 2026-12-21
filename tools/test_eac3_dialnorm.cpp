/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "AEStreamInfo.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>

int main()
{
  // Six blocks, 5.1 plus a dependent rear pair (chanmap 0x0200), both at -27.
  std::array<uint8_t, 128> packet{0x0b, 0x77, 0x00, 0x1f, 0x3f, 0x86, 0xc0};
  packet[62] = packet[63] = 0xc5;
  const uint8_t rear[]{0x0b, 0x77, 0x40, 0x1f, 0x34, 0x86, 0xe0, 0x10, 0x20};
  std::copy_n(rear, sizeof(rear), packet.begin() + 64);
  packet[126] = 0xf7;
  packet[127] = 0x4b;

  auto neutral = packet;
  neutral[5] = neutral[69] = 0x87;
  neutral[62] = 0x7a;
  neutral[63] = 0x3f;
  neutral[126] = 0x48;
  neutral[127] = 0xb1;

  auto check = [&](bool enabled, bool joc, const auto& expected)
  {
    CAEStreamParser parser;
    parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
    parser.SetDialnorm(enabled, joc, false, false);
    uint8_t* output = nullptr;
    unsigned int size = 0;
    for (unsigned int offset = 0; offset < packet.size(); offset += 16)
    {
      assert(!size);
      assert(parser.AddData(packet.data() + offset, 16, &output, &size) == 16);
    }
    assert(size == expected.size());
    assert(std::equal(expected.begin(), expected.end(), output));
    delete[] output;
  };
  check(false, false, packet);
  check(true, true, packet);
  check(true, false, neutral);
  packet.back() ^= 1;
  check(true, false, packet);
}
