/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "WinSystemGbmEGLContext.h"
#include "cores/VideoPlayer/VideoRenderers/FrameBufferObject.h"
#include "rendering/gles/RenderSystemGLES.h"
#include "utils/EGLUtils.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <tuple>
#include <mutex>
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/VideoRenderers/DVBridgeGLES.h"
#include "StudioManagedCapture.h"
#include "cores/VideoPlayer/VideoRenderers/NativeStudioPeak.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSelection.h"
#include "drm/DVBridgeState.h"
#include "ModeChangeHold.h"
#include "DVPresentStall.h"
#include "PascalHDR10Scanout.h"
#include "utils/DVBridgePresentation.h"
#ifdef CB1_HAS_HDR10_AI
#include "utils/GeneratedDVCadence.h"
#endif
#endif

namespace CB1::ToneCurves { enum class CurveCircuit; }
class CGuiCompositeShaderGLES;

class CVaapiProxy;
class VideoSourceSideData;

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CWinSystemGbmGLESContext : public CWinSystemGbmEGLContext, public CRenderSystemGLES
{
public:
  CWinSystemGbmGLESContext();
  ~CWinSystemGbmGLESContext() override;

  static void Register();
  using CWinSystemGbm::Register;
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  // Implementation of CWinSystemBase via CWinSystemGbm
  CRenderSystemBase* GetRenderSystem() override { return this; }
  bool InitWindowSystem() override;
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override;
  void PresentRender(bool rendered, bool videoLayer) override;
  void StageVideoSource(bool rendered, std::shared_ptr<const VideoSourceSideData> source, double pts)
  {
    m_videoSourceSideData = rendered ? std::move(source) : nullptr;
#ifdef HAVE_DVBRIDGE
    m_nativeSourcePts=pts;
    m_videoFrameRendered = rendered;
    m_nativeSourceStaged = true;
#endif
  }
#ifdef HAVE_DVBRIDGE
  void StageTestImage(const std::shared_ptr<const VideoPicture>& picture) { m_nativeTestImage = picture; }
  bool BeginRender() override;
  void StageNativeToneCurve(uint64_t generation, uint64_t serial, uint64_t selectionRevision,
                            uint64_t curveId, uint64_t profileRevision, const std::string& name,
                            CB1::ToneCurves::CurveCircuit circuit, bool pixelsChanged, bool curveAvailable,
                            uint64_t resourceRevision = 0);
  void AbandonNativeToneCurveFrame() { m_nativeCurveFrameAbandoned = true; }
  static bool HDR10PlusCurveLab();
  int HDR10PlusCurveReason(int version);
  int HDR10PlusCurveUIReason() const {return HDR10PlusCurveLab()?m_plusUIReason.load():42660;}
  bool HDR10PlusCurveBlocked(uint64_t generation,uint64_t selection) const;
  int NativePlusAdmission(const std::shared_ptr<const VideoSourceSideData>& source,uint64_t selection,
                          double pts,bool geometry);
  bool CaptureNativePlus(const std::shared_ptr<const VideoSourceSideData>& source,uint64_t selection,
                         uint64_t curve,uint64_t profile,double pts,bool limited);
  void BlockHDR10PlusCurve(uint64_t generation,uint64_t selection,int reason);
  bool NativeHDR10PlusTransport() const;
  bool NativeKodiPQReady(uint64_t generation, CB1::ToneCurves::CurveCircuit circuit) const;
  bool NativeToneCurveWasAccepted(uint64_t generation, CB1::ToneCurves::CurveCircuit circuit,
                                  uint64_t id, uint64_t profileRevision, uint64_t resourceRevision = 0) const;
  bool RejectNativeToneCurve(uint64_t generation, uint64_t selectionRevision);
  bool NativeVideoRoute() const override
  {
    return m_dvSelection.route == DVBRIDGE::OutputRoute::Vanilla;
  }
  void BindNativePascalHDRFramebuffer();
  bool DrawNativeHDR10Pair(int width, int height, const float* matrix, float center);
  int GetOutputBitDepth() const override
  {
    if (NativePacked422())
      return 12;
    return m_pascalHDRMode != PascalHDRMode::None ? 10 :
                                                  CWinSystemGbmEGLContext::GetOutputBitDepth();
  }
  bool Hide() override;
  bool Show(bool raise = true) override;
  float GetDisplayLatency() override;
#endif

  // GUI compositing for HDR
  bool SetGuiCompositing(int colorTransfer) override;
  bool SupportsP20Compatibility() const override;
  bool BeginGuiComposite(bool guiWillRender) override;
  bool CanReuseGuiComposite() const override;
  void EndGuiComposite() override;
  void CompositeGui() override;
  bool IsHdrComposite() const override { return m_guiCompositing; }
  bool UseGuiCoverageAlpha() const override
  {
#ifdef HAVE_DVBRIDGE
    // Captured DV state survives until ordinary restoration is acknowledged.
    if (!m_cb1RestoringPreferences && !m_dvOrdinaryFrame &&
        (m_dvState.Captured() || m_hdrConversion))
      return true;
#endif
    return CWinSystemBase::UseGuiCoverageAlpha();
  }
#ifdef HAVE_DVBRIDGE
  bool UsesPremultipliedGui() const override
  {
    return CWinSystemBase::UsesPremultipliedGui() ||
           (m_guiCompositing && !m_cb1RestoringPreferences && !m_dvOrdinaryFrame &&
            ((m_dvState.Captured() && m_dvConfiguredOutput == DVBRIDGE_MODE_PLAYER_LED) ||
             (m_hdrConversion && !m_dvSelection.curve &&
              m_dvConfiguredOutput == DVBRIDGE_MODE_HDR10_EXPERT)));
  }
  void InvalidateGuiComposite();
  static bool DVBridgeRequested(const VideoPicture* picture);
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override;
  void RefreshDVOutputCapabilities();
  void RefreshNativeDVCapability();
  void BeginDVStartupEdidWait();
  bool PendingDVStartupEdid() const;
  CTVLedEdidRecovery::Owner TVLedEdidOwner(const VideoPicture& picture) const;
  bool WaitForCommittedTVLedEdid(const VideoPicture& picture);
  CTVLedEdidRecovery::Result PollTVLedEdid();
  void RefreshHDR10LinkDepth();
  bool ToneCurveAvailable(bool hdr) const;
  bool ToneCurveGPUAvailable() const { return m_toneCurveGPU.load(); }
  bool ToneCurveReferenceDVAvailable() const { return m_toneCurveGPU.load() && m_referenceCurveGPU.load(); }
  bool ToneCurvePreviewOutputReady();
  static bool ToneCurvePreviewActive();
  DVBRIDGE::OutputCapabilities GetDVOutputCapabilities(const VideoPicture* picture,
      bool allowModeSwitch = false) const;
  DVBRIDGE::OutputCapabilities GetDVOutputCapabilities(const VideoPicture* picture,
      const DVBRIDGE::OutputPreferences& preferences, bool allowModeSwitch = false) const;
  bool CanRetainDVSource() const;
  bool SupportsDVOutputTiming(const RESOLUTION_INFO& mode) const;
  RESOLUTION ChooseDVCompatibleResolution(RESOLUTION chosen) const;
  bool CompleteDVModeSwitch(const VideoPicture& picture);
  std::optional<RESOLUTION> PlayerLedResolution(double fps, bool atStartup, const VideoPicture* picture) const;
  int PlayerLedResolutionReason(RESOLUTION resolution, int preference) const;
  std::optional<RESOLUTION> PlayerLedStartupHDR10Resolution(RESOLUTION resolution,
                                                         int preference,
                                                         bool sourceRateTooHigh) const;
  bool LldvSupportsPlaybackTiming(double fps, bool requireCurrentMode = false) const;
  bool ConsumeDVModeSwitchDeferral();
  void ObserveDVImport(DVBRIDGE::SourceBinding binding, dvbridge_geometry geometry, bool usable);
  DVBRIDGE::OutputSelection SelectedDVOutput(const VideoPicture* picture) const;
  DVBRIDGE::OutputReason ConsumeDVPlaybackFailure(DVBRIDGE::SourceBinding binding,uint64_t selectionRevision);
  void RecordDVPlaybackFailure(DVBRIDGE::OutputReason reason,uint64_t selectionRevision);
  bool HasPendingDVBridgeRestore() const
  {
    return m_dvStopPending || m_failedHDR10SetupRestore || m_hdrDeepColorPrevious || m_hdrConversion ||
        m_dvState.Captured();
  }
  bool BeginDVBridge();
  bool PrepareDVOutputFrame(const VideoPicture& picture);
  bool PrepareRendererFrame(const VideoPicture& picture, bool& requested);
  std::optional<bool> PreparedOrdinaryHDR() const
  {
    if (!m_dvOrdinaryFrame || m_dvStopPending)
      return std::nullopt;
    return m_dvOrdinaryHDR;
  }
  void DeferOrdinaryVideo(std::shared_ptr<const VideoPicture> picture);
  void MarkDeferredOrdinaryVideoAttempted(const VideoPicture& picture);
  void MarkDeferredOrdinaryVideoDrawn(const VideoPicture& picture);
  bool CancelDeferredOrdinaryVideo();
#ifdef CB1_HAS_HDR10_AI
  bool HDR10AILookaheadActive() const;
  bool RetainNativeDVOutput(const VideoPicture& picture);
  bool CanRetainHDR10Output(const VideoPicture& picture) const;
  void BeginHDR10Handoff();
  bool HDR10HandoffPending() const { return m_hdr10HandoffPending; }
  void StageHDR10Handoff(const VideoPicture& picture);
  bool RetainHDR10DVOutput(const VideoPicture& picture);
  bool OwnsHDR10DVOutput() const
  {
    return m_dvState.Captured() && m_dvSelection.route == DVBRIDGE::OutputRoute::NativeDV &&
        !m_dvStopPending && !m_dvEndPending && HDR10AIFrameCommitted();
  }
  bool HDR10AIMetadataOnly() const { return m_dvContext && m_dvContext->HDR10AI().MetadataOnly(); }
  bool HDR10AISelectionPending() const
  {
    const auto preferences = DVBRIDGE::FrameOutputSettings();
    std::lock_guard lock(m_dvCapabilityMutex);
    return preferences.revision != m_aiSelectionPolicy;
  }
  bool HDR10AIFrameCommitted() const
  {
    return m_dvBridge && m_dvContext &&
        m_dvContext->HDR10AI().Current(m_aiActivation,
            DVBRIDGE::FrameOutputSettings(m_dvContext->HDR10AI().HDR10Plus(), m_dvBridge->HDR10AISourceHLG())) &&
        m_dvBridge->CommittedHDR10AI().has_value();
  }
  bool PrepareHDR10AIQueue(const VideoPicture& picture,
      std::span<const CDVBridgeGLES::Layer> queue, bool end, bool paused,
      uint64_t presentationDeadline = 0);
  struct GeneratedPage
  {
    DVBRIDGE::GeneratedCurveSelection selection;
    uint64_t picture{}, model{}, frontier{}, requiredLead{};
    bool terminal{};
    std::optional<CDVBridgeGLES::Layer> pilotSource;
    uint64_t release{};
  };
  std::optional<DVBRIDGE::GeneratedCurveSelection> m_generatedOwner;
  std::optional<GeneratedPage> m_generatedPage;
  std::optional<CDVBridgeGLES::Layer> m_pilotSource;
  bool GuidedPilotPlaying() const;
  bool GeneratedSegmentClock() const;
  bool GeneratedFirstDraw() const;
  bool GeneratedPageQueued() const
  {
    return m_generatedPage && m_generatedOwner && m_generatedPage->selection == *m_generatedOwner;
  }
  CB1::GeneratedDVCadence m_generatedCadence;
  bool m_generatedPhysical{}, m_generatedQualified{};
  uint64_t m_generatedModel{}, m_generatedEnd{};
  void CompleteGeneratedPage(const GeneratedPage& page, CB1::CadenceTiming timing);
  bool FinishGeneratedCadence(bool admitted, const char* reason);
  bool PollGeneratedCadence();
  bool RejectGeneratedDVCurve(const VideoPicture& picture,
      const DVBRIDGE::OutputPreferences& preferences,const char* stage);
#endif
  bool RestoreFailedHDR10Setup();
  bool ConfigureSDRConversion(const VideoPicture& picture);
  bool SupportsSDRConversion() const;
  bool ConfigureHDR10Conversion(const VideoPicture& picture);
  std::atomic<bool> m_toneCurveGPU{false};
  std::atomic<bool> m_referenceCurveGPU{false};
  bool SupportsHDR10Conversion(bool requireCurrentMode = true);
  void SetDVBridgeOverlays(bool visible, bool requiresFullRaster)
  {
    m_dvOverlays = visible;
    m_dvOverlayRequiresFullRaster = requiresFullRaster;
  }
  // Kodi presentation timestamp of the picture the next CB1 render prepares.
  void SetCB1RenderPts(double pts) { m_cb1RenderPts = pts; }
  bool CB1FramePending() const { return m_cb1FramePending || m_deferredOrdinaryPicture; }
  bool HasPendingCB1VideoPresentation() const;
  bool HasHDR10ConversionGUI() const
  {
    return m_hdrConversion && m_dvSelection.policy.mode == DVBRIDGE_MODE_HDR10_BASIC &&
           m_guiCacheValid && m_guiCachedElementCount > m_dvSubtitleDraws;
  }
  bool CB1AsyncPlayback() const
  {
    return CB1AsyncAvailable() && m_dvBridge->AsyncPreparationActive();
  }
  bool CB1AdaptiveScanout() const;
  std::optional<double> CB1PresentationAge() const;
  // Kodi presentation timestamp and KMS completion time of the latest presented CB1 picture.
  std::optional<std::pair<double, uint64_t>> CB1PresentedPicture() const;
  void RecordDVSubtitle(const CRect& rect, unsigned texture);
  bool BeginDVPQSubtitle(bool behindMenu = false);
  void EndDVPQSubtitle();
  bool DVPQSubtitlesReady() const { return m_dvPQSubtitleDraws != 0; }
  bool HasDVBridgeScreenshot() const { return m_dvState.Captured() || m_hdrConversion; }
  bool UsesPresentedScreenshot() const
  {
    return (m_hdrConversion && m_sdrConversion) ||
           (m_dvState.Captured() && (m_dvSelection.policy.mode == DVBRIDGE_MODE_STANDARD ||
                                     m_dvSelection.policy.mode == DVBRIDGE_MODE_ENHANCED_DV));
  }
  float StudioInputPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const;
  float StudioSourcePeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const;
  float StudioOutputPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const;
  std::array<float, 3> StudioDynamicPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id) const;
  void StageNativeAnalyzer(const KODI::RENDERING::CAPTURE::AnalyzerKey& key,
      KODI::RENDERING::CAPTURE::AnalyzerPoint point, const int (&region)[4],
      const CB1::ToneCurves::NativePeakSignal& signal, bool passthrough);
  void StageNativeStudioPeak(const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id,
                            float inputNits, float outputNits, std::array<float, 3> dynamic);
  bool IsDVBridgeScreenshotSDR() const
  {
    return HasDVBridgeScreenshot() && m_sdrConversion;
  }
  bool ReadDVBridgeScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out, bool videoOnly = false,
                             KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred = nullptr);
  bool ReadScaledDVBridgeScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out,
                                    unsigned int width, unsigned int height);
  KODI::RENDERING::CAPTURE::StudioFrameIdentity StudioScreenshotIdentity();
  bool StudioScreenshotConfirmed()
  {
    const bool accepted = m_studioCapturePending && m_studioCaptureAccepted;
    m_studioCapturePending = m_studioCaptureAccepted = false;
    return accepted;
  }
  bool RenderDVBridge(const CDVBridgeGLES::Layer& layer, std::shared_ptr<AVFrame> enhancement,
                       DVBRIDGE::SourceBinding enhancementBinding,
                       const CDVMetadataBuffer& metadata,
                       dvbridge_geometry geometry,
                       const CDVBridgeGLES::FELSuccessor* successor = nullptr);
  bool EndDVBridge();
  void DiscardDVBridgeFrame();
  bool StopDVBridgePlayback();
  bool DeferRendererForOutputRestore();
  bool SetVideoOutput(const VideoPicture* picture) override;
  bool DestroyWindowSystem() override;
  bool DestroyWindow() override;
#endif

protected:
  void SetVSyncImpl(bool enable) override {}
  void PresentRenderImpl(bool rendered) override {};
  bool CreateContext() override;
#ifdef HAVE_DVBRIDGE
  bool ConnectorPreferencesAllowed() const override;
  bool StageTransportPreferences() override;
  std::optional<bool> TransportLimitedColor() const override;
  bool CaptureCB1ConnectorPreferences();
  std::optional<uint64_t> RestoredConnectorProperty(const char* name) const override;
  bool StageCB1ConnectorPreferences(bool restore);
  void CompleteCB1ConnectorRestore();
  int VideoOutputBitDepth(const VideoPicture* picture) const override;
  bool RejectDVOutputSurface() override;
#endif

private:
#ifdef HAVE_DVBRIDGE
  CModeChangeHold m_modeHold;
  CHeldModeAnnouncement m_modeAnnouncement;
  CDVPresentStall m_presentStall;
  bool CB1ModeCanJoin(const RESOLUTION_INFO& res) const;
  bool HoldCB1Mode(RESOLUTION_INFO& res);
  bool HoldCB1Stop();
  bool PrepareNvidiaModeRestore(const RESOLUTION_INFO& res);
  void AnnounceCB1Mode(bool transport);
  void CompleteCB1Mode(bool accepted, bool transport);
#endif
  void PublishVideoSource(bool accepted, const std::shared_ptr<const VideoSourceSideData>& source);
  std::shared_ptr<const VideoSourceSideData> m_videoSourceSideData;
#ifdef HAVE_DVBRIDGE
  void PublishSubmittedSource(const CDVBridgeGLES::Submission& submission);
  std::weak_ptr<const VideoPicture> m_nativeTestImage;
  using CaptureReceipt = CDVBridgeGLES::CaptureReceipt;
  void ConfirmCapture(const CaptureReceipt& capture);
  CaptureReceipt m_preparedCapture;
  std::optional<CaptureReceipt> m_pageCapture;
  bool m_captureActive{};
  struct NativeCurveFrame
  {
    uint64_t generation{}, serial{}, selectionRevision{}, curveId{}, profileRevision{};
    std::string name;
    CB1::ToneCurves::CurveCircuit circuit{};
    bool pixelsChanged{}, curveAvailable{};
    int reason{};
    uint64_t drawSerial{};
    uint64_t resourceRevision{};
  };
  std::optional<NativeCurveFrame> m_nativeCurveDraw, m_nativeCurveAccepted;
  double m_nativeSourcePts{};
  bool m_nativeSourceStaged{}, m_nativeCurveFrameAbandoned{};
  bool m_studioCapturePending{}, m_studioCaptureAccepted{};
  StudioManagedCapture m_managedStudio;
  bool NativePlusReady();
  void ReleaseNativePlus();
  struct NativePlusTap
  {
    std::shared_ptr<const VideoSourceSideData> source;
    double pts{};
    uint64_t selection{},curve{},profile{},edid{};
    uint32_t port{};
    dvbridge_identity identity{};
    std::optional<std::array<uint8_t,31>> packet;
  } m_plusTap;
  cb1_hdr10plus_analysis* m_plusAnalysis{};
  CFrameBufferObject m_plusScratch;
  int m_plusWidth{},m_plusHeight{},m_plusBlockedReason{};
  std::atomic<int> m_plusUIReason{42661};
  bool m_plusWaiting{};
  unsigned m_plusMisses{};
  uint64_t m_plusMissGeneration{},m_plusMissSelection{};
  uint64_t m_plusDraw{},m_plusBlockedGeneration{},m_plusBlockedSelection{};
  bool NativeCurveFrameCurrent() const;
  struct NativeKodiPQReceipt
  {
    uint64_t generation{};
    CB1::ToneCurves::CurveCircuit circuit{};
    uint32_t connector{};
    uint64_t edid{};
    int reason{};
    std::chrono::steady_clock::time_point nextRead{};
  };
  NativeKodiPQReceipt m_nativeKodiPQ{};
  int ReadNativeKodiPQReason() const;
  void RecordNativeKodiPQ(NativeCurveFrame& frame);
  bool NativeCurveSignalMatches() const;
  bool CanPresentNativeCurve();
  bool LeavingCorrectedKodiPQ() const;
  bool SubmitNativeCurveRestore(CDRMAtomic& drm, const std::function<bool()>& submit);
  bool CompleteNativeCurveFrame(bool accepted);
  bool PresentPlayerLedFrame();
  void PresentPlayerLedCpu(const DVBRIDGE::LldvTransport& transport);
  void RefreshPlayerLedRejection(const DVBRIDGE::LldvTransport& transport);
  void TrackCB1VideoPage(bool pending);
  bool CompleteDVBridgePage(int timeoutMs = 0);
  bool FinishPlayerLedFrame(const CDVBridgeGLES::PlayerLedFrame& frame, double pts);
  void RejectPlayerLedSwitch(uint64_t generation, uint64_t revision);
  bool RecoverPlayerLedSwitch();
  bool ValidatePlayerLedSwitch(const VideoPicture& picture);
  std::optional<CDVBridgeGLES::PlayerLedFrame> m_playerLedPage;
  double m_playerLedPagePts{};
  int StageNativeHDR10Plus();
  std::string m_hdr10plusReason;
  uint64_t m_dvProfileLoggedRevision{},m_dvProfileLoggedStream{};
#endif
#ifdef CB1_HAS_HDR10_AI
  bool m_hdr10HandoffPending{false};
  unsigned m_hdr10HandoffFailures{0};
  std::unique_ptr<VideoPicture> m_hdr10HandoffPicture;
#endif
#ifdef HAVE_DVBRIDGE
  bool VideoOwnsOutput() const override
  {
    return HasPendingDVBridgeRestore() || m_dvEndPending || m_dvOrdinaryFrame ||
           m_dvOutputRetiring || m_modeHold.Holding() != CModeChangeHold::Kind::NONE;
  }
#endif
  void PresentFrame(bool rendered, bool videoLayer);
  bool m_guiCompositing{false};
  int m_guiColorTransfer{0};
  bool m_compositeShaderLimited{false};
  CFrameBufferObject m_guiFbo;
  int m_guiFboWidth{0};
  int m_guiFboHeight{0};
  // True when the GUI FBO is empty (no draws this frame); CompositeGui skips composite when true.
  bool m_guiFboClean{false};
  bool m_nativePairReady{};
  // Whether the GUI render pass will run this frame; set by BeginGuiComposite.
  bool m_guiWillRender{true};
  bool m_guiCacheValid{false};
  unsigned m_guiCachedElementCount{0};

  std::unique_ptr<CGuiCompositeShaderGLES> m_compositeShader;
  float m_guiSDRGamma{2.4f};
  bool ConfigureGuiCompositing(int colorTransfer, float gamma);
#ifdef HAVE_DVBRIDGE
  DVBRIDGE::OutputSelection SelectedDVOutput(const VideoPicture* picture,
      const DVBRIDGE::OutputPreferences& preferences, DVBRIDGE::OutputCapabilities& capabilities) const;
  std::unique_ptr<CDVBridgeGLES> m_dvBridge;
  struct NativeStudioPeaks
  {
    KODI::RENDERING::CAPTURE::StudioFrameIdentity identity;
    float input, output;
    std::array<float, 3> dynamic;
  };
  std::optional<NativeStudioPeaks> m_nativeStudioPeak;
  CB1::ToneCurves::NativeVideoAnalyzer m_nativeAnalyzer;
  std::shared_ptr<CDVBridgeGLES::Context> m_dvContext;
  bool RetireDVContext();
  bool ComposeDVPQGUI();
  bool CB1AsyncAvailable() const;
  int ExportCB1GPUFence();
  bool CreateCB1GPUFence(const CDVBridgeGLES::Submission& submission);
  DVBRIDGE::MasterSafety m_masterSafety;
  uint64_t m_masterFramePeriodNs{};
  bool m_continuousFrameEligible{};
  uint64_t m_previousSourceStream{};
  double m_previousSourcePts{};
  DVBRIDGE::SourceBinding m_preparedSource{}, m_cb1PageSource{}, m_cb1DisplayedSource{};
  DVBRIDGE::SourceBinding m_hdr10plusCurveBinding{};
  uint32_t m_hdr10plusCurvePort{};
  uint64_t m_hdr10plusCurveEdid{};
  double m_preparedSourcePts{};
  double m_cb1RenderPts{}, m_preparedRenderPts{};
  bool m_dvShutdownFence{};
  bool m_dvModeSwitchDeferred{};
  bool m_dvRejectedSurface{}, m_dvRollbackFailed{};
  bool m_dvResumePlayerLed{};
  std::optional<DVBRIDGE::LldvTransport> m_confirmedPlayerLedTransport;
  bool PollRejectedDVSurface();
  bool PrepareOrdinaryDVOutput(const VideoPicture* picture);
  bool RecoverDVActivation();
  void ResetDVActivation(const VideoPicture* picture);
  bool m_dvSuperseded{}; // Benign cancellation still uses the complete recovery owner.
  bool m_dvRecoveryPending{}, m_dvNativeFailed{}, m_dvHDR10Failed{}, m_dvSDRFailed{}, m_dvPlayerLedFailed{}, m_dvFallbackActive{};
  bool m_dvActivating{};
  uint64_t m_dvActivationStream{}, m_dvActivationPolicy{};
  unsigned m_dvAttemptFailures{};
  unsigned m_expansionDepth{};
  std::pair<uint64_t, std::string> m_expansionOutput;
  DVBRIDGE::OutputRoute m_dvRejectedRoute{DVBRIDGE::OutputRoute::Vanilla};
  DVBRIDGE::OutputReason m_dvActivationReason{DVBRIDGE::OutputReason::None};
  // Render-thread ownership. Empty signal requires a fresh SDR property commit.
  std::optional<dvbridge_gamut> m_sdrSignal;
  bool m_sdrBT2020Rejected{};
  bool m_convertedSDRYuv422{};
  std::pair<uint64_t, std::string> m_sdrBT2020OutputKey, m_pendingSDRBT2020OutputKey;
  std::optional<dvbridge_mode> m_dvConfiguredOutput;
  std::optional<dvbridge_mode> m_dvPriorConfiguredOutput;
  DVBRIDGE::OutputSelection m_dvSelection;
  // Also owns the coherent activation stream/policy, failure flags and reason
  // shared by video-thread selection. GPU/DRM operations remain render-owned.
  mutable std::mutex m_dvCapabilityMutex;
#ifdef CB1_HAS_HDR10_AI
  DVBRIDGE::SourceBinding m_aiActivation{};
  uint64_t m_aiPolicy{};
  uint64_t m_aiSelectionPolicy{}; // Last completed preparation or stop decision.
  bool m_aiReady{}, m_aiFallback{}, m_aiActive{};
#endif
  DVBRIDGE::OutputCapabilities m_dvCapabilities;
  bool m_dvAvailableNativeDV{}, m_dvAvailableHDR10{};
  std::vector<DVOutputTiming> m_dvOutputTimings;
  std::atomic<uint64_t> m_hdr10MaxBpc{0};
  std::atomic<bool> m_hdr10Y44412Capable{false};
  DVBRIDGE::LldvConnectorStatus m_dvLldvStatus{};
  uint32_t m_lastMasterConnector{};
  uint64_t m_lastMasterPresentationMs{};
  std::atomic<uint64_t> m_dvStartupEdidUntil{};
  DVBRIDGE::SourceBinding m_dvImportBinding{};
  dvbridge_geometry m_dvImportGeometry{};
  bool m_dvImportUsable{};
  uint64_t m_dvImportGeneration{};
  // Receiver mode refresh and GL lifetime are separate generations.
  uint64_t m_nativeSDRCapabilityRevision{};
  using NativeSDRAdmission =
      std::tuple<uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, bool>;
  std::optional<NativeSDRAdmission> m_nativeSDRAdmission;
  DVBRIDGE::SourceBinding m_dvFatalBinding{};
  DVBRIDGE::OutputReason m_dvFatalReason{DVBRIDGE::OutputReason::None};
  uint64_t m_dvFatalPolicy{};
  bool m_dvFatalConsumed{};
  bool m_dvPriorHDRConversion{}, m_dvPriorGuiCompositing{};
  uint64_t m_dvPendingStream{}, m_dvPendingPolicy{}, m_dvFailedStream{}, m_dvFailedPolicy{};
  bool m_dvOutputRetiring{}, m_dvOrdinaryFrame{}, m_dvOrdinaryHDR{};
  std::shared_ptr<const VideoPicture> m_deferredOrdinaryPicture;
  enum class OrdinaryDraw { Deferred, Awaiting, Attempted, Drawn };
  OrdinaryDraw m_deferredOrdinaryDraw{OrdinaryDraw::Deferred};
  void BeginDeferredOrdinaryVideo();
  CDVBridgeState m_dvState;
  CDVBridgeState m_cb1ConnectorState;
  bool m_cb1RestoringPreferences{};
  std::optional<bool> m_cb1LimitedRange, m_cb1OrdinaryLimitedRange;
  std::optional<uint64_t> m_cb1BroadcastRange;
  std::optional<uint64_t> m_hdr10AutoColorFormat;
  DVBRIDGE::DiagnosticFailures m_dvSetupFailures;
  DVBRIDGE::DiagnosticFailures m_dvScreenshotFailures;
  DVBRIDGE::DiagnosticInterval m_dvGuiDiagnostic;
  bool m_dvFrame = false;
  bool m_cb1FramePending{};
  bool m_cb1SourcePreparing{};
  bool m_dvEndPending{};
  bool m_dvStopPending{};
  enum class PascalHDRMode { None, Conversion, Native };
  void SelectPascalHDRMode(PascalHDRMode mode);
  bool PrepareHDR10Scanout(const VideoPicture* picture) override;
  bool RetainHDR10ScanoutOnTransition() const override
  {
    return m_priorPascalHDRMode != PascalHDRMode::None;
  }
  unsigned int HDR10Framebuffer() const;
  std::shared_ptr<gbm_bo> BlitNativePascalHDRFrame();
  bool StageNativePascalHDR10();
  std::unique_ptr<CPascalHDR10Scanout> m_pascalHDRScanout;
  PascalHDRMode m_pascalHDRMode{PascalHDRMode::None};
  PascalHDRMode m_priorPascalHDRMode{PascalHDRMode::None};
  bool m_hdrConversion = false;
  bool m_sdrConversion = false;
  bool m_dvPriorSDRConversion = false;
  float m_dvPriorGuiSDRGamma{2.4f};
  std::optional<dvbridge_hdr10_session> m_hdr10Session;
  std::unique_ptr<VideoPicture> m_hdr10BasicSignal;
  std::optional<std::array<unsigned, 5>> m_hdr10Signal;
  uint64_t m_hdr10SessionStream{};
  std::optional<uint64_t> m_hdrDeepColorPrevious;
  bool m_failedHDR10SetupRestore = false;
  bool m_dvOverlays = true;
  bool m_dvOverlayRequiresFullRaster = true;
  CRect m_dvSubtitleBounds;
  unsigned m_dvSubtitleDraws{};
  uint64_t m_dvSubtitleContent{};
  uint64_t m_dvGUIContentGeneration{};
  CFrameBufferObject m_dvPQSubtitleFbo;
  CFrameBufferObject m_dvMenuSubtitleFbo;
  CRect m_dvMenuSubtitleBounds;
  uint64_t m_dvMenuSubtitleGeneration{};
  unsigned m_dvMenuSubtitleDraws{};
  bool m_dvMenuSubtitleRendering{};
  int m_dvPQSubtitleWidth{}, m_dvPQSubtitleHeight{}, m_dvPQPreviousFbo{};
  unsigned m_dvPQSubtitleDraws{};
  bool m_dvPQGuiMergeAttempted{}, m_dvPQGuiComposed{};
  bool m_dvPQSubtitleCleared{}, m_dvPQSubtitleRendering{};
  bool m_dvNativeGui{};
#endif
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
