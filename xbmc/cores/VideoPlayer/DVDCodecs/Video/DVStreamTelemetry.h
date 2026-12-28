/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "DVPlaybackInfo.h"
#include "DVMetadataBuffer.h"
#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoProcessingInfo.h"
#ifdef HAVE_DVBRIDGE
#include "cb1_circuit.h"
#endif

#include <array>
#include <bitset>
#include <atomic>
#include <chrono>
#include <mutex>
#include <tuple>

extern "C"
{
#include <libavutil/dovi_meta.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixfmt.h>
}

namespace DVBRIDGE
{
struct StreamSnapshot
{
  uint64_t informationGeneration{};
  struct Transaction
  {
    SourceBinding identity{};
    int requested{},effective{};
    const char* stage{""};
    OutputCapabilities capabilities{};
    OutputReason reason{OutputReason::None};
    int atomicError{};
    unsigned retryCount{};
    bool restored{};
  } transaction;
  bool referenceWarning{};
  // Committed output is independent of sampled source metadata and counters.
  struct Output
  {
    unsigned flags{}, bits{};
    float target{};
    bool level6{};
    int requested{}, effective{1}, method{}, panel{}, gamut{};
    double manualPeak{}, displayBlack{}, sdrGamma{};
    unsigned sdrHDRInputUsed{}; // MDCV min/max, MaxCLL fallback, HDR10+ max/avg: bits 1/2/4/8/16.
    std::array<float,4> sdrHDRInputValues{}; // Imported scene_max RGB and scene_avg, in nits.
    uint64_t revision{};
    uint64_t selectionRevision{};
    bool fallback{};
    uint64_t stream{}, picture{};
    uint32_t format{};
    unsigned width{}, height{};
    float refresh{};
    bool authoredLegacy{};
    bool sdrExpanded{};
    std::array<double,3> rawStatistics{};
    float rawSum{};
    uint32_t sampleCount{};
    OutputReason reason{OutputReason::None};
    unsigned minimumLinkBits{};
    bool creativeKnown{}, creativeL2BypassedByProfile{};
    uint32_t creativeApplied{}, creativeEdited{};
    int creativeStatus{}, creativeReason{};
    bool iptTransport{};
    bool l2TrimsDisabled{};
    bool ignoreL5{}; // Actual accepted frame geometry, independent of later preferences.
    bool transmittedL5{};
    bool cmv40Appended{};
    int felUpscaling{-1};
    std::optional<VideoProcessingInfo::PlayerLed> lldv{};
    std::optional<std::array<unsigned, 2>> hdr10ScenePQ{};
    int renderingCircuit{};
#ifdef HAVE_DVBRIDGE
    cb1_circuit playerLedCircuit{CB1_DV_DV_LLDV};
#endif
    std::string toneCurve{};
    uint64_t toneCurveId{}, toneCurveRevision{};
    std::optional<bool> nativeCurveGeometry{};
    bool emittedL1Known{};
    std::array<unsigned,3> emittedL1{};
#ifdef CB1_HAS_HDR10_AI
    bool hdr10AI{};
    bool hlgAI{}, sdrHDRSource{}, sdrHLGSource{};
    bool hdr10PlusDV{}, untranslatedCurve{}, untranslatedSaturation{};
    unsigned guidedSourceFields{}, guidedEstimatedFields{};
    std::array<unsigned,6> aiL1L3{};
    std::string aiModel{};
    std::array<unsigned,3> aiBaseline{};
    const char* Circuit() const
    {
      if (!flags) return "";
      if (lldv) return cb1_circuit_version(playerLedCircuit);
      if (sdrExpanded) return cb1_circuit_version(effective==1 ? CB1_SDR_DV : CB1_SDR_HDR10);
      if (effective==8)
        return cb1_circuit_version(sdrHLGSource ? CB1_HLG_SDR : sdrHDRSource ? CB1_HDR10_SDR : CB1_DV_SDR);
      if (hdr10AI)
      {
        if (hlgAI) return cb1_circuit_version(CB1_HLG_DV_REFERENCE);
        if (hdr10PlusDV) return cb1_circuit_version(CB1_HDR10PLUS_DV_REFERENCE);
        if (effective==1) return cb1_circuit_version(CB1_HDR10_DV_REFERENCE);
        if (effective==4) return cb1_circuit_version(CB1_HDR10_DV_ADAPTIVE);
      }
      else
      {
        if (effective==1) return cb1_circuit_version(CB1_DV_DV_REFERENCE);
        if (effective==2) return cb1_circuit_version(CB1_DV_HDR10_BASIC);
        if (effective==3) return cb1_circuit_version(CB1_DV_HDR10_EXPERT);
        if (effective==4) return cb1_circuit_version(CB1_DV_DV_ADAPTIVE);
        if (effective==5) return cb1_circuit_version(iptTransport ? CB1_DV_DV_MASTER_IPT : CB1_DV_DV_MASTER_REFERENCE);
        if (effective==6) return cb1_circuit_version(CB1_DV_DV_ADAPTIVE_B);
        if (effective==7) return cb1_circuit_version(CB1_DV_HDR10PLUS);
      }
      return "";
    }
#endif
    VideoSdrSource sdrSource{VideoSdrSource::Unknown};
  } output;
  unsigned profile{}, level{}, major{}, minor{}, compatibility{};
  bool multiview{}, packedViews{}, rightEye{};
  bool bl{}, el{}, rpu{}, metadata{}, cm4{}, fel{};
  bool l1{}, l5{}, l6{};
  std::array<unsigned, 3> pq{};
  std::array<unsigned, 4> area{};
  unsigned maxMaster{}, minMaster{}, maxCLL{}, maxFALL{};
  VideoDVLevels levels;
  unsigned framebufferBits{}, sourceBits{};
  AVPixelFormat sourceFormat{AV_PIX_FMT_NONE};
  VideoSourceTags tags;
  int dropped{}, skipped{};
  bool counters{};
  bool sourceMastering{}, sourceLight{};
  double sourceMax{}, sourceMin{};
  unsigned sourceCLL{}, sourceFALL{};
  std::bitset<256> blocks;

  std::bitset<256> AppliedBlocks() const
  {
    std::bitset<256> result;
    if (!output.flags || !metadata) return result;
    result[5]=blocks[5]; // Active-picture geometry, not a creative trim.
    for(unsigned level=0;level<32;++level)
      if (output.creativeApplied & (1u<<level)) result[level]=blocks[level];
    if ((((output.flags & CDVPlaybackInfo::HDR10) && output.effective!=7) ||
         (output.flags & CDVPlaybackInfo::SDR)) || (output.authoredLegacy && !output.toneCurveRevision))
    {
      const bool cieY = (output.flags & CDVPlaybackInfo::SDR) ||
          ((output.flags & CDVPlaybackInfo::HDR10) && output.effective==2);
      result[1]=blocks[1] && pq[0]<=pq[2] && pq[2]<=pq[1] && pq[1]>0 && pq[1]<=4095 &&
          (!cieY || pq[2]>0);
      result[6]=blocks[6] && !(output.flags & CDVPlaybackInfo::SDR) &&
          (output.effective>=3 || output.level6);
    }
    if (output.ignoreL5) result[5]=false;
    return result;
  }
  std::bitset<256> TransmittedBlocks() const
  {
    std::bitset<256> result;
    if (!(output.flags & CDVPlaybackInfo::HDMI) || output.lldv || !metadata) return result;
    if (output.authoredLegacy) { result[1]=true; result[5]=output.transmittedL5; return result; }
    result=blocks;
    if (output.l2TrimsDisabled) result[2]=false;
    if (output.cmv40Appended) result[3]=result[9]=result[11]=result[254]=true;
    result[6]=false; // L6 is static HDR metadata, not dynamic DV wire data.
    result[5]=output.transmittedL5;
    return result;
  }
};

class StreamTelemetry
{
public:
  static void PublishNativeInfo(uint64_t generation, bool force = false);
  static void PublishNativePending(uint64_t generation);

  // The adapter session fixes target/precision. L5 can change within a stream.
  static bool Presented(unsigned flags, unsigned bits, float target, bool level6, bool transmittedL5)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (CDVPlaybackInfo::presented.load() == flags && m_snapshot.output.transmittedL5 == transmittedL5)
      return false;
    m_snapshot.output = {flags, bits, target, level6};
    m_snapshot.output.transmittedL5 = transmittedL5;
    CDVPlaybackInfo::presented.store(flags);
    return true;
  }

  static void ClearOutput()
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.output = {};
    m_snapshot.transaction = {};
    m_snapshot.referenceWarning=false;
    m_nativeActive = false;
    CDVPlaybackInfo::presented.store(0);
  }

  static void SourceBits(unsigned bits, AVPixelFormat format, const SourceInfo& source,
                         const VideoSourceTags& tags = {})
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (source.informationGeneration!=m_decodedSource.informationGeneration ||
        (m_nativeActive && source.informationGeneration!=m_nativeSource.informationGeneration))
    {
      m_nativeActive=false;
      m_snapshot={};
    }
    m_decodedSource=source;
    m_decodedSource.bits=bits;
    m_decodedSource.format=static_cast<int>(format);
    m_decodedTags=tags;
  }

  static void Counters(int dropped, int skipped)
  {
    m_dropped.store(dropped, std::memory_order_relaxed);
    m_skipped.store(skipped, std::memory_order_relaxed);
    m_counters.store(true, std::memory_order_relaxed);
  }

  static void StaticMetadata(const AVMasteringDisplayMetadata* mastering,
                             const AVContentLightMetadata* light)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (mastering && mastering->has_luminance &&
        mastering->max_luminance.den > 0 && mastering->min_luminance.den > 0)
    {
      m_snapshot.sourceMastering = true;
      m_snapshot.sourceMax = av_q2d(mastering->max_luminance);
      m_snapshot.sourceMin = av_q2d(mastering->min_luminance);
    }
    if (light)
    {
      m_snapshot.sourceLight = true;
      m_snapshot.sourceCLL = light->MaxCLL;
      m_snapshot.sourceFALL = light->MaxFALL;
    }
  }

  static void Begin(unsigned profile, unsigned level, unsigned major, unsigned minor,
                    bool bl, bool el, bool rpu)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto output = m_snapshot.output;
    m_snapshot = {};
    m_snapshot.output = output;
    m_counters.store(false, std::memory_order_relaxed);
    m_snapshot.profile = profile;
    m_snapshot.level = level;
    m_snapshot.major = major;
    m_snapshot.minor = minor;
    m_snapshot.bl = bl;
    m_snapshot.el = el;
    m_snapshot.rpu = rpu;
    m_next = {};
  }

  // Called on the renderer thread only, after its metadata bounds validation.
  static void Metadata(const AVDOVIMetadata* data, bool fel, unsigned bits)
  {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(m_mutex);
    if (now < m_next)
      return;
    m_next = now + std::chrono::milliseconds(500);
    StoreMetadata(m_snapshot,data,fel,bits);
  }

  static void NativePresented(const SourceInfo& source,const CDVMetadataBuffer& metadata,
                              const StreamSnapshot::Output& output,
                              SourceBinding decoded = {})
  {
    const SourceBinding identity{output.stream,output.picture,output.revision};
#ifdef HAVE_DVBRIDGE
    const bool convertedPlayerLed = output.lldv && output.playerLedCircuit != CB1_DV_DV_LLDV;
#else
    constexpr bool convertedPlayerLed = false;
#endif
    if (convertedPlayerLed && (!decoded.Valid() || source.profile || metadata.Data()))
      return;
    if (!decoded.Valid()) decoded = identity;
    if (output.lldv && (decoded.stream!=identity.stream || decoded.picture!=identity.picture ||
        (!convertedPlayerLed && (!metadata.Data() || metadata.Binding()!=decoded))))
      return;
    std::lock_guard<std::mutex> lock(m_mutex);
    m_nativeActive = true;
    m_nativeSource = source;
    const auto now=std::chrono::steady_clock::now();
    // A player-led plan and its source facts describe the same accepted picture.
    if (metadata.Data() && (output.lldv || output.hdr10ScenePQ != m_snapshot.output.hdr10ScenePQ ||
        output.transmittedL5!=m_snapshot.output.transmittedL5 ||
        !m_snapshot.metadata || output.stream!=m_snapshot.output.stream ||
        output.revision!=m_snapshot.output.revision || now>=m_next))
    {
      StoreMetadata(m_snapshot,reinterpret_cast<const AVDOVIMetadata*>(metadata.Data()),
          (output.flags & CDVPlaybackInfo::FEL)!=0,output.bits);
      m_next=now+std::chrono::milliseconds(500);
    }
    if (!metadata.Data()) { m_snapshot.metadata=false; m_snapshot.blocks.reset(); }
    m_snapshot.output = output;
    if (m_snapshot.transaction.identity==identity)
    {
      if (output.effective!=7 || output.reason==OutputReason::None)
        m_snapshot.output.reason=m_snapshot.transaction.reason;
      m_snapshot.output.fallback |= m_snapshot.output.reason!=OutputReason::None;
      m_snapshot.output.requested=m_snapshot.transaction.requested;
      if (!output.lldv && !output.minimumLinkBits && (output.flags & CDVPlaybackInfo::HDR10))
        m_snapshot.output.minimumLinkBits = 10;
    }
    m_snapshot.referenceWarning=false;
    if (m_snapshot.transaction.identity==identity)
      m_snapshot.transaction.stage="Committed";
    CDVPlaybackInfo::presented.store(output.flags);
  }

  static void NativeRequest(SourceBinding identity,int requested,int effective,
                            SourceBinding admissionIdentity = {})
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshot.transaction.identity!=identity &&
        (!admissionIdentity.Valid() || m_snapshot.transaction.identity!=admissionIdentity))
      m_snapshot.transaction={};
    auto& transaction=m_snapshot.transaction;
    transaction.identity=identity; transaction.requested=requested;
    transaction.effective=effective; transaction.stage="Requested";
  }
  static void NativeSelection(SourceBinding identity,const OutputCapabilities& capabilities,
                              int requested,int effective,OutputReason reason)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshot.transaction.identity!=identity)
    {
      m_snapshot.transaction={};
      m_snapshot.transaction.stage="Admission checked";
    }
    auto& transaction=m_snapshot.transaction;
    transaction.identity=identity; transaction.capabilities=capabilities;
    transaction.requested=requested; transaction.effective=effective;
    transaction.reason=reason;
  }
  static void NativeFailure(OutputReason reason,int error,unsigned retries,bool restored)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& transaction=m_snapshot.transaction;
    transaction.reason=reason; transaction.atomicError=error;
    transaction.retryCount=retries; transaction.restored=restored;
    transaction.stage=restored ? "Activation failed" : "Restoration failed";
  }
  static void NativeStage(SourceBinding identity,const char* stage)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshot.transaction.identity==identity) m_snapshot.transaction.stage=stage;
  }
  static void ReferenceWarning()
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snapshot.referenceWarning=true;
  }

  static void NativeFormat(SourceBinding identity,uint32_t format,unsigned width,
                           unsigned height,float refresh)
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto& output=m_snapshot.output;
    if (!m_nativeActive || identity.stream!=output.stream || identity.picture!=output.picture ||
        identity.revision!=output.revision) return;
    output.format=format; output.width=width; output.height=height; output.refresh=refresh;
  }

private:
  static void StoreMetadata(StreamSnapshot& out,const AVDOVIMetadata* data,bool fel,unsigned bits)
  {
    out.metadata = true;
    out.fel = fel;
    out.framebufferBits = bits;
    out.l1 = out.l5 = out.l6 = out.cm4 = false;
    out.blocks.reset();
    out.levels = {};
    auto& levels = out.levels;
    for (int i = 0; i < data->num_ext_blocks; ++i)
    {
      const auto* ext = av_dovi_get_ext(data, i);
      out.blocks.set(ext->level);
      switch (ext->level)
      {
        case 1:
          out.l1 = true;
          out.pq = {ext->l1.min_pq, ext->l1.max_pq, ext->l1.avg_pq};
          break;
        case 2:
          if (levels.l2Count < levels.l2.size())
            levels.l2[levels.l2Count++] = ext->l2.target_max_pq;
          break;
        case 4:
          levels.l4 = {ext->l4.anchor_pq, ext->l4.anchor_power};
          break;
        case 5:
          out.l5 = true;
          out.area = {ext->l5.left_offset, ext->l5.right_offset,
                      ext->l5.top_offset, ext->l5.bottom_offset};
          break;
        case 6:
          out.l6 = true;
          out.maxMaster = ext->l6.max_luminance;
          out.minMaster = ext->l6.min_luminance;
          out.maxCLL = ext->l6.max_cll;
          out.maxFALL = ext->l6.max_fall;
          break;
        case 3:
          out.cm4 = true;
          levels.l3 = {ext->l3.min_pq_offset, ext->l3.max_pq_offset, ext->l3.avg_pq_offset};
          break;
        case 8:
          out.cm4 = true;
          if (levels.l8Count < levels.l8.size())
            levels.l8[levels.l8Count++] = ext->l8.target_display_index;
          break;
        case 9:
          out.cm4 = true;
          levels.l9 = ext->l9.source_primary_index;
          break;
        case 10:
          out.cm4 = true;
          if (levels.l10Count < levels.l10.size())
            levels.l10[levels.l10Count++] = {ext->l10.target_display_index,
                ext->l10.target_primary_index, ext->l10.target_max_pq, ext->l10.target_min_pq};
          break;
        case 11:
          out.cm4 = true;
          levels.contentType = ext->l11.content_type;
          levels.whitepoint = ext->l11.whitepoint;
          levels.referenceMode = ext->l11.reference_mode_flag != 0;
          break;
        case 254:
          out.cm4 = true;
          levels.dmMode = ext->l254.dm_mode;
          levels.dmVersion = ext->l254.dm_version_index;
          break;
        case 255:
          levels.runMode = ext->l255.dm_run_mode;
          levels.runVersion = ext->l255.dm_run_version;
          break;
      }
    }
  }

public:
  static StreamSnapshot Read()
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto result = m_snapshot;
    result.counters = m_counters.load(std::memory_order_relaxed);
    result.dropped = m_dropped.load(std::memory_order_relaxed);
    result.skipped = m_skipped.load(std::memory_order_relaxed);
    {
      const auto& source = m_nativeActive ? m_nativeSource : m_decodedSource;
      result.informationGeneration=source.informationGeneration;
      result.profile = source.profile; result.level = source.level;
      result.major = source.major; result.minor = source.minor;
      result.compatibility = source.compatibility;
      result.multiview = source.multiview;
      result.packedViews = source.packedViews;
      result.rightEye = source.rightEye;
      result.bl = source.bl; result.el = source.el;
      result.rpu = source.profile == 20 ? source.frameRpu : source.rpu;
      result.sourceBits = source.bits; result.sourceFormat = static_cast<AVPixelFormat>(source.format);
      result.sourceMastering = source.mastering; result.sourceLight = source.light;
      result.sourceMax = source.maxLuma; result.sourceMin = source.minLuma;
      result.sourceCLL = source.maxCLL; result.sourceFALL = source.maxFALL;
    }
    result.tags = m_decodedTags;
    return result;
  }

private:
  inline static std::atomic<int> m_dropped{}, m_skipped{};
  inline static std::atomic<bool> m_counters{false};
  inline static std::mutex m_mutex;
  inline static StreamSnapshot m_snapshot;
  inline static SourceInfo m_nativeSource;
  inline static SourceInfo m_decodedSource;
  inline static VideoSourceTags m_decodedTags;
  inline static bool m_nativeActive{};
  inline static std::chrono::steady_clock::time_point m_next;
};
} // namespace DVBRIDGE

#include "DVProcessingInfo.h"
inline void DVBRIDGE::StreamTelemetry::PublishNativeInfo(uint64_t generation, bool force)
{
  // Bounded summaries refresh at 2 Hz; accepted mode/format changes publish immediately.
  using Key=std::tuple<uint64_t,uint64_t,uint64_t,uint64_t,unsigned,int,uint32_t,unsigned,unsigned,bool,int>;
  static Key previous{};
  static std::chrono::steady_clock::time_point next;
  const auto source=Read();
  const auto& output=source.output;
  const Key key{generation,output.stream,output.revision,output.selectionRevision,output.flags,output.effective,
      output.format,output.bits,output.minimumLinkBits,output.fallback,int(output.reason)};
  const auto now=std::chrono::steady_clock::now();
  // Studio's already accepted one-shot must identify this exact picture.
  if (!force && now<next && key==previous) return;
  if (CServiceBroker::GetDataCacheCore().SetVideoProcessingInfo(generation,NativeProcessingInfo(source)))
  {
    previous=key;
    next=now+std::chrono::milliseconds(500);
  }
}

inline void DVBRIDGE::StreamTelemetry::PublishNativePending(uint64_t generation)
{
  auto& cache=CServiceBroker::GetDataCacheCore();
  auto info=cache.GetVideoProcessingInfo();
  info.transaction=NativeProcessingInfo(Read()).transaction;
  cache.SetVideoProcessingInfo(generation,info);
}
