# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the native seek and timestamp branches without a video device."""
import unittest
from pathlib import Path
import subprocess
import tempfile

TREE = Path(__file__).resolve().parents[1]

VP = TREE / 'xbmc/cores/VideoPlayer'
VIDEO = (VP / 'VideoPlayerVideo.cpp').read_text()


def body(text, signature):
    start = text.index('{', text.index(signature))
    depth = 1
    end = start + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


def execute(program):
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory) / 'seek'
        subprocess.run(['c++', '-std=c++20', '-I', str(TREE / 'xbmc'), '-x', 'c++',
                        '-', '-o', str(binary)], input=program, text=True, check=True)
        subprocess.run([binary], check=True)


class SeekPreroll(unittest.TestCase):
    def test_reordered_reference_and_relaxed_target(self):
        packet = body(VIDEO, 'if (m_awaitingFirstKeptPacket)')
        picture = body(VIDEO, 'if (m_seekDropping || m_seekDropBeforePts')
        execute("""
#include <algorithm>
#include <cassert>
#include "cores/VideoPlayer/Interface/TimingConstants.h"
constexpr int DVP_FLAG_DROPPED=1, LOGDEBUG=0;
struct CLog { static void Log(auto...) {} };
struct Seek {
  bool m_awaitingFirstKeptPacket=true, m_seekDropping=false;
  int m_seekDroppedPictures=0;
  double m_seekDropBeforePts=DVD_NOPTS_VALUE;
  void input(bool bPacketDrop, double target, double dts, double pts) {
    struct Packet { double m_seekTarget,dts,pts; } packet{target,dts,pts};
    auto* pPacket=&packet;
    if (m_awaitingFirstKeptPacket) """ + packet + """
  }
  bool drop(double pts) {
    bool hasTimestamp=pts!=DVD_NOPTS_VALUE;
    struct Picture { double pts; int iFlags; } m_picture{pts,0};
    if (m_seekDropping || m_seekDropBeforePts != DVD_NOPTS_VALUE) """ + picture + """
    return m_picture.iFlags!=0;
  }
};
int main() {
  constexpr double none=DVD_NOPTS_VALUE;
  Seek b;
  b.input(true,10052000,none,10010000);
  b.input(false,none,none,10177000);
  assert(b.drop(10010000) && b.drop(none) && !b.drop(10052000));
  Seek edl;
  edl.input(true,none,500,500);
  edl.input(false,none,800,900);
  assert(edl.drop(799) && !edl.drop(800));
  Seek relaxed;
  relaxed.input(true,30000000,none,none);
  relaxed.input(false,none,5000000,6000000);
  assert(!relaxed.drop(5000000));
  Seek bounded;
  bounded.input(true,1000,none,none);
  for (int i=0;i<250;++i) assert(bounded.drop(none));
  assert(!bounded.drop(none));
}
""")

    def test_only_discard_nonrefs_inside_accurate_sdr_seek(self):
        start = VIDEO.index("if (bPacketDrop && m_seekDropping")
        end = VIDEO.index("#endif", start)
        execute("""
#include <cassert>
#include <string>
#include "cores/VideoPlayer/Interface/TimingConstants.h"
enum class StreamHdrType { HDR_TYPE_NONE, HDR_TYPE_HDR10 };
constexpr int AV_CODEC_ID_HEVC=1, CODEC_BLURAY_NAVIGATION=1;
struct {
  int codec=AV_CODEC_ID_HEVC;
  StreamHdrType hdrType=StreamHdrType::HDR_TYPE_NONE;
  struct {int dv_profile{}, rpu_present_flag{};} dovi;
  bool preferHybridHDR10Plus{};
  int codecOptions{};
  std::string stereo_mode;
} m_hints;
struct {bool hw=true;bool IsVideoHwDecoder() const {return hw;}} m_processInfo;
struct {double m_seekTarget=3*DVD_TIME_BASE;} packet;
struct {double pts=100;struct {bool valid{};} doviLayerTimes;bool videoWindowed{};} input;
auto* pPacket=&input;
int m_speed=DVD_PLAYSPEED_NORMAL;
bool maySkip(bool bPacketDrop=true,bool m_seekDropping=true) {
  bool bRequestDrop=false;
""" + VIDEO[start:end] + """
  return bRequestDrop;
}
int main() {
  assert(maySkip() && !maySkip(false) && !maySkip(true,false));
  input.pts=2*DVD_TIME_BASE;assert(!maySkip());
  input.pts=DVD_NOPTS_VALUE;assert(!maySkip());
  input.pts=100;packet.m_seekTarget=DVD_NOPTS_VALUE;assert(!maySkip());
  packet.m_seekTarget=3*DVD_TIME_BASE;
  input.doviLayerTimes.valid=true;assert(!maySkip());input={};
  input.videoWindowed=true;assert(!maySkip());input={};
  m_hints.dovi.dv_profile=7;assert(!maySkip());m_hints={};
  m_hints.dovi.rpu_present_flag=1;assert(!maySkip());m_hints={};
  m_hints.hdrType=StreamHdrType::HDR_TYPE_HDR10;assert(!maySkip());m_hints={};
  m_hints.codecOptions=CODEC_BLURAY_NAVIGATION;assert(!maySkip());m_hints={};
  m_hints.stereo_mode="left_right";assert(!maySkip());m_hints={};
  m_hints.codec=0;assert(!maySkip());m_hints={};
  m_processInfo.hw=false;assert(!maySkip());m_processInfo.hw=true;
  m_speed=DVD_PLAYSPEED_PAUSE;assert(maySkip());
  m_speed=-DVD_PLAYSPEED_NORMAL;assert(!maySkip());
}
""")

    def test_poll_only_after_progress(self):
        wrapper = body(VIDEO, 'const auto processDecoderOutput =')
        timeout = body(VIDEO, 'if (onlyPrioMsgs || (drain ==')
        execute("""
#include <cassert>
#include <chrono>
using namespace std::chrono_literals;
int main() {
  constexpr int DVD_NOPTS_VALUE=-1, OUTPUT_DROPPED=1;
  bool pollAfterPreroll=false, m_paused=false, progress=true;
  int m_seekDroppedPictures=0, m_outputSate=OUTPUT_DROPPED, m_seekDropBeforePts=105;
  int frametime=0, pts=0;
  auto ProcessDecoderOutput=[&](int,int){if(progress) ++m_seekDroppedPictures; return true;};
  auto output=[&]() """ + wrapper + """;
  enum class DrainState { Idle, Draining };
  auto drain=DrainState::Idle;
  auto wait=[&](){
    int iPriority=0;
    auto timeout=100ms;
    """ + timeout + """
    assert(iPriority==1);
    return timeout;
  };
  assert(output() && wait()==0ms);
  m_paused=true;
  assert(wait()==1ms);
  m_paused=false;
  drain=DrainState::Draining;
  assert(wait()==1ms);
  drain=DrainState::Idle;
  progress=false;
  assert(output() && wait()==1ms);
  progress=true;
  m_seekDropBeforePts=DVD_NOPTS_VALUE;
  assert(output() && wait()==1ms);
}
""")

    def test_exact_millisecond_chapter_survives_both_timebase_conversions(self):
        demux = (VP / 'DVDDemuxers/DVDDemuxFFmpeg.cpp').read_text()
        codec = (VP / 'DVDCodecs/Video/DVDVideoCodecFFmpeg.cpp').read_text()
        convert = body(demux, 'double CDVDDemuxFFmpeg::ConvertTimestamp')
        prefix = convert[:convert.index('  double starttime')] + '  double starttime=0;\n'
        suffix = convert[convert.index('  if (m_checkTransportStream)'):]
        stamp = codec[codec.index('  constexpr double toAvTime'):].split('packet.pts * toAvTime);', 1)[0] + 'packet.pts * toAvTime);'
        execute("""
#include <cassert>
#include <cmath>
#include <cstdint>
constexpr int AV_TIME_BASE=1000000;
constexpr int64_t AV_NOPTS_VALUE=INT64_MIN;
#include "cores/VideoPlayer/Interface/TimingConstants.h"
constexpr bool m_bSup=false, m_checkTransportStream=false;
constexpr double m_startTime=0;
double convert(int64_t pts, int den, int num) """ + prefix + suffix + """
int main() {
  struct Input { double pts,dts; } packet{};
  struct Output { int64_t pts,dts; } out{}, *avpkt=&out;
  for (int i=1;i<=600000;++i) {
    packet.pts=convert(i,1000,1);
    packet.dts=DVD_NOPTS_VALUE;
    """ + stamp + """
    assert(packet.pts==i*1000 && out.pts==i*1000 && out.dts==AV_NOPTS_VALUE);
  }
  assert(convert(AV_NOPTS_VALUE,1000,1)==DVD_NOPTS_VALUE);
  assert(convert(1,90000,1)==1.0/90000*DVD_TIME_BASE);
}
""")


if __name__ == '__main__':
    unittest.main()
