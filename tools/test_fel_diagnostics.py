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

# Exercise AV1 fallback and the FEL tag consumed by both GBM renderers.
start = source.index('static bool UseAV1HDR10Base')
helper = source[start:source.index('\n}', start) + 2]
start = source.index('        if (hdr->el_spatial_resampling_filter_flag')
tag = source[start:source.index('\n#ifdef', start)]
xbmc = Path(__file__).resolve().parents[1] / 'xbmc'
log = (xbmc / 'utils/DVBridgeDiagnosticLog.h').read_text()
start = log.index('inline void DiagnosticStartup(')
startup = log[start:log.index('\n}', start) + 2]
test = r"""
#include "utils/DVBridgeDiagnosticState.h"
#include <cassert>
#include <mutex>
#include <string>
namespace DVBRIDGE {
std::mutex diagnosticMutex;
DiagnosticSession diagnosticSession;
uint64_t diagnosticGeneration = 2;
constexpr int LOGINFO = 1;
void WriteDiagnosticLocked(auto...) {}
@STARTUP@
}
enum { AV_CODEC_ID_AV1, AV_CODEC_ID_HEVC, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
       AVCOL_SPC_BT2020_NCL, AVCOL_RANGE_MPEG, AV_FRAME_DATA_DOVI_METADATA };
enum AVPixelFormat { AV_PIX_FMT_NONE, P010, YUV420P };
struct CDVDStreamInfo {
  int codec = AV_CODEC_ID_AV1;
  struct { int dv_profile=10, el_present_flag=0, bl_present_flag=1, rpu_present_flag=1,
               dv_bl_signal_compatibility_id=6; } dovi;
};
struct AVDOVIMetadata { bool disable_residual_flag=false, el_spatial_resampling_filter_flag=true, mel=false; };
struct AVFrame {
  int color_primaries=AVCOL_PRI_BT2020, color_trc=AVCOL_TRC_SMPTE2084,
      colorspace=AVCOL_SPC_BT2020_NCL, color_range=AVCOL_RANGE_MPEG, format=P010;
  AVDOVIMetadata metadata;
};
struct { const void* data; unsigned size; } side;
const auto* av_frame_get_side_data(const AVFrame* f,int) { side={&f->metadata,1}; return &side; }
bool dvbridge_metadata_bounds(const void*, unsigned size) { return size; }
auto av_dovi_get_header(const AVDOVIMetadata* m) { return m; }
bool dvbridge_dv_is_mel(const AVDOVIMetadata* m) { return m->mel; }
struct { struct { int depth; } comp[1]; } desc;
auto av_pix_fmt_desc_get(AVPixelFormat format) { desc.comp[0].depth=format==P010 ? 10 : 8; return &desc; }

@HELPER@

int main()
{
  CDVDStreamInfo m_hints;
  auto& config = m_hints.dovi;
  AVFrame frame;
  auto* dovi = &frame.metadata;
  auto* hdr = av_dovi_get_header(dovi);
  struct { std::string strDVELType; } picture;
  auto* pVideoPicture = &picture;
  const auto tag = [&] {
    picture.strDVELType.clear();
@TAG@
    return picture.strDVELType;
  };
  const auto base = [&] { return UseAV1HDR10Base(m_hints, &frame, AV_PIX_FMT_NONE); };
  assert(base() && tag().empty());
  using namespace DVBRIDGE;
  auto& session = diagnosticSession;
  session.Candidate(0);
  DiagnosticStartup(2, 8, "av1-hdr10-base", false, 0);
  assert(!session.WaitDue(5000) && !session.Admit(6000, DiagnosticEvent::Final));
  assert(!session.FirstPresented() && std::string(session.Stage()) == "av1-hdr10-base");
  session.Observe(7000, 8, 1, 8, 9, "gpu-pending", true, false);
  DiagnosticStartup(2, 9, "av1-hdr10-base", false, 0);
  assert(session.WaitDue(12000) && session.Presented(8));
  assert(session.FirstPresented() && session.Admit(13000, DiagnosticEvent::Final));
  session.Open();
  session.Candidate(0);
  DiagnosticStartup(1, 7, "av1-hdr10-base", false, 0);
  DiagnosticStartup(2, 9, "base-decoded", true, 0);
  assert(session.WaitDue(5000));
  assert(!UseAV1HDR10Base(m_hints, &frame, YUV420P));
  dovi->disable_residual_flag=true; assert(!base() && tag().empty());
  dovi->disable_residual_flag=false; dovi->mel=true; assert(!base());
  dovi->mel=false; frame.color_trc=0; assert(!base() && tag().empty());
  frame.color_trc=AVCOL_TRC_SMPTE2084;
  config.dv_bl_signal_compatibility_id=0; assert(!base());
  config.dv_bl_signal_compatibility_id=1; assert(base());
  config.el_present_flag=1; assert(!base());
  m_hints.codec=AV_CODEC_ID_HEVC; config.dv_profile=7; config.dv_bl_signal_compatibility_id=6;
  assert(!base() && tag()=="FEL");
  dovi->mel=true; assert(tag()=="MEL");
}
"""
with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / 'av1-base'
    test = test.replace('@HELPER@', helper).replace('@TAG@', tag).replace('@STARTUP@', startup)
    subprocess.run(['c++', '-std=c++20', '-I', str(xbmc), '-x', 'c++', '-', '-o', binary],
                   input=test, text=True, check=True)
    subprocess.run([binary], check=True)
