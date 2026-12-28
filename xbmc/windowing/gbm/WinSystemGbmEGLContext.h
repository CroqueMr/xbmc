/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PascalHDR10Scanout.h"
#include "WinSystemGbm.h"
#include "utils/EGLFence.h"
#include "utils/EGLUtils.h"
#include "windowing/linux/WinSystemEGL.h"

#include <memory>
#ifdef HAVE_DVBRIDGE
#include "DVWindowRetirement.h"
#include "VideoFlipTiming.h"
#include "platform/posix/utils/FileHandle.h"
#include "drm/DVBridgeState.h"
#include "GuiOutputPicture.h"
#include "GuiOutputState.h"
#include "HDMITrace.h"
#include "utils/DVBridgeLldv.h"
#include "threads/Event.h"
#endif

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CVaapiProxy;

class CWinSystemGbmEGLContext : public KODI::WINDOWING::LINUX::CWinSystemEGL, public CWinSystemGbm
{
public:
  bool SupportsNativeHDR10Format(unsigned selection) const;
  bool SupportsHDR10Reference42212() const { return HDR10Reference42212Depth() != 0; }
  ~CWinSystemGbmEGLContext() override;

  bool DestroyWindowSystem() override;
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override;
  bool DestroyWindow() override;
  void SetDirtyRegions(const CDirtyRegionList& dirtyRegions) override
  {
    m_eglContext.SetDamagedRegions(dirtyRegions);
  }
  int GetBufferAge() override { return m_eglContext.GetBufferAge(); }
  int GetOutputBitDepth() const override { return m_eglContext.GetConfigAttrib(EGL_RED_SIZE); }
  bool HasFloatOutput() const override
  {
    return m_eglContext.GetConfigAttrib(EGL_NATIVE_VISUAL_ID) == DRM_FORMAT_ABGR16161616F;
  }

  bool BindTextureUploadContext() override;
  bool UnbindTextureUploadContext() override;
  bool HasContext() override;

  std::vector<uint64_t> OutputModifiers(uint32_t format);
  bool SetVideoOutput(const VideoPicture* videoPicture) override;
#ifdef HAVE_DVBRIDGE
  float GetDisplayLatency() override;
  bool SetHDR(const VideoPicture* videoPicture) override;
  void SetColorimetry(const VideoPicture* picture, bool nativeSDRShader = false) override;
  GuiOutputChoice GuiOutputPreference() const;
  GuiOutputChoice GuiOutputEffective() const { return m_guiOutput; }
  const std::optional<CGuiOutputState::Preview>& GuiOutputPreview() const
  {
    return m_guiOutputState.Trial();
  }
  const char* GuiOutputUnavailable(GuiOutputFormat format) const;
  const char* PreviewGuiOutput(GuiOutputChoice choice);
  bool FinishGuiOutput(uint32_t token, bool keep);
  void TickGuiOutput();
  CEvent& GuiOutputPresentedEvent() { return m_guiOutputPresented; }
#endif

protected:
  CWinSystemGbmEGLContext(EGLenum platform, std::string const& platformExtension);

  /**
   * Inheriting classes should override InitWindowSystem() without parameters
   * and call this function there with appropriate parameters
   */
  bool InitWindowSystemEGL(EGLint renderableType, EGLint apiType);
  bool ChooseEGLConfig(EGLint renderableType, int bitDepth = 8);
#ifdef HAVE_DVBRIDGE
  ManualHDR10Formats ReadManualHDR10Formats();
  ManualHDR10Formats m_manualHDR10Formats;
#endif
  bool FloatOutputUsable() const;
  bool GuiHDRFloatUsable() const;
  HDR10Packing HDR10Y444Packing(bool expand) const;
  unsigned HDR10Reference42212Depth() const;
  unsigned HDR10Reference42210Depth() const;
  unsigned HDR10Y422ScanoutDepth() const;
  bool RejectHDR10Reference42212(bool requested, bool y44412 = false);
  std::optional<std::pair<uint64_t, std::string>> m_hdr10Reference42212Rejected;
  bool HasLldvRgb16Scanout() const override;
  bool HasLldvRgb10Scanout() const override;
  void CheckFloatOutput(bool accepted);
  bool m_floatOutputBlocked{}, m_nativeSDRDeepSurfaceBlocked{};
  bool m_lldvRgb16Visual{};
  bool m_guiFloatVisual{};
  std::vector<uint32_t> m_lldvRgb10Visuals;
  std::unique_ptr<VideoPicture> m_floatOutputPicture;
  virtual bool CreateContext() = 0;
  bool UsesSDRScanout(const VideoPicture* picture) const;
  virtual int VideoOutputBitDepth(const VideoPicture* picture) const;
  virtual bool PrepareHDR10Scanout(const VideoPicture*) { return false; }
  virtual bool RetainHDR10ScanoutOnTransition() const { return false; }
  // Opt-in only for DV frame transactions. Ordinary output keeps native semantics.
  void UseDVOutputSurfaceTransaction(bool enabled) { m_dvOutputSurface = enabled; }
  bool CompleteDVOutputSurface(bool submitted);
  virtual bool RejectDVOutputSurface() { return CompleteDVOutputSurface(false); }
  bool HasPendingDVOutputSurface() const { return m_dvSurfacePending; }
  bool UsesNvidiaGbm() const;
  bool DestroyOutputSurface();
  bool DestroyNvidiaWindowSystem();
  bool SetVideoOutputDepth(const VideoPicture* picture, std::optional<int> depth = std::nullopt);
#ifdef HAVE_DVBRIDGE
  enum class NativeLink { Off, Unavailable, Auto, Y444, Y422, Y422_10, Packed422, Packed422_10, Y444_12 };
  CHDMITrace m_hdmiTrace;
  void TraceHDMI(bool afterFlip);
  bool CheckStoppedTVLedLink();
  bool MessagePump() override;
#ifdef HAVE_LIBUDEV
  class DrmEvents;
  std::unique_ptr<DrmEvents> m_drmEvents;
#endif
  uint64_t m_lastLinkTrace{};
  uint64_t m_settledTraceAt{};
  bool m_checkLink{false};
  bool m_videoSinkChanged{false};
  XbmcThreads::EndTime<> m_lldvEdidRefresh;
  bool RefreshVideoSink(bool canCheckStop, bool startupEdid, bool playerLed);
  bool StageNativeHDR10(bool force = false) override;
  void CompleteNativeHDR10(bool accepted, bool retryable = false) override;
  bool NativeHDR10Yuv() const override { return m_nativeLink >= NativeLink::Y444; }
  bool UsesPacked422() const
  {
    return m_nativeLink == NativeLink::Packed422 || m_nativeLink == NativeLink::Packed422_10 ||
           m_nativeLink == NativeLink::Y444_12;
  }
  bool NativePacked422() const { return UsesPacked422() && m_packedHDR; }
  virtual bool NativeVideoRoute() const { return false; }
  void RecordVideoFlip(bool accepted, double pts);
  CVideoFlipTiming m_videoTiming;
  KODI::UTILS::POSIX::CFileHandle m_videoTimingFence;
  std::unique_ptr<CPascalHDR10Scanout> m_packedHDR;
  bool PrepareReference444();
  std::unique_ptr<CPascalHDR10Scanout> m_reference444;
  virtual bool VideoOwnsOutput() const { return false; }
  void PrepareGuiOutput(bool gles);
  bool PresentGuiOutput(bool rendered, bool videoLayer);
  void SuspendGuiOutput();
  bool LeaveGuiOutputForModeset();
  bool GuiOwnsSDR() const override
  {
    return !m_guiOutputFrame && m_guiOutput.format == GuiOutputFormat::SDR && !GuiVideoBusy();
  }
  bool GuiDolbyMatchesConnector() const;
  bool GuiDolbyOwnsOutput() const { return m_guiDolbyState.Captured(); }
  bool GuiDolbyLimited() const { return m_guiDolbyLimited; }
#endif

  EGLint m_renderableType{0};
  bool m_dvOutputSurface{}, m_dvSurfacePending{};
  CDRMPlane* m_priorOutputPlane{};
  uint32_t m_priorOutputFormat{};
  uint64_t m_priorOutputModifier{};
  bool m_priorOutputVideo{};
#ifdef HAVE_DVBRIDGE
  NativeLink NativeHDR10Link(const VideoPicture* picture) const;
  NativeLink m_nativeLink{NativeLink::Off};
  NativeLink m_priorNativeLink{NativeLink::Off};
  CDVBridgeState m_nativeHDMIState;
  bool m_nativeLinkPending{};
  bool m_nativeLinkRefused{};
  std::shared_ptr<CDVBridgeGLES::Context> m_nativeDVRetirement;
  std::shared_ptr<void> m_nativeDVProperties;
  GuiOutputDisplay GuiDisplay() const;
  bool GuiVideoBusy() const;
  bool RetireGuiDolbyTransport();
  void RedrawGuiOutput();
  void RejectGuiOutput(GuiOutputChoice choice, GuiOutputDisplay display);
  CGuiOutputState m_guiOutputState;
  CEvent m_guiOutputPresented{true};
  CGuiOutputPicture m_guiOutputPicture;
  CDVBridgeState m_guiDolbyState;
  bool m_guiDolbyLimited{};
  GuiOutputChoice m_guiOutput;
  std::optional<GuiOutputChoice> m_guiOutputFrame;
  GuiOutputDisplay m_guiOutputDisplay, m_guiOutputFrameDisplay;
  std::optional<std::pair<GuiOutputDisplay, GuiOutputChoice>> m_guiOutputRejected;
  uint64_t m_guiOutputOpening{};
  unsigned m_guiSDRRestoreFailures{};
  DVBRIDGE::LldvTransport m_guiLldvFrame;
  double m_guiLldvPeak{};

#endif

  std::unique_ptr<KODI::UTILS::EGL::CEGLFence> m_eglFence;

  struct delete_CVaapiProxy
  {
    void operator()(CVaapiProxy* p) const;
  };
  std::unique_ptr<CVaapiProxy, delete_CVaapiProxy> m_vaapiProxy;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
