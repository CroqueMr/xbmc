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
test = r"""
#include <cassert>
#include <string>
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
    subprocess.run(['c++', '-std=c++20', '-x', 'c++', '-', '-o', binary],
                   input=test.replace('@HELPER@', helper).replace('@TAG@', tag), text=True, check=True)
    subprocess.run([binary], check=True)
