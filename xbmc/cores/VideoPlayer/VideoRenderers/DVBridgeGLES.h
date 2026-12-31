/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <utility>
#include "cores/VideoPlayer/CB1ProcessingConfig.h"

#include "cores/VideoPlayer/DVDCodecs/Video/DVMetadataBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "utils/DVBridgeDiagnosticState.h"
#include "utils/Geometry.h"
#include "cores/VideoSettings.h"
#include "rendering/capture/CaptureTypes.h"
#include "cores/VideoProcessingInfo.h"
#include <chrono>
#include <optional>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#ifdef CB1_HAS_HDR10_AI
#include "HDR10AISource.h"
#include "HDR10PlusDVSource.h"
#endif

extern "C"
{
#include "dvbridge_gl_frame.h"
#include "dvbridge_gl_pack.h"
#include "dvbridge_render.h"
#include "utils/DVBridgeLldv.h"
#include "dvbridge_dmabuf.h"
#include "dvbridge_fel_vpp.h"
#include "cb1_dv_hdr10plus.h"
#include "cb1_circuit.h"
}
#if DVBRIDGE_DV_POLICY_API < 5 || DVBRIDGE_HDR10_POLICY_API < 4
#error "DV bridge requires DV policy API 5 and HDR10 policy API 4"
#endif

namespace CB1 { struct GeneratedCurveAdmission; }
class StudioGpuPreview;
class VideoSourceSideData;
struct VideoPicture;
struct gbm_bo;
struct gbm_device;
namespace KODI::RENDERING::CAPTURE { struct ReadbackBuffer; struct StudioFrameIdentity; struct StudioReferenceCarrier; struct CaptureRequest; }

class CDVBridgeGLES
{
public:
  void InvalidateScreenshot() { ++m_nativeOverlayRevision; }
  bool ScreenshotSDR() const { return m_prepared && m_direct && m_effectiveMode==DVBRIDGE_MODE_SDR; }
  static bool UsesMasterSourceCarrier(dvbridge_mode mode, bool masterIPT,
                                      const CDVMetadataBuffer& metadata);
  bool UsesMasterSourceCarrier() const
  {
    return !RegradedNativeDV() && UsesMasterSourceCarrier(m_effectiveMode, m_requested.masterIPT, m_pendingMetadata);
  }
  float ScreenshotPeakNits() const;
  bool ReadScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out, bool videoOnly = false,
                      unsigned int maxWidth = 0, unsigned int maxHeight = 0,
                      KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred = nullptr);
  bool ReadScaledScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out,
                            unsigned int width, unsigned int height,
                            KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred = nullptr);
  KODI::RENDERING::CAPTURE::StudioFrameIdentity StudioScreenshotIdentity() const;
  float StudioInputPeak() const;
  float StudioSourcePeak() const;
  float StudioOutputPeak() const;
  std::array<float, 3> StudioDynamicPeak() const;
  std::shared_ptr<KODI::RENDERING::CAPTURE::CaptureRequest> StudioPeakAttempt() const;
  bool RegradedNativeDV() const
  {
    return !m_pendingExpansion && m_advanced && m_dvPolicyActive && m_pendingCurveRevision &&
        (m_effectiveMode == DVBRIDGE_MODE_STANDARD || dvbridge_mode_native_reference(m_effectiveMode));
  }
  static constexpr bool CanComposeSDRGUI(bool enabled, bool hdr10, bool capture,
                                         int width, int height, unsigned pqDraws)
  {
    return enabled && !hdr10 && !capture && width > 0 && !(width & 1) && height > 0 && !pqDraws;
  }
  struct Layer;
  class Context
  {
  public:
    Context();
    ~Context();
    bool Initialize(bool allowSoftware);
    dvbridge_renderer* Attach();
    // Why Attach() returned null.
    const char* AttachRefusal() const;
    void Detach(dvbridge_renderer* renderer);
    dvbridge_dv_policy_status Poll(bool allowAhead = false);
    bool Close();
    bool Quarantined() const;
    bool AsyncPreparation(uint64_t stream);
    bool AsyncPreparationConfigured() const;
    bool FELHardwareUpscaling(uint64_t stream);
    void SetSpatialMethod(ESCALINGMETHOD method,
                          ESCALINGMETHOD fallback,
                          bool exact,
                          uint64_t stream);
    int Upscaler() const;
    pl_opengl GL() const;
    pl_log Log() const;
    void Retain(std::shared_ptr<void> base, std::shared_ptr<void> enhancement = {});
    void SourceReadComplete();
    bool FenceLastUse();
#ifdef CB1_HAS_HDR10_AI
    HDR10AISource& HDR10AI();
    bool HasGuidedPilot() const;
    void PollGuidedPilot(bool playing);
    void GuidedPilotPage(const DVBRIDGE::GeneratedCurveSelection& owner,uint64_t picture,uint64_t period,
                         const Layer* layer,const char* bundle);
    bool FenceHDR10AIUse(bool force = false);
    const CB1::Processing::Config* ActiveHDR10AICurve() const;
    std::string_view ActiveHDR10AICurveName() const;
    CB1::GeneratedCurveAdmission& GeneratedAdmission();
    bool GeneratedCurveUnpresented(uint64_t generation, uint64_t selection) const;
    void GeneratedCurvePresented(uint64_t stream, uint64_t selection);
    bool HDR10AICurveSourceMatches(const Layer& base) const;
    const pl_frame* CorrectHDR10AI(const Layer& base, const pl_frame& source, bool analyse);
    std::array<float, 3> HDR10AIPresentedScene(DVBRIDGE::SourceBinding binding) const;
    bool StopHDR10AI();
    void ClearNextHDR10AI();
    void AdvanceNextHDR10AI(DVBRIDGE::SourceBinding accepted,
        const DVBRIDGE::OutputPreferences& preferences);
    cb1_ai_status BeginHDR10AI(const char* bundle,
        const DVBRIDGE::OutputPreferences& preferences, DVBRIDGE::SourceBinding binding,
        double pts, uint64_t now, bool buffered = true);
    cb1_ai_status AnalyseHDR10AI(const Layer& base);
    HDR10AISource::Decision PrepareHDR10AIQueue(std::span<const Layer> queue,
        const DVBRIDGE::OutputPreferences& preferences, const char* bundle,
        uint64_t now, bool end, cb1_ai_result* result, bool paused,
        uint64_t presentationDeadline, const dvbridge_geometry& geometry = {});
#endif
    static bool NewContextBlocked() { return m_stranded || m_nativeWindowRetained; }
    static void NativeWindowRetained(bool retained) { m_nativeWindowRetained = retained; }
  private:
#ifdef CB1_HAS_HDR10_AI
    bool RetireGuidedPilot();
#endif
    struct State;
    inline static State* m_stranded{};
    inline static bool m_nativeWindowRetained{};
    std::unique_ptr<State> m_state;
  };
  struct Layer
  {
    dvbridge_gl_layout layout;
    ESCALINGMETHOD scalingMethod{VS_SCALINGMETHOD_LINEAR};
    ESCALINGMETHOD autoScalingMethod{VS_SCALINGMETHOD_LINEAR};
    int width;
    int height;
    int originalELWidth{}, originalELHeight{};
    dvbridge_gl_plane planes[3];
    double pts;
    DVBRIDGE::SourceBinding binding{};
    std::shared_ptr<void> lease;
    DVBRIDGE::SourceInfo sourceInfo{};
    std::shared_ptr<const VideoSourceSideData> sourceSideData;
    std::weak_ptr<const VideoPicture> testImage{};
    uint64_t sourceSerial{};
    bool fullRange{};
    bool hlg{};
    bool sdrInput{};
    AVColorSpace sdrMatrix{AVCOL_SPC_UNSPECIFIED};
    AVColorPrimaries sdrPrimaries{AVCOL_PRI_UNSPECIFIED};
    AVColorTransferCharacteristic sdrTransfer{AVCOL_TRC_UNSPECIFIED};
    bool hdr10PlusSource{};
    bool generatedCurveSource{};
    pl_hdr_metadata hdr{};
    AVChromaLocation chromaLocation{AVCHROMA_LOC_UNSPECIFIED};
  };
  enum class FrameStatus { Failed, Pending, Busy, Ready, Reused, Unsupported };
#ifdef CB1_HAS_HDR10_AI
  cb1_ai_status BeginHDR10AI(const char* bundle, const DVBRIDGE::OutputPreferences& preferences,
      DVBRIDGE::SourceBinding binding, double pts, uint64_t now);
  cb1_ai_status AnalyseHDR10AI(const Layer& base);
  cb1_ai_status CollectHDR10AI();
  cb1_ai_status SealHDR10AI(double pts);
  void EndHDR10AI();
  HDR10AISource::Decision PredictHDR10AI(DVBRIDGE::SourceBinding binding,
      const DVBRIDGE::OutputPreferences& preferences, uint64_t now, cb1_ai_result* result);
  const std::optional<cb1_ai_result>& CommittedHDR10AI() const;
  bool GeneratedAdmissionPending() const;
  bool FinishGeneratedAdmission(bool final);
  bool HDR10AISourceHLG() const { return m_sourceHLG; }
  FrameStatus PrepareHDR10AIFrame(const Layer& base, dvbridge_geometry geometry,
      const DVBRIDGE::OutputPreferences& preferences, const cb1_ai_result& prediction,
      dvbridge_policy policy, bool allowAsync = false, bool allowPacked = false,
      bool allowFittedPacked = false);
#endif
  FrameStatus PrepareFrame(const Layer& base, const Layer* enhancement,
                           const CDVMetadataBuffer& metadata, dvbridge_geometry geometry,
                           const DVBRIDGE::OutputPreferences& preferences, bool allowPacked,
                           const dvbridge_policy* selected = nullptr, bool allowAsync = false,
                           const CB1::Processing::Config* curve = nullptr,
                           std::string_view curveName = {});
  FrameStatus PrepareHardwareFrame(const Layer& base, std::shared_ptr<AVFrame> enhancement,
      DVBRIDGE::SourceBinding enhancementBinding, const CDVMetadataBuffer& metadata,
      dvbridge_geometry geometry, const DVBRIDGE::OutputPreferences& preferences, bool allowPacked,
      const dvbridge_policy* selected = nullptr, bool allowAsync = false,
      const CB1::Processing::Config* curve = nullptr, std::string_view curveName = {});
  bool HDR10PlusCreativeRefused() const { return m_hdr10plusCreativeRefused; }
  bool HasPreparedToneCurve() const { return m_prepared && !m_pendingCurveName.empty(); }
  FrameStatus PrepareCurveFrame(const Layer& base, dvbridge_geometry geometry,
                                const DVBRIDGE::OutputPreferences& preferences,
                                const dvbridge_policy& policy, const CB1::Processing::Config& config,
                                const std::string& name);
  struct FELSuccessor
  {
    std::shared_ptr<AVFrame> frame;
    DVBRIDGE::SourceBinding binding;
    CDVMetadataBuffer metadata;
  };
  void PrefetchHardwareFEL(const FELSuccessor& successor,
      const DVBRIDGE::OutputPreferences& preferences);
  void ClearFELPrefetch();
  struct CaptureReceipt
  {
    std::shared_ptr<const VideoSourceSideData> source;
    std::shared_ptr<const VideoPicture> picture;
  };
  struct Submission
  {
    dvbridge_identity identity{};
    pl_tex target{};
    uint64_t resolveSerial{}, sequence{};
    bool asyncEligible{};
    uint64_t informationGeneration{};
    std::shared_ptr<const VideoSourceSideData> sourceSideData{};
    CaptureReceipt capture{};
    int felFilter{-1}, felBackend{};
    std::optional<std::array<uint8_t,CB1_HDR10PLUS_VSIF_BYTES>> hdr10plus{};
    bool hdr10plusAccepted{};
    cb1_cmv40_status cmv40Status{CB1_CMV40_OFF};
    int upscaler{-1};
    bool requireHDR10Plus{}, hdr10plusCreativeRefused{};
    double hdr10plusSourcePts{};
    uint64_t hdr10plusCurveId{}, hdr10plusCurveRevision{};
    uint64_t selectionRevision{};
    DVBRIDGE::CurveRecipe recipe{};
    unsigned hdr10LinkBits{};
  };
  uint64_t PendingSourceGeneration() const { return m_pendingSourceInfo.informationGeneration; }
  uint64_t PendingSelectionRevision() const { return m_requested.revision; }
  DVBRIDGE::CurveRecipe PendingRecipe() const { return m_pendingRecipe; }
  uint64_t PendingCurveId() const { return m_pendingCurveId; }
  uint64_t PendingCurveProfileRevision() const { return m_pendingCurveRevision; }
  Submission CaptureSubmission()
  {
    auto submission=m_submission;
    submission.informationGeneration=m_pendingSourceInfo.informationGeneration;
    submission.selectionRevision = PendingSelectionRevision();
    submission.recipe = m_pendingRecipe;
    submission.hdr10plusCreativeRefused = m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS && m_hdr10plusCreativeRefused;
    if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS && m_hdr10plusGraded)
    {
      submission.requireHDR10Plus = true;
      submission.hdr10plusSourcePts = m_hdr10plusSourcePts;
      submission.hdr10plusCurveId = m_pendingCurveId;
      submission.hdr10plusCurveRevision = m_pendingCurveRevision;
    }
    submission.cmv40Status=dvbridge_renderer_cmv40_status(m_renderer);
    submission.upscaler = m_context->Upscaler();
    const bool fel=(m_pendingInfo & CDVPlaybackInfo::FEL) != 0;
    submission.felFilter=fel ? m_requested.felUpscaling : -1;
    submission.felBackend=fel ? (m_effectiveMode == DVBRIDGE_MODE_MASTER_REFERENCE || m_requested.felUpscaling == 2 ? 3 :
        m_hardwareBinding == m_pendingBinding &&
        m_hardwareFELFilter == m_requested.felUpscaling && m_hardwareFELVpp ? 2 : 1) : 0;
    if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS && m_prepared && m_hdr10plusMetadata)
    {
      std::array<uint8_t,CB1_HDR10PLUS_VSIF_BYTES> packet;
      if (cb1_hdr10plus_vsif(packet.data(), &*m_hdr10plusMetadata,
          m_guiComposed || m_overlayVisible, true) == CB1_HDR10PLUS_OK)
        submission.hdr10plus = packet;
      if (submission.requireHDR10Plus) m_submission.hdr10plus = submission.hdr10plus;
      ObserveHDR10PlusSubmission(submission);
    }
    return submission;
  }
  void SetHDR10PlusVersion(int version)
  {
    const int supported = version < 0 ? -1 : version == 0 ? 0 : 1;
    if (supported == m_hdr10plusVersion) return;
    if (m_effectiveMode == DVBRIDGE_MODE_HDR10PLUS) Cancel();
    m_hdr10plusVersion = supported;
  }
  bool AsyncPreparationActive() const { return m_live && m_hasCommitted && m_asyncEligible; }
  bool Presented(bool success, const Submission& submission, bool pagePending = false);
  void ConfirmStudioAnalyzerPage();
#ifdef CB1_HAS_HDR10_AI
  bool GeneratedCurvePresented(const Submission& submission);
  std::optional<DVBRIDGE::GeneratedCurveSelection> GeneratedPage(const Submission& submission) const;
#endif
  bool PollReady();
  FrameStatus PollStatus(uint64_t timeoutNs);
  void Cancel();
  const dvbridge_hdr10_policy_output* HDR10Output() const;
  bool Fallback() const { return m_fallback; }
  bool Advanced() const { return m_advanced; }
  bool SetNativeOverlay(unsigned texture, unsigned degamma, unsigned pq,
                        const CRect& bounds, uint64_t content, bool inputPQ, bool optimized = false);
  bool NativeOverlayComposed() const
  {
    return (m_playerLed && m_guiComposed) || (m_direct && m_nativeOverlayEnabled);
  }
  bool NativeOverlayPrimed() const { return m_nativeOverlayPrimed; }
  // Keep the composition state separate from the full-raster metadata request.
  void SetOverlayVisibility(bool visible, bool requiresFullRaster);
  bool SupportsMode(dvbridge_mode mode) const { return dvbridge_renderer_supports_mode(m_renderer, mode); }
#ifdef CB1_HAS_HDR10_AI
  bool SupportsSDRExpansion(bool dv) const { return dvbridge_renderer_supports_sdr_expansion(m_renderer, dv); }
#endif
  bool SupportsReferenceCurve() const { return dvbridge_renderer_supports_reference_curve(m_renderer); }
  bool SupportsHDR10AI(dvbridge_mode mode) const { return dvbridge_renderer_supports_hdr10_ai(m_renderer, mode); }
  bool HasRenderer() const { return m_renderer != nullptr; }
  dvbridge_mode EffectiveMode() const { return m_effectiveMode; }
  DVBRIDGE::SourceBinding SelectionIdentity(DVBRIDGE::SourceBinding binding,
      const DVBRIDGE::OutputPreferences& preferences, dvbridge_mode mode) const;
  std::shared_ptr<Context> GetContext() const { return m_context; }

  explicit CDVBridgeGLES(bool playerLed = false);
  ~CDVBridgeGLES();
  CDVBridgeGLES(const CDVBridgeGLES&) = delete;
  CDVBridgeGLES& operator=(const CDVBridgeGLES&) = delete;

  bool Initialize(bool allowSoftware = false, bool hdr10 = false,
                  std::shared_ptr<Context> context = {}, bool sdr = false,
                  unsigned int framebuffer = 0, bool packed422 = false);
  bool PlayerLed() const { return m_playerLed; }
  bool AuthoredPlayerLed() const { return m_playerLed && m_playerLedCircuit == CB1_DV_DV_LLDV; }
  bool SetHDR10Session(const dvbridge_hdr10_session& session, uint64_t stream = 0,
                      bool limited = false, bool tenBit422 = false);
  bool SetSDROutputRange(bool limited);
  bool RebindOutputSurface(bool hdr10, bool sdr = false, unsigned int framebuffer = 0,
                           bool packed422 = false);
  void Reset();
  bool Prepare(const Layer& base, const Layer* enhancement,
               const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked = false,
               const CB1::Processing::Config* curve = nullptr);
  bool PrepareHardware(const Layer& base, const AVFrame* enhancement,
                       const CDVMetadataBuffer& metadata, dvbridge_geometry geometry, bool allowPacked = false);
  unsigned int GetPQTexture() const;
  unsigned int GetPQFramebuffer(bool forGUI = true);
  bool GetHDR10OutputTarget(unsigned& framebuffer, unsigned& bits)
  {
    if (!m_hdr10 || !m_prepared || !m_direct || !m_scanout) return false;
    framebuffer = m_scanoutFramebuffer;
    bits = m_outputBits;
    // As with GetPQFramebuffer, redraw film before another equal-PTS GUI blend.
    if (m_live) m_guiComposed = true;
    return true;
  }
  bool Pack(unsigned int framebuffer, int width, int height, bool flipY);
  bool EnsurePacked422Carrier();
  bool BlitPacked422Carrier();
  bool PackPlayerLed(DVBRIDGE::LldvTransport transport);
  struct PlayerLedFrame
  {
    Submission submission;
    DVBRIDGE::SourceInfo source;
    DVBRIDGE::SourceBinding decoded;
    CDVMetadataBuffer metadata;
    DVBRIDGE::LldvTransport transport;
    dvbridge_creative_plan plan;
    uint64_t overlayRevision{};
    bool fel{}, l2Disabled{}, withoutGui{};
    std::string curveName;
    uint64_t curveId{}, curveRevision{};
    cb1_circuit circuit{CB1_DV_DV_LLDV};
    bool manualTarget{}, ignoreL5{};
  };
  std::optional<PlayerLedFrame> SubmitPlayerLed(bool accepted, const Submission& submission);
  struct PlayerLedCpuOutput
  {
    PlayerLedFrame frame;
    double pts{};
    double renderPts{};
    gbm_bo* buffer{};
    std::shared_ptr<void> lease;
    int acquire{-1}; // Transferred to the caller.
  };
  void EnablePlayerLedCpu(gbm_device* device, bool studioSample = false)
  {
    m_playerLedCpuDevice = device;
    m_studioGpuSample = studioSample;
  }
  bool PlayerLedCpuPrepared() const;
  bool PlayerLedCpuReserve() const;
  bool PlayerLedCpuPending() const;
  bool PlayerLedCpuHasNewPicture(DVBRIDGE::SourceBinding displayed) const;
  bool PlayerLedCpuCurrent(uint64_t generation) const;
  bool QueuePlayerLedCpu(DVBRIDGE::LldvTransport transport, double pts, double renderPts, int acquire,
                         std::shared_ptr<const VideoSourceSideData> source,
                         std::chrono::milliseconds primeWindow);
  bool PlayerLedCpuHealthy();
  std::optional<PlayerLedCpuOutput> TakePlayerLedCpu();
  bool ConfirmPlayerLed(const PlayerLedFrame& frame, const DVBRIDGE::LldvConnectorStatus& connector);
  bool ResolveHDR10(bool limited, bool packed422);
  bool Presented(bool success);

private:
  void ApplyOverlayVisibility(dvbridge_mode mode);
  bool StandardDVScreenshot() const
  {
    return m_effectiveMode == DVBRIDGE_MODE_STANDARD &&
           (!m_advanced || (m_pendingExpansion && m_dvPolicyActive));
  }
  bool ResolvedPolicyDVScreenshot() const;
  bool ReadPlayerLedScreenshot(KODI::RENDERING::CAPTURE::ReadbackBuffer& out);
  bool PreparePlayerLed(const pl_frame& source, const CDVMetadataBuffer& metadata,
                        dvbridge_geometry geometry, const dvbridge_policy& policy,
                        double pts, double elPts, const CB1::Processing::Config* curve);
  struct HDR10PlusCurveSource
  {
    Layer base;
    std::optional<Layer> enhancement;
    CB1::Processing::Config curve;
  };
  std::optional<HDR10PlusCurveSource> m_hdr10plusCurveSource;
  cb1_hdr10plus_analysis* m_hdr10plusGradedAnalysis{};
  bool m_hdr10plusGraded{}, m_hdr10plusCreativeRefused{};
  double m_hdr10plusSourcePts{};
  FrameStatus PollHDR10PlusClassification();
  FrameStatus BeginHDR10Plus();
  FrameStatus PollHDR10Plus();
  void ObserveHDR10PlusSubmission(const Submission& submission) const;
  void ReportHDR10Plus();
  int m_hdr10plusVersion{-1};
  cb1_hdr10plus_analysis* m_hdr10plusAnalysis{};
  std::optional<AVDynamicHDRPlus> m_hdr10plusMetadata;
  cb1_dv_hdr10plus_report m_hdr10plusReport{};
  void BeginDiagnosticStream(uint64_t stream);
  uint64_t m_diagnosticStream{};
  DVBRIDGE::DiagnosticInterval m_hdr10plusDiagnostics;
  DVBRIDGE::DiagnosticFrames m_hdr10plusAnalyzed, m_hdr10plusAccepted;
  mutable DVBRIDGE::DiagnosticFrames m_hdr10plusGenerated;
  uint64_t m_hdr10plusSubmits{};
  std::array<double,4> m_hdr10plusLight{};
  struct FELPrefetch;
  std::shared_ptr<FELPrefetch> m_felPrefetch;
  FrameStatus TakeFELPrefetch(const std::shared_ptr<AVFrame>& frame,
      DVBRIDGE::SourceBinding binding, const DVBRIDGE::OutputPreferences& preferences,
      std::shared_ptr<dvbridge_fel_vpp>& vpp, const dvbridge_fel_vpp_image*& image);
  void CaptureMetadata(const CDVMetadataBuffer& metadata, bool fel);
  std::shared_ptr<Context> m_context;
  CDVMetadataBuffer m_pendingMetadata;
  DVBRIDGE::SourceInfo m_pendingSourceInfo{};
  VideoSdrSource m_pendingSdrSource{VideoSdrSource::Unknown};
  unsigned m_pendingSDRHDRInputUsed{};
  std::array<float,4> m_pendingSDRHDRInputValues{};
  std::shared_ptr<void> m_hardwareLease;
  std::weak_ptr<AVFrame> m_hardwareFrame;
  std::vector<std::shared_ptr<void>> m_rawELCache;
  uint64_t m_rawELImports{},m_rawELHits{};
  std::shared_ptr<dvbridge_fel_vpp> m_felVpp;
  uint64_t m_felVppStream{};
  bool m_felVppEnabled{}, m_felVppReported{};
  bool m_hardwareFELVpp{};
  int m_reportedFELKey{-1};
  uint64_t m_reportedFELStream{};
  DVBRIDGE::SourceBinding m_hardwareBinding{};
  int m_hardwareFELFilter{-1};
  pl_chroma_location m_hardwareFELChroma{PL_CHROMA_UNKNOWN};
  DVBRIDGE::SourceBinding m_pendingBinding{}, m_committedBinding{};
  dvbridge_identity m_pendingIdentity{};
  dvbridge_identity m_studioPeakIdentity{};
  std::weak_ptr<KODI::RENDERING::CAPTURE::CaptureRequest> m_studioPeakRequest;
  void BeginStudioPeak(double pts, bool source = false);
  void CollectStudioAnalyzer();
  void ConfirmPlayerLedAnalyzer(const dvbridge_identity& identity, bool accepted);
  void ResetPlayerLedCpu();
  void FinishStudioAnalyzer(bool accepted, float target = 0, bool pagePending = false,
                            std::optional<std::array<float, 3>> preparedDynamicPeak = std::nullopt);
  struct AnalyzerReceipt
  {
    dvbridge_identity identity;
    KODI::RENDERING::CAPTURE::StudioFrameIdentity presented;
    double seconds;
    float dtm, target, masteringNits;
    bool tvLed, pagePending, playerLed;
  };
  std::vector<AnalyzerReceipt> m_analyzerReceipts;
  KODI::RENDERING::CAPTURE::StudioPresentedDynamicPeak m_studioPresentedDynamicPeak;
  double m_analyzerSeconds{};
  float m_analyzerMasteringNits{};
  bool m_analyzerPending{};
  dvbridge_identity m_failedIdentity{};
  DVBRIDGE::OutputPreferences m_requested;
  DVBRIDGE::CurveRecipe m_pendingRecipe{};
  dvbridge_mode m_effectiveMode{DVBRIDGE_MODE_STANDARD};
  dvbridge_mode m_committedMode{DVBRIDGE_MODE_DISABLED};
  Submission m_submission{};
  uint64_t m_submissionSequence{};
  bool m_live{}, m_advanced{}, m_dvPolicyActive{}, m_pending{}, m_fallback{};
  bool m_asyncEligible{};
#ifdef CB1_HAS_HDR10_AI
  bool m_sourceHLG{};
  bool m_aiFrame{}, m_aiOutputAccepted{}, m_aiBudgetRequired{};
  std::optional<cb1_hdr10plus_dovi_result> m_aiGuidance;
  uint64_t m_aiRenderSubmitNs{};
  DVBRIDGE::DiagnosticInterval m_aiSummary;
#endif
  bool m_hasCommitted{}, m_committedPacked{};
  bool m_committedDirectRegrade{};
  uint64_t m_pendingCurveSourceRevision{}, m_committedCurveSourceRevision{};
  bool m_guiComposed{};
  uint64_t m_committedRevision{};
  dvbridge_geometry m_sourceGeometry{};
  std::pair<ESCALINGMETHOD, ESCALINGMETHOD> m_spatialMethod{VS_SCALINGMETHOD_MAX, VS_SCALINGMETHOD_MAX};
  uint64_t m_geometryRevision{1};
  // The DTM history follows the source and authored profile, not GUI transactions.
  std::tuple<uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
             dvbridge_mode, uint64_t, double> m_dynamicContext{};
  uint64_t m_dynamicRevision{1};
  uint64_t m_overlayRefreshRevision{};
  dvbridge_gamut m_sdrGamut{DVBRIDGE_GAMUT_UNSET};
  bool m_geometryKnown{};
  bool Failure(const char* stage);
  void PreparedAudit(std::string_view sdr = {});
  void Summary(const char* event);
  void CountPresentation(bool committed, uint64_t receiptStream = 0, uint64_t sourcePicture = 0);
  using ResetDiagnosticSnapshot = std::tuple<
      uint64_t,uint64_t,uint64_t,uint64_t,int,bool,
      uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t>;
  std::optional<ResetDiagnosticSnapshot> m_lastResetReported;
  DVBRIDGE::DiagnosticFailures m_failures;
  DVBRIDGE::DiagnosticFailures m_captureFailures;
  DVBRIDGE::DiagnosticFailures m_auditRequested,m_auditPrepared,m_auditCommitted;
  DVBRIDGE::DiagnosticFailures m_auditCreative;
  DVBRIDGE::DiagnosticFailures m_auditCMv40;
  uint64_t m_cmv40LogStream{};
  uint64_t m_lldvEdidGeneration{};
  uint64_t m_auditStream{},m_auditSource{},m_auditPolicy{};
  int m_auditSerial{},m_auditRequestedSerial{},m_auditPreparedSerial{},m_auditCommittedSerial{};
  uint64_t m_prepares{0}, m_directFrames{0}, m_presentations{0}, m_failedPresentations{0};
  uint64_t m_lastSummary{0}, m_lastReported{0};
  uint64_t m_lastPresentedSourcePicture{}, m_nonadvancingSource{}, m_sourceGaps{};
  bool m_firstFrame{true};
  bool m_hdr10{false};
  bool m_hdr10Packed{};
  unsigned m_hdr10PackedBits{12};
  bool m_hdr10Limited{false};
  std::optional<dvbridge_hdr10_session> m_hdr10Session;
  uint64_t m_hdr10SessionStream{};
  DVBRIDGE::DiagnosticFailures m_hdr10Fallbacks;
  unsigned m_pendingHDR10Fallback{0}, m_hdr10FallbackReason{0};
  unsigned m_outputBits{8};
  // All methods, including destruction, require the owning GL context/thread.
  std::unique_ptr<StudioGpuPreview> m_studioGpuPreview;
  pl_opengl m_gl = nullptr;
  pl_log m_log = nullptr;
  dvbridge_renderer* m_renderer = nullptr;
  dvbridge_gl_packer* m_packer = nullptr;
  pl_tex m_scanout = nullptr;
  bool m_playerLed{};
  struct PlayerLedCpu;
  std::unique_ptr<PlayerLedCpu> m_playerLedCpu;
  gbm_device* m_playerLedCpuDevice{};
  bool m_studioGpuSample{};
  bool m_playerLedCpuUnavailable{};
  pl_tex m_playerLedSource{}, m_playerLedFitted{}, m_playerLedPicture{}, m_playerLedCarrier{};
  GLuint m_playerLedTexture{};
  dvbridge_policy m_playerLedPolicy{};
  dvbridge_creative_plan m_playerLedPlan{};
  cb1_circuit m_playerLedCircuit{CB1_DV_DV_LLDV};
  DVBRIDGE::LldvTransport m_playerLedTransport{};
  unsigned m_scanoutFramebuffer{};
  bool m_direct = false;
  bool m_directUsable = true;
  dvbridge_native_overlay m_nativeOverlay{};
  unsigned m_nativeOverlayTextures[3]{};
  bool m_nativeOverlayEnabled{}, m_nativeOverlayPrimed{}, m_overlayVisible{}, m_pendingOverlayVisible{};
  bool m_overlayRequiresFullRaster{}, m_pendingOverlayRequiresFullRaster{};
  bool m_committedOverlayRequiresFullRaster{};
  uint64_t m_nativeOverlayContent{};
  uint64_t m_nativeOverlayRevision{}, m_pendingOverlayRevision{}, m_committedOverlayRevision{};
  bool m_prepared = false;
  bool m_packed = false;
  unsigned m_pendingInfo = 0;
  bool m_pendingExpansion{};
  std::array<unsigned,6> m_pendingExpansionL1L3{};
  std::optional<bool> m_pendingCurveInputHdr;
  bool m_pendingHDR10NativeProfile{};
  std::string m_pendingCurveName;
  uint64_t m_pendingCurveId{}, m_pendingCurveRevision{};
  float m_pendingCurveTarget{};
  std::tuple<uint64_t,uint64_t,uint64_t,uint64_t> m_reportedCurve{};
  unsigned int m_framebuffer = 0;
};
