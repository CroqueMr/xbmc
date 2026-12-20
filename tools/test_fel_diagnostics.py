#!/usr/bin/env python3
"""Exercise the actual FEL admission branch without a video device."""
from pathlib import Path
import subprocess
import tempfile


source = (Path(__file__).resolve().parents[1] /
          'xbmc/cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp').read_text()
start = source.index('    if (!submitted)', source.index('// Submit once'))
end = source.index('\n  }', start)

test = r"""
#include <cassert>
#include <cstdint>
#include <string>

constexpr int LOGERROR = 3;
unsigned reports = 0, accepted = 0;
std::string mode;

struct CLog
{
  static void Log(int level, const char*, const char* kind, int64_t pts, uint64_t epoch)
  {
    assert(level == LOGERROR && pts == 4004000 && epoch == 17);
    mode = kind;
    ++reports;
  }
};

void ReportDVStartup(unsigned, const char*) { ++accepted; }

int main()
{
  struct { bool preferHybridHDR10Plus; } m_hints{};
  struct { bool valid; } timing{};
  struct { int64_t pts; } packet{4004000};
  auto* avpkt = &packet;
  uint64_t m_dvLayerEpoch{17};
  bool m_dvFailed{false};
  const auto submit = [&](bool submitted)
  {
@ADMISSION@
  };

  submit(true);
  assert(!m_dvFailed && accepted == 1 && reports == 0);
  submit(false);
  assert(m_dvFailed && reports == 1 && mode == "packed");
  submit(false);
  assert(reports == 1);

  m_dvFailed = false;
  timing.valid = true;
  submit(false);
  assert(m_dvFailed && reports == 2 && mode == "dual");

  m_dvFailed = false;
  m_hints.preferHybridHDR10Plus = true;
  submit(false);
  assert(m_dvFailed && reports == 2 && accepted == 1);
}
"""

with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / 'fel-diagnostics'
    subprocess.run(['c++', '-std=c++17', '-O2', '-x', 'c++', '-', '-o', binary],
                   input=test.replace('@ADMISSION@', source[start:end]), text=True, check=True)
    subprocess.run([binary], check=True)
