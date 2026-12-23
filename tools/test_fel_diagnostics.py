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

# Feed the real rejection branch both valid PQ and contradictory decoded frames.
start = source.index('          if (result < 0)', source.index('const bool ownRpu'))
end = source.index('          if (!result)', start)
test = r"""
#include <cassert>
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#define DVBRIDGE_FEL_RETIRED (-2)
enum {LOGERROR, VC_FATAL, VC_FEL_BASE_RETRY, CODEC_BLURAY_NAVIGATION};
enum {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL};
struct CLog { template<class... T> static void Log(T...) {} };
int main()
{
  struct Hints {
    struct { int dv_profile = 7; } dovi;
    bool doviDeclaredEL{},preferHybridHDR10Plus{};
    int codecOptions{};
    bool HasHDR10PlusCompatibleDolbyVisionBase() const { return true; }
  } m_hints;
  struct Base {
    int color_primaries = AVCOL_PRI_BT2020, color_transfer = AVCOL_TRC_SMPTE2084;
    int color_space = AVCOL_SPC_BT2020_NCL, colorBits = 10;
    bool colorPrimariesGuessed{};
  } picture;
  auto* base = &picture;
  bool ownRpu=true;
  unsigned m_dvLayerEpoch=0;
  struct Pending { int size() const { return 1; } } m_dvPending;
  auto reportFailure=[](const char*) {};
  auto decision = [&](int result) {
@BRANCH@
    return VC_FATAL;
  };
  assert(decision(-2)==VC_FEL_BASE_RETRY && decision(-1)==VC_FATAL);
  base->colorBits=8; assert(decision(-2)==VC_FATAL);
  base->colorBits=10; base->color_transfer=0; assert(decision(-2)==VC_FATAL);
  base->color_transfer=AVCOL_TRC_SMPTE2084;
  ownRpu=false; assert(decision(-2)==VC_FATAL);
  ownRpu=true; ++m_dvLayerEpoch; assert(decision(-2)==VC_FATAL);
  m_dvLayerEpoch=0; m_hints.codecOptions=CODEC_BLURAY_NAVIGATION;
  assert(decision(-2)==VC_FATAL);
}
"""
with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / 'fel-retry'
    subprocess.run(['c++', '-std=c++20', '-I', str(Path(__file__).resolve().parents[1] / 'xbmc'),
                    '-x', 'c++', '-', '-o', binary], input=test.replace('@BRANCH@', source[start:end]),
                   text=True, check=True)
    subprocess.run([binary], check=True)
