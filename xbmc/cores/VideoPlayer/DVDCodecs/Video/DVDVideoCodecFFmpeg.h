/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDVideoCodec.h"
#include "DVDVideoPP.h"
#include "MultiviewFramePairer.h"
#include "MVHEVCFramePacker.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#ifdef HAVE_DVBRIDGE
#include <deque>
struct dvbridge_fel;
#endif

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libswscale/swscale.h>
}

class CVideoBufferPoolFFmpeg;

class CDVDVideoCodecFFmpeg : public CDVDVideoCodec, public ICallbackHWAccel
{
public:
  explicit CDVDVideoCodecFFmpeg(CProcessInfo &processInfo);
  ~CDVDVideoCodecFFmpeg() override;
  bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) override;
  bool AddData(const DemuxPacket &packet) override;
  void Reset() override;
  void Reopen() override;
  CDVDVideoCodec::VCReturn GetPicture(VideoPicture* pVideoPicture) override;
  const char* GetName() override { return m_name.c_str(); }; // m_name is never changed after open
  unsigned GetConvergeCount() override;
  unsigned GetAllowedReferences() override;
  bool GetCodecStats(double &pts, int &droppedFrames, int &skippedPics) override;
  void SetCodecControl(int flags) override;

  IHardwareDecoder* GetHWAccel() override;
  bool GetPictureCommon(VideoPicture* pVideoPicture) override;
#ifdef CB1_HAS_HDR10_AI
  unsigned GetHDR10AIBufferCount() const override;
  void PrepareHDR10AIReopen() override;
  void BindHDR10AISource(VideoPicture& picture);
#endif
#ifdef HAVE_DVBRIDGE
  static constexpr unsigned DVEnhancementPendingPictures = 16;
  static bool ReprimeDVEnhancement(std::unique_ptr<CDVDVideoCodec>& codec,
                                  std::function<bool()> rejectDevice);
  bool NeedsDVEnhancement() const
  {
    return m_dvNativeOutput && m_hints.dovi.dv_profile == 7 && m_hints.dovi.el_present_flag &&
           m_hints.hdrType != StreamHdrType::HDR_TYPE_HDR10PLUS;
  }
#endif

protected:
  void CaptureSourceSideData(VideoPicture* picture);
  std::optional<AVMasteringDisplayMetadata> m_sourceMasteringMetadata;
  std::optional<AVContentLightMetadata> m_sourceLightMetadata;
  CDVDVideoCodec::VCReturn GetBasePicture(VideoPicture* picture);
  CDVDVideoCodec::VCReturn GetPairedPicture(VideoPicture* pVideoPicture);
  CDVDVideoCodec::VCReturn GetMVHEVCPicture(AVFrame* frame, VideoPicture* picture);
  bool PacksMVHEVC() const;
#ifdef HAVE_DVBRIDGE
  std::shared_ptr<dvbridge_fel> m_dvFel;
  std::deque<std::shared_ptr<VideoPicture>> m_dvPending;
  bool m_dvFailed{false};
  uint64_t m_dvLayerEpoch{0};
  bool m_dvEpochDrain{false}; // Pictures of the previous epoch are still being handed over.
  bool m_dvVideoWindow{false};
  unsigned m_dvStartupReported{};
  uint64_t m_dvDiagnosticGeneration{};
  void ReportDVStartup(unsigned fact, const char* stage) noexcept;
  bool m_dvNativeOutput{false};
  std::function<bool()> m_rejectDVDevice;
  DVBRIDGE::SourceOwner m_dvSourceOwner;
  bool m_sdrExpansionBlocked{false};
  // Last in-band HDR10 static metadata of this stream (see GetPictureCommon).
  bool m_dvHasStreamDisplayMetadata{false};
  AVMasteringDisplayMetadata m_dvStreamDisplayMetadata{};
  bool m_dvHasStreamLightMetadata{false};
  AVContentLightMetadata m_dvStreamLightMetadata{};
#endif
  void Dispose();
  CDVDVideoCodec::VCReturn HandleHwFatal();
  static enum AVPixelFormat GetFormat(struct AVCodecContext * avctx, const AVPixelFormat * fmt);

  int  FilterOpen(const std::string& filters, bool scale);
  void FilterClose();
  CDVDVideoCodec::VCReturn FilterProcess(AVFrame* frame);
  void SetFilters();
  void UpdateName();
  bool SetPictureParams(VideoPicture* pVideoPicture);
  void UpdateDropControl(int64_t pts);

  bool HasHardware() { return m_pHardware != nullptr; }
  void SetHardware(IHardwareDecoder *hardware);

  AVFrame* m_pFrame = nullptr;;
  AVFrame* m_pDecodedFrame = nullptr;;
  AVCodecContext* m_pCodecContext = nullptr;;
  std::shared_ptr<CVideoBufferPoolFFmpeg> m_videoBufferPool;

  std::string m_filters;
  std::string m_filters_next;
  AVFilterGraph* m_pFilterGraph = nullptr;
  AVFilterContext* m_pFilterIn = nullptr;
  AVFilterContext* m_pFilterIn2 = nullptr; //!< second view of a multiview stream
  AVFilterContext* m_pFilterOut = nullptr;;
  AVFrame* m_pFilterFrame = nullptr;;
  bool m_filterEof = false;
  bool m_eof = false;

  //! Eyes are coded as separate views and are packed side by side by the filter graph.
  bool m_multiview = false;
  int m_mvHevcBaseView{-1};
  CMVHEVCFramePacker m_mvHevcPacker;
  CMultiviewFramePairer m_multiviewPairer; //!< routes the views to the graph's two inputs
  std::string m_stereoMode; //!< mode the packed frame is in, empty when not stereoscopic

  std::unique_ptr<IDVDVideoPP> m_postProc;

  int m_iPictureWidth = 0;
  int m_iPictureHeight = 0;
  int m_iScreenWidth = 0;
  int m_iScreenHeight = 0;
  int m_iOrientation = 0;// orientation of the video in degrees counter clockwise

  std::string m_name;
  int m_decoderState;
  int m_hwFailedCount = 0;
  IHardwareDecoder *m_pHardware = nullptr;
  int m_iLastKeyframe = 0;
  double m_dts = DVD_NOPTS_VALUE;
  bool m_started = false;
  bool m_startedInput = false;
  std::vector<AVPixelFormat> m_formats;
  double m_decoderPts = DVD_NOPTS_VALUE;
  int m_skippedDeint = 0;
  int m_droppedFrames = 0;
  bool m_requestSkipDeint = false;
  int m_codecControlFlags = 0;
  bool m_interlaced = false;
  double m_DAR = 1.0;
  CDVDStreamInfo m_hints;
#ifdef CB1_HAS_HDR10_AI
  unsigned m_hdr10AIReopenBuffers{0};
#endif
  CDVDCodecOptions m_options;
  bool m_exportDoviRpu = false;
  bool m_av1HDR10Base = false;
  std::map<int64_t, std::vector<uint8_t>> m_av1DoviRpus; // by packet pts

  struct CDropControl
  {
    CDropControl();
    void Reset(bool init);
    void Process(int64_t pts, bool drop);

    int64_t m_lastPTS;
    int64_t m_diffPTS;
    int m_count;
    enum
    {
      INIT,
      VALID
    } m_state;
  } m_dropCtrl;
};
