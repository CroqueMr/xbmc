/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "OmniphonySession.h"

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
  void Remember(const std::shared_ptr<CDVDMsgDemuxerPacket>& message);
  bool AddData(const DemuxPacket& packet) override;
  void GetData(DVDAudioFrame& frame) override;
  std::string GetName() override;
  int GetProfile() override;
  AEAudioFormat GetFormat() override;
  void EndInput() override { m_ending = true; }
  bool IsOmniphony() const override { return !m_bypass; }

private:
  bool RenderPCM(const DVDAudioFrame& frame);
  void Monitor();
  void Revert(const char* reason);
  KODI::AUDIO::OMNIPHONY::Session m_renderer;
  KODI::AUDIO::OMNIPHONY::Snapshot m_live;
  std::unique_ptr<CDVDAudioCodec> m_native;
  AEAudioFormat m_format;
  std::vector<float> m_pcm;
  std::deque<std::shared_ptr<CDVDMsgDemuxerPacket>> m_probe;
  size_t m_pendingBytes{};
  uint64_t m_flacLayout{};
  bool m_proved{};
  void NativeData(DVDAudioFrame& frame);
  double m_anchor{}, m_untimedDuration{};
  bool m_knownDuration{true};
  uint64_t m_track{};
  int m_profile{};
  bool m_raw{}, m_bypass{}, m_ready{}, m_ending{}, m_timed{}, m_listening{};
};
#endif
