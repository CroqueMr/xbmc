/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cstdint>

extern "C"
{
#include <libavcodec/codec_id.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/frame.h>
#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mastering_display_metadata.h>
}

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// Original source facts, owned with a picture and published only after acceptance.
// Logical data is immutable; only the on-demand wire representation is cached.
enum class StreamHdrType;

class VideoSourceSideData
{
public:
  enum class Hybrid
  {
    DolbyVision,
    ProbeHDR10Plus,
    HDR10Plus,
    HDR10Base,
  };

  static std::shared_ptr<const VideoSourceSideData> Capture(
      uint64_t generation, uint64_t serial, AVCodecID codec, const AVFrame* frame,
      const AVDOVIDecoderConfigurationRecord* config,
      const AVMasteringDisplayMetadata* mastering = nullptr,
      const AVContentLightMetadata* light = nullptr,
      Hybrid hybrid = Hybrid::DolbyVision) noexcept;
  uint64_t Generation() const { return m_generation; }
  uint64_t Serial() const { return m_serial; }
  AVRational SampleAspectRatio() const { return m_sampleAspectRatio; }
  unsigned RejectedSections() const { return m_rejected; }
  const AVDynamicHDRPlus* HDR10Plus() const { return m_hdr10plus.get(); }
  bool StaticPQBase(bool dolby) const
  {
    if (m_rejected & 1) return false; // Malformed Dolby configuration.
    if (HDR10BaseIsPrimary()) return !dolby;
    return dolby ? HasDolbyVision() && !HDR10PlusIsPrimary() && m_hdr10Base :
        m_config.empty() || (HDR10PlusIsPrimary() && m_hdr10Base);
  }
  bool HDR10PlusIsPrimary() const { return m_hdr10PlusPrimary; }
  bool HDR10BaseIsPrimary() const { return m_hdr10BasePrimary; }
  bool HasDolbyVision() const { return !m_config.empty() || !m_rpu.empty(); }
  const AVMasteringDisplayMetadata* StaticMastering() const
  { return m_staticMastering ? &*m_staticMastering : nullptr; }
  const AVContentLightMetadata* StaticLight() const
  { return m_staticLight ? &*m_staticLight : nullptr; }
  const std::string& JSON() const;
  StreamHdrType PrimaryType(StreamHdrType stream) const;

private:
  VideoSourceSideData(uint64_t generation, uint64_t serial)
    : m_generation(generation), m_serial(serial) {}
  const uint64_t m_generation, m_serial;
  AVRational m_sampleAspectRatio{0, 1};
  static bool HDR10CompatibleDolbyBase(const AVDOVIDecoderConfigurationRecord& config);
  bool m_hdr10PlusPrimary{}, m_hdr10Base{}, m_hdr10BasePrimary{};
  unsigned m_rejected{};
  std::vector<uint8_t> m_config, m_rpu, m_mdcv, m_cll;
  std::unique_ptr<const AVDynamicHDRPlus> m_hdr10plus;
  std::optional<AVMasteringDisplayMetadata> m_staticMastering;
  std::optional<AVContentLightMetadata> m_staticLight;
  mutable std::once_flag m_jsonOnce;
  mutable std::string m_json;
};
