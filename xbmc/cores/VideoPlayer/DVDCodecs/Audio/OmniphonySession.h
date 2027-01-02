/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "OmniphonyRuntime.h"
#ifdef CB1_HAS_OMNIPHONY
#include "cores/VideoPlayer/OmniphonyLayout.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>
#include <string_view>

namespace KODI::AUDIO::OMNIPHONY
{
// A session is owned by VideoPlayer's audio thread. No sound device is opened.
class Session
{
public:
  friend class MeasurementSession;
  Session() = default;
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  ~Session()
  {
    if (m_handle)
      m_api.destroy(m_handle);
  }

  bool Open(const char* codec, uint32_t rate, const std::string& config,
            const std::string& layout, const std::string& bridges, bool binaural,
            double tailMs = 0., bool requireRoom = false, const SceneLayout* reference = nullptr,
            bool music = false)
  {
    if (m_handle || !m_api.Compatible() || rate < 8000 || rate > 192000)
      return false;
    OrenderConfig cfg{};
    cfg.sample_rate = rate;
    cfg.config_yaml_path = config.c_str();
    cfg.speaker_layout_path = layout.c_str();
    cfg.bridge_path = bridges.c_str();
    cfg.codec = codec;
    m_handle = m_api.create(&cfg);
    if (!m_handle || m_api.set_option(m_handle, "decode_thread", "off") != 0)
      return false;

    if (!std::isfinite(tailMs) || tailMs < 0 || tailMs > 50)
      return false;
    m_relativeTail = static_cast<uint32_t>(std::ceil(rate * tailMs / 1000.));
    m_headphones = binaural;
    m_requireRoom = requireRoom;
    if (binaural && m_api.set_option(m_handle, "synchronous_stages", "on") != 0)
      return false;
    if (codec && std::string_view(codec) == "eac3" &&
        m_api.set_option(m_handle, "align_joc", "on") != 0)
      return false;
    m_api.set_channel_mode(m_handle, 1);
    m_api.set_channel_mapping(m_handle, 1);
    m_count = m_api.channel_layout(m_handle, m_layout.data(), m_layout.size());
    if (!m_count || m_count > m_layout.size())
      return false;
    if (reference ? (binaural || m_count != reference->speakers.size()) :
        binaural ? (m_count != 2 || m_layout[0] != 0 || m_layout[1] != 1)
                 : (m_count != 6 && m_count != 8 && !(music && (m_count == 2 || m_count == 3))))
      return false;
    uint32_t mask = 0;
    for (uint32_t i = 0; i < m_count; ++i)
    {
      const auto channel = m_layout[i];
      if (channel >= channels.size() || (mask & (1u << channel)))
        return false;
      mask |= 1u << channel;
    }
    if (mask != (reference ? reference->Mask() : m_count == 2 ? 3u : m_count == 3 ? 11u : m_count == 6 ? 0x3fu : 0xc03fu))
      return false;
    m_rate = rate;
    m_samples.resize(16384 * m_count);
#if ORENDER_ABI_MINOR >= 17
    if (binaural && m_api.Tracking())
      m_tracking = Tracker(m_api.tracking_open(m_handle), m_api.tracking_close);
#endif
    return true;
  }

  // Layout order is the renderer's order, not HDMI channel order.
  bool Prepare(uint32_t rate, const std::vector<std::vector<float>>& taps, uint32_t tailFrames = 0)
  {
#if ORENDER_ABI_MINOR >= 14
    if (!m_handle || m_primed || !m_api.prepare_filters || m_headphones ||
        (m_count != 2 && m_count != 3 && m_count != 6 && m_count != 8) || taps.size() != m_count)
      return false;
    constexpr uint8_t bassOrder[] = {0, 1, 3};
    constexpr uint8_t shortOrder[] = {0, 1, 2, 3, 4, 5};
    constexpr uint8_t longOrder[] = {0, 1, 2, 3, 14, 15, 4, 5};
    if (!std::equal(m_layout.begin(), m_layout.begin() + m_count,
                    m_count == 8 ? longOrder : m_count == 3 ? bassOrder : shortOrder))
      return false;
    std::array<const float*, 8> values{};
    std::array<uint32_t, 8> sizes{};
    for (size_t i = 0; i < taps.size(); ++i)
    {
      values[i] = taps[i].data();
      sizes[i] = taps[i].size();
    }
    if (!rate || tailFrames > rate / 20 || (tailFrames && m_relativeTail) ||
        m_api.prepare_filters(m_handle, rate, values.data(), sizes.data(), m_count) != 0)
      return false;
    if (tailFrames)
      m_relativeTail = static_cast<uint32_t>(std::ceil(double(tailFrames) * m_rate / rate));
    return true;
#else
    return false;
#endif
  }

  const Tracker& Tracking() const { return m_tracking; }

  void Discard()
  {
    m_tracking.reset();
    if (m_handle)
      m_api.destroy(m_handle);
    m_handle = nullptr;
    m_remaining = 0;
    m_primed = m_drained = m_decoded = false;
    m_skip = m_delay = m_frames = m_offset = 0;
    m_position = 0;
  }

  void Reset()
  {
    m_api.reset(m_handle);
    m_remaining = 0;
    m_primed = m_drained = false;
    m_skip = m_delay = m_frames = m_offset = 0;
    m_position = 0;
  }
  bool Packet(const uint8_t* data, size_t size, int64_t pts)
  {
    return data && size && !m_drained && Decode(data, size, pts);
  }

  bool PCM(const float* pcm, uint32_t frames, const uint8_t* labels, unsigned channels)
  {
    if (!pcm || !labels || !channels || frames == 0 || m_drained)
      return false;
    return m_api.render_pcm(m_handle, pcm, frames, labels, channels, m_samples.data(),
                            m_samples.size()) == static_cast<int>(frames) &&
           Expose(frames, m_count);
  }

  // Repeated calls yield all queued decoder frames, then precisely the
  // delayed DSP samples. Discarding priming on the front keeps the duration
  // unchanged. A seek calls Reset, never Finish.
  // Relative speaker delays alone may extend the final block.
  bool Finish()
  {
    m_frames = 0;
    if (m_drained)
      return FlushTail();
    static constexpr uint8_t end{0};
    for (int attempt = 0; attempt < 64; ++attempt)
    {
      if (!Decode(nullptr, 0, 0))
        return false;
      if (m_frames)
        return true;
      if (m_decoded)
        continue;
      if (!Decode(&end, 0, 0))
        return false;
      if (m_frames)
        return true;
      if (m_decoded)
        continue;
      m_drained = true;
      m_remaining = m_primed ? m_delay + m_relativeTail : 0;
      return FlushTail();
    }
    return false;
  }

  uint32_t Channels() const { return m_count; }
  uint8_t Label(size_t i) const { return m_layout[i]; }
  template<class Settings>
  bool UpdateGain(const Settings& previous, const Settings& next)
  {
#if ORENDER_ABI_MINOR >= 18
    return m_handle && m_api.set_gain &&
           m_api.set_gain(m_handle, next.master, next.master != previous.master,
                          next.automatic, next.ceiling) == 1;
#else
    return false;
#endif
  }

  template<class Frame>
  void GainMeter(Frame& frame) const
  {
#if ORENDER_ABI_MINOR >= 18
    frame.gainValid = false;
    OrenderGain value{};
    if (m_handle && m_api.read_gain && m_api.read_gain(m_handle, &value))
    {
      frame.gainValid = true;
      frame.effective = value.master_db;
      frame.clips = value.clips;
      std::copy_n(value.head, frame.head.size(), frame.head.begin());
      frame.clipChannel = value.last_channel;
      frame.correctionDb = value.dialnorm_correction_db;
      if (m_api.dialnorm_db)
        frame.dialnorm = m_api.dialnorm_db(m_handle);
    }
#endif
  }

  uint32_t Rate() const { return m_rate; }
  uint64_t Consumed() const { return m_position + (m_delay - m_skip); }
  uint64_t Position() const { return m_position - m_frames; }
  size_t Frames() const { return m_frames; }
  float* Data() { return m_samples.data() + m_offset * m_count; }
  // ActiveAE owns the PCM clock. Expose priming here and feed the same
  // number of silent frames at final drain, never at an album boundary.
  const float* ClockedData() const { return m_samples.data(); }
  uint32_t DrainFrames() const { return m_delay + m_relativeTail; }
  uint32_t Latency() const { return m_delay; }
  uint32_t Objects(OrenderObject* values, uint32_t capacity)
  {
    return m_api.read_objects(m_handle, values, capacity);
  }

private:
  bool Decode(const uint8_t* data, size_t len, int64_t pts)
  {
    size_t frames{};
    uint32_t channels{};
    int64_t decoded{};
    for (;;)
    {
      const int status =
          data ? m_api.process(m_handle, data, len, pts, m_samples.data(), m_samples.size(),
                               &frames, &channels, &decoded)
               : m_api.drain(m_handle, m_samples.data(), m_samples.size(), &frames, &channels,
                             &decoded);
      if (status <= 0)
        return status == 0 && Expose(frames, channels);
      if (m_samples.size() >= 262144 * m_count)
        return false;
      m_samples.resize(m_samples.size() * 2);
    }
  }

  bool FlushTail()
  {
    while (m_remaining && !m_frames)
    {
      const auto n = std::min<uint32_t>(m_remaining, 16384);
      if (m_api.render_pcm(m_handle, nullptr, n, nullptr, 0, m_samples.data(), m_samples.size()) !=
              static_cast<int>(n) || !Expose(n, m_count))
        return false;
      m_remaining -= n;
    }
    return true;
  }

  bool Expose(size_t frames, uint32_t channels)
  {
    m_frames = 0;
    m_decoded = frames > 0;
    if (!frames)
      return true;
    if (channels != m_count || frames > m_samples.size() / m_count ||
        m_api.render_rate(m_handle) != m_rate)
      return false;
    if (!m_primed)
    {
#if ORENDER_ABI_MINOR >= 15
      if (m_headphones)
      {
        const int status = m_api.ear_status ? m_api.ear_status(m_handle) : -1;
        if (status < 0 || (status & 3) || (m_requireRoom && !(status & 4)))
          return false;
      }
#endif
      const uint64_t latency = m_api.output_latency_samples(m_handle);
      // FIR crossovers can exceed one output buffer at 192 kHz.
      if (latency > std::max<uint64_t>(16384, m_rate / 4))
        return false;
      m_skip = m_delay = static_cast<uint32_t>(latency);
      m_primed = true;
    }
    else if (m_headphones && m_api.output_latency_samples(m_handle) != m_delay)
      return false;
    m_offset = std::min<size_t>(m_skip, frames);
    m_skip -= m_offset;
    m_frames = frames - m_offset;
    m_position += m_frames;
    return true;
  }

  Tracker m_tracking;
  bool m_headphones{}, m_requireRoom{};
  uint32_t m_remaining{}, m_relativeTail{};
  const Runtime& m_api{Library()};
  OrenderRenderer* m_handle{};
  std::array<uint8_t, SceneLayout::MAX_CHANNELS> m_layout{};
  std::vector<float> m_samples;
  uint32_t m_rate{}, m_count{}, m_skip{}, m_delay{};
  size_t m_frames{}, m_offset{};
  uint64_t m_position{};
  bool m_primed{}, m_drained{}, m_decoded{};
};
} // namespace KODI::AUDIO::OMNIPHONY
#endif
