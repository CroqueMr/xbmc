/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/HDR10AIActivation.h"
extern "C"
{
#include "cb1_hdr10_ai.h"
#include "cb1_hdr10plus_dovi.h"
}
#include <optional>
#include <vector>
#include <utility>
#include <cmath>

// Render-thread confined. The owning GL context must retire GPU use before destruction.
class HDR10AISource
{
public:
  using Decision = DVBRIDGE::HDR10AIActivation::Decision;
  HDR10AISource() = default;
  HDR10AISource(const HDR10AISource&) = delete;
  HDR10AISource& operator=(const HDR10AISource&) = delete;
  ~HDR10AISource();
  // Called only after the owning context's retirement fence has completed.
  void ReleaseRetired();
  cb1_ai_status Begin(pl_gpu gpu, const char* bundle, const DVBRIDGE::OutputPreferences& preferences,
      DVBRIDGE::SourceBinding binding, double pts, uint64_t now, bool buffered = true,
      bool metadataOnly = false);
  bool MetadataOnly() const { return m_metadataOnly; }
  bool HDR10Plus() const { return m_preferences.hdr10Source == DVBRIDGE::HDR10SourceMode::HDR10PlusDV; }
  static cb1_hdr10plus_dovi_status DescribeHDR10PlusMetadata(cb1_hdr10plus_dovi_result& result,
      const AVDynamicHDRPlus& source, const pl_hdr_metadata& hdr);
  Decision DescribeHDR10Plus(DVBRIDGE::SourceBinding binding,
      std::shared_ptr<const AVDynamicHDRPlus> source, double pts, uint64_t now,
      cb1_ai_result* result, const pl_hdr_metadata& hdr = {});
  cb1_ai_status Submit(const pl_frame* frame, DVBRIDGE::SourceBinding binding, double pts,
      std::shared_ptr<void> lease,std::shared_ptr<const AVDynamicHDRPlus> metadata = {},uint64_t sourceSerial = 0);
  bool GuidedSourceMatches(DVBRIDGE::SourceBinding binding,uint64_t serial) const;
  cb1_ai_status Seal(double pts);
  void End();
  Decision Prediction(DVBRIDGE::SourceBinding binding,
      const DVBRIDGE::OutputPreferences& preferences, uint64_t now, cb1_ai_result* result,
      bool required = true);
  bool Presented(DVBRIDGE::SourceBinding binding, const cb1_ai_identity& presented, bool success);
  void DiscardBefore(DVBRIDGE::SourceBinding binding, uint64_t now);
  Decision Preparation(DVBRIDGE::SourceBinding binding, cb1_ai_status status, uint64_t now);
  bool FallbackEvent() { return m_activation.TakeFallbackEvent(); }
  bool Active() const { return m_active && !m_fallback; }
  bool ResetPending() const { return m_resetPending; }
  bool Current(DVBRIDGE::SourceBinding binding, const DVBRIDGE::OutputPreferences& preferences) const
  {
    // A renderer change can retain the stream and policy across two analysis segments.
    return Matches(binding) && (!m_ended || binding.picture <= m_lastSubmitted) &&
        preferences.revision == m_preferences.revision &&
        preferences.SameValues(m_preferences);
  }
  bool OwnsPrediction(DVBRIDGE::SourceBinding binding, const cb1_ai_identity& presented) const
  {
    const auto expected = Identity(binding);
    return Matches(binding) && expected.stream == presented.stream &&
        expected.picture == presented.picture && expected.revision == presented.revision;
  }
  bool Describes(DVBRIDGE::SourceBinding binding, const cb1_ai_result& prediction) const
  {
    return OwnsPrediction(binding,prediction.id);
  }
  bool DescribesAt(DVBRIDGE::SourceBinding binding, const cb1_ai_result& prediction, double pts) const
  {
    return Describes(binding,prediction) && std::isfinite(pts) &&
        prediction.pts == pts-m_origin;
  }
  uint64_t LastSubmitted() const { return m_lastSubmitted; }
  void SetPresentationDeadline(uint64_t deadline) { m_activation.SetPresentationDeadline(deadline); }
  void InputReady(uint64_t now) { m_activation.InputReady(now); }
  void SetPaused(bool paused, uint64_t now)
  {
    m_paused = paused;
    m_activation.SetPaused(paused,now);
  }
  const std::optional<cb1_ai_result>& Committed() const { return m_committed; }
  bool AwaitingPresentation() const
  {
    return m_prepared && (!m_committed || m_prepared->id.picture != m_committed->id.picture);
  }
  struct cb1_hdr10_ai_metrics Metrics() const;
  cb1_ai_status Collect();
  cb1_ai_status RecordStatus(const char* stage, cb1_ai_status status, bool processing=true)
  {
    if (!m_diagnosticFailure)
    {
      m_diagnosticStage = stage;
      m_diagnosticStatus = status;
      m_diagnosticFailure = processing && status != CB1_AI_READY && status != CB1_AI_PENDING;
    }
    return status;
  }
  const char* DiagnosticStage() const { return m_diagnosticStage; }
  cb1_ai_status DiagnosticStatus() const { return m_diagnosticStatus; }

private:
  cb1_ai_identity Identity(DVBRIDGE::SourceBinding binding) const;
  bool Matches(DVBRIDGE::SourceBinding binding) const;
  cb1_hdr10_ai* m_context{};
  pl_gpu m_gpu{};
  DVBRIDGE::HDR10AIActivation m_activation;
  DVBRIDGE::OutputPreferences m_preferences;
  DVBRIDGE::SourceBinding m_binding{}, m_preparedBinding{};
  cb1_ai_identity m_jobIdentity{};
  std::shared_ptr<void> m_lease;
  std::optional<cb1_ai_result> m_prepared, m_committed;
  std::shared_ptr<const AVDynamicHDRPlus> m_preparedHDR10Plus, m_committedHDR10Plus, m_lastSubmittedHDR10Plus;
  std::vector<std::pair<uint64_t,uint64_t>> m_guidedSources;
  uint64_t m_committedGuidedSerial{};
  uint64_t m_revision{};
  uint64_t m_lastSubmitted{};
  double m_origin{}, m_jobPts{};
  bool m_active{}, m_job{}, m_fallback{}, m_resetPending{}, m_paused{};
  bool m_metadataOnly{};
  bool m_ended{};
  const char* m_diagnosticStage{"none"};
  cb1_ai_status m_diagnosticStatus{CB1_AI_READY};
  bool m_diagnosticFailure{};
};
