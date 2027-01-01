/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodecFFmpeg.h"
#include "cores/VideoSourceSideData.h"
#ifdef CB1_HAS_HDR10_AI
#include "HDR10AIBuffers.h"
#include "HDR10SourceType.h"
#include "SDRSourceType.h"
#endif

#include "DVDCodecs/DVDCodecs.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "DVDStreamInfo.h"
#ifdef HAVE_LIBPOSTPROC
#include "DVDVideoPPFFmpeg.h"
#endif
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/FFmpeg.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoSettings.h"
#include "settings/AdvancedSettings.h"
#include "rendering/RenderSystemTypes.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/CPUInfo.h"
#include "utils/DVBridgeDiagnosticLog.h"
#include "utils/DolbyVisionRpu.h"
#include "utils/StringUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <cstring>
#include <iterator>
#include <memory>
#include <mutex>
#include "dvbridge_metadata_bounds.h"
#ifdef HAVE_DVBRIDGE
#include "DVPlaybackPolicy.h"
#include "DVOutputSettings.h"
#include "HDR10SourceType.h"
#include <cstdlib>
#include <cmath>
extern "C"
{
#include "dvbridge_fel.h"
#include <libavutil/hwcontext.h>
#ifdef HAVE_LIBVA
#include <libavutil/hwcontext_vaapi.h>
#endif
}
#endif

extern "C" {
#include <libavcodec/defs.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libavutil/video_enc_params.h>
}

#ifndef TARGET_POSIX
#define RINT(x) ((x) >= 0 ? ((int)((x) + 0.5)) : ((int)((x) - 0.5)))
#else
#include <math.h>
#define RINT lrint
#endif

#ifdef HAVE_DVBRIDGE
namespace
{
bool CanUseDecodedHDR(const CDVDStreamInfo& hints)
{
  const bool inferredHDR10 = hints.hdrType == StreamHdrType::HDR_TYPE_HDR10 &&
                             hints.masteringMetadata &&
                             (hints.colorTransferCharacteristic == AVCOL_TRC_UNSPECIFIED ||
                              hints.colorTransferCharacteristic == AVCOL_TRC_BT2020_10);
  return (hints.hdrType == StreamHdrType::HDR_TYPE_NONE || inferredHDR10) &&
         !hints.dovi.dv_profile && !hints.dovi.rpu_present_flag && !hints.preferHybridHDR10Plus;
}

StreamHdrType DecodedHDR(AVColorTransferCharacteristic transfer)
{
  if (transfer == AVCOL_TRC_SMPTE2084)
    return StreamHdrType::HDR_TYPE_HDR10;
  if (transfer == AVCOL_TRC_ARIB_STD_B67)
    return StreamHdrType::HDR_TYPE_HLG;
  return StreamHdrType::HDR_TYPE_NONE;
}

char presentableDVPacket;
char decodeOnlyDVPacket;
struct FELBaseIdentity
{
  int64_t pts;
  uint64_t epoch;
};
}
#endif

enum DecoderState
{
  STATE_NONE,
  STATE_SW_SINGLE,
  STATE_HW_SINGLE,
  STATE_HW_FAILED,
  STATE_SW_MULTI
};

enum EFilterFlags {
  FILTER_NONE                =  0x0,
  FILTER_DEINTERLACE_BWDIF   =  0x1,  //< use first deinterlace mode
  FILTER_DEINTERLACE_ANY     =  0xf,  //< use any deinterlace mode
  FILTER_DEINTERLACE_FLAGGED = 0x10,  //< only deinterlace flagged frames
  FILTER_DEINTERLACE_HALFED  = 0x20,  //< do half rate deinterlacing
  FILTER_ROTATE              = 0x40,  //< rotate image according to the codec hints
};

//------------------------------------------------------------------------------
// Video Buffers
//------------------------------------------------------------------------------

class CVideoBufferFFmpeg : public CVideoBuffer
{
public:
  CVideoBufferFFmpeg(IVideoBufferPool &pool, int id);
  ~CVideoBufferFFmpeg() override;
  void GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES]) override;
  void GetStrides(int(&strides)[YuvImage::MAX_PLANES]) override;

  void SetRef(AVFrame *frame);
  void Unref();

protected:
  AVFrame* m_pFrame;
};

CVideoBufferFFmpeg::CVideoBufferFFmpeg(IVideoBufferPool &pool, int id)
: CVideoBuffer(id)
{
  m_pFrame = av_frame_alloc();
}

CVideoBufferFFmpeg::~CVideoBufferFFmpeg()
{
  av_frame_free(&m_pFrame);
}

void CVideoBufferFFmpeg::GetPlanes(uint8_t*(&planes)[YuvImage::MAX_PLANES])
{
  planes[0] = m_pFrame->data[0];
  planes[1] = m_pFrame->data[1];
  planes[2] = m_pFrame->data[2];
}

void CVideoBufferFFmpeg::GetStrides(int(&strides)[YuvImage::MAX_PLANES])
{
  strides[0] = m_pFrame->linesize[0];
  strides[1] = m_pFrame->linesize[1];
  strides[2] = m_pFrame->linesize[2];
}

void CVideoBufferFFmpeg::SetRef(AVFrame *frame)
{
  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, frame);
  m_pixFormat = (AVPixelFormat)m_pFrame->format;
}

void CVideoBufferFFmpeg::Unref()
{
  av_frame_unref(m_pFrame);
}

//------------------------------------------------------------------------------

class CVideoBufferPoolFFmpeg : public IVideoBufferPool
{
public:
  ~CVideoBufferPoolFFmpeg() override;
  void Return(int id) override;
  CVideoBuffer* Get() override;

protected:
  CCriticalSection m_critSection;
  std::vector<CVideoBufferFFmpeg*> m_all;
  std::deque<int> m_used;
  std::deque<int> m_free;
};

CVideoBufferPoolFFmpeg::~CVideoBufferPoolFFmpeg()
{
  for (auto buf : m_all)
  {
    delete buf;
  }
}

CVideoBuffer* CVideoBufferPoolFFmpeg::Get()
{
  std::unique_lock lock(m_critSection);

  CVideoBufferFFmpeg *buf = nullptr;
  if (!m_free.empty())
  {
    int idx = m_free.front();
    m_free.pop_front();
    m_used.push_back(idx);
    buf = m_all[idx];
  }
  else
  {
    int id = m_all.size();
    buf = new CVideoBufferFFmpeg(*this, id);
    m_all.push_back(buf);
    m_used.push_back(id);
  }

  buf->Acquire(GetPtr());
  return buf;
}

void CVideoBufferPoolFFmpeg::Return(int id)
{
  std::unique_lock lock(m_critSection);

  m_all[id]->Unref();
  auto it = m_used.begin();
  while (it != m_used.end())
  {
    if (*it == id)
    {
      m_used.erase(it);
      break;
    }
    else
      ++it;
  }
  m_free.push_back(id);
}

//------------------------------------------------------------------------------
// main class
//------------------------------------------------------------------------------

CDVDVideoCodecFFmpeg::CDropControl::CDropControl()
{
  Reset(true);
}

void CDVDVideoCodecFFmpeg::CDropControl::Reset(bool init)
{
  m_lastPTS = AV_NOPTS_VALUE;

  if (init || m_state != VALID)
  {
    m_count = 0;
    m_diffPTS = 0;
    m_state = INIT;
  }
}

void CDVDVideoCodecFFmpeg::CDropControl::Process(int64_t pts, bool drop)
{
  if (m_state == INIT)
  {
    if (pts != AV_NOPTS_VALUE && m_lastPTS != AV_NOPTS_VALUE)
    {
      m_diffPTS += pts - m_lastPTS;
      m_count++;
    }
    if (m_count > 10)
    {
      m_diffPTS = m_diffPTS / m_count;
      if (m_diffPTS > 0)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: calculated diff time: {}",
                  m_diffPTS);
        m_state = CDropControl::VALID;
        m_count = 0;
      }
    }
  }
  else if (m_state == VALID && !drop)
  {
    if (std::abs(pts - m_lastPTS - m_diffPTS) > m_diffPTS * 0.2)
    {
      m_count++;
      if (m_count > 5)
      {
        CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::CDropControl: lost diff");
        Reset(true);
      }
    }
    else
      m_count = 0;
  }
  m_lastPTS = pts;
}

enum AVPixelFormat CDVDVideoCodecFFmpeg::GetFormat(struct AVCodecContext * avctx, const AVPixelFormat * fmt)
{
  ICallbackHWAccel *cb = static_cast<ICallbackHWAccel*>(avctx->opaque);
  CDVDVideoCodecFFmpeg* ctx  = dynamic_cast<CDVDVideoCodecFFmpeg*>(cb);

  const char* pixFmtName = av_get_pix_fmt_name(*fmt);

  ctx->m_processInfo.SetVideoDimensions(avctx->coded_width, avctx->coded_height);

  // if frame threading is enabled hw accel is not allowed
  // 2nd condition:
  // fix an ffmpeg issue here, it calls us with an invalid profile
  // then a 2nd call with a valid one
  // 3rd condition:
  // no hw accel decodes the dependent layer of a multiview stream, and the
  // filter graph that packs the views is skipped entirely when one is attached
  if (ctx->m_decoderState != STATE_HW_SINGLE || ctx->m_multiview ||
      (avctx->codec_id == AV_CODEC_ID_VC1 && avctx->profile == AV_PROFILE_UNKNOWN))
  {
    AVPixelFormat defaultFmt = avcodec_default_get_format(avctx, fmt);
    pixFmtName = av_get_pix_fmt_name(defaultFmt);
    ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
    ctx->m_processInfo.SetSwDeinterlacingMethods();
    return defaultFmt;
  }

  // FFmpeg asks again on every SPS change, even if the decoder could carry on
  if (ctx->HasHardware())
  {
    for (const AVPixelFormat* cur = fmt; *cur != AV_PIX_FMT_NONE; cur++)
    {
      if (ctx->m_pHardware->Reuse(avctx, *cur))
        return *cur;
    }
  }

  // hardware decoder de-selected, restore standard ffmpeg
  if (ctx->HasHardware())
  {
    ctx->SetHardware(nullptr);
    avctx->get_buffer2 = avcodec_default_get_buffer2;
    avctx->slice_flags = 0;
    av_buffer_unref(&avctx->hw_frames_ctx);
  }

  const AVPixelFormat * cur = fmt;
  while (*cur != AV_PIX_FMT_NONE)
  {
    pixFmtName = av_get_pix_fmt_name(*cur);

    auto hwaccels = CDVDFactoryCodec::GetHWAccels();
    for (auto &hwaccel : hwaccels)
    {
      IHardwareDecoder *pDecoder(CDVDFactoryCodec::CreateVideoCodecHWAccel(hwaccel, ctx->m_hints,
                                                                           ctx->m_processInfo, *cur));
      if (pDecoder)
      {
        if (pDecoder->Open(avctx, ctx->m_pCodecContext, *cur))
        {
          ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
          ctx->SetHardware(pDecoder);
          return *cur;
        }
        pDecoder->Release();
      }
    }
    cur++;
  }

  ctx->m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");
  ctx->m_decoderState = STATE_HW_FAILED;
  return avcodec_default_get_format(avctx, fmt);
}

CDVDVideoCodecFFmpeg::CDVDVideoCodecFFmpeg(CProcessInfo& processInfo)
  : CDVDVideoCodec(processInfo),
    m_videoBufferPool(std::make_shared<CVideoBufferPoolFFmpeg>())
#ifdef HAVE_LIBPOSTPROC
    ,
    m_postProc(std::make_unique<CDVDVideoPPFFmpeg>(processInfo))
#endif
{
  m_decoderState = STATE_NONE;
}

CDVDVideoCodecFFmpeg::~CDVDVideoCodecFFmpeg()
{
  Dispose();
}

bool CDVDVideoCodecFFmpeg::Open(CDVDStreamInfo &hints, CDVDCodecOptions &options)
{
  if (hints.cryptoSession)
  {
    CLog::Log(LOGERROR,"CDVDVideoCodecFFmpeg::Open() CryptoSessions unsupported!");
    return false;
  }

  m_hints = hints;
  m_sourceMasteringMetadata.reset();
  m_sourceLightMetadata.reset();
  m_options = options;
#ifdef HAVE_DVBRIDGE
  m_dvNativeOutput = DVBRIDGE::RetainsDVSource(hints);
  m_dvSourceOwner.BeginStream();
  m_sdrExpansionBlocked = false;
  m_dvStartupReported = 0;
  m_dvDiagnosticGeneration = DVBRIDGE::DiagnosticGeneration();
  m_dvHasStreamDisplayMetadata = false;
  m_dvHasStreamLightMetadata = false;
#endif

  const int doviProfile = hints.dovi.dv_profile;
  m_av1HDR10Base = false;
  m_exportDoviRpu =
      (doviProfile == 5 || doviProfile == 7 || doviProfile == 8 || doviProfile == 10 ||
       doviProfile == 20) &&
      m_processInfo.WantsDolbyVisionRpu();
  m_av1DoviRpus.clear();

  const AVCodec* pCodec = nullptr;

  m_iOrientation = hints.orientation;

  m_formats.clear();
  m_formats = m_processInfo.GetPixFormats();
#if LIBAVFILTER_BUILD < AV_VERSION_INT(10, 6, 100)
  m_formats.push_back(AV_PIX_FMT_NONE); /* always add none to get a terminated list in ffmpeg world */
#endif
  m_processInfo.SetSwDeinterlacingMethods();
  m_processInfo.SetVideoInterlaced(false);

  // libdav1d av1 sw decoding is implemented as a separate decoder
  // in ffmpeg which is always found first when calling `avcodec_find_decoder`.
  // To get hwaccels we look for decoders registered for `av1` (unless sw decoding is enforced).
  // The decoder state check is needed to successfully fallback to sw decoding if
  // necessary (on retry).
  if (hints.codec == AV_CODEC_ID_AV1 && m_decoderState != STATE_HW_FAILED &&
      !(hints.codecOptions & CODEC_FORCE_SOFTWARE))
    pCodec = avcodec_find_decoder_by_name("av1");

  if (!pCodec)
    pCodec = avcodec_find_decoder(hints.codec);

  if(pCodec == NULL)
  {
    CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::Open() Unable to find codec {}", hints.codec);
    return false;
  }

  CLog::Log(LOGINFO, "CDVDVideoCodecFFmpeg::Open() Using codec: {}",
            pCodec->long_name ? pCodec->long_name : pCodec->name);

  m_pCodecContext = avcodec_alloc_context3(pCodec);
  if (!m_pCodecContext)
    return false;

  m_pCodecContext->opaque = static_cast<ICallbackHWAccel*>(this);
  m_pCodecContext->debug = 0;
  m_pCodecContext->workaround_bugs = FF_BUG_AUTODETECT;
  m_pCodecContext->get_format = GetFormat;
  m_pCodecContext->codec_tag = hints.codec_tag;

#if LIBAVCODEC_VERSION_MAJOR >= 60
  m_pCodecContext->flags = AV_CODEC_FLAG_COPY_OPAQUE;
#endif

  // setup threading model
  // P20.0 needs readable planes for the IPT fallback even during normal playback.
  if (doviProfile == 20 && hints.codec == AV_CODEC_ID_HEVC &&
      hints.dovi.dv_bl_signal_compatibility_id == 0 && !(hints.codecOptions & CODEC_FORCE_SOFTWARE))
  {
    m_decoderState = STATE_SW_MULTI;
    m_pCodecContext->thread_count = std::clamp(CServiceBroker::GetCPUInfo()->GetCPUCount(), 1, 16);
    m_pCodecContext->thread_type = FF_THREAD_FRAME;
  }
  else if (!(hints.codecOptions & CODEC_FORCE_SOFTWARE))
  {
    if (m_decoderState == STATE_NONE)
    {
      m_decoderState = STATE_HW_SINGLE;
    }
    else
    {
      int num_threads = CServiceBroker::GetCPUInfo()->GetCPUCount() * 3 / 2;
      num_threads = std::max(1, std::min(num_threads, 16));
      m_pCodecContext->thread_count = num_threads;
      m_decoderState = STATE_SW_MULTI;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - open frame threaded with {} threads",
                num_threads);
    }
  }
  else
    m_decoderState = STATE_SW_SINGLE;

  // if we don't do this, then some codecs seem to fail.
  m_pCodecContext->coded_height = hints.height;
  m_pCodecContext->coded_width = hints.width;
  m_pCodecContext->bits_per_coded_sample = hints.bitsperpixel;
  m_pCodecContext->bits_per_raw_sample = hints.bitdepth;

  if (hints.extradata)
  {
    m_pCodecContext->extradata =
        (uint8_t*)av_mallocz(hints.extradata.GetSize() + AV_INPUT_BUFFER_PADDING_SIZE);
    if (m_pCodecContext->extradata)
    {
      m_pCodecContext->extradata_size = hints.extradata.GetSize();
      memcpy(m_pCodecContext->extradata, hints.extradata.GetData(), hints.extradata.GetSize());
    }
  }

  // advanced setting override for skip loop filter (see avcodec.h for valid options)
  //! @todo allow per video setting?
  int iSkipLoopFilter = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_iSkipLoopFilter;
  if (iSkipLoopFilter != 0)
  {
    m_pCodecContext->skip_loop_filter = static_cast<AVDiscard>(iSkipLoopFilter);
  }

  // set any special options
  for(std::vector<CDVDCodecOption>::iterator it = options.m_keys.begin(); it != options.m_keys.end(); ++it)
  {
    av_opt_set(m_pCodecContext, it->m_name.c_str(), it->m_value.c_str(), 0);
  }

  m_multiview = false;
  m_multiviewPairer.Reset();
  m_mvHevcPacker.Reset();
  m_mvHevcBaseView = -1;
  m_stereoMode.clear();
  if (hints.multiview)
  {
    // Ask for every coded view rather than just the base layer. The views come
    // out as separate frames sharing one PTS. MV-HEVC packing preserves the
    // base view's Dolby Vision side data.
    if (av_opt_set(m_pCodecContext, "view_ids", "-1", AV_OPT_SEARCH_CHILDREN) < 0)
    {
      CLog::Log(LOGWARNING,
                "CDVDVideoCodecFFmpeg::{} - decoder has no multiview support, playing the base "
                "view only",
                __FUNCTION__);
      // The demuxer advertised the packed layout this decoder was expected to
      // produce. It is not going to, so say so rather than let the renderer
      // crop half of a single view.
      m_stereoMode = "mono";
    }
    else
    {
      m_multiview = true;
      m_stereoMode = hints.stereo_mode;

      // FFmpeg can decode consecutive HEVC pictures in parallel while preserving
      // the dependency between views of the same access unit. Slice threading
      // alone cannot parallelise titles with only one slice per eye.
      m_pCodecContext->thread_count =
          std::max(1, std::min(CServiceBroker::GetCPUInfo()->GetCPUCount(), 16));
      m_pCodecContext->thread_type =
          hints.codec == AV_CODEC_ID_HEVC ? FF_THREAD_FRAME : FF_THREAD_SLICE;
    }
  }

  if (doviProfile == 20 && hints.codec == AV_CODEC_ID_HEVC)
  {
    auto* config = av_packet_side_data_new(&m_pCodecContext->coded_side_data,
        &m_pCodecContext->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF, sizeof(hints.dovi), 0);
    if (!config)
    {
      avcodec_free_context(&m_pCodecContext);
      return false;
    }
    std::memcpy(config->data, &hints.dovi, sizeof(hints.dovi));
    // FFmpeg discards a bad RPU on CRC failure only with both flags.
    m_pCodecContext->err_recognition |= AV_EF_CRCCHECK | AV_EF_EXPLODE;
  }

  if (avcodec_open2(m_pCodecContext, pCodec, nullptr) < 0)
  {
    CLog::Log(LOGDEBUG,"CDVDVideoCodecFFmpeg::Open() Unable to open codec");
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pFrame = av_frame_alloc();
  if (!m_pFrame)
  {
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pDecodedFrame = av_frame_alloc();
  if (!m_pDecodedFrame)
  {
    av_frame_free(&m_pFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  m_pFilterFrame = av_frame_alloc();
  if (!m_pFilterFrame)
  {
    av_frame_free(&m_pFrame);
    av_frame_free(&m_pDecodedFrame);
    avcodec_free_context(&m_pCodecContext);
    return false;
  }

  UpdateName();
  const char* pixFmtName = av_get_pix_fmt_name(m_pCodecContext->pix_fmt);
  m_processInfo.SetVideoDimensions(m_pCodecContext->coded_width, m_pCodecContext->coded_height);
  m_processInfo.SetVideoPixelFormat(pixFmtName ? pixFmtName : "");

  m_dropCtrl.Reset(true);
  m_eof = false;
#ifdef HAVE_DVBRIDGE
  if (NeedsDVEnhancement())
  {
    AVCodecParameters* parameters = avcodec_parameters_alloc();
    if (!parameters)
      return m_hints.preferHybridHDR10Plus;
    int result = avcodec_parameters_from_context(parameters, m_pCodecContext);
    AVCodecParameters* enhancement = nullptr;
    if (result >= 0 && hints.doviDeclaredEL)
    {
      enhancement = avcodec_parameters_alloc();
      if (!enhancement)
        result = AVERROR(ENOMEM);
      else
      {
        enhancement->codec_type = AVMEDIA_TYPE_VIDEO;
        enhancement->codec_id = AV_CODEC_ID_HEVC;
        enhancement->width = hints.doviELWidth;
        enhancement->height = hints.doviELHeight;
        if (hints.doviELConfig)
        {
          enhancement->extradata_size = hints.doviELConfig.GetSize();
          enhancement->extradata = static_cast<uint8_t*>(
              av_mallocz(enhancement->extradata_size + AV_INPUT_BUFFER_PADDING_SIZE));
          if (!enhancement->extradata)
            result = AVERROR(ENOMEM);
          else
            std::memcpy(enhancement->extradata, hints.doviELConfig.GetData(),
                        enhancement->extradata_size);
        }
      }
    }
    else if (result >= 0 && hints.doviELConfig)
    {
      AVPacketSideData* side = av_packet_side_data_new(&parameters->coded_side_data,
          &parameters->nb_coded_side_data, AV_PKT_DATA_HEVC_CONF, hints.doviELConfig.GetSize(), 0);
      if (side)
        std::memcpy(side->data, hints.doviELConfig.GetData(), hints.doviELConfig.GetSize());
      else
        result = AVERROR(ENOMEM);
    }
    if (result >= 0)
      m_dvFel = {dvbridge_fel_create_layers(parameters, enhancement, AVRational{1, AV_TIME_BASE}),
                 dvbridge_fel_destroy};
    avcodec_parameters_free(&enhancement);
    avcodec_parameters_free(&parameters);
    if (!m_dvFel && !m_hints.preferHybridHDR10Plus)
      return false;
  }
#endif
  return true;
}

void CDVDVideoCodecFFmpeg::Dispose()
{
  m_mvHevcPacker.Reset();
#ifdef HAVE_DVBRIDGE
  m_dvPending.clear();
  m_dvFel.reset();
  m_dvEpochDrain = false;
  m_dvLayerEpoch = 0;
  m_dvVideoWindow = false;
  m_dvFailed = false;
  m_dvNativeOutput = false;
  m_rejectDVDevice = {};
#endif
  av_frame_free(&m_pFrame);
  av_frame_free(&m_pDecodedFrame);
  av_frame_free(&m_pFilterFrame);
  avcodec_free_context(&m_pCodecContext);

  if (m_pHardware)
  {
    m_pHardware->Release();
    m_pHardware = nullptr;
  }

  FilterClose();
}

void CDVDVideoCodecFFmpeg::SetFilters()
{
  // ask codec to do deinterlacing if possible
  EINTERLACEMETHOD mInt = m_processInfo.GetVideoSettings().m_InterlaceMethod;

  if (!m_processInfo.Supports(mInt))
    mInt = m_processInfo.GetFallbackDeintMethod();

  unsigned int filters = 0;

  if (mInt != VS_INTERLACEMETHOD_NONE && m_interlaced)
  {
    if (mInt == VS_INTERLACEMETHOD_DEINTERLACE)
      filters = FILTER_DEINTERLACE_ANY;
    else if (mInt == VS_INTERLACEMETHOD_DEINTERLACE_HALF)
      filters = FILTER_DEINTERLACE_ANY | FILTER_DEINTERLACE_HALFED;

    if (filters)
      filters |= FILTER_DEINTERLACE_FLAGGED;
  }

  if (m_codecControlFlags & DVD_CODEC_CTRL_ROTATE)
    filters |= FILTER_ROTATE;

  m_filters_next.clear();

  if (filters & FILTER_ROTATE)
  {
    switch(m_iOrientation)
    {
      case 90:
        m_filters_next += "transpose=1";
        break;
      case 180:
        m_filters_next += "vflip,hflip";
        break;
      case 270:
        m_filters_next += "transpose=2";
        break;
      default:
        break;
      }
  }

  if (filters & FILTER_DEINTERLACE_BWDIF)
  {
    if (filters & FILTER_DEINTERLACE_HALFED)
      m_filters_next = "bwdif=0:-1";
    else
      m_filters_next = "bwdif=1:-1";

    if (filters & FILTER_DEINTERLACE_FLAGGED)
      m_filters_next += ":1";
  }
}

void CDVDVideoCodecFFmpeg::UpdateName()
{
  if(m_pCodecContext->codec->name)
    m_name = std::string("ff-") + m_pCodecContext->codec->name;
  else
    m_name = "ffmpeg";

  if(m_pHardware)
    m_name += "-" + m_pHardware->Name();

  m_processInfo.SetVideoDecoderName(m_name, m_pHardware ? true : false);

  CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg - Updated codec: {}", m_name);
}

#if LIBAVCODEC_VERSION_MAJOR < 60
union pts_union
{
  double pts_d;
  int64_t pts_i;
};

static int64_t pts_dtoi(double pts)
{
  pts_union u;
  u.pts_d = pts;
  return u.pts_i;
}
#endif

bool CDVDVideoCodecFFmpeg::AddData(const DemuxPacket &packet)
{
  if (!m_pCodecContext)
    return true;

#ifdef HAVE_DVBRIDGE
  const auto& layer = packet.doviLayerTimes;
  if (!packet.pData && !layer.enhancement)
    return true;
  const bool hybridLayer = m_hints.dovi.dv_profile == 7 &&
                           (m_hints.preferHybridHDR10Plus || m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS);
  if ((m_dvFel || hybridLayer) && layer.valid && m_dvLayerEpoch && layer.epoch != m_dvLayerEpoch)
  {
    if (layer.epoch < m_dvLayerEpoch)
    {
      if (m_dvFel && !m_dvFailed && !m_hints.preferHybridHDR10Plus)
        CLog::Log(LOGERROR, "DV FEL: stale epoch={} current={}", layer.epoch, m_dvLayerEpoch);
      m_dvFailed = true;
      return true;
    }
    // Pictures from before the boundary are still inside the decoders. Refuse the packet
    // until GetPicture() has handed them over, or the end of the clip is never shown.
    if (m_dvEpochDrain || (m_startedInput && !m_eof))
    {
      m_dvEpochDrain = true;
      return false;
    }
    Reset(); // Both native decoders and pending pictures share this boundary.
  }
  const bool terminalEnhancement = layer.valid && layer.basePts == AV_NOPTS_VALUE &&
                                   layer.enhancementPts != AV_NOPTS_VALUE;
  if (!m_dvFel && terminalEnhancement)
    return true; // A terminal enhancement unit has no base picture to decode.
#else
  if (!packet.pData)
    return true;
#endif
  if (m_eof)
  {
    Reset();
  }

  if (packet.recoveryPoint)
    m_started = true;

#ifdef HAVE_DVBRIDGE
  if (!terminalEnhancement)
#endif
    m_dts = packet.dts;

#if LIBAVCODEC_VERSION_MAJOR < 60
  m_pCodecContext->reordered_opaque = pts_dtoi(packet.pts);
#endif

  AVPacket* avpkt = av_packet_alloc();
  if (!avpkt)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
              strerror(errno));
    return false;
  }

  avpkt->data = packet.pData;
  avpkt->size = packet.iSize;
  bool discard = packet.videoDecodeOnly;
#ifdef HAVE_DVBRIDGE
  const bool decodeOnly = discard || (layer.valid && !layer.presentable);
  if (layer.valid)
    avpkt->flags = layer.baseFlags & ~AV_PKT_FLAG_DISCARD;
  if ((m_dvFel && packet.videoWindowed) || (hybridLayer && (packet.videoWindowed || decodeOnly)))
    avpkt->opaque = decodeOnly ? &decodeOnlyDVPacket : &presentableDVPacket;
  discard = !m_dvFel && decodeOnly;
#endif
  if (discard)
    avpkt->flags |= AV_PKT_FLAG_DISCARD;
  constexpr double toAvTime = static_cast<double>(AV_TIME_BASE) / DVD_TIME_BASE;
  avpkt->dts = (packet.dts == DVD_NOPTS_VALUE)
                   ? AV_NOPTS_VALUE
                   : static_cast<int64_t>(packet.dts * toAvTime);
  avpkt->pts = (packet.pts == DVD_NOPTS_VALUE)
                   ? AV_NOPTS_VALUE
                   : static_cast<int64_t>(packet.pts * toAvTime);
#ifdef HAVE_DVBRIDGE
  if (m_dvFel && layer.valid && layer.basePts != AV_NOPTS_VALUE)
  {
    avpkt->opaque_ref = av_buffer_alloc(sizeof(FELBaseIdentity));
    if (!avpkt->opaque_ref)
    {
      if (!m_dvFailed && !m_hints.preferHybridHDR10Plus)
        CLog::Log(LOGERROR, "DV FEL: base identity allocation failed pts={}", avpkt->pts);
      av_packet_free(&avpkt);
      m_dvFailed = true;
      return true;
    }
    const FELBaseIdentity identity{layer.basePts, layer.epoch};
    std::memcpy(avpkt->opaque_ref->data, &identity, sizeof(identity));
  }
#endif
  avpkt->side_data = static_cast<AVPacketSideData*>(packet.pSideData);
  avpkt->side_data_elems = packet.iSideDataElems;

  int ret;
#ifdef HAVE_DVBRIDGE
  if (m_dvFel && layer.valid && layer.basePts == AV_NOPTS_VALUE)
    ret = 0; // An explicit terminal EL unit is not a BL access unit.
  else
#endif
    ret = avcodec_send_packet(m_pCodecContext, avpkt);
#ifdef HAVE_DVBRIDGE
  if (ret == 0 && layer.valid && (m_dvFel || hybridLayer))
  {
    m_dvLayerEpoch = layer.epoch;
    m_dvVideoWindow = packet.videoWindowed;
  }
  // Submit once, only after BL accepted the packet (Kodi retries EAGAIN).
  if (ret == 0 && m_dvFel)
  {
    const auto& timing = packet.doviLayerTimes;
    const dvbridge_fel_source source{timing.basePts, timing.enhancementPts,
        {timing.clockNum, timing.clockDen}, timing.epoch, timing.presentable && !(timing.baseFlags & AV_PKT_FLAG_DISCARD)};
    // The BL entered the decoder exactly once. Its companion AU can now be
    // admitted independently, using the source identities kept by the demuxer.
    const bool submitted = timing.valid ?
        dvbridge_fel_submit_layers(m_dvFel.get(), timing.enhancement.get(), &source) :
        dvbridge_fel_submit(m_dvFel.get(), avpkt);
    if (!submitted)
    {
      if (!m_dvFailed && !m_hints.preferHybridHDR10Plus)
        CLog::Log(LOGERROR, "DV FEL: {} input rejected pts={} epoch={}",
                  timing.valid ? "dual" : "packed", avpkt->pts, m_dvLayerEpoch);
      m_dvFailed = true;
    }
    else
      ReportDVStartup(2, "fel-input-accepted");
  }
#endif
  // FFmpeg doesn't export the AV1 RPU, so keep it for the frame with the same pts
  if (ret == 0 && m_exportDoviRpu && m_hints.codec == AV_CODEC_ID_AV1 && avpkt->pts != AV_NOPTS_VALUE)
  {
    std::vector<uint8_t> rpu = KODI::UTILS::DOLBYVISION::ExtractAv1Rpu(packet.pData, packet.iSize);
    if (!rpu.empty())
    {
      m_av1DoviRpus[avpkt->pts] = std::move(rpu);
      if (m_av1DoviRpus.size() > 64)
        m_av1DoviRpus.erase(m_av1DoviRpus.begin());
    }
  }


  //! @todo: properly handle avpkt side_data. this works around our improper use of the side_data
  // as we pass pointers to ffmpeg allocated memory for the side_data. we should really be allocating
  // and storing our own AVPacket. This will require some extensive changes.
  avpkt->side_data = nullptr;
  avpkt->side_data_elems = 0;
  av_packet_free(&avpkt);

#ifdef HAVE_DVBRIDGE
  if (m_dvFel && layer.valid && layer.basePts == AV_NOPTS_VALUE)
    return true;
#endif
  // try again
  if (ret == AVERROR(EAGAIN))
  {
    return false;
  }
  // error
  else if (ret)
  {
    // handle VC_NOBUFFER error for hw accel
    if (m_pHardware)
    {
      int result = m_pHardware->Check(m_pCodecContext);
      if (result == VC_NOBUFFER)
      {
        return false;
      }
    }
#ifdef HAVE_DVBRIDGE
    if (m_dvFel && layer.valid)
    {
      if (!m_dvFailed && !m_hints.preferHybridHDR10Plus)
        CLog::Log(LOGERROR, "DV FEL: base input rejected pts={} error={}", layer.basePts, ret);
      m_dvFailed = true;
      return true;
    }
#endif
  }

  m_iLastKeyframe++;
  // put a limit on convergence count to avoid huge mem usage on streams without keyframes
  if (m_iLastKeyframe > 300)
    m_iLastKeyframe = 300;

  m_startedInput = true;

  return true;
}

#ifdef HAVE_DVBRIDGE
void CDVDVideoCodecFFmpeg::ReportDVStartup(unsigned fact, const char* stage) noexcept
{
  if (!DVBRIDGE::DiagnosticsEnabled() || (m_dvStartupReported & fact)) return;
  m_dvStartupReported |= fact;
  DVBRIDGE::DiagnosticStartup(m_dvDiagnosticGeneration, m_dvSourceOwner.Stream(), stage, bool(m_dvFel),
                             m_dvPending.size());
}
#endif

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetPicture(VideoPicture* pVideoPicture)
{
#ifdef HAVE_DVBRIDGE
  if (m_dvEpochDrain && !(m_codecControlFlags & DVD_CODEC_CTRL_POLL))
  {
    // Drop requests belong to the incoming packet, never to the previous clip.
    const int flags = m_codecControlFlags;
    SetCodecControl((flags & ~(DVD_CODEC_CTRL_DROP | DVD_CODEC_CTRL_DROP_ANY)) | DVD_CODEC_CTRL_DRAIN);
    const auto result = GetPairedPicture(pVideoPicture);
    SetCodecControl(flags);
    // Retrying the new packet cannot recover a failed drain.
    if (result == VC_ERROR)
      return VC_FATAL;
    if (result != VC_EOF)
      return result;

    m_dvEpochDrain = false;
    m_eof = true;
    return VC_BUFFER;
  }
#endif
  return GetPairedPicture(pVideoPicture);
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetPairedPicture(VideoPicture* pVideoPicture)
{
#ifdef HAVE_DVBRIDGE
  if (m_dvFel)
  {
    // A hybrid probe can still resolve to an authored HDR10+ base.
    const auto reportFailure = [&](const char* reason)
    {
      if (!m_hints.preferHybridHDR10Plus)
        CLog::Log(LOGERROR, "DV FEL: {} pending={} epoch={} flags={}", reason, m_dvPending.size(),
                  m_dvLayerEpoch, m_codecControlFlags);
    };
    for (;;)
    {
      auto emit = [&]() -> VCReturn
      {
        while (!m_dvPending.empty())
        {
          auto& base = m_dvPending.front();
          const int64_t pairPts = m_dvLayerEpoch ? base->doviPairPts : base->doviSourcePts;
          if (pairPts == AV_NOPTS_VALUE || base->doviSourcePts == AV_NOPTS_VALUE)
          {
            reportFailure("missing picture timestamp");
            return VC_FATAL;
          }
          AVFrame* enhancement = nullptr;
          const auto& metadata = base->doviMetadata;
          const bool ownRpu = metadata.Binding() == base->doviSourceBinding &&
              (base->doviSourceInfo.frameRpu ||
               ((m_hints.codecOptions & CODEC_BLURAY_NAVIGATION) && m_dvLayerEpoch));
          const int result = ownRpu ?
              dvbridge_fel_take_mel(m_dvFel.get(), pairPts, &enhancement,
                                   metadata.Data(), metadata.Size()) :
              dvbridge_fel_take(m_dvFel.get(), pairPts, &enhancement);
          if (result == 2)
          {
            m_dvPending.pop_front();
            continue;
          }
          if (result < 0)
          {
#ifdef DVBRIDGE_FEL_RETIRED
            if (result == DVBRIDGE_FEL_RETIRED && ownRpu && !m_dvLayerEpoch &&
                !(m_hints.codecOptions & CODEC_BLURAY_NAVIGATION) &&
                DVBRIDGE::CanRetryFELBase(m_hints) && base->colorBits == 10 &&
                base->color_transfer == AVCOL_TRC_SMPTE2084 && !base->colorPrimariesGuessed &&
                base->color_primaries == AVCOL_PRI_BT2020 && base->color_space == AVCOL_SPC_BT2020_NCL)
            {
              reportFailure("repeated enhancement picture, HDR10 base available");
              return VC_FEL_BASE_RETRY;
            }
#endif
            CLog::Log(LOGERROR, "DV FEL: cannot pair {} pending base pictures; stopping without substitution",
                      m_dvPending.size());
            return VC_FATAL;
          }
          if (!result)
            return VC_NONE;
          if (m_dvLayerEpoch && (!base->doviMetadata.Data() ||
              !(base->doviMetadata.Binding() == base->doviSourceBinding)))
          {
            av_frame_free(&enhancement);
            reportFailure(metadata.Data() ? "metadata binding mismatch" : "missing metadata");
            return VC_FATAL;
          }
          if (result == 1)
          {
            // Keep the renderer's BL and EL timestamps on the same presentation clock.
            enhancement->pts = enhancement->best_effort_timestamp = base->doviSourcePts;
            ReportDVStartup(4, "el-decoded");
#ifdef HAVE_LIBVA
            if (base->iFlags & DVP_FLAG_DROPPED)
            {
              // Preroll bypasses the renderer's normal EL completion check. Consume
              // its decode report before retiring the image, as Kodi does for BL.
              const auto* frames = enhancement->hw_frames_ctx ?
                  reinterpret_cast<const AVHWFramesContext*>(enhancement->hw_frames_ctx->data) : nullptr;
              const auto* device = frames ?
                  reinterpret_cast<const AVVAAPIDeviceContext*>(frames->device_ctx->hwctx) : nullptr;
              if (!device || vaSyncSurface(device->display,
                  static_cast<VASurfaceID>(reinterpret_cast<uintptr_t>(enhancement->data[3]))) != VA_STATUS_SUCCESS)
              {
                CLog::Log(LOGERROR, "DV FEL: discarded picture decode did not complete at {}",
                          base->doviSourcePts);
                av_frame_free(&enhancement);
                return VC_FATAL;
              }
            }
#endif
            base->doviEnhancement = {enhancement, [](AVFrame* f) { av_frame_free(&f); }};
            // The pairing owner consumed the exact EL from this stream/reset epoch.
            base->doviEnhancementBinding = base->doviMetadata.Binding();
          }
          if (m_hints.preferHybridHDR10Plus)
          {
            m_dvPending.pop_front(); // Still probing: this was preroll or an invalid base.
            continue;
          }
          pVideoPicture->CopyRef(*base);
          m_dvPending.pop_front();
          ReportDVStartup(8, result == 3 ? "mel-metadata-only" : "fel-paired");
          return VC_PICTURE;
        }
        return VC_NONE;
      };
      VCReturn paired = emit();
      if (paired == VC_FATAL)
        break;
      if (paired != VC_NONE)
        return paired;
      if (m_dvFailed || dvbridge_fel_failed(m_dvFel.get()))
      {
        if (!m_dvFailed)
          reportFailure("enhancement decoder failed");
        break;
      }
      if (m_codecControlFlags & DVD_CODEC_CTRL_POLL)
        return VC_BUFFER;
      if (m_dvPending.size() >= DVEnhancementPendingPictures)
      {
        reportFailure("base queue full");
        break;
      }
      auto base = std::make_shared<VideoPicture>();
      base->Reset();
      VCReturn result = GetBasePicture(base.get());
      if (result == VC_PICTURE && base->hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS &&
          base->sourceSideData && base->sourceSideData->HDR10PlusIsPrimary())
      {
        // The first presentable BL selected authored HDR10+. Any older unpaired
        // pictures preceded that decision (preroll or invalid input).
        m_dvPending.clear();
        m_dvFel.reset();
        pVideoPicture->CopyRef(*base);
        return VC_PICTURE;
      }
      if (result == VC_FATAL && m_hints.preferHybridHDR10Plus)
        return result; // Failure decoding the base itself.
      if (m_pCodecContext->hw_frames_ctx)
      {
        auto* frames = reinterpret_cast<AVHWFramesContext*>(m_pCodecContext->hw_frames_ctx->data);
        if (!dvbridge_fel_device(m_dvFel.get(), frames->device_ref))
        {
          // The device becomes known only after decoding starts. A first-bind
          // refusal can keep the live base decoder; pairing errors stay fatal.
          if (!m_rejectDVDevice || result == VC_FATAL || !m_rejectDVDevice())
          {
            reportFailure("decoder device rejected");
            break;
          }
          m_rejectDVDevice = {};
          m_dvFel.reset();
          m_dvPending.clear();
          m_dvLayerEpoch = 0;
          m_dvVideoWindow = false;
          m_dvNativeOutput = false;
          if (result == VC_PICTURE)
            pVideoPicture->CopyRef(*base);
          return result;
        }
        if (m_rejectDVDevice)
          m_rejectDVDevice = {};
      }
      if (result == VC_PICTURE)
      {
        ReportDVStartup(1, "base-decoded");
        m_dvPending.push_back(std::move(base));
      }
      // Classify the last decoded BL before closing the enhancement stream.
      paired = emit();
      if (paired == VC_FATAL)
        break;
      if (paired != VC_NONE)
        return paired;
      if (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN)
      {
        if (result == VC_NONE)
          return VC_NONE; // A BL was consumed. Retry before acknowledging end of output.
        if (result == VC_ERROR || result == VC_REOPEN || result == VC_FLUSHED)
        {
          if (!m_hints.preferHybridHDR10Plus)
            CLog::Log(LOGERROR, "DV FEL: base failure during drain result={}", static_cast<int>(result));
          return VC_FATAL; // Terminal FEL cannot resume with a partial decoder epoch.
        }
      }
      if (result == VC_EOF || ((m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) &&
          ((m_hints.codecOptions & CODEC_BLURAY_NAVIGATION) || m_dvLayerEpoch ||
           dvbridge_fel_has_enhancement(m_dvFel.get()))))
      {
        const char* reason = nullptr;
        if (!dvbridge_fel_drain(m_dvFel.get(), &reason))
        {
          if (reason && !m_hints.preferHybridHDR10Plus)
            CLog::Log(LOGERROR, "DV FEL: {}; choose Kodi Default to play the Profile 7 HDR10 base", reason);
          break;
        }
        paired = emit();
        if (paired == VC_FATAL)
          break;
        if (paired != VC_NONE)
          return paired;
      }
      if (result == VC_EOF)
      {
        const bool recovering = dvbridge_fel_recovering(m_dvFel.get());
        if (recovering && !m_hints.preferHybridHDR10Plus)
          CLog::Log(LOGERROR, "DV FEL: no shared random-access picture before end of stream");
        if (recovering || !m_dvPending.empty())
        {
          if (!recovering)
            reportFailure("unmatched base at end of stream");
          break;
        }
      }
      if (result == VC_PICTURE && (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN))
        continue; // Retire internal preroll until a real picture or native EOF.
      return result == VC_PICTURE ? VC_BUFFER : result;
    }
    if (!m_hints.preferHybridHDR10Plus)
      return VC_FATAL;
    // The optional enhancement failed before a presentable BL proved the source.
    // Its absence still makes a later Dolby Vision decision fail, including after a seek.
    m_dvFel.reset();
    m_dvPending.clear();
  }
#endif
  auto result = GetBasePicture(pVideoPicture);
  while (result == VC_PICTURE && m_hints.preferHybridHDR10Plus)
  {
    pVideoPicture->Reset();
    result = GetBasePicture(pVideoPicture); // Discard unreadable/preroll input until a presentable BL.
  }
#ifdef CB1_HAS_HDR10_AI
  if (result == VC_PICTURE)
    DVBRIDGE::BindSDRPresentation(*pVideoPicture, m_dvSourceOwner, m_sdrExpansionBlocked);
#endif
#ifdef HAVE_DVBRIDGE
  // Hardware decoders can return a queued picture even when their metadata
  // callback rejected it. Never present an IPT base as the HLG fallback.
  if (result == VC_PICTURE && pVideoPicture->doviSourceInfo.p20Invalid)
    return VC_ERROR;
  if (result == VC_PICTURE && NeedsDVEnhancement())
    return VC_FATAL; // A verified Dolby Vision selection requires the missing enhancement.
  if (result == VC_PICTURE && m_dvNativeOutput)
    ReportDVStartup(1, "base-decoded");
#endif
  return result;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetBasePicture(VideoPicture* pVideoPicture)
{
  if (!m_startedInput)
  {
    return VC_BUFFER;
  }
  else if (m_eof)
  {
    return VC_EOF;
  }

  // handle hw accelerators first, they may have frames ready
  if (m_pHardware)
  {
    int flags = m_codecControlFlags;
    flags &= ~DVD_CODEC_CTRL_DRAIN;
#ifdef HAVE_DVBRIDGE
    if (m_dvFel) flags &= ~DVD_CODEC_CTRL_DROP_ANY;
#endif
    m_pHardware->SetCodecControl(flags);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, nullptr);
    if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        return VC_PICTURE;
      }
      else
        return VC_ERROR;
    }
    else if (ret == VC_BUFFER)
      ;
    else if (ret == VC_FATAL)
      return HandleHwFatal();
    else
      return ret;
  }
  else if (m_pFilterGraph && !m_filterEof)
  {
    CDVDVideoCodec::VCReturn ret = FilterProcess(nullptr);
    if (ret == VC_PICTURE)
    {
      if (!SetPictureParams(pVideoPicture))
        return VC_ERROR;
      return VC_PICTURE;
    }
    else if (ret == VC_BUFFER)
      ;
    else
      return ret;
  }

  // process ffmpeg
  if (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN)
  {
    AVPacket* avpkt = av_packet_alloc();
    if (!avpkt)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::{} - av_packet_alloc failed: {}", __FUNCTION__,
                strerror(errno));
      return VC_ERROR;
    }
    avpkt->data = nullptr;
    avpkt->size = 0;
    avpkt->dts = AV_NOPTS_VALUE;
    avpkt->pts = AV_NOPTS_VALUE;
    avcodec_send_packet(m_pCodecContext, avpkt);

    av_packet_free(&avpkt);
  }

  int ret = avcodec_receive_frame(m_pCodecContext, m_pDecodedFrame);

  if (m_decoderState == STATE_HW_FAILED && !m_pHardware)
    return VC_REOPEN;

  if(m_iLastKeyframe < m_pCodecContext->has_b_frames + 2)
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;

  if (ret == AVERROR_EOF)
  {
    if (PacksMVHEVC())
    {
      const auto result = GetMVHEVCPicture(nullptr, pVideoPicture);
      if (result != VC_NONE)
        return result;
      m_eof = true;
      return VC_EOF;
    }

    // next drain hw accel or filter
    if (m_pHardware)
    {
      int flags = m_codecControlFlags;
      flags |= DVD_CODEC_CTRL_DRAIN;
#ifdef HAVE_DVBRIDGE
      if (m_dvFel) flags &= ~DVD_CODEC_CTRL_DROP_ANY;
#endif
      m_pHardware->SetCodecControl(flags);
      int ret = m_pHardware->Decode(m_pCodecContext, nullptr);
      if (ret == VC_PICTURE)
      {
        if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
        {
          m_hwFailedCount = 0;
          return VC_PICTURE;
        }
        else
          return VC_ERROR;
      }
      else
      {
#ifdef HAVE_DVBRIDGE
        if (m_dvFel && ret != VC_BUFFER && ret != VC_EOF)
          return ret == VC_FATAL ? HandleHwFatal() : static_cast<VCReturn>(ret);
#endif
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof hw accel");
        return VC_EOF;
      }
    }
    else if (m_pFilterGraph && !m_filterEof)
    {
      int ret = FilterProcess(nullptr);
      if (ret == VC_PICTURE)
      {
        if (!SetPictureParams(pVideoPicture))
          return VC_ERROR;
        else
          return VC_PICTURE;
      }
      else
      {
        m_eof = true;
        CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof filter");
        return VC_EOF;
      }
    }
    else
    {
      m_eof = true;
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::GetPicture - eof");
      return VC_EOF;
    }
  }
  else if (ret == AVERROR(EAGAIN))
  {
    return VC_BUFFER;
  }
  else if (ret)
  {
    CLog::Log(LOGERROR, "{} - avcodec_receive_frame returned failure", __FUNCTION__);
    return VC_ERROR;
  }

  // FFmpeg produced a decoded frame. During terminal drain the hardware
  // may consume it without producing a picture until it sees more frames.
  const bool terminalDrain = (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN) &&
                             !(m_codecControlFlags & DVD_CODEC_CTRL_POLL);
#ifdef HAVE_DVBRIDGE
  const bool continueBaseDrain = terminalDrain && (m_pHardware || m_dvFel);
#else
  const bool continueBaseDrain = terminalDrain && m_pHardware;
#endif
  if (!m_multiview)
    UpdateDropControl(m_pDecodedFrame->best_effort_timestamp);

  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_KEY)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  // AV1 with keyframe-filtering=2 encodes hidden keyframes (show_frame=0) that
  // are decoded but never output. The first visible frame is INTER, not KEY.
  // The decoder only outputs frames with valid references, so trust it.
  else if (m_pCodecContext->codec_id == AV_CODEC_ID_AV1 && !m_started)
  {
    m_started = true;
    m_iLastKeyframe = m_pCodecContext->has_b_frames + 2;
  }
  if (m_pDecodedFrame->flags & AV_FRAME_FLAG_INTERLACED)
    m_interlaced = true;
  else
    m_interlaced = false;

  if (!m_processInfo.GetVideoInterlaced() && m_interlaced)
    m_processInfo.SetVideoInterlaced(m_interlaced);

  if (!m_started)
  {
    int frames = 300;
    if (m_dropCtrl.m_state == CDropControl::VALID)
      frames = static_cast<int>(6000000 / m_dropCtrl.m_diffPTS);
    else if (m_multiview && m_hints.fpsrate > 0 && m_hints.fpsscale > 0)
      frames = static_cast<int>(
          std::clamp<int64_t>(6LL * m_hints.fpsrate / m_hints.fpsscale, 1, 300));
    if (m_iLastKeyframe >= frames && m_pDecodedFrame->pict_type == AV_PICTURE_TYPE_I)
    {
      m_started = true;
    }
    else
    {
      av_frame_unref(m_pDecodedFrame);
      return continueBaseDrain ? VC_NONE : VC_BUFFER;
    }
  }

  // push the frame to hw decoder for further processing
  if (m_pHardware)
  {
    av_frame_unref(m_pFrame);
    av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    CDVDVideoCodec::VCReturn ret = m_pHardware->Decode(m_pCodecContext, m_pFrame);
    if (ret == VC_FLUSHED)
    {
      Reset();
      return ret;
    }
    else if (ret == VC_FATAL)
    {
      return HandleHwFatal();
    }
    else if (ret == VC_PICTURE)
    {
      if (m_pHardware->GetPicture(m_pCodecContext, pVideoPicture))
      {
        m_hwFailedCount = 0;
        return VC_PICTURE;
      }
      else
        return VC_ERROR;
    }

    return ret == VC_BUFFER && continueBaseDrain ? VC_NONE : ret;
  }
  else if (PacksMVHEVC())
  {
    return GetMVHEVCPicture(m_pDecodedFrame, pVideoPicture);
  }
  // process filters for sw decoding
  else
  {
    SetFilters();

    bool need_scale = std::ranges::find(m_formats, m_pCodecContext->pix_fmt) == m_formats.end();

    bool need_reopen = false;
    if (m_filters != m_filters_next)
      need_reopen = true;

    if (!m_filters_next.empty() && m_filterEof)
      need_reopen = true;

    if (m_pFilterIn)
    {
      if (m_pFilterIn->outputs[0]->format != m_pCodecContext->pix_fmt ||
          m_pFilterIn->outputs[0]->w != m_pCodecContext->width ||
          m_pFilterIn->outputs[0]->h != m_pCodecContext->height)
        need_reopen = true;
    }

    // the multiview graph packs the two views together, so it has to stay up
    // for the whole stream even when no other filtering is wanted
    if (m_multiview && m_filterEof)
      need_reopen = true;

    // try to setup new filters
    if (need_reopen || ((need_scale || m_multiview) && m_pFilterGraph == nullptr))
    {
      m_filters = m_filters_next;

      if (FilterOpen(m_filters, need_scale) < 0)
        FilterClose();
    }

    if (m_pFilterGraph && !m_filterEof)
    {
      CDVDVideoCodec::VCReturn ret = FilterProcess(m_pDecodedFrame);
      if (ret != VC_PICTURE)
        return VC_NONE;
    }
    else
    {
      av_frame_unref(m_pFrame);
      av_frame_move_ref(m_pFrame, m_pDecodedFrame);
    }

    if (!SetPictureParams(pVideoPicture))
      return VC_ERROR;
    else
      return VC_PICTURE;
  }

  return VC_NONE;
}

bool CDVDVideoCodecFFmpeg::PacksMVHEVC() const
{
  return m_multiview && m_hints.codec == AV_CODEC_ID_HEVC;
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::GetMVHEVCPicture(AVFrame* frame,
                                                            VideoPicture* picture)
{
#if FFMPEG_HAVE_MULTIVIEW
  if (frame && m_mvHevcBaseView < 0)
  {
    unsigned count{0};
    int64_t first{-1};
    if (av_opt_get_array_size(m_pCodecContext, "view_ids_available", AV_OPT_SEARCH_CHILDREN,
                              &count) >= 0 &&
        count > 0 &&
        av_opt_get_array(m_pCodecContext, "view_ids_available", AV_OPT_SEARCH_CHILDREN, 0, 1,
                         AV_OPT_TYPE_INT64, &first) >= 0)
      m_mvHevcBaseView = static_cast<int>(first);
  }
#endif

  const bool baseOnRight = m_hints.stereo_mode == "right_left";
#ifdef HAVE_DVBRIDGE
  if (m_hints.dovi.dv_profile == 20)
  {
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const auto mode = static_cast<RenderStereoMode>(
        settings->GetInt(CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE));
    m_mvHevcPacker.SelectView(mode == RenderStereoMode::MONO,
                              m_processInfo.GetVideoSettings().m_StereoInvert,
                              m_hints.dovi.dv_bl_signal_compatibility_id == 0);
  }
#endif
  const auto fallbacks = m_mvHevcPacker.BaseFallbacks();
  const int result = frame ? m_mvHevcPacker.Push(frame, m_pFrame, m_mvHevcBaseView, baseOnRight)
                           : m_mvHevcPacker.Drain(m_pFrame, baseOnRight);
  if (result < 0)
  {
    CLog::Log(LOGERROR, "MV-HEVC: could not pack the decoded views ({})", result);
    return VC_ERROR;
  }
  if (result == 0)
    return VC_NONE;

  const auto total = m_mvHevcPacker.BaseFallbacks();
  if (total != fallbacks && (total == 1 || total % 120 == 0))
    CLog::Log(LOGWARNING, "MV-HEVC: missing or incompatible second view, base view used {} times", total);

  if (m_pFrame->pts != AV_NOPTS_VALUE)
  {
    if (m_dropCtrl.m_lastPTS == AV_NOPTS_VALUE)
      m_dropCtrl.Reset(true);
    UpdateDropControl(m_pFrame->pts);
  }
  return SetPictureParams(picture) ? VC_PICTURE : VC_ERROR;
}

void CDVDVideoCodecFFmpeg::UpdateDropControl(int64_t pts)
{
  if (m_pCodecContext->skip_frame > AVDISCARD_DEFAULT)
  {
    if (m_dropCtrl.m_state == CDropControl::VALID &&
        m_dropCtrl.m_lastPTS != AV_NOPTS_VALUE && pts != AV_NOPTS_VALUE &&
        pts > (m_dropCtrl.m_lastPTS + m_dropCtrl.m_diffPTS * 1.5))
    {
      m_droppedFrames++;
      if (m_interlaced)
        m_droppedFrames++;
    }
  }
  m_dropCtrl.Process(pts, m_pCodecContext->skip_frame > AVDISCARD_DEFAULT);
}

bool CDVDVideoCodecFFmpeg::SetPictureParams(VideoPicture* pVideoPicture)
{
  if (!GetPictureCommon(pVideoPicture))
    return false;

  pVideoPicture->iFlags |= m_pFrame->data[0] ? 0 : DVP_FLAG_DROPPED;

  if (pVideoPicture->videoBuffer)
    pVideoPicture->videoBuffer->Release();
  pVideoPicture->videoBuffer = nullptr;

  CVideoBufferFFmpeg *buffer = dynamic_cast<CVideoBufferFFmpeg*>(m_videoBufferPool->Get());
  buffer->SetRef(m_pFrame);
  pVideoPicture->videoBuffer = buffer;

  if (m_postProc && m_processInfo.GetVideoSettings().m_PostProcess)
  {
    m_postProc->SetType(
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoPPFFmpegPostProc,
        false);
    m_postProc->Process(pVideoPicture);
  }

  return true;
}

void CDVDVideoCodecFFmpeg::Reset()
{
  m_sourceMasteringMetadata.reset();
  m_sourceLightMetadata.reset();
#ifdef HAVE_DVBRIDGE
  m_dvSourceOwner.Seek();
  m_dvPending.clear();
  dvbridge_fel_reset(m_dvFel.get());
  m_dvFailed = false;
  m_dvEpochDrain = false;
  m_dvLayerEpoch = 0;
  m_dvVideoWindow = false;
#endif
  m_started = false;
  m_startedInput = false;
  m_interlaced = false;
  m_decoderPts = DVD_NOPTS_VALUE;
  m_skippedDeint = 0;
  m_droppedFrames = 0;
  m_eof = false;
  m_iLastKeyframe = m_pCodecContext->has_b_frames;
  avcodec_flush_buffers(m_pCodecContext);
  av_frame_unref(m_pFrame);

  if (m_pHardware)
    m_pHardware->Reset();

  m_av1DoviRpus.clear();

  m_filters = "";
  m_multiviewPairer.Reset();
  m_mvHevcPacker.Reset();
  m_mvHevcBaseView = -1;
  FilterClose();
  m_dropCtrl.Reset(false);
}

#ifdef HAVE_DVBRIDGE
bool CDVDVideoCodecFFmpeg::ReprimeDVEnhancement(std::unique_ptr<CDVDVideoCodec>& codec,
                                                std::function<bool()> rejectDevice)
{
  auto* current = dynamic_cast<CDVDVideoCodecFFmpeg*>(codec.get());
  if (!current || current->m_hints.dovi.dv_profile != 7 ||
      !current->m_hints.dovi.el_present_flag || current->m_hints.preferHybridHDR10Plus ||
      current->m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS)
    return false;
  if (current->m_dvFel)
    return true;
  if (!DVBRIDGE::WantsNativeOutput(current->m_hints))
    return false;

  // Kodi Default opened a base-only decoder. The hardware pool and EL decoder
  // must be negotiated together before the first packet of the new seek.
  auto replacement = std::make_unique<CDVDVideoCodecFFmpeg>(current->m_processInfo);
  if (!replacement->Open(current->m_hints, current->m_options) || !replacement->m_dvFel)
  {
    current->UpdateName();
    return false;
  }
  replacement->m_rejectDVDevice = std::move(rejectDevice);
  codec = std::move(replacement);
  return true;
}
#endif

void CDVDVideoCodecFFmpeg::Reopen()
{
  Dispose();
  // Replay can start on the last PTS seen by the previous decoder.
  m_decoderPts = DVD_NOPTS_VALUE;
  m_dts = DVD_NOPTS_VALUE;
  if (!Open(m_hints, m_options))
  {
    Dispose();
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::HandleHwFatal()
{
  m_hwFailedCount++;
  CLog::Log(LOGWARNING,
            "CDVDVideoCodecFFmpeg::{} - hw decode failure {} (consecutive), retrying hardware",
            __FUNCTION__, m_hwFailedCount);
  m_decoderState = STATE_NONE;
  return VC_REOPEN;
}

static bool HybridProbePicture(const AVFrame* frame, int codecFlags)
{
  return frame && frame->best_effort_timestamp != AV_NOPTS_VALUE && !frame->decode_error_flags &&
         !(frame->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) &&
         !(codecFlags & DVD_CODEC_CTRL_DROP);
}

#ifdef HAVE_DVBRIDGE
static bool UseAV1HDR10Base(const CDVDStreamInfo& hints, const AVFrame* frame, AVPixelFormat format)
{
  const auto& config = hints.dovi;
  if (hints.codec != AV_CODEC_ID_AV1 || config.dv_profile != 10 || config.el_present_flag ||
      !config.bl_present_flag || !config.rpu_present_flag ||
      (config.dv_bl_signal_compatibility_id != 1 && config.dv_bl_signal_compatibility_id != 6) ||
      !frame || frame->color_primaries != AVCOL_PRI_BT2020 ||
      frame->color_trc != AVCOL_TRC_SMPTE2084 || frame->colorspace != AVCOL_SPC_BT2020_NCL ||
      frame->color_range != AVCOL_RANGE_MPEG)
    return false;

  // Some AV1 transcodes retain an RPU that requires the original HEVC residual.
  const auto* sd = av_frame_get_side_data(frame, AV_FRAME_DATA_DOVI_METADATA);
  if (!sd || !dvbridge_metadata_bounds(sd->data, sd->size))
    return false;
  const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(sd->data);
  const auto* desc = av_pix_fmt_desc_get(
      format == AV_PIX_FMT_NONE ? static_cast<AVPixelFormat>(frame->format) : format);
  return desc && desc->comp[0].depth == 10 && !av_dovi_get_header(metadata)->disable_residual_flag &&
         !dvbridge_dv_is_mel(metadata);
}
#endif

void CDVDVideoCodecFFmpeg::CaptureSourceSideData(VideoPicture* pVideoPicture)
{
  // Capture original native source facts before any bridge/AI/output mutation.
  // This is deliberately independent of HAVE_DVBRIDGE and output eligibility.
  if (const auto* sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
  {
    if (sd->data && sd->size == sizeof(AVMasteringDisplayMetadata))
      m_sourceMasteringMetadata = *reinterpret_cast<const AVMasteringDisplayMetadata*>(sd->data);
    else
      m_sourceMasteringMetadata.reset();
  }
  if (const auto* sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL))
  {
    if (sd->data && sd->size == sizeof(AVContentLightMetadata))
      m_sourceLightMetadata = *reinterpret_cast<const AVContentLightMetadata*>(sd->data);
    else
      m_sourceLightMetadata.reset();
  }
  using Hybrid = VideoSourceSideData::Hybrid;
  const bool wasDV = m_hints.dovi.dv_profile != 0;
  bool presentable = m_hints.preferHybridHDR10Plus && HybridProbePicture(m_pFrame, m_codecControlFlags);
#ifdef HAVE_DVBRIDGE
  if (presentable && (m_pFrame->opaque == &decodeOnlyDVPacket ||
                      (m_dvVideoWindow && m_pFrame->opaque != &presentableDVPacket)))
    presentable = false;
#endif
  auto hybrid = wasDV && m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS ?
      Hybrid::HDR10Plus : Hybrid::DolbyVision;
#ifdef HAVE_DVBRIDGE
  m_av1HDR10Base = UseAV1HDR10Base(m_hints, m_pFrame, m_pCodecContext->sw_pix_fmt);
  if (m_av1HDR10Base)
    hybrid = Hybrid::HDR10Base;
#endif
  if (presentable)
  {
    const auto format = m_pCodecContext->sw_pix_fmt == AV_PIX_FMT_NONE ?
        static_cast<AVPixelFormat>(m_pFrame->format) : m_pCodecContext->sw_pix_fmt;
    const auto* desc = av_pix_fmt_desc_get(format);
    auto transfer = m_pFrame->color_trc;
    if (transfer == AVCOL_TRC_UNSPECIFIED)
      transfer = m_pCodecContext->color_trc != AVCOL_TRC_UNSPECIFIED ?
          m_pCodecContext->color_trc : m_hints.colorTransferCharacteristic;
    auto primaries = m_pFrame->color_primaries;
    if (primaries == AVCOL_PRI_UNSPECIFIED)
      primaries = m_pCodecContext->color_primaries != AVCOL_PRI_UNSPECIFIED ?
          m_pCodecContext->color_primaries : m_hints.colorPrimaries;
    if (desc && desc->comp[0].depth >= 10 && transfer == AVCOL_TRC_SMPTE2084 &&
        primaries == AVCOL_PRI_BT2020)
      hybrid = Hybrid::ProbeHDR10Plus;
  }

  pVideoPicture->sourceSideData = VideoSourceSideData::Capture(
      m_videoProcessingGeneration, ++m_videoSourceSerial, m_pCodecContext->codec_id,
      m_pFrame, m_hints.dovi.dv_profile ? &m_hints.dovi : nullptr,
      m_sourceMasteringMetadata ? &*m_sourceMasteringMetadata : m_hints.masteringMetadata.get(),
      m_sourceLightMetadata ? &*m_sourceLightMetadata : m_hints.contentLightMetadata.get(), hybrid);

  if (presentable)
  {
    m_hints.preferHybridHDR10Plus = false;
    if (pVideoPicture->sourceSideData && pVideoPicture->sourceSideData->HDR10PlusIsPrimary())
      m_hints.hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
    CLog::Log(LOGINFO, "Hybrid Dolby Vision / HDR10+ playback source: {}",
              m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS ? "HDR10+" : "Dolby Vision");
  }
}

bool CDVDVideoCodecFFmpeg::GetPictureCommon(VideoPicture* pVideoPicture)
{
  CaptureSourceSideData(pVideoPicture);
  if (pVideoPicture->sourceSideData && pVideoPicture->sourceSideData->RejectedSections())
  {
    static thread_local uint64_t rejectedGeneration{};
    static thread_local unsigned rejectedSections{};
    if (rejectedGeneration != m_videoProcessingGeneration)
    {
      rejectedGeneration = m_videoProcessingGeneration;
      rejectedSections = 0;
    }
    const auto sections = pVideoPicture->sourceSideData->RejectedSections();
    if (sections & ~rejectedSections)
      DVBRIDGE::DiagnosticLog(LOGDEBUG, "Native source side-data omitted: sections={}", sections);
    rejectedSections |= sections;
  }
  if (!m_pFrame)
    return false;

  pVideoPicture->iWidth = m_pFrame->width;
  pVideoPicture->iHeight = m_pFrame->height;

  /* crop of 10 pixels if demuxer asked it */
  if(m_pCodecContext->coded_width  && m_pCodecContext->coded_width  < (int)pVideoPicture->iWidth
                                   && m_pCodecContext->coded_width  > (int)pVideoPicture->iWidth  - 10)
    pVideoPicture->iWidth = m_pCodecContext->coded_width;

  if(m_pCodecContext->coded_height && m_pCodecContext->coded_height < (int)pVideoPicture->iHeight
                                   && m_pCodecContext->coded_height > (int)pVideoPicture->iHeight - 10)
    pVideoPicture->iHeight = m_pCodecContext->coded_height;

  double aspect_ratio;

  /* use variable in the frame */
  AVRational pixel_aspect = m_pFrame->sample_aspect_ratio;

  if (pixel_aspect.num == 0)
    aspect_ratio = 0;
  else
    aspect_ratio = av_q2d(pixel_aspect) * pVideoPicture->iWidth / pVideoPicture->iHeight;

  if (aspect_ratio <= 0.0)
    aspect_ratio = static_cast<double>(pVideoPicture->iWidth) / pVideoPicture->iHeight;

  if (m_DAR != aspect_ratio)
  {
    m_DAR = aspect_ratio;
    m_processInfo.SetVideoDAR(static_cast<float>(m_DAR));
  }

  /* XXX: we suppose the screen has a 1.0 pixel ratio */ // CDVDVideo will compensate it.
  pVideoPicture->iDisplayHeight = pVideoPicture->iHeight;
  pVideoPicture->iDisplayWidth  = ((int)RINT(pVideoPicture->iHeight * aspect_ratio)) & -3;
  if (pVideoPicture->iDisplayWidth > pVideoPicture->iWidth)
  {
    pVideoPicture->iDisplayWidth  = pVideoPicture->iWidth;
    pVideoPicture->iDisplayHeight = ((int)RINT(pVideoPicture->iWidth / aspect_ratio)) & -3;
  }


  pVideoPicture->pts = DVD_NOPTS_VALUE;

  AVDictionaryEntry * entry = av_dict_get(m_pFrame->metadata, "stereo_mode", NULL, 0);
  if(entry && entry->value)
  {
    pVideoPicture->stereoMode = (const char*)entry->value;
  }
  // a stream whose views the decoder packs itself carries no such tag - the
  // mode is the one the packing produced
  else if (!m_stereoMode.empty())
    pVideoPicture->stereoMode = m_stereoMode;
  else
    pVideoPicture->stereoMode.clear();

  pVideoPicture->iRepeatPicture = 0.5 * m_pFrame->repeat_pict;
  pVideoPicture->iFlags = 0;
  pVideoPicture->iFlags |= m_pFrame->flags & AV_FRAME_FLAG_INTERLACED ? DVP_FLAG_INTERLACED : 0;
  pVideoPicture->iFlags |=
      m_pFrame->flags & AV_FRAME_FLAG_TOP_FIELD_FIRST ? DVP_FLAG_TOP_FIELD_FIRST : 0;

  if (m_codecControlFlags & DVD_CODEC_CTRL_DROP)
  {
    pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
  }

  // sw_pix_fmt is unset for a decoder that allocates its own frames, since it reaches neither
  // place libavcodec assigns it. Fall back to the frame, which is the picture actually handed to
  // the renderer, but never to a hardware surface, which describes no layout.
  pVideoPicture->pixelFormat = m_pCodecContext->sw_pix_fmt;
  if (pVideoPicture->pixelFormat == AV_PIX_FMT_NONE)
  {
    const auto frameFormat = static_cast<AVPixelFormat>(m_pFrame->format);
    const AVPixFmtDescriptor* frameDesc = av_pix_fmt_desc_get(frameFormat);
    if (frameDesc && !(frameDesc->flags & AV_PIX_FMT_FLAG_HWACCEL))
    {
      pVideoPicture->pixelFormat = frameFormat;
    }
  }

  pVideoPicture->chroma_position = m_pCodecContext->chroma_sample_location;
  pVideoPicture->color_primaries = m_pCodecContext->color_primaries == AVCOL_PRI_UNSPECIFIED ? m_hints.colorPrimaries : m_pCodecContext->color_primaries;
  pVideoPicture->m_originalColorPrimaries = pVideoPicture->color_primaries;
  pVideoPicture->color_transfer = m_pCodecContext->color_trc == AVCOL_TRC_UNSPECIFIED ? m_hints.colorTransferCharacteristic : m_pCodecContext->color_trc;
  pVideoPicture->color_space = m_pCodecContext->colorspace == AVCOL_SPC_UNSPECIFIED ? m_hints.colorSpace : m_pCodecContext->colorspace;
  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(pVideoPicture->pixelFormat);
  pVideoPicture->colorBits = desc ? desc->comp[0].depth : 8;

  if (m_pCodecContext->color_range == AVCOL_RANGE_JPEG ||
    m_pCodecContext->pix_fmt == AV_PIX_FMT_YUVJ420P)
    pVideoPicture->color_range = 1;
  else
    pVideoPicture->color_range = m_hints.colorRange == AVCOL_RANGE_JPEG ? 1 : 0;

  //! @todo: ffmpeg doesn't seem like they know how they want to handle this.
  // av_frame_get_qp_table is deprecated but there doesn't seem to be a valid
  // replacement. the following is basically what av_frame_get_qp_table does
  // internally so we can avoid the deprecation warning however it may still
  // break in the future because some definitions are guarded and may be removed.

  pVideoPicture->qp_table = nullptr;
  pVideoPicture->qstride = 0;
  pVideoPicture->qscale_type = 0;

  pVideoPicture->hdrType = m_hints.hdrType;
  if (m_av1HDR10Base)
  {
#ifdef HAVE_DVBRIDGE
    if (m_dvNativeOutput)
      ReportDVStartup(1, "av1-hdr10-base");
#endif
    pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
    pVideoPicture->color_primaries = m_pFrame->color_primaries;
    pVideoPicture->m_originalColorPrimaries = m_pFrame->color_primaries;
    pVideoPicture->color_transfer = m_pFrame->color_trc;
    pVideoPicture->color_space = m_pFrame->colorspace;
    pVideoPicture->color_range = 0;
  }
  const bool p20 = m_hints.codec == AV_CODEC_ID_HEVC && m_hints.dovi.dv_profile == 20;
  if (p20 && m_hints.dovi.dv_bl_signal_compatibility_id == 4)
  {
    // Preserve the Dolby configuration for diagnostics, while presenting the
    // compatible base layer through the ordinary HLG output.
    pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HLG;
    pVideoPicture->color_primaries = AVCOL_PRI_BT2020;
    pVideoPicture->m_originalColorPrimaries = AVCOL_PRI_BT2020;
    pVideoPicture->color_transfer = AVCOL_TRC_ARIB_STD_B67;
    pVideoPicture->color_space = AVCOL_SPC_BT2020_NCL;
  }
#ifdef HAVE_DVBRIDGE
  bool retainStaticDV = m_dvNativeOutput;
#endif

#if defined(TARGET_DARWIN_TVOS)
  // Adaptive manifests may omit HDR signaling even when the decoded HEVC
  // picture identifies an HDR10/HLG base layer. A Dolby Vision fallback is
  // valid only when its profile and compatibility ID say so explicitly.
  if ((pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE ||
       pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION) &&
      pVideoPicture->color_primaries == AVCOL_PRI_BT2020)
  {
    const bool noDolbyVision =
        pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE && m_hints.dovi.dv_profile == 0;
    if (pVideoPicture->color_transfer == AVCOL_TRC_SMPTE2084 &&
        (noDolbyVision || m_hints.HasHDR10DolbyVisionBaseLayer()))
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10;
    else if (pVideoPicture->color_transfer == AVCOL_TRC_ARIB_STD_B67 &&
             (noDolbyVision || m_hints.HasHLGDolbyVisionBaseLayer()))
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HLG;
  }
#elif defined(HAVE_DVBRIDGE)
  // DASH may omit the transfer, and HEVC can signal HLG in an alternative
  // transfer SEI. Keep the native circuit and output transfer on the same frame.
  if (CanUseDecodedHDR(m_hints))
  {
    if (m_pFrame->color_trc != AVCOL_TRC_UNSPECIFIED &&
        (DecodedHDR(m_pFrame->color_trc) != StreamHdrType::HDR_TYPE_NONE ||
         DecodedHDR(pVideoPicture->color_transfer) != StreamHdrType::HDR_TYPE_NONE))
    {
      pVideoPicture->color_transfer = m_pFrame->color_trc;
      if (m_pFrame->color_primaries != AVCOL_PRI_UNSPECIFIED)
      {
        pVideoPicture->color_primaries = m_pFrame->color_primaries;
        pVideoPicture->m_originalColorPrimaries = m_pFrame->color_primaries;
      }
    }

    const auto decoded = DecodedHDR(pVideoPicture->color_transfer);
    if (decoded != StreamHdrType::HDR_TYPE_NONE)
      pVideoPicture->hdrType = decoded;
  }
#endif

  AVFrameSideData* sd;

  // https://github.com/FFmpeg/FFmpeg/blob/991d417692/doc/APIchanges#L18-L20
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_VIDEO_ENC_PARAMS);
  if (sd)
  {
    unsigned int mb_h = (m_pFrame->height + 15) / 16;
    unsigned int mb_w = (m_pFrame->width + 15) / 16;
    unsigned int nb_mb = mb_h * mb_w;
    unsigned int block_idx;

    auto par = reinterpret_cast<AVVideoEncParams*>(sd->data);
    if (par->type == AV_VIDEO_ENC_PARAMS_MPEG2 && (par->nb_blocks == 0 || par->nb_blocks == nb_mb))
    {
      pVideoPicture->qstride = mb_w;
      pVideoPicture->qscale_type = par->type;
      pVideoPicture->qp_table = static_cast<int8_t*>(av_malloc(nb_mb));
      for (block_idx = 0; block_idx < nb_mb; block_idx++)
      {
        AVVideoBlockParams* b = av_video_enc_params_block(par, block_idx);
        pVideoPicture->qp_table[block_idx] = par->qp + b->delta_qp;
      }
    }
  }

  pVideoPicture->pict_type = m_pFrame->pict_type;

  // metadata
  pVideoPicture->hasDisplayMetadata = false;
  pVideoPicture->hasLightMetadata = false;
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA);
  if (sd)
  {
    pVideoPicture->displayMetadata = *(AVMasteringDisplayMetadata *)sd->data;
    pVideoPicture->hasDisplayMetadata = true;
#ifdef HAVE_DVBRIDGE
    m_dvStreamDisplayMetadata = pVideoPicture->displayMetadata;
    m_dvHasStreamDisplayMetadata = true;
#endif
  }
#ifdef HAVE_DVBRIDGE
  // HDR10 static metadata describes the whole stream, but encoders may carry
  // its SEI only on the first IRAP. Without it a later frame compares as a
  // format change, the renderer is rebuilt and native DV output is restarted
  // (two full HDMI modesets mid-playback). Keep the last in-band values for
  // the rest of this DV stream; a new SEI still replaces them.
  else if (retainStaticDV && m_dvHasStreamDisplayMetadata)
  {
    pVideoPicture->displayMetadata = m_dvStreamDisplayMetadata;
    pVideoPicture->hasDisplayMetadata = true;
  }
#endif
  else if (m_hints.masteringMetadata)
  {
    pVideoPicture->displayMetadata = *m_hints.masteringMetadata.get();
    pVideoPicture->hasDisplayMetadata = true;
  }
  sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL);
  if (sd)
  {
    pVideoPicture->lightMetadata = *(AVContentLightMetadata *)sd->data;
    pVideoPicture->hasLightMetadata = true;
#ifdef HAVE_DVBRIDGE
    m_dvStreamLightMetadata = pVideoPicture->lightMetadata;
    m_dvHasStreamLightMetadata = true;
#endif
  }
#ifdef HAVE_DVBRIDGE
  else if (retainStaticDV && m_dvHasStreamLightMetadata)
  {
    pVideoPicture->lightMetadata = m_dvStreamLightMetadata;
    pVideoPicture->hasLightMetadata = true;
  }
#endif
  else if (m_hints.contentLightMetadata)
  {
    pVideoPicture->lightMetadata = *m_hints.contentLightMetadata.get();
    pVideoPicture->hasLightMetadata = true;
  }

  pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  pVideoPicture->strDVELType.clear();
  pVideoPicture->doviMetadata.Reset();
  pVideoPicture->doviSourceBinding = {};
#ifdef HAVE_DVBRIDGE
  if (p20 || pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
    pVideoPicture->doviSourceBinding = m_dvSourceOwner.NextPicture();
#endif
  // Decoded source facts are preserved in sourceSideData. Only the active HDR10+
  // rendering path sees an ordinary HDR10+ base picture with no Dolby processing data.
  const bool hybridHDR10Plus = m_hints.dovi.dv_profile &&
      m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS;
  const auto config = hybridHDR10Plus || m_av1HDR10Base ? AVDOVIDecoderConfigurationRecord{} :
                                                         m_hints.dovi;
  if (hybridHDR10Plus)
    pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_DOLBYVISION;
  pVideoPicture->doviSourceInfo = {config.dv_profile,config.dv_level,
      config.dv_version_major,config.dv_version_minor,
      static_cast<unsigned>(pVideoPicture->colorBits),m_pFrame->format,
      bool(config.bl_present_flag),bool(config.el_present_flag),
      bool(config.rpu_present_flag),false,
      pVideoPicture->hasLightMetadata,
      0.0,0.0,
      pVideoPicture->hasLightMetadata ? pVideoPicture->lightMetadata.MaxCLL : 0u,
      pVideoPicture->hasLightMetadata ? pVideoPicture->lightMetadata.MaxFALL : 0u};
  const auto& sourceMastering = pVideoPicture->displayMetadata;
  auto& sourceInfo = pVideoPicture->doviSourceInfo;
  sourceInfo.informationGeneration = m_videoProcessingGeneration;
  sourceInfo.compatibility = config.dv_bl_signal_compatibility_id;
  sourceInfo.mastering = pVideoPicture->hasDisplayMetadata && sourceMastering.has_luminance &&
      sourceMastering.max_luminance.den > 0 && sourceMastering.min_luminance.den > 0;
  if (sourceInfo.mastering)
  {
    sourceInfo.maxLuma = av_q2d(sourceMastering.max_luminance);
    sourceInfo.minLuma = av_q2d(sourceMastering.min_luminance);
  }
  pVideoPicture->doviSourcePts = m_pFrame->best_effort_timestamp;
#ifdef HAVE_DVBRIDGE
  if (m_dvLayerEpoch)
  {
    pVideoPicture->doviSourcePts = m_pFrame->pts;
    const auto* identity = m_pFrame->opaque_ref;
    if (m_dvFel && identity && identity->size == sizeof(FELBaseIdentity))
    {
      FELBaseIdentity source{};
      std::memcpy(&source, identity->data, sizeof(source));
      if (source.epoch == m_dvLayerEpoch)
        pVideoPicture->doviPairPts = source.pts;
    }
  }
#endif
  pVideoPicture->doviRpu.reset();
  if (m_exportDoviRpu)
  {
    std::vector<uint8_t> rpu;
    if (m_hints.codec == AV_CODEC_ID_AV1)
    {
      const auto it = m_av1DoviRpus.find(m_pFrame->pts);
      if (it != m_av1DoviRpus.end())
      {
        rpu = std::move(it->second);
        m_av1DoviRpus.erase(m_av1DoviRpus.begin(), std::next(it));
      }
    }
    else
    {
      sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
      if (sd && sd->size > 0)
        rpu = KODI::UTILS::DOLBYVISION::HevcRpuToNal(sd->data, sd->size);
    }

    if (!rpu.empty() && !m_av1HDR10Base)
      pVideoPicture->doviRpu = std::make_shared<DoviRpu>(DoviRpu{
          m_hints.dovi.dv_profile, m_hints.dovi.dv_bl_signal_compatibility_id, std::move(rpu)});
  }

  if (p20 || pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_METADATA);
    if (sd)
    {
      const auto binding = pVideoPicture->doviSourceBinding;
      if (!pVideoPicture->doviMetadata.Assign(sd->data, sd->size,binding) ||
          !dvbridge_metadata_bounds(pVideoPicture->doviMetadata.Data(),
                                    pVideoPicture->doviMetadata.Size()))
      {
        pVideoPicture->doviMetadata.Reset();
        // Keep repeated failures bounded across codecs on this decoder thread.
        static thread_local DVBRIDGE::DiagnosticFailures failures;
        if (DVBRIDGE::DiagnosticsEnabled() &&
            failures.Record(DVBRIDGE::DiagnosticNowMs(), "picture-metadata"))
          CLog::Log(LOGWARNING, "Unable to retain valid Dolby Vision picture metadata: failures={}",
                    failures.Count());
      }
      else
      {
        const auto* dovi = reinterpret_cast<const AVDOVIMetadata*>(pVideoPicture->doviMetadata.Data());
        const AVDOVIRpuDataHeader* hdr = av_dovi_get_header(dovi);
        if (hdr->el_spatial_resampling_filter_flag == 1 && hdr->disable_residual_flag == 0 &&
            !(m_hints.codec == AV_CODEC_ID_AV1 && config.dv_profile == 10 && !config.el_present_flag))
          pVideoPicture->strDVELType = dvbridge_dv_is_mel(dovi) ? "MEL" : "FEL";
#ifdef HAVE_DVBRIDGE
        if (m_dvFel && (m_dvLayerEpoch || !(m_hints.codecOptions & CODEC_BLURAY_NAVIGATION)))
        {
          // FFmpeg can retain parsed metadata from a previous picture. The
          // current picture must also carry its own RPU.
          const auto* raw = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
          sourceInfo.frameRpu = pVideoPicture->doviSourceBinding.Valid() &&
              m_pFrame->pts != AV_NOPTS_VALUE && pVideoPicture->doviSourcePts == m_pFrame->pts &&
              !m_pFrame->decode_error_flags &&
              !(m_pFrame->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) &&
              raw && raw->data && raw->size >= 5 && raw->data[0] == 25 && (raw->data[1] >> 2) == 2;
        }
#endif
      }
    }
  }

#ifdef HAVE_DVBRIDGE
  if (p20)
  {
    const auto* raw = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
    sourceInfo.frameRpu = raw && raw->data && raw->size >= 5 && raw->data[0] == 25 &&
                          (raw->data[1] >> 2) == 2;
    sourceInfo.frameRate = m_hints.fpsscale ? double(m_hints.fpsrate) / m_hints.fpsscale : 0.0;
    sourceInfo.decodeBoth = PacksMVHEVC();
    sourceInfo.multiview = m_hints.mvHevcBaseRight.has_value() || m_hints.multiview;
    sourceInfo.packedViews = PacksMVHEVC() && !m_mvHevcPacker.Mono();
    sourceInfo.rightEye =
        PacksMVHEVC() ? m_mvHevcPacker.RightEye()
                      : CMVHEVCFramePacker::BaseOnRight(m_pFrame, m_hints.mvHevcBaseRight.value_or(false));
    const auto* metadata = reinterpret_cast<const AVDOVIMetadata*>(pVideoPicture->doviMetadata.Data());
    const bool ipt = config.dv_bl_signal_compatibility_id == 0;
    const bool hlg = config.dv_bl_signal_compatibility_id == 4;
    const bool conflict = (ipt && m_pFrame->color_trc == AVCOL_TRC_ARIB_STD_B67) ||
        (hlg && (m_pFrame->colorspace == AVCOL_SPC_IPT_C2 ||
                 m_pFrame->colorspace == AVCOL_SPC_BT709 ||
                 m_pFrame->color_primaries == AVCOL_PRI_BT709 ||
                 m_pFrame->color_trc == AVCOL_TRC_SMPTE2084 ||
                 (metadata && av_dovi_get_header(metadata)->bl_video_full_range_flag)));
    const bool valid = metadata && sourceInfo.frameRpu && m_pFrame->pts != AV_NOPTS_VALUE &&
                       pVideoPicture->doviSourcePts == m_pFrame->pts &&
                       !(m_pFrame->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)) &&
                       !m_pFrame->decode_error_flags && !(pVideoPicture->iFlags & DVP_FLAG_INTERLACED) &&
                       av_dovi_get_header(metadata)->disable_residual_flag &&
                       av_dovi_get_header(metadata)->bl_bit_depth == 10;
    if (conflict || (ipt && (!valid || !av_dovi_get_header(metadata)->bl_video_full_range_flag ||
                            av_dovi_get_color(metadata)->signal_color_space != 2)))
    {
      sourceInfo.p20Invalid = true;
      CLog::Log(LOGERROR, "P20 picture has missing or incompatible reconstruction metadata");
      return false;
    }
    sourceInfo.p20Dolby = valid && !sourceInfo.packedViews &&
                          DVBRIDGE::P20Configuration(config) && sourceInfo.bits == 10 &&
                          av_dovi_get_color(metadata)->signal_color_space == (ipt ? 2 : 0) &&
                          bool(av_dovi_get_header(metadata)->bl_video_full_range_flag) == ipt;
    if (sourceInfo.p20Dolby)
      pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
    if (sourceInfo.multiview && !sourceInfo.packedViews)
      pVideoPicture->stereoMode = "mono";
  }
  if (m_dvLayerEpoch)
  {
    // COPY_OPAQUE follows the AU through native reordering and VAAPI references.
    // The ordinary paired path still validates/synchronizes EL before Kodi drops it.
    if ((m_dvVideoWindow || m_hints.preferHybridHDR10Plus || hybridHDR10Plus) &&
        m_pFrame->opaque == &decodeOnlyDVPacket)
      pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
    const auto* raw = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DOVI_RPU_BUFFER);
    if ((m_dvVideoWindow && m_pFrame->opaque != &presentableDVPacket &&
         m_pFrame->opaque != &decodeOnlyDVPacket) ||
        m_pFrame->pts == AV_NOPTS_VALUE || m_pFrame->decode_error_flags ||
        (m_pFrame->flags & AV_FRAME_FLAG_CORRUPT) || !raw || !raw->data || raw->size < 5 ||
        raw->data[0] != 25 || (raw->data[1] >> 2) != 2)
      pVideoPicture->doviMetadata.Reset();
  }
  else if (m_pFrame->opaque == &decodeOnlyDVPacket)
  {
    // A windowed preroll packet may still be in the base decoder after an EL refusal.
    pVideoPicture->iFlags |= DVP_FLAG_DROPPED;
  }
#endif

  if ((!m_av1HDR10Base && pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10) ||
      pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION)
  {
    sd = av_frame_get_side_data(m_pFrame, AV_FRAME_DATA_DYNAMIC_HDR_PLUS);
    if (sd)
    {
      if (pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_HDR10)
      {
        pVideoPicture->hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
        // Retain decoded source identity across pool reopen and missing SEI frames.
        m_hints.hdrType = StreamHdrType::HDR_TYPE_HDR10PLUS;
      }
      else
        pVideoPicture->hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
    }
  }

#ifdef CB1_HAS_HDR10_AI
  BindHDR10AISource(*pVideoPicture);
#endif
#if defined(HAVE_DVBRIDGE) && !defined(CB1_HAS_HDR10_AI)
  const bool curveSource = pVideoPicture->hdrType == StreamHdrType::HDR_TYPE_NONE ||
      DVBRIDGE::IsHDR10Family(pVideoPicture->hdrType);
  if (curveSource && !pVideoPicture->doviSourceInfo.profile &&
      pVideoPicture->doviSourcePts != AV_NOPTS_VALUE)
    pVideoPicture->doviSourceBinding = m_dvSourceOwner.NextPicture();
#endif
  if (pVideoPicture->iRepeatPicture)
    pVideoPicture->dts = DVD_NOPTS_VALUE;
  else
    pVideoPicture->dts = m_dts;

  m_dts = DVD_NOPTS_VALUE;

  int64_t bpts = m_pFrame->best_effort_timestamp;
  if (bpts != AV_NOPTS_VALUE)
  {
    pVideoPicture->pts = (double)bpts * DVD_TIME_BASE / AV_TIME_BASE;
    if (pVideoPicture->pts == m_decoderPts)
    {
      pVideoPicture->iRepeatPicture = -0.5;
      pVideoPicture->pts = DVD_NOPTS_VALUE;
      pVideoPicture->dts = DVD_NOPTS_VALUE;
    }
  }
  else
    pVideoPicture->pts = DVD_NOPTS_VALUE;

  if (pVideoPicture->pts != DVD_NOPTS_VALUE)
    m_decoderPts = pVideoPicture->pts;

  if (m_requestSkipDeint)
  {
    pVideoPicture->iFlags |= DVD_CODEC_CTRL_SKIPDEINT;
    m_skippedDeint++;
  }

  m_requestSkipDeint = false;
  pVideoPicture->iFlags |= m_codecControlFlags;

  pVideoPicture->colorPrimariesGuessed = pVideoPicture->color_primaries == AVCOL_PRI_UNSPECIFIED;
  if (pVideoPicture->colorPrimariesGuessed)
  {
    if (pVideoPicture->iDisplayWidth > 1024 || pVideoPicture->iDisplayHeight >= 600)
      pVideoPicture->color_primaries = AVCOL_PRI_BT709;
    else
      pVideoPicture->color_primaries = AVCOL_PRI_BT470BG;
  }

  return true;
}

int CDVDVideoCodecFFmpeg::FilterOpen(const std::string& filters, bool scale)
{
  int result;

  if (m_pFilterGraph)
    FilterClose();

  if (filters.empty() && !scale && !m_multiview)
    return 0;

  if (m_pHardware)
  {
    CLog::Log(LOGWARNING, "CDVDVideoCodecFFmpeg::FilterOpen - skipped opening filters on hardware decode");
    return 0;
  }

  if (!((m_pFilterGraph = avfilter_graph_alloc())))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - unable to alloc filter graph");
    return -1;
  }

  const AVFilter* srcFilter = avfilter_get_by_name("buffer");
  const AVFilter* outFilter = avfilter_get_by_name("buffersink"); // should be last filter in the graph for now

  std::string args = StringUtils::Format(
      "video_size={}x{}:pix_fmt={}:time_base={}/{}:pixel_aspect={}/{}", m_pCodecContext->width,
      m_pCodecContext->height, m_pCodecContext->pix_fmt,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.num : 1,
      m_pCodecContext->time_base.num ? m_pCodecContext->time_base.den : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.num : 1,
      m_pCodecContext->sample_aspect_ratio.num != 0 ? m_pCodecContext->sample_aspect_ratio.den : 1);

  if (!((m_pFilterOut = avfilter_graph_alloc_filter(m_pFilterGraph, outFilter, "out"))))
  {
    CLog::LogF(LOGERROR, "unable to alloc filter out");
    return -1;
  }

#if LIBAVFILTER_BUILD >= AV_VERSION_INT(10, 6, 100)
  if ((result = av_opt_set_array(m_pFilterOut, "pixel_formats", AV_OPT_SEARCH_CHILDREN, 0,
                                 m_formats.size(), AV_OPT_TYPE_PIXEL_FMT, m_formats.data())) < 0)
#else
  if ((result = av_opt_set_int_list(m_pFilterOut, "pix_fmts", m_formats.data(), AV_PIX_FMT_NONE,
                                    AV_OPT_SEARCH_CHILDREN)) < 0)
#endif
  {
    CLog::LogF(LOGERROR, "failed setting pix formats");
    return result;
  }

  if ((result = avfilter_init_str(m_pFilterOut, nullptr) < 0))
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_init_str: out");
    avfilter_free(m_pFilterOut);
    return result;
  }

  if ((result = avfilter_graph_create_filter(&m_pFilterIn, srcFilter, "src", args.c_str(), NULL,
                                             m_pFilterGraph)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_create_filter: src");
    return result;
  }

  // The second view arrives on its own source with the same parameters. hstack
  // pairs the two by pts, which is what the decoder gives both views of an
  // access unit, so the eyes cannot drift apart.
  if (m_multiview)
  {
    if ((result = avfilter_graph_create_filter(&m_pFilterIn2, srcFilter, "src2", args.c_str(), NULL,
                                               m_pFilterGraph)) < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_create_filter: src2");
      return result;
    }
  }

  if (!filters.empty() || m_multiview)
  {
    AVFilterInOut* outputs = avfilter_inout_alloc();
    AVFilterInOut* inputs  = avfilter_inout_alloc();

    outputs->name = av_strdup("in");
    outputs->filter_ctx = m_pFilterIn;
    outputs->pad_idx = 0;
    outputs->next = nullptr;

    inputs->name = av_strdup("out");
    inputs->filter_ctx = m_pFilterOut;
    inputs->pad_idx = 0;
    inputs->next = nullptr;

    std::string graphDesc = filters;
    if (m_multiview)
    {
      AVFilterInOut* outputs2 = avfilter_inout_alloc();
      outputs2->name = av_strdup("in2");
      outputs2->filter_ctx = m_pFilterIn2;
      outputs2->pad_idx = 0;
      outputs2->next = nullptr;
      outputs->next = outputs2;

      graphDesc = "[in][in2]hstack=inputs=2";
      if (!filters.empty())
        graphDesc += "," + filters;
    }

    result = avfilter_graph_parse_ptr(m_pFilterGraph, graphDesc.c_str(), &inputs, &outputs, NULL);
    avfilter_inout_free(&outputs);
    avfilter_inout_free(&inputs);

    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_parse");
      return result;
    }

    if (filters.compare(0,5,"bwdif") == 0)
    {
      m_processInfo.SetVideoDeintMethod(filters);
    }
    else
    {
      m_processInfo.SetVideoDeintMethod("none");
    }
  }
  else
  {
    if ((result = avfilter_link(m_pFilterIn, 0, m_pFilterOut, 0)) < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_link");
      return result;
    }

    m_processInfo.SetVideoDeintMethod("none");
  }

  if ((result = avfilter_graph_config(m_pFilterGraph,  nullptr)) < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterOpen - avfilter_graph_config");
    return result;
  }

  m_multiviewPairer.SetInputs(m_pFilterIn, m_pFilterIn2);

  if (CServiceBroker::GetLogging().CanLogComponent(LOGVIDEO))
  {
    char* graphDump = avfilter_graph_dump(m_pFilterGraph, nullptr);
    if (graphDump)
    {
      CLog::Log(LOGDEBUG, "CDVDVideoCodecFFmpeg::FilterOpen - Final filter graph:\n{}", graphDump);
      av_freep(&graphDump);
    }
  }

  m_filterEof = false;
  return result;
}

void CDVDVideoCodecFFmpeg::FilterClose()
{
  m_multiviewPairer.SetInputs(nullptr, nullptr);

  if (m_pFilterGraph)
  {
    CLog::Log(LOGDEBUG, LOGVIDEO, "CDVDVideoCodecFFmpeg::FilterClose - Freeing filter graph");
    avfilter_graph_free(&m_pFilterGraph);

    // Disposed by above code
    m_pFilterIn = nullptr;
    m_pFilterIn2 = nullptr;
    m_pFilterOut = nullptr;
  }
}

CDVDVideoCodec::VCReturn CDVDVideoCodecFFmpeg::FilterProcess(AVFrame* frame)
{
  int result;

  if (frame || (m_codecControlFlags & DVD_CODEC_CTRL_DRAIN))
  {
    // A multiview graph is fed through the pairer, which holds a base view frame back
    // until it knows whether a dependent view is coming, and drains both of its inputs.
    if (m_pFilterIn2)
      result =
          frame ? m_multiviewPairer.AddFrame(frame, m_stereoMode) : m_multiviewPairer.Drain();
    else
      result = av_buffersrc_add_frame(m_pFilterIn, frame);

    if (result < 0)
    {
      CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersrc_add_frame");
      return VC_ERROR;
    }
  }

  result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);

  if (result  == AVERROR(EAGAIN))
    return VC_BUFFER;
  else if (result == AVERROR_EOF)
  {
    result = av_buffersink_get_frame(m_pFilterOut, m_pFilterFrame);
    m_filterEof = true;
    if (result < 0)
      return VC_BUFFER;
  }
  else if (result < 0)
  {
    CLog::Log(LOGERROR, "CDVDVideoCodecFFmpeg::FilterProcess - av_buffersink_get_frame");
    return VC_ERROR;
  }

  // hstack can rescale an unknown timestamp to AV_NOPTS_VALUE + 1.
  if (m_multiview && m_pFilterFrame->pts > AV_NOPTS_VALUE + 1)
  {
    // Count temporal pictures, not the two decoded views of each MVC picture.
    const int64_t pts = av_rescale_q(m_pFilterFrame->pts,
                                    av_buffersink_get_time_base(m_pFilterOut),
                                    m_pFilterIn->outputs[0]->time_base);
    if (m_dropCtrl.m_lastPTS == AV_NOPTS_VALUE)
      m_dropCtrl.Reset(true);
    UpdateDropControl(pts);
  }

  av_frame_unref(m_pFrame);
  av_frame_move_ref(m_pFrame, m_pFilterFrame);

  return VC_PICTURE;
}

unsigned CDVDVideoCodecFFmpeg::GetConvergeCount()
{
  return m_iLastKeyframe;
}

#ifdef CB1_HAS_HDR10_AI
void CDVDVideoCodecFFmpeg::BindHDR10AISource(VideoPicture& picture)
{
  if (DVBRIDGE::IsHDR10Family(picture.hdrType) && !picture.doviSourceInfo.profile &&
      picture.doviSourcePts != AV_NOPTS_VALUE)
    picture.doviSourceBinding = m_dvSourceOwner.NextPicture();
}
#endif

#ifdef CB1_HAS_HDR10_AI
void CDVDVideoCodecFFmpeg::PrepareHDR10AIReopen()
{
  // Keep the requested capacity through GOP replay. At get_format the
  // alternative transfer SEI is not available yet.
  if (m_av1HDR10Base || CanUseDecodedHDR(m_hints))
    m_hdr10AIReopenBuffers = GetHDR10AIBufferCount();

  // Pool resizing is not a hardware decode failure.
  m_decoderState = STATE_NONE;
}

unsigned CDVDVideoCodecFFmpeg::GetHDR10AIBufferCount() const
{
  const bool hybrid = m_hints.preferHybridHDR10Plus ||
      (m_hints.dovi.dv_profile && m_hints.hdrType == StreamHdrType::HDR_TYPE_HDR10PLUS);
  auto source = hybrid ? StreamHdrType::HDR_TYPE_HDR10PLUS : m_hints.hdrType;
  if (m_av1HDR10Base)
    source = StreamHdrType::HDR_TYPE_HDR10;
  else if (CanUseDecodedHDR(m_hints))
  {
    // AV1 exposes the sequence transfer at get_format. HEVC may only reveal
    // HLG on the first frame, after VAAPI has created its surface pool.
    const auto decoded = DecodedHDR(m_pCodecContext->color_trc);
    if (decoded != StreamHdrType::HDR_TYPE_NONE)
      source = decoded;
  }
  const auto mode = source == StreamHdrType::HDR_TYPE_HLG ? DVBRIDGE::hlgPlaybackMode.load() :
      source == StreamHdrType::HDR_TYPE_HDR10PLUS ?
      DVBRIDGE::hdr10PlusPlaybackMode.load() : DVBRIDGE::hdr10PlaybackMode.load();
  const bool hdr10 = DVBRIDGE::IsHDR10AIInput(
      source, mode == DVBRIDGE::HDR10SourceMode::HDR10PlusDV) &&
      (hybrid || m_av1HDR10Base || !m_hints.dovi.rpu_present_flag);
  const double fps = m_hints.fpsscale > 0 ? double(m_hints.fpsrate) / m_hints.fpsscale : 0;
  // AV1 HLG can enter the lookahead route while already decoding. Allocate
  // that pool when the VA context opens so a live switch never replays its GOP.
  const auto poolMode = m_hints.codec == AV_CODEC_ID_AV1 &&
      source == StreamHdrType::HDR_TYPE_HLG ?
      DVBRIDGE::HDR10SourceMode::ReferenceDV : mode;
  return std::max(m_hdr10AIReopenBuffers,
                  DVBRIDGE::HDR10AIBuffers::Count(hdr10, poolMode, fps, m_interlaced));
}
#endif

unsigned CDVDVideoCodecFFmpeg::GetAllowedReferences()
{
  if(m_pHardware)
    return m_pHardware->GetAllowedReferences();
  else
    return 0;
}

bool CDVDVideoCodecFFmpeg::GetCodecStats(double &pts, int &droppedFrames, int &skippedPics)
{
  if (m_decoderPts != DVD_NOPTS_VALUE)
    pts = m_decoderPts;
  else
    pts = m_dts;

  if (m_droppedFrames)
    droppedFrames = m_droppedFrames;
  else
    droppedFrames = -1;
  m_droppedFrames = 0;

  if (m_skippedDeint)
    skippedPics = m_skippedDeint;
  else
    skippedPics = -1;
  m_skippedDeint = 0;

  return true;
}

void CDVDVideoCodecFFmpeg::SetCodecControl(int flags)
{
#ifdef HAVE_DVBRIDGE
  if (m_dvFel && (flags & DVD_CODEC_CTRL_POLL))
    flags &= ~DVD_CODEC_CTRL_DRAIN;
#endif
  m_codecControlFlags = flags;
  flags &= ~DVD_CODEC_CTRL_POLL;
#ifdef HAVE_DVBRIDGE
  // Keep the native drop request on the picture, not either layer's decoder.
  if (m_dvFel)
    flags &= ~DVD_CODEC_CTRL_DROP_ANY;
#endif

  if (m_pCodecContext)
  {
    bool bDrop = (flags & DVD_CODEC_CTRL_DROP_ANY) != 0;
    if (bDrop && m_pHardware && m_pHardware->CanSkipDeint())
    {
      m_requestSkipDeint = true;
      bDrop = false;
    }
    else
      m_requestSkipDeint = false;

    if (bDrop)
    {
      m_pCodecContext->skip_frame = AVDISCARD_NONREF;
      m_pCodecContext->skip_idct = AVDISCARD_NONREF;
      m_pCodecContext->skip_loop_filter = AVDISCARD_NONREF;
    }
    else
    {
      m_pCodecContext->skip_frame = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_idct = AVDISCARD_DEFAULT;
      m_pCodecContext->skip_loop_filter = AVDISCARD_DEFAULT;
    }
  }

  if (m_pHardware)
    m_pHardware->SetCodecControl(flags);
}

void CDVDVideoCodecFFmpeg::SetHardware(IHardwareDecoder* hardware)
{
  if (m_pHardware)
    m_pHardware->Release();
  m_pHardware = hardware;
  UpdateName();
}

IHardwareDecoder* CDVDVideoCodecFFmpeg::GetHWAccel()
{
  return m_pHardware;
}
