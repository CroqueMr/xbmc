# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare Kodi's MAT bursts with and without a post-DialNorm observer."""

from pathlib import Path
import subprocess
import tempfile
import unittest

XBMC = Path(__file__).resolve().parents[1] / 'xbmc'
UTILS = XBMC / 'cores/AudioEngine/Utils'
CODEC = XBMC / 'cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodecPassthrough'


class TrueHDMonitor(unittest.TestCase):
    def test_analysis_receives_an_independent_copy_of_the_emitted_units(self):
        # Use the same parser, capture block and packer as VideoPlayer.
        header = CODEC.with_suffix('.h').read_text()
        fields = header[header.index('  struct MonitorPacket'):header.index(
            '#endif', header.index('  struct MonitorPacket'))]
        source = CODEC.with_suffix('.cpp').read_text()
        start = source.index('  const auto epoch = ')
        capture = source[start:source.index('#endif', start)]
        self.assertLess(source.index('m_parser.AddData('), start)
        self.assertLess(start, source.index('m_packerMAT->PackTrueHD('))
        driver = r"""
#include "AEStreamInfo.h"
#include "PackerMAT.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <vector>

namespace KODI::AUDIO::OMNIPHONY
{
uint64_t enabled{};
uint64_t MonitorEpoch() { return enabled; }
}

auto pack(bool monitor, bool dialnorm)
{
  KODI::AUDIO::OMNIPHONY::enabled = monitor;
  @FIELDS@
  CAEStreamParser parser;
  parser.SetExpectedType(CAEStreamInfo::STREAM_TYPE_TRUEHD);
  parser.SetDialnorm(false, false, dialnorm, false);
  CPackerMAT packer;
  std::vector<std::vector<uint8_t>> bursts;
  uint8_t* m_buffer = nullptr;
  unsigned m_dataSize = 0;
  for (int i = 0; i < 80; ++i)
  {
    // Synthetic 48 kHz major sync with -27 dB DialNorm and a valid major CRC.
    std::array<uint8_t, 64> unit{
        0,32,0,0,0xf8,0x72,0x6f,0xba,0,0,0,0x1b,0,0,0,0,0,0,0,0,
        0x30,0x80,0,0,0,0,0,0,0,1,0x2d,0x80,0xf0,0,0,0,0x22,0x40};
    unit[2] = (i * 40) >> 8;
    unit[3] = i * 40;
    const auto original = unit;
    assert(parser.AddData(unit.data(), unit.size(), &m_buffer, &m_dataSize) == unit.size());
    assert(unit == original && m_dataSize == unit.size());
    const auto& streamInfo = parser.GetStreamInfo();
    assert(streamInfo.m_dialnorm.applied == dialnorm);
    assert(m_buffer[30] == (dialnorm ? 0x2f : 0x2d));
    @CAPTURE@
    if (monitor)
    {
      auto& copy = m_collecting.units.back();
      assert(std::equal(copy.begin(), copy.end(), m_buffer, m_buffer + m_dataSize));
      copy[30] = 0;
    }
    else
      assert(m_collecting.units.empty());
    if (packer.PackTrueHD(m_buffer, m_dataSize))
    {
      bursts.push_back(packer.GetOutputFrame());
      m_collecting = {};
    }
  }
  delete[] m_buffer;
  assert(bursts.size() >= 2 && bursts.front().size() == 61440);
  return bursts;
}
int main()
{
  const auto original = pack(false, false);
  const auto corrected = pack(false, true);
  assert(original != corrected);
  assert(original == pack(true, false));
  assert(corrected == pack(true, true));
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            (work / 'utils').mkdir()
            (work / 'utils/log.h').write_text(
                '#include <string>\nenum { LOGINFO, LOGDEBUG, LOGERROR };\n'
                'struct CLog { template<class... T> static void Log(T&&...) {} };\n')
            test = work / 'monitor.cpp'
            test.write_text(driver.replace('@FIELDS@', fields).replace('@CAPTURE@', capture))
            subprocess.run(['g++', '-std=c++20', '-I', work, '-I', XBMC, '-I', UTILS,
                            test, UTILS / 'AEStreamInfo.cpp', UTILS / 'PackerMAT.cpp',
                            XBMC / 'utils/BitstreamReader.cpp', '-lavutil', '-o', work / 'monitor'],
                           check=True)
            subprocess.run([work / 'monitor'], cwd=work, check=True)


if __name__ == '__main__':
    unittest.main()
