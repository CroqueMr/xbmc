/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "OmniphonySession.h"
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
  void Monitor(size_t offset, size_t frames);
  void Revert(const char* reason);
  KODI::AUDIO::OMNIPHONY::Session m_renderer;
  KODI::AUDIO::OMNIPHONY::Snapshot m_live;
  std::unique_ptr<CDVDAudioCodec> m_native;
  AEAudioFormat m_format;
  std::vector<float> m_pcm;
  std::deque<std::shared_ptr<CDVDMsgDemuxerPacket>> m_probe;
  size_t m_pendingBytes{}, m_slice{};
  uint64_t m_flacLayout{};
  bool m_proved{};
  void NativeData(DVDAudioFrame& frame);
  KODI::AUDIO::OMNIPHONY::Timeline m_timeline;
  uint64_t m_track{};
  int m_profile{};
  bool m_raw{}, m_bypass{}, m_ready{}, m_ending{}, m_listening{};
};
#endif
