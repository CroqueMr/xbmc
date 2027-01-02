// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "DVDCodecs/Audio/OmniphonySession.h"
#include "OmniphonyControl.h"
#include "OmniphonyRoom.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAEBuffer.h"
#include "filesystem/SpecialProtocol.h"
#include "utils/log.h"

namespace KODI::AUDIO::OMNIPHONY
{
// Owned by ActiveAE, after PAPlayer's ReplayGain and fades, before GUI sounds.
// One instance spans an album, including the slave stream prepared in advance.
class MusicDSP
{
public:
  MusicDSP(uint64_t serial, int mode, const AEAudioFormat& format, const AE::SinkInfo& sink,
           bool subwoofer)
    : m_serial(serial), m_format(format), m_sink(sink)
  {
    m_frame.active = mode;
    std::string reason;
    if (!Native(mode))
    {
      if (sink.mode != AE::SinkMode::PCM)
        reason = "Music requires PCM";
      else if (mode == SPEAKERS && subwoofer && format.m_channelLayout.Count() != 3)
        reason = "Music requires a separate LFE channel";
      else if (!Prepare(mode == BINAURAL, reason) && reason.empty())
        reason = "Music output unavailable";
      if (!reason.empty())
      {
        m_session.Discard();
        m_frame.active = KODI_AUDIO;
      }
    }
    m_track = MusicTrack(serial, mode, m_frame.active, reason);
    if (!Native(mode))
      CLog::Log(LOGINFO, "CB1 Omniphony music: serial={} mode={} active={} PCM={} Hz sink={} Hz "
                         "channels={} latency={} correction={} {}",
                serial, mode, m_frame.active, format.m_sampleRate, sink.format.m_sampleRate,
                m_count, m_session.Latency(), m_frame.correction, reason);
  }

  bool Matches(uint64_t serial, const AEAudioFormat& format, const AE::SinkInfo& sink) const
  {
    return serial == m_serial && format.m_sampleRate == m_format.m_sampleRate &&
           format.m_channelLayout == m_format.m_channelLayout &&
           format.m_dataFormat == m_format.m_dataFormat && sink.device == m_sink.device &&
           sink.mode == m_sink.mode && sink.format.m_sampleRate == m_sink.format.m_sampleRate &&
           sink.format.m_channelLayout == m_sink.format.m_channelLayout;
  }

  void Reset()
  {
    m_tail = 0;
    if (Native(m_frame.active))
      return;
    m_session.Reset();
    m_bass = {};
    if (!Prime())
      Fail();
  }

  unsigned Tail() const { return m_tail; }

  void Process(ActiveAE::CSoundPacket& packet, bool draining)
  {
    if (Native(m_frame.active) || !m_track || MusicSerial() != m_serial)
    {
      m_tail = 0;
      return;
    }
    if (packet.nb_samples <= 0)
      return;
    if (packet.config.channels != int(m_count) || packet.bytes_per_sample != sizeof(float) ||
        (packet.planes != 1 && packet.planes != int(m_count)))
      return Fail();

    const unsigned frames = packet.nb_samples;
    const auto sample = [&](unsigned f, unsigned c) -> float& {
      if (packet.planes == 1)
        return reinterpret_cast<float*>(packet.data[0])[f * m_count + c];
      return reinterpret_cast<float*>(packet.data[c])[f];
    };

    double sum = 0;
    m_frame.levels.fill(0);
    for (unsigned base = 0; base < frames; base += BLOCK)
    {
      const auto count = std::min(BLOCK, frames - base);
      for (unsigned f = 0; f < count; ++f)
      {
        float* row = m_pcm.data() + f * m_count;
        for (unsigned i = 0; i < m_count; ++i)
          row[i] = sample(base + f, m_index[i]);
        if (m_count == 3 && m_redirect)
          m_bass.Split(row, m_k);
      }
      if (!m_session.PCM(m_pcm.data(), count, m_frame.labels.data(), m_count))
        return Fail();
      const auto* rendered = m_session.ClockedData();
      for (unsigned f = 0; f < count; ++f)
        for (unsigned i = 0; i < m_count; ++i)
        {
          const float value = *rendered++;
          if (!std::isfinite(value))
            return Fail();
          m_frame.levels[i] = std::max(m_frame.levels[i], std::abs(value));
          sum += value * value;
          sample(base + f, m_index[i]) = std::clamp(value, -1.f, 1.f);
        }
    }
    m_tail = draining ? m_tail - std::min(m_tail, frames) : m_session.DrainFrames();
    m_frame.rms = std::sqrt(sum / (frames * m_count));
    m_frame.sequence++;
    m_frame.latency = m_session.Latency();
    Publish(m_track, m_frame);
  }

  bool NeedsBassRouting() const { return m_frame.active == SPEAKERS && m_count == 3; }
  void RedirectBass(bool stereo) { m_redirect = stereo; }

private:
  // Two cascaded Butterworth sections per branch make a fourth-order
  // Linkwitz-Riley crossover. A discrete LFE bed bypasses this split.
  struct Bass
  {
    struct Section
    {
      double z1{}, z2{};
      double Run(double input, double k, bool low)
      {
        const double norm = 1. / (1. + std::sqrt(2.) * k + k * k);
        const double b = (low ? k * k : 1.) * norm;
        const double y = b * input + z1;
        z1 = (low ? 2 : -2) * b * input - 2 * (k * k - 1) * norm * y + z2;
        z2 = b * input - (1 - std::sqrt(2.) * k + k * k) * norm * y;
        return y;
      }
    };
    Section stages[2][4]{};
    void Split(float* row, double k)
    {
      row[2] = 0;
      for (int c = 0; c < 2; ++c)
      {
        auto& s = stages[c];
        row[2] += 0.5 * s[1].Run(s[0].Run(row[c], k, true), k, true);
        row[c] = s[3].Run(s[2].Run(row[c], k, false), k, false);
      }
    }
  };

  void Fail()
  {
    m_tail = 0;
    m_frame.active = KODI_AUDIO;
    Fallback(m_track, "Music renderer failed");
  }

  bool Prime()
  {
    m_pcm.fill(0);
    return m_session.PCM(m_pcm.data(), BLOCK, m_frame.labels.data(), m_count);
  }

  bool Prepare(bool headphones, std::string& reason)
  {
    m_count = m_format.m_channelLayout.Count();
    const auto rate = m_format.m_sampleRate;
    if (rate < 8000 || rate > 192000 || rate != m_sink.format.m_sampleRate ||
        (headphones ? m_count != 2 : ROOM::Names(m_count).empty()))
      return false;
    const std::string directory = "/usr/share/omniphony/config/";
    const auto name = headphones || m_count == 8 ? "7.1" : m_count == 6 ? "5.1" :
                      m_count == 3 ? "2.1" : "2.0";
    if (!m_session.Open(nullptr, rate, directory + (headphones ? "headphones.yaml" : "speakers.yaml"),
                        directory + name + ".yaml", "/usr/lib/omniphony/libreference_bridge.so",
                        headphones, 0, false, nullptr, true) || m_session.Channels() != m_count)
      return false;
    static constexpr AEChannel names[] = {AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE,
        AE_CH_SL, AE_CH_SR, AE_CH_TFL, AE_CH_TFR, AE_CH_NULL, AE_CH_NULL, AE_CH_TBL,
        AE_CH_TBR, AE_CH_FLOC, AE_CH_FROC, AE_CH_BL, AE_CH_BR};
    for (unsigned i = 0; i < m_count; ++i)
    {
      const auto label = m_session.Label(i);
      if (label >= std::size(names))
        return false;
      auto channel = names[label];
      if (m_count == 6 && !m_format.m_channelLayout.HasChannel(channel))
        channel = label == 4 ? AE_CH_BL : label == 5 ? AE_CH_BR : channel;
      unsigned j = 0;
      while (j < m_count && m_format.m_channelLayout[j] != channel)
        ++j;
      if (j == m_count || (m_count == 3 && !m_sink.format.m_channelLayout.HasChannel(channel)))
        return false;
      m_index[i] = j;
      m_frame.labels[i] = label;
    }
    m_frame.channels = m_count;
    m_frame.rate = rate;
    m_frame.route = headphones ? 2 : m_count == 2 ? 20 : m_count;
    m_k = std::tan(3.141592653589793 * 80. / rate);
    if (!headphones)
    {
      ROOM::Bank bank;
      const auto base = CSpecialProtocol::TranslatePath("special://profile/");
      if (!ROOM::Decode(ROOM::Load(base, m_count), m_count, bank))
      {
        reason = "Invalid room filters";
        return false;
      }
      if (!bank.fir.empty())
      {
        if (!ROOM::SameDevice(bank.device, m_sink.device))
        {
          reason = "Room filters belong to a different device";
          return false;
        }
        if (!m_session.Prepare(bank.rate, bank.fir, bank.tailFrames))
        {
          reason = "Room filters unavailable at this rate";
          return false;
        }
        m_frame.correction = bank.revision;
      }
    }
    return Prime();
  }

  static constexpr unsigned BLOCK = 2048;
  const uint64_t m_serial;
  const AEAudioFormat m_format;
  const AE::SinkInfo m_sink;
  uint64_t m_track{};
  unsigned m_count{}, m_tail{};
  double m_k{};
  bool m_redirect{};
  Session m_session;
  Snapshot m_frame;
  Bass m_bass;
  std::array<unsigned, 8> m_index{};
  std::array<float, BLOCK * 8> m_pcm{};
};
} // namespace KODI::AUDIO::OMNIPHONY
