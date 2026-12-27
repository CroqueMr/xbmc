/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "HDR10AISource.h"
#include "utils/DVBridgeDiagnosticState.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

HDR10AISource::~HDR10AISource() { cb1_hdr10_ai_destroy(&m_context); }

void HDR10AISource::ReleaseRetired()
{
  m_job = m_active = m_fallback = m_resetPending = false;
  m_ended = false;
  m_lease.reset();
  m_prepared.reset();m_committed.reset();
  m_preparedHDR10Plus.reset();m_committedHDR10Plus.reset();m_lastSubmittedHDR10Plus.reset();m_metadataOnly=false;
  m_guidedSources.clear();m_committedGuidedSerial=0;
  m_activation.Stop();
}

bool HDR10AISource::Matches(DVBRIDGE::SourceBinding binding) const
{
  return m_active && binding.Valid() && binding.stream == m_binding.stream &&
      binding.revision == m_binding.revision;
}

cb1_ai_identity HDR10AISource::Identity(DVBRIDGE::SourceBinding binding) const
{
  return {binding.stream,binding.picture,m_revision};
}

cb1_ai_status HDR10AISource::Collect()
{
  if (!m_job) return CB1_AI_READY;
  const auto status = cb1_hdr10_ai_submit(m_context,nullptr,m_jobIdentity,m_jobPts);
  if (status == CB1_AI_READY)
  {
    m_job = false;
    m_lastSubmitted = m_jobIdentity.picture;
    m_activation.AnalysisCompleted(m_jobIdentity, DVBRIDGE::DiagnosticNowMs());
    m_lease.reset();
  }
  return RecordStatus("analysis-collect",status);
}

cb1_ai_status HDR10AISource::Begin(pl_gpu gpu, const char* bundle,
    const DVBRIDGE::OutputPreferences& preferences, DVBRIDGE::SourceBinding binding,
    double pts, uint64_t now, bool buffered, bool metadataOnly)
{
  if (!binding.Valid() || !std::isfinite(pts) || !gpu)
    return RecordStatus("analysis-begin",CB1_AI_INVALID);
  if (m_gpu && m_gpu != gpu)
    return RecordStatus("analysis-begin",CB1_AI_INCOMPATIBLE);
  if (!m_resetPending || !Current(binding,preferences))
  {
    m_diagnosticStage = "none";
    m_diagnosticStatus = CB1_AI_READY;
    m_diagnosticFailure = false;
    m_preferences = preferences;
    m_binding = binding;
    m_origin = pts;
    m_revision = DVBRIDGE::NextRevisionAfter(std::max(preferences.revision,binding.revision));
    m_prepared.reset();m_committed.reset();m_preparedBinding = {};
    m_preparedHDR10Plus.reset();m_committedHDR10Plus.reset();m_lastSubmittedHDR10Plus.reset();
    m_guidedSources.clear();m_committedGuidedSerial=0;
    m_metadataOnly=metadataOnly;
    m_fallback = false;
    m_active = preferences.hdr10Source != DVBRIDGE::HDR10SourceMode::Native;
    m_resetPending = true;
    if (m_active)
    {
      m_activation.Begin(binding.stream,m_revision,now);
      if (!buffered) m_activation.WaitForInput();
      m_activation.SetPaused(m_paused,now);
    }
    else m_activation.Stop();
  }
  if (m_fallback) return CB1_AI_INCOMPATIBLE;
  if (buffered) m_activation.InputReady(now);
  // A policy/seek reset must not release a decoder surface still read by the GPU.
  if (m_job)
  {
    const auto status = Collect();
    if (status != CB1_AI_READY)
    {
      // Terminal work belongs to the retiring source. The context owner
      // fences it before releasing its lease and starting the new source.
      if (status != CB1_AI_PENDING)
        return CB1_AI_INVALID;
      if (m_active && m_activation.Observe(status,Identity(binding),now) == Decision::Native)
      {
        m_fallback = true;
        return CB1_AI_INCOMPATIBLE;
      }
      return CB1_AI_PENDING;
    }
  }
  m_resetPending = false;
  m_job = false;
  m_lastSubmitted = 0;
  m_ended = false;
  if (!m_active)
  {
    cb1_hdr10_ai_destroy(&m_context);
    m_gpu = nullptr;
    m_activation.Stop();
    return CB1_AI_READY;
  }
  if(m_metadataOnly)
  {
    // The context owner retired prior GPU use before selecting this strategy.
    cb1_hdr10_ai_destroy(&m_context);
    m_gpu=nullptr;
    return CB1_AI_READY;
  }
  auto status = CB1_AI_READY;
  if (!m_context)
    status = cb1_hdr10_ai_create(gpu,bundle,&m_context);
  RecordStatus("ai-create",status);
  if (status != CB1_AI_READY)
  {
    m_activation.Observe(CB1_AI_INCOMPATIBLE,Identity(binding),now);
    m_fallback = true;
    return status;
  }
  m_gpu = gpu;
  cb1_hdr10_ai_reset(m_context,binding.stream,m_revision);
  if (!cb1_hdr10_ai_set_coalesced_bounds(m_context,true))
    return RecordStatus("analysis-configuration",CB1_AI_INVALID);
  return CB1_AI_READY;
}

cb1_ai_status HDR10AISource::Submit(const pl_frame* frame, DVBRIDGE::SourceBinding binding,
    double pts, std::shared_ptr<void> lease,std::shared_ptr<const AVDynamicHDRPlus> metadata,uint64_t sourceSerial)
{
  if (!Matches(binding) || m_fallback || !m_context || !std::isfinite(pts) || pts < m_origin)
    return RecordStatus("analysis-submit",CB1_AI_INVALID);
  const auto collected = Collect();
  if (collected != CB1_AI_READY) return collected;
  const auto submissions = Metrics().gpu_submissions;
  if (metadata && m_lastSubmitted && binding.picture==m_lastSubmitted)
    return RecordStatus("guided-repeat",metadata==m_lastSubmittedHDR10Plus && pts-m_origin==m_jobPts &&
        GuidedSourceMatches(binding,sourceSerial) ?
        CB1_AI_READY : CB1_AI_INVALID);
  // Match the temporal model's 256-record bound without retaining decoder surfaces.
  if (metadata && (!sourceSerial || m_guidedSources.size()>=256))
    return RecordStatus("guided-lookahead",CB1_AI_INVALID);
  const bool cut=metadata && (!m_lastSubmittedHDR10Plus ||
      !cb1_hdr10plus_dovi_same_scene(m_lastSubmittedHDR10Plus.get(),metadata.get()));
  const auto status = metadata ?
      cb1_hdr10_ai_submit_guided(m_context,frame,Identity(binding),pts-m_origin,cut) :
      cb1_hdr10_ai_submit(m_context,frame,Identity(binding),pts-m_origin);
  if (status==CB1_AI_PENDING && metadata)
  {
    m_lastSubmittedHDR10Plus=std::move(metadata);
    m_guidedSources.emplace_back(binding.picture,sourceSerial);
  }
  // Failed partial batches still read the decoder surface until retirement.
  if (status == CB1_AI_PENDING || Metrics().gpu_submissions != submissions)
  {
    m_job = true;m_jobIdentity = Identity(binding);m_jobPts = pts-m_origin;
    m_lease = std::move(lease);
  }
  else if (status == CB1_AI_READY) m_lastSubmitted = binding.picture;
  return RecordStatus("analysis-submit",status);
}

cb1_ai_status HDR10AISource::Seal(double pts)
{
  if (!m_context || !Active() || !std::isfinite(pts) || pts < m_origin)
    return RecordStatus("temporal-seal",CB1_AI_INVALID);
  const auto status = Collect();
  return status == CB1_AI_READY ?
      RecordStatus("temporal-seal",cb1_hdr10_ai_advance(m_context,pts-m_origin)) : status;
}

void HDR10AISource::End()
{
  if (m_context && Active() && !m_ended)
  {
    cb1_hdr10_ai_end(m_context);
    m_ended = true;
  }
}

HDR10AISource::Decision HDR10AISource::Prediction(DVBRIDGE::SourceBinding binding,
    const DVBRIDGE::OutputPreferences& preferences, uint64_t now, cb1_ai_result* result,
    bool required)
{
  if (!result || !Matches(binding) || preferences.revision != m_preferences.revision ||
      !preferences.SameValues(m_preferences))
    return Decision::Ignore;
  if (m_fallback) return Decision::Native;
  if (m_committed && m_committed->id.picture == binding.picture)
  {
    *result = *m_committed;
    return Decision::Prepare;
  }
  if (m_prepared && binding == m_preparedBinding)
  {
    *result = *m_prepared;
    return m_activation.Observe(CB1_AI_READY,Identity(binding),now);
  }
  // Speculative preparation must not replace an image awaiting presentation.
  if (!required && m_prepared &&
      (!m_committed || m_prepared->id.picture != m_committed->id.picture))
    return Decision::Wait;
  const auto started=std::chrono::steady_clock::now();
  cb1_ai_result prediction{};
  const auto collected = Collect();
  const auto status = collected == CB1_AI_READY || collected == CB1_AI_PENDING ?
      cb1_hdr10_ai_poll(m_context,Identity(binding),&prediction) : collected;
  RecordStatus("prediction",status,false);
  const auto elapsed=static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now()-started).count());
  const auto completed=std::max(DVBRIDGE::DiagnosticNowMs(),
      now+std::min(elapsed,std::numeric_limits<uint64_t>::max()-now));
  const auto decision = m_activation.Observe(status,Identity(binding),completed,required);
  if (decision == Decision::Prepare)
  {
    m_prepared = prediction;m_preparedBinding = binding;*result = prediction;
  }
  if (decision == Decision::Native) m_fallback = true;
  return decision;
}

bool HDR10AISource::Presented(DVBRIDGE::SourceBinding binding,
    const cb1_ai_identity& presented, bool success)
{
  if (!OwnsPrediction(binding,presented)) return false;
  if (Matches(binding) && m_committed && m_committed->id.picture == binding.picture)
  {
    if (!success) m_fallback = true;
    return success;
  }
  if (binding != m_preparedBinding || !m_prepared ||
      !m_activation.Presented(m_prepared->id,success))
  {
    if (binding == m_preparedBinding && !success) m_fallback = true;
    return false;
  }
  const auto record=std::find_if(m_guidedSources.begin(),m_guidedSources.end(),
      [&](const auto& item){return item.first==binding.picture;});
  m_committedGuidedSerial=record==m_guidedSources.end() ? 0 : record->second;
  m_committed = m_prepared;
  m_committedHDR10Plus=m_preparedHDR10Plus;
  return true;
}

cb1_hdr10plus_dovi_status HDR10AISource::DescribeHDR10PlusMetadata(cb1_hdr10plus_dovi_result& result,
    const AVDynamicHDRPlus& source, const pl_hdr_metadata& hdr)
{
  const auto status = cb1_hdr10plus_dovi_describe(&result, &source, nullptr);
  if (status != CB1_HDR10PLUS_DOVI_UNSUPPORTED || source.num_windows != 1)
    return status;

  // This validated single-window payload has no usable scene peak. Keep the
  // source's static PQ envelope and mark the resulting L1 as an estimate.
  const auto validPeak = [](float nits) { return nits > 0 && nits <= 10000 ? nits : 0.0f; };
  const float staticPeak = std::max(validPeak(hdr.max_cll), validPeak(hdr.max_luma));
  const float peak = staticPeak > 0 ? staticPeak : 10000.0f;
  const float average = static_cast<float>(av_q2d(source.params[0].average_maxrgb) * 10000.0);
  const auto pqCode = [](float nits)
  {
    return static_cast<uint16_t>(std::lround(4095.0f * pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, nits)));
  };
  const cb1_l1l3 estimate{0, std::max(uint16_t{1}, pqCode(peak)),
                          pqCode(std::min(average, peak)), 2048, 2048, 2048};
  return cb1_hdr10plus_dovi_describe(&result, &source, &estimate);
}

HDR10AISource::Decision HDR10AISource::DescribeHDR10Plus(DVBRIDGE::SourceBinding binding,
    std::shared_ptr<const AVDynamicHDRPlus> source,double pts,uint64_t now,cb1_ai_result* result,
    const pl_hdr_metadata& hdr)
{
  if(!result || !Current(binding,m_preferences) || !std::isfinite(pts))return Decision::Ignore;
  if(m_fallback)return Decision::Native;
  if(source && m_prepared && (m_prepared->source_flags&CB1_SOURCE_HDR10PLUS) &&
      binding==m_preparedBinding && m_preparedHDR10Plus==source)
  { *result=*m_prepared;return m_activation.Observe(CB1_AI_READY,Identity(binding),now); }
  cb1_ai_result described=m_metadataOnly ? cb1_ai_result{} : *result;
  if(!m_metadataOnly && !Describes(binding,described))return Decision::Ignore;
  const bool same=m_committed && source && m_committedHDR10Plus &&
      cb1_hdr10plus_dovi_same_scene(source.get(),m_committedHDR10Plus.get());
  const bool reusable=same && (m_committed->source_flags&CB1_SOURCE_STATISTICS);
  cb1_hdr10plus_dovi_result metadata{};
  if (!source || (!reusable && (m_metadataOnly ? DescribeHDR10PlusMetadata(metadata, *source, hdr)
      : cb1_hdr10plus_dovi_describe(&metadata, source.get(), &described.raw)) != CB1_HDR10PLUS_DOVI_OK))
  {
    RecordStatus("hdr10plus-description",CB1_AI_INCOMPATIBLE);
    m_activation.Observe(CB1_AI_INCOMPATIBLE,Identity(binding),now);
    m_fallback=true;
    return Decision::Native;
  }
  described.id=Identity(binding);described.pts=pts-m_origin;
  described.raw=reusable ? m_committed->raw : metadata.metadata;
  described.source_flags=CB1_SOURCE_HDR10PLUS | (same ? 0 : CB1_SOURCE_SCENE_REFRESH) |
      (reusable ? CB1_SOURCE_STATISTICS :
       (metadata.source_fields&CB1_HDR10PLUS_DOVI_AVG ? CB1_SOURCE_STATISTICS : 0));
  const auto decision=m_activation.Observe(CB1_AI_READY,described.id,now);
  if(decision==Decision::Prepare)
  {
    m_prepared=described;m_preparedBinding=binding;m_preparedHDR10Plus=std::move(source);
    *result=described;
  }
  return decision;
}

bool HDR10AISource::GuidedSourceMatches(DVBRIDGE::SourceBinding binding,uint64_t serial) const
{
  if (!serial || !Matches(binding)) return false;
  if (m_committed && m_committed->id.picture==binding.picture && m_committedGuidedSerial==serial)
    return true;
  return std::find(m_guidedSources.begin(),m_guidedSources.end(),
                   std::make_pair(binding.picture,serial))!=m_guidedSources.end();
}

void HDR10AISource::DiscardBefore(DVBRIDGE::SourceBinding binding, uint64_t now)
{
  if (!m_guidedSources.empty() && Matches(binding))
    m_guidedSources.erase(m_guidedSources.begin(),std::lower_bound(m_guidedSources.begin(),m_guidedSources.end(),
        binding.picture,[](const auto& item,uint64_t picture){return item.first<picture;}));
  if (Matches(binding) && AwaitingPresentation() &&
      binding.picture > m_preparedBinding.picture)
  {
    if (m_activation.CancelPrepared(m_prepared->id, now) == Decision::Native)
      m_fallback = true;
    // Kodi discarded this image; no presentation state is committed.
    m_prepared.reset();
    m_preparedBinding = {};
  }
}

HDR10AISource::Decision HDR10AISource::Preparation(DVBRIDGE::SourceBinding binding,
    cb1_ai_status status, uint64_t now)
{
  if (!Matches(binding) || binding != m_preparedBinding || !m_prepared)
    return Decision::Ignore;
  const auto decision = m_activation.Observe(status, m_prepared->id, now);
  if (decision == Decision::Native) m_fallback = true;
  return decision;
}

struct cb1_hdr10_ai_metrics HDR10AISource::Metrics() const
{
  struct cb1_hdr10_ai_metrics metrics{};
  if (m_context) cb1_hdr10_ai_metrics(m_context,&metrics);
  return metrics;
}
