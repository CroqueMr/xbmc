/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "OmniphonySession.h"
#include "OmniphonyMeterQueue.h"
#include "OmniphonyTimeline.h"

#ifdef CB1_HAS_OMNIPHONY
#include "DVDAudioCodec.h"
#include "cores/VideoPlayer/DVDMessage.h"
#include <deque>
#include "cores/VideoPlayer/OmniphonyControl.h"

class CDVDAudioCodecOmniphony final : public CDVDAudioCodec
{
public:
  explicit CDVDAudioCodecOmniphony(CProcessInfo& info) : CDVDAudioCodec(info) {}
  static std::unique_ptr<CDVDAudioCodec> Create(CDVDStreamInfo& hints, CProcessInfo& info);
  bool Open(CDVDStreamInfo& hints, CDVDCodecOptions&) override;
  void Dispose() override;
  void Reset() override;
  void Installed();
  void Submitted(uint32_t samples, double queuedSeconds);
  void ResetMeters();
  bool HasLivePose() const;
  bool HasMeterTail() const { return m_listening && !m_bypass && m_ending && !m_meters.Empty(); }
  void PresentMeters(double queuedSeconds);
  bool HasCorrection() const { return !m_bypass && !m_roomDevice.empty(); }
  void CheckOutput(bool ready);
  void Remember(const std::shared_ptr<CDVDMsgDemuxerPacket>& message);
  bool AddData(const DemuxPacket& packet) override;
  void GetData(DVDAudioFrame& frame) override;
  std::string GetName() override;
  int GetProfile() override;
  AEAudioFormat GetFormat() override;
  void EndInput() override { m_ending = true; }
  std::shared_ptr<CAEStereoTrim> StereoTrim() const override
  {
    return m_bypass ? nullptr : m_live.stereo;
  }
  bool IsOmniphony() const override { return !m_bypass; }

private:
  bool RenderPCM(const DVDAudioFrame& frame);
  void Monitor(size_t offset, size_t frames);
  void Revert(const char* reason);
  KODI::AUDIO::OMNIPHONY::Session m_renderer;
  KODI::AUDIO::OMNIPHONY::Snapshot m_live;
  KODI::AUDIO::OMNIPHONY::MeterQueue<KODI::AUDIO::OMNIPHONY::Snapshot> m_meters;
  std::unique_ptr<CDVDAudioCodec> m_native;
  AEAudioFormat m_format;
  std::vector<float> m_pcm;
  std::string m_roomDevice, m_config, m_speakers, m_bridge;
  const char* m_codec{};
  uint64_t m_roomRevision{};
  double m_tailMs{};
  std::deque<std::shared_ptr<CDVDMsgDemuxerPacket>> m_probe;
  size_t m_pendingBytes{}, m_slice{};
  uint64_t m_flacLayout{};
  bool m_trueHD{};
  bool m_proved{};
  void NativeData(DVDAudioFrame& frame);
  KODI::AUDIO::OMNIPHONY::Timeline m_timeline;
  KODI::AUDIO::OMNIPHONY::GainSettings m_pendingGain;
  uint64_t m_track{};
  uint8_t m_sensor{};
  int m_profile{};
  uint64_t m_inputSamples{}, m_outputSamples{};
  bool m_loggedDrain{};
  bool m_raw{}, m_bypass{}, m_ready{}, m_ending{}, m_listening{};
};
#endif
