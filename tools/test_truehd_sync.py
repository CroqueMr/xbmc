"""Drive ActiveAE's adjustment loop with a deterministic clock and one packet."""

from pathlib import Path
import subprocess
import tempfile
import unittest


AE = Path(__file__).resolve().parents[1] / 'xbmc/cores/AudioEngine/Engines/ActiveAE'


class TrueHDSync(unittest.TestCase):
    def test_burst_accounting(self):
        engine = (AE / 'ActiveAE.cpp').read_text()
        header = (AE / 'ActiveAEStream.h').read_text()
        start = header.index('class CSyncError\n')
        accumulator = header[start:header.index('\n};', start) + 3]
        start = engine.index('bool CActiveAE::IsTrueHDPassthrough()')
        sync = engine[start:engine.index('void CActiveAE::MixSounds(', start)]
        start = engine.index('if (isTrueHDPassthrough)', engine.index('double error = playingPts'))
        sample = engine[start:engine.index('if (error > maxError)', start)]
        start = engine.index('    initSink = true;', engine.index('void CActiveAE::Configure('))
        reopen = engine[engine.index('\n', start):engine.index('    m_stats.Reset(', start)]
        constants = '\n'.join(line for line in engine.splitlines() if line.startswith(
            ('constexpr double MAX_LATE_START_MS', 'constexpr double TRUEHD_SYNC_ERROR_SCALE')))
        driver = r'''
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
using namespace std::chrono_literals;
namespace XbmcThreads {
template <typename = void> struct EndTime {
  static inline std::chrono::milliseconds now{0};
  std::chrono::milliseconds end{0};
  void Set(std::chrono::milliseconds interval) { end = now + interval; }
  bool IsTimePast() const { return now >= end; }
  auto GetStartTime() const { return std::chrono::steady_clock::time_point{}; }
};
}
@CONSTANTS@
@ACCUMULATOR@
constexpr int LOGDEBUG = 0;
struct CLog { template <class... Args> static void Log(Args...) {} };
struct CAESyncInfo { enum AESyncState { SYNC_START, SYNC_MUTE, SYNC_ADJUST, SYNC_INSYNC }; };
struct CAEStreamInfo {
  enum Type { STREAM_TYPE_TRUEHD, DTS } m_type = STREAM_TYPE_TRUEHD;
  double GetDuration() const { return m_type == DTS ? 10.0 : 20.0; }
};
struct Format { CAEStreamInfo m_streamInfo; int m_frames = 960; };
struct Packet {
  int nb_samples = 960, max_nb_samples = 960, pause_burst_ms = 0;
  int planes = 1, bytes_per_sample = 1, linesize = 960;
  char data[1][960]{};
  struct { int sample_rate = 48000, channels = 1; } config;
};
struct CSampleBuffer { Packet *pkt; void Return() {} };
struct Buffers {
  Format m_inputFormat;
  std::deque<CSampleBuffer*> m_outputSamples;
  CSampleBuffer* GetFreeBuffer() { return m_outputSamples.front(); }
  void SetRR(double, double) {}
};
struct Clock { double GetClockSpeed() { return 1.0; } };
struct CActiveAEStream {
  Clock *m_pClock;
  Buffers *m_processingBuffers;
  Format m_format;
  CSyncError m_syncError;
  CAESyncInfo::AESyncState m_syncState = CAESyncInfo::SYNC_ADJUST;
  bool m_lateStartHandedOver = false, m_resampleMode = false;
  double m_resampleIntegral = 0, m_lastSyncError = 0;
  auto GetErrorInterval() { return 100ms; }
  double CalcResampleRatio(double) { return 1.0; }
};
enum Mode { MODE_RAW, MODE_TRANSCODE, PCM };
struct CActiveAE {
  Mode m_mode;
  Format m_sinkFormat, m_encoderFormat;
  Buffers *m_silenceBuffers;
  struct { double atempoThreshold = 0; } m_settings;
  bool IsTrueHDPassthrough() const;
  CSampleBuffer* SyncStream(CActiveAEStream*);
  double Sample(double error) const {
    const bool isTrueHDPassthrough = IsTrueHDPassthrough();
    @SAMPLE@
    return error;
  }
};
@SYNC@
void check(int sign, Mode mode, CAEStreamInfo::Type codec, double residual) {
  Clock clock;
  Packet input, pause;
  CSampleBuffer audio{&input}, silence{&pause};
  Format format{{codec}};
  Buffers media{format, {&audio}}, quiet{format, {&silence}};
  CActiveAE engine{mode, format, {}, &quiet};
  CActiveAEStream stream{&clock, &media, format};
  stream.m_syncError.Correction(engine.Sample(sign * 120.0));
  auto* out = engine.SyncStream(&stream);
  assert(out == (sign > 0 ? &silence : nullptr));
  unsigned int time;
  assert(stream.m_syncError.GetLastError(time) == sign * residual);
  assert(stream.m_syncState == CAESyncInfo::SYNC_ADJUST);
  if (mode == MODE_RAW && sign > 0)
    assert(pause.pause_burst_ms == format.m_streamInfo.GetDuration());
  if (sign < 0)
    assert(input.nb_samples == 0);
  if (engine.IsTrueHDPassthrough()) {
    // At 120 ms of physical error, each 20 ms burst removes 9 of 54 tracked ms.
    input.nb_samples = 960;
    engine.SyncStream(&stream);
    assert(stream.m_syncError.GetLastError(time) == sign * 36.0);
    assert(stream.m_syncState == CAESyncInfo::SYNC_ADJUST);
    input.nb_samples = 960;
    engine.SyncStream(&stream);
    assert(stream.m_syncState == CAESyncInfo::SYNC_INSYNC);
  }
}
// A measurement due during the adjustment still shows the packets dropped so far.
void check_adjustment_kept() {
  Clock clock;
  Packet input;
  CSampleBuffer audio{&input};
  Format format;
  Buffers media{format, {&audio}};
  CActiveAE engine{MODE_RAW, format, {}, &media};
  CActiveAEStream stream{&clock, &media, format};
  stream.m_syncError.Correction(engine.Sample(-120.0));
  engine.SyncStream(&stream);
  XbmcThreads::EndTime<>::now += 100ms;
  stream.m_syncError.Add(engine.Sample(-120.0));
  input.nb_samples = 960;
  engine.SyncStream(&stream);
  unsigned int time;
  assert(stream.m_syncError.GetLastError(time) == -36.0);
}
void check_sink_reopen(Mode mode) {
  Clock clock;
  Packet input;
  CSampleBuffer audio{&input};
  Format format;
  Buffers media{format, {&audio}};
  CActiveAE engine{mode, format, {}, &media};
  CActiveAEStream stream{&clock, &media, format};
  stream.m_syncState = CAESyncInfo::SYNC_MUTE;
  stream.m_syncError.Add(engine.Sample(-310.0));
  XbmcThreads::EndTime<>::now += 100ms;

  CActiveAEStream synced{&clock, &media, format}, adjusting{&clock, &media, format};
  synced.m_syncState = CAESyncInfo::SYNC_INSYNC;
  std::deque<CActiveAEStream*> m_streams{&synced, &stream, &adjusting};
  @REOPEN@
  assert(synced.m_syncState == CAESyncInfo::SYNC_INSYNC);
  assert(adjusting.m_syncState == CAESyncInfo::SYNC_ADJUST);

  // The expired measurement belongs to the old sink. Start a fresh interval.
  engine.SyncStream(&stream);
  assert(stream.m_syncState == CAESyncInfo::SYNC_MUTE);
  stream.m_syncError.Add(0.0);
  XbmcThreads::EndTime<>::now += 100ms;
  input.nb_samples = 960;
  engine.SyncStream(&stream);
  assert(stream.m_syncState == CAESyncInfo::SYNC_INSYNC);
  assert(input.nb_samples == 960);
}
int main() {
  check_sink_reopen(MODE_RAW);
  check_sink_reopen(PCM);
  for (int sign : {-1, 1}) {
    check(sign, MODE_RAW, CAEStreamInfo::DTS, 110);
    check(sign, PCM, CAEStreamInfo::STREAM_TYPE_TRUEHD, 100);
    check(sign, MODE_RAW, CAEStreamInfo::STREAM_TYPE_TRUEHD, 45);
  }
  check_adjustment_kept();
}
'''
        driver = driver.replace('@CONSTANTS@', constants).replace('@ACCUMULATOR@', accumulator)
        driver = driver.replace('@SYNC@', sync).replace('@SAMPLE@', sample)
        driver = driver.replace('@REOPEN@', reopen)
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / 'sync'
            subprocess.run(['c++', '-std=c++20', '-x', 'c++', '-', '-o', binary],
                           input=driver, text=True, check=True)
            subprocess.run([binary], cwd=work, check=True)
