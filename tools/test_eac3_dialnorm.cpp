/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "AEStreamInfo.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <span>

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

  auto check = [](auto& input, bool enabled, bool joc, const auto& expected, bool atmos = false)
  {
    CAEStreamParser parser;
    parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_EAC3);
    parser.SetDialnorm(enabled, joc, false, false);
    parser.SetAtmosDialnorm(atmos);
    uint8_t* output = nullptr;
    unsigned int size = 0;
    for (unsigned int offset = 0; offset < input.size() && !size; offset += 16)
    {
      assert(parser.AddData(input.data() + offset, 16, &output, &size) == 16);
    }
    assert(size == expected.size());
    assert(std::equal(expected.begin(), expected.end(), output));
    const auto& report = parser.GetStreamInfo().m_dialnorm;
    using Field = AE::DialnormReport::Field;
    const bool requested = joc ? atmos : enabled;
    assert(report.field == (requested ? Field::DOLBY : Field::NONE));
    if (requested)
    {
      assert(report.level == 27);
      // A damaged dependent rolls back the independent substream too.
      assert(report.applied == !std::equal(expected.begin(), expected.end(), input.begin()));
    }
    parser.Reset();
    assert(report.field == Field::NONE);
    delete[] output;
  };
  check(packet, false, false, packet);
  check(packet, true, true, packet);
  check(packet, true, false, neutral);
  auto neutralAtmos = packet;
  std::copy_n(neutral.begin(), 64, neutralAtmos.begin());
  check(packet, false, true, neutralAtmos, true);
  check(packet, false, false, packet, true);
  packet.back() ^= 1;
  check(packet, true, false, packet);
  check(packet, false, true, packet, true);

  // Standalone 5.1 with a second primary for lookahead. Rewriting the first
  // would produce the sync word 0x0b77 as CRC without the reserved-bit escape.
  std::copy_n(packet.begin(), 64, packet.begin() + 64);
  packet[59] = neutral[59] = 0x3a;
  packet[60] = neutral[60] = 0x17;
  packet[62] = 0xb4;
  packet[63] = 0x8d;
  neutral[61] = 1;
  neutral[62] = 0x8b;
  neutral[63] = 0x72;
  check(packet, true, false, std::span(neutral).first(64));

  // Blu-ray 7.1 at 48 kHz: 640 kb/s AC-3 core plus 256 kb/s E-AC-3
  // dependent carrying the side and rear channels (chanmap 0x1a00).
  std::array<uint8_t, 3584> bluray{0x0b, 0x77, 0xfc, 0x2c, 0x24, 0x40, 0xeb, 0xd8};
  const uint8_t surround[]{0x0b, 0x77, 0x41, 0xff, 0x3c, 0x86, 0xe0, 0x11, 0xa0};
  std::copy_n(surround, sizeof(surround), bluray.begin() + 2560);
  bluray[3582] = 0xa8;
  bluray[3583] = 0x20;
  auto neutralBluray = bluray;
  neutralBluray[2] = 0x29;
  neutralBluray[3] = 0x79;
  neutralBluray[7] = 0xf8;
  neutralBluray[2565] = 0x87;
  neutralBluray[3582] = 0x11;
  neutralBluray[3583] = 0xbc;
  check(bluray, false, false, bluray);
  check(bluray, false, false, bluray, true);
  check(bluray, true, true, bluray);
  check(bluray, true, false, neutralBluray);
  // The dependent may carry programme loudness in a skip field. Its channel
  // map and mix metadata precede skipflde at bit 103.
  auto withSkip = bluray;
  const uint8_t sideRear[]{0x3a, 0x86, 0xe0, 0xf1, 0xa0, 0x0a, 0x49, 0x00, 0x01};
  std::copy_n(sideRear, sizeof(sideRear), withSkip.begin() + 2564);
  withSkip[2600] = 0x55;
  withSkip[3582] = 0x95;
  withSkip[3583] = 0xf1;
  auto neutralSkip = withSkip;
  std::copy_n(neutralBluray.begin(), 2560, neutralSkip.begin());
  neutralSkip[2565] = 0x87;
  neutralSkip[3582] = 0x2c;
  neutralSkip[3583] = 0x6d;
  check(withSkip, false, false, withSkip);
  check(withSkip, true, false, neutralSkip);
  check(withSkip, true, true, withSkip);

  // The same layout with auxiliary data still rolls back the entire group.
  withSkip[3581] = 0x02;
  withSkip[3582] = 0x15;
  withSkip[3583] = 0xfe;
  check(withSkip, true, false, withSkip);

  bluray.back() ^= 1;
  check(bluray, true, false, bluray);
}
