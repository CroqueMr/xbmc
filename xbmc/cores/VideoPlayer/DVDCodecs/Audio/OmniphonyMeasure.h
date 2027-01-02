/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "OmniphonySession.h"

#if defined(CB1_HAS_OMNIPHONY) && ORENDER_ABI_MINOR >= 16
namespace KODI::AUDIO::OMNIPHONY
{
// A flat, isolated speaker renderer. Its control and render calls run on the
// same worker and never borrow a playback decoder.
class MeasurementSession
{
public:
  ~MeasurementSession()
  {
    if (m_control)
      Library().measure_close(m_control);
  }

  static bool Supported()
  {
    const auto& api = Library();
    return api.Compatible() && api.version_minor() >= 16 && api.measure_open &&
           api.measure_close && api.measure_exchange;
  }

  bool Open(const std::string& config, const std::string& bridge, unsigned channels)
  {
    if (!Supported() || (channels != 2 && channels != 3 && channels != 6 && channels != 8) ||
        !m_session.Open(nullptr, 48000, config + "/speakers.yaml",
                        config + (channels == 2 ? "/measure-2.0.yaml" : channels == 3 ? "/measure-2.1.yaml" :
                                  channels == 6 ? "/measure-5.1.yaml" : "/measure-7.1.yaml"),
                        bridge, false) || m_session.m_count != channels)
      return false;
    constexpr uint8_t bassOrder[] = {0, 1, 3};
    constexpr uint8_t shortOrder[] = {0, 1, 2, 3, 4, 5};
    constexpr uint8_t longOrder[] = {0, 1, 2, 3, 14, 15, 4, 5};
    if (!std::equal(m_session.m_layout.begin(), m_session.m_layout.begin() + channels,
                    channels == 8 ? longOrder : channels == 3 ? bassOrder : shortOrder))
      return false;
    m_control = Library().measure_open(m_session.m_handle);
    return m_control != nullptr;
  }

  bool Exchange(std::string_view request, std::string& reply)
  {
    if (!m_control || request.empty() || request.size() > 65536)
      return false;
    std::array<uint8_t,65536> buf;
    int n = Library().measure_exchange(m_control, reinterpret_cast<const uint8_t*>(request.data()),
                                       request.size(), buf.data(), buf.size());
    if (n <= 0 || static_cast<size_t>(n) > buf.size())
      return false;
    reply.assign(reinterpret_cast<const char*>(buf.data()), n);
    return true;
  }

  bool Render(float* out, unsigned frames, size_t capacity)
  {
    if (!m_control || !out || !frames || frames > 480 || frames * m_session.m_count > capacity ||
        Library().measure_exchange(m_control, nullptr, 0, nullptr, 0) != 0 ||
        Library().render_pcm(m_session.m_handle, nullptr, frames, nullptr, 0, out, capacity) !=
            static_cast<int>(frames))
      return false;
    for (unsigned i = 0; i < frames * m_session.m_count; ++i)
    {
      if (!std::isfinite(out[i]) || std::abs(out[i]) > 0.02f)
        return false;
    }
    return true;
  }

private:
  Session m_session;
  OrenderMeasure* m_control{};
};
} // namespace KODI::AUDIO::OMNIPHONY
#endif
