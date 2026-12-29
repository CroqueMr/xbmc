/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#ifdef HAVE_DVBRIDGE
#include "OutputSignal.h"
#include "TVLedEdidRecovery.h"
#include "utils/DVBridgeLldv.h"
#endif

#include "VideoLayerBridge.h"
#include "messaging/ApplicationMessenger.h"
#include "settings/lib/ISettingCallback.h"
#include "drm/DRMObject.h"
#include "drm/DRMUtils.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "utils/DisplayInfo.h"
#include "windowing/WinSystem.h"

#include "platform/linux/input/LibInputHandler.h"

#include <tuple>
#include <atomic>
#include <functional>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <gbm.h>
#include <drm_mode.h>

class IDispResource;
class VideoSourceSideData;
struct VideoProcessingInfo;

namespace KODI
{
namespace UTILS
{
class CDisplayInfo;
}
namespace WINDOWING
{
namespace GBM
{
class CDVBridgeState;

enum class ColorRange
{
  AUTO = 0, //!< leave it to the graphics driver
  FULL = 1, //!< output full range (0-255) and signal it
  LIMITED = 2, //!< output limited range (16-235) and signal it
};

enum class ColorFormat
{
  AUTO = 0, //!< leave it to the graphics driver
  RGB = 1,
  YUV444 = 2,
  YUV422 = 3,
  YUV420 = 4,
  ADAPTIVE = 5, //!< Auto, with YCbCr for >8 bit video when RGB does not fit the mode
};

class CWinSystemGbm : public CWinSystemBase, public ISettingCallback
{
public:
  CWinSystemGbm();
  ~CWinSystemGbm() override;

  const std::string GetName() override;

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  bool InitWindowSystem() override;
  bool DestroyWindowSystem() override;

  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override;
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override;

  void FlipPage(bool rendered, bool videoLayer, bool async);
  bool FlipPage(bool rendered, bool videoLayer, bool async, const std::shared_ptr<gbm_bo>& carrier,
                bool guardFrame = false, uint32_t hdrBlob = 0);
#ifdef HAVE_DVBRIDGE
  bool FlipDVBridgePage(CDVBridgeState& state, bool restore, bool async = false,
                        bool retainSignal = false, struct gbm_bo* bo = nullptr,
                        unsigned hdr10Guard = 0,
                        const std::function<bool()>& stageGuiDestination = {});
  bool CompleteDVBridgePage(int timeoutMs = 0);
  bool SupportsNativeDVOutput(bool requireCurrentMode = true) const;
  bool SupportsDVOutputMode(bool requireCurrentMode = true) const;
  bool SupportsKernelNativeDVMode(bool requireCurrentMode = true) const;
  bool RefreshDisplayInfoForVideo();
#endif

  bool CanDoWindowed() override { return false; }
  void UpdateResolutions() override;
  std::optional<uint32_t> GetBluray3DDisplayCapabilities() const override
  {
    return m_bluray3DDisplayCapabilities.load();
  }
  std::optional<bool> HasStereoDisplayMode() const override
  {
    return m_hasStereoDisplayMode.load();
  }

  bool UseLimitedColor() override;

  bool Hide() override;
  bool Show(bool raise = true) override;
  void Register(IDispResource* resource) override;
  void Unregister(IDispResource* resource) override;

  bool SetVideoOutput(const VideoPicture* videoPicture) override;

  void SetColorimetry(const VideoPicture* videoPicture, bool nativeSDRShader = false) override;
  KODI::UTILS::Colorimetry GetColorimetry() const override
  {
    return m_nativeSDRActive ? KODI::UTILS::Colorimetry::BT2020_YCC : m_colorimetry;
  }
  bool UsesNativeSDRBT2020() const override { return m_nativeSDRActive; }
  bool IsNativeSDRVideo() const { return m_nativeSDRVideo; }
  bool BeginFrameGuiComposite(bool guiWillRender) override;
  KODI::UTILS::Eotf GetEotf() const override { return m_eotf; }
  bool SetHDR(const VideoPicture* videoPicture) override;
  bool IsHDRDisplay() override;
  CHDRCapabilities GetDisplayHDRCapabilities() const override;
#ifdef HAVE_DVBRIDGE
  enum class SDRBT2020Support { Available, Display, Driver };
  SDRBT2020Support GetSDRBT2020Support(bool nativeFormat = false) const;
  bool SupportsSDRHDMIDepth(unsigned depth) const;
  int GetSDRHDMIFormatUnavailableReason(unsigned format, unsigned depth) const;
  DVBRIDGE::LldvConnectorStatus GetLldvConnectorStatus(bool snapshot = false) const;
  OutputSample ReadOutputSample(const VideoProcessingInfo& data) const;
  std::string GetStudioConnectorType() const;
  bool PackedHDR10TenBit() const { return m_packedHDR10TenBit.load(); }
  std::string GetStudioDisplayModel(uint32_t connector, uint64_t generation) const;
  struct StudioDisplayEdid
  {
    CHDRCapabilities hdr;
    std::optional<std::array<float, 8>> chromaticity;
  };
  std::optional<StudioDisplayEdid> GetStudioDisplayEdid(uint32_t connector, uint64_t generation) const;
  bool FlipPlayerLedPage(CDVBridgeState& state, const DVBRIDGE::LldvTransport& packed,
                         bool async = false, gbm_bo* carrier = nullptr,
                         std::shared_ptr<void> lease = {}, bool guiOutput = false);
#endif

  // holding the returned reference defers video plane teardown until it is released
  std::shared_ptr<CVideoLayerBridge> GetVideoLayerBridge() const { return m_videoLayerBridge; }
  void RegisterVideoLayerBridge(std::shared_ptr<CVideoLayerBridge> bridge)
  {
    m_videoLayerBridge = std::move(bridge);
  };

  float GetFrameLatencyAdjustment() override;

  CGBMUtils::CGBMDevice& GetGBMDevice() const { return m_GBM->GetDevice(); }
  std::shared_ptr<CDRMUtils> GetDrm() const { return m_DRM; }

  std::vector<std::string> GetConnectedOutputs() override;

protected:
#ifdef HAVE_DVBRIDGE
  // Both payload precisions use the same HDMI 4:2:2 carrier.
  std::atomic<bool> m_packedHDR10TenBit{false};
  bool m_waitForNativeHDR10Frame{};
  bool m_videoFrameRendered{};
  virtual bool StageNativeHDR10(bool = false) { return true; }
  virtual void CompleteNativeHDR10(bool, bool = false) {}
  virtual bool NativeHDR10Yuv() const { return false; }
  bool NativeSDRBT2020Committed() const { return m_nativeSDRSubmitted; }
  std::pair<uint64_t, std::string> SDRBT2020OutputKey() const;
  std::optional<uint64_t> ConvertedSDRBT2020Yuv422() const;

  struct DVOutputTiming
  {
    int index;
    int width;
    int height;
    double refresh;
  };
  std::vector<DVOutputTiming> GetDVOutputTimings() const;
#endif
  virtual bool ConnectorPreferencesAllowed() const { return true; }
  void DeferConnectorPreferences();
  void ApplyColorspace(std::optional<bool> yuv = {});
  void SetColorimetryForOutput(const VideoPicture* videoPicture, bool nativeSDRShader,
                              std::optional<bool> yuv);
  bool CanKeepHDR10Signal(const VideoPicture& picture) const;
  bool PresentHDR10Handoff(const VideoPicture& picture, bool pixelsChanged = false);
#ifdef HAVE_DVBRIDGE
  struct NativeCurveHDR
  {
    hdr_output_metadata wire{};
    CDRMPropertyBlob blob;
    uint32_t id{};
  };
  bool NativePQBlobCommitted(const CDRMConnector& connector) const;
  bool PrepareNativeCurveHDR(const VideoSourceSideData& source, bool pixelsChanged,
                             NativeCurveHDR& candidate) const;
  void AcceptNativeCurveHDR(NativeCurveHDR& candidate);
  bool GuiHDR10SignalSupported(std::optional<uint64_t> restoredBpc = {}) const;
  std::optional<uint64_t> StageGuiHDR10(bool hdr, unsigned whiteNits, NativeCurveHDR& packet);
  void CompleteGuiHDR10(bool hdr, uint64_t colorspace, NativeCurveHDR& packet);
  void DetachGuiHDR10();
#endif
  virtual std::optional<bool> TransportLimitedColor() const { return {}; }
  bool OrdinaryShaderLimitedColor();
  ColorRange GetColorRange() const;
  virtual bool StageTransportPreferences() { return true; }
  virtual bool HasLldvRgb16Scanout() const { return false; }
  virtual bool HasLldvRgb10Scanout() const { return false; }
  virtual std::optional<uint64_t> RestoredConnectorProperty(const char*) const { return {}; }
  std::optional<uint64_t> DefaultMaxBpc() const { return m_defaultMaxBpc; }
  //! The "max bpc" in effect: the choice, or what the connector has. 0 if unknown
  uint64_t GetEffectiveMaxBpc(std::optional<uint64_t> restored = {}) const;
  bool SDRBT2020DeepColorSupported() const;
  unsigned SDRHDMIOutputFormat(bool wide = false) const;
  unsigned NativeSDRPresentationFormat() const;
  unsigned SDRHDMIOutputDepth() const;
  uint64_t NativeSDRHDMIFormatGuard(unsigned format) const;
  int SDRScanoutDepth(bool wide) const;
  bool RejectSDRHDMIFormat(unsigned format);
  std::optional<std::tuple<uint64_t, std::string, unsigned>> m_sdrHDMIRejected;
  std::optional<uint64_t> SDRBT2020MaxBpc() const;
  bool WantsNativeSDRBT2020(const VideoPicture* picture) const;
  std::optional<uint64_t> NativeSDRBT2020Colorspace(
      std::optional<bool> yuvOverride = std::nullopt) const;
  bool RequeueOutputProperties();
  std::optional<uint64_t> m_queuedColorspace, m_queuedHdrMetadata;
  void OnLostDevice();
  void OnResetDisplay();

#ifdef HAVE_DVBRIDGE
  bool StageOrdinaryHDR10Recovery();
  void CompleteOrdinaryHDR10Recovery();
  const UTILS::CDisplayInfo* GetDisplayInfo() const { return m_info.get(); }
  std::pair<uint32_t, uint64_t> GuiConnectorEpoch() const;
  void TrackTVLedEdid(CTVLedEdidRecovery::Owner owner);
  bool TVLedEdidAbsent() const { return m_publishedEdidBlob == 0; }
  bool TVLedEdidUnavailable() const
  {
    return TVLedEdidAbsent() || m_publishedEdidBlob == UINT64_MAX;
  }
  CTVLedEdidRecovery::Result InspectTVLedEdid();
  CTVLedEdidRecovery m_tvLedEdidRecovery;
#endif
  std::unique_ptr<CVideoSync> GetVideoSync(CVideoReferenceClock* clock) override;

  std::shared_ptr<CDRMUtils> m_DRM;
  std::unique_ptr<CGBMUtils> m_GBM;
  std::shared_ptr<CVideoLayerBridge> m_videoLayerBridge;

  CCriticalSection m_resourceSection;
  std::vector<IDispResource*> m_resources;

  bool m_dispReset = false;
  XbmcThreads::EndTime<> m_dispResetTimer;
  std::unique_ptr<CLibInputHandler> m_libinput;

private:
  static void ApplyColorRangeSetting(void* userptr);
  static void ApplyColorFormatSetting(void* userptr);
  static void ApplyMaxBpcSetting(void* userptr);
  KODI::MESSAGING::ThreadMessageCallback m_colorRangeCallback{ApplyColorRangeSetting, this};
  KODI::MESSAGING::ThreadMessageCallback m_colorFormatCallback{ApplyColorFormatSetting, this};
  KODI::MESSAGING::ThreadMessageCallback m_maxBpcCallback{ApplyMaxBpcSetting, this};

  struct PropertyRequest
  {
    const char* property{nullptr};
    bool queued{false};
    uint64_t target{0};
  };

  void ApplyConnectorProperties(bool retry = false);
  void RetryConnectorProperties();
  void RequeueConnectorProperties();
  void ApplyBroadcastRange();
  void ApplyColorFormat();
  void ApplyMaxBpc();

  bool QueueConnectorProperty(PropertyRequest& request,
                              const char* property,
                              const char* valueName);
  bool QueueConnectorProperty(PropertyRequest& request,
                              const char* property,
                              uint64_t target,
                              std::string_view label);
  //! True if the request's commit was refused. Clears its queued flag
  bool IsRequestRejected(PropertyRequest& request);

  //! True if the connector offers the format, or if that is not known
  bool IsColorFormatOffered(ColorFormat format) const;

  ColorFormat GetColorFormat() const;
  //! The format to ask the driver for: the choice or Adaptive's pick, if listed and not refused
  ColorFormat GetRequestedColorFormat() const;
  //! True if the HDMI link can be driven with FRL, which carries 4K 60 Hz 10 bit RGB
  bool IsHdmiFrlLink() const;
  //! True if >8 bit video in the active HDMI mode does not fit as RGB, but does as YCbCr
  bool ContentNeedsSubsampling() const;

  bool StageNativeSDRSignal(bool rendered, bool& wideTransition);

  bool IsYuvRequested() const;
  bool IsYuvFormatCommitted(const CDRMConnector& connector) const;
  bool IsYuvFormat(const CDRMConnector& connector, std::optional<uint64_t> current) const;

  void MigrateLimitedRangeSetting();

  void UpdateDriverLimitedRange();

  std::atomic<int> m_colorRange{static_cast<int>(ColorRange::AUTO)};
  std::atomic<int> m_shaderColorRange{static_cast<int>(ColorRange::AUTO)};

  bool m_nvidiaLimitedRGB{false};

  //! True while "Broadcast RGB" is committed as "Limited 16:235"
  std::atomic<bool> m_driverLimitedRange{false};

  bool m_migratingColorRange{false};

  PropertyRequest m_rangeRequest;
  PropertyRequest m_formatRequest;
  PropertyRequest m_bpcRequest;
  int m_connectorRetries{0};
  bool m_connectorPreferencesDeferred{false};

  std::atomic<int> m_colorFormat{static_cast<int>(ColorFormat::AUTO)};

  //! Index into the "Maximum bit depth" options, 0 is Auto
  std::atomic<int> m_maxBpc{0};
  //! The driver refused the chosen "max bpc", so the default is used
  bool m_maxBpcFallback{false};
  //! The mode that refused the chosen depth, the fallback only holds there
  std::string m_maxBpcFailedMode;
  //! The default depth is being tried, to see whether the chosen one was refused
  bool m_bpcProbe{false};
  //! The "max bpc" the connector had before Kodi wrote to it
  std::optional<uint64_t> m_defaultMaxBpc;
  std::string m_externalDepthSink;

  //! Bits per component of the video that is playing, 0 when there is none
  std::atomic<int> m_contentBits{0};

  //! How many formats the driver refused for m_colorFormatFailedMode, they are skipped there
  int m_colorFormatSkip{0};
  std::string m_colorFormatFailedMode;
  std::string m_currentModeId;

  virtual bool GuiOwnsSDR() const { return false; }
  bool m_guiColorimetry{true};
  bool m_nativeSDRVideo{false};
  bool m_nativeSDRSource{false};
  bool m_nativeSDRCompositor{false};
  std::atomic<bool> m_nativeSDRActive{false};
  bool m_nativeSDRSubmitted{false};
  bool m_nativeSDRRejected{false};
#ifdef HAVE_DVBRIDGE
  std::pair<uint64_t, std::string> m_nativeSDRBT2020OutputKey;
#endif
  unsigned m_nativeSDRFormat{}, m_nativeSDRFormatSubmitted{};
  bool m_nativeSDRRetryAuto = false;
  std::optional<uint64_t> m_nativeSDRColorFormatBefore;

  //! Whether the "Colorspace" tag was last set for a YCbCr output
  bool m_scanoutYuv{false};
  // Claim no 3D display formats until an entire DRM mode enumeration proves them.
  std::atomic<uint32_t> m_bluray3DDisplayCapabilities{0};
  std::atomic<bool> m_hasStereoDisplayMode{false};
  CDRMPropertyBlob m_hdrBlob;
  std::optional<hdr_output_metadata> m_hdrWire;
  KODI::UTILS::Eotf m_eotf = KODI::UTILS::Eotf::TRADITIONAL_SDR;
  KODI::UTILS::Colorimetry m_colorimetry = KODI::UTILS::Colorimetry::DEFAULT;

  std::unique_ptr<UTILS::CDisplayInfo> m_info;
  std::vector<uint8_t> m_displayEdid;
  uint32_t m_maxModeClock{};
#ifdef HAVE_DVBRIDGE
  mutable std::mutex m_lldvEdidMutex;
  mutable std::array<uint64_t, 9> m_lastOutputLog{};
  std::string m_lldvModel;
  DVBRIDGE::LldvDisplay m_lldvDisplay;
  uint32_t m_lldvEdidConnector{};
  uint64_t m_publishedEdidBlob{};
  std::string m_tvLedEdidMode;
  uint64_t m_lldvEdidGeneration{};
  std::array<unsigned, 10> m_lldvRejectedTimings{};
#endif
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
