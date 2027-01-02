/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "OmniphonyMeterQueue.h"
#include "OmniphonySession.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/VideoPlayer/OmniphonyControl.h"
#include "cores/VideoPlayer/OmniphonyTuning.h"
#include "filesystem/SpecialProtocol.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace KODI::AUDIO::OMNIPHONY
{
// Only copies of elementary units accepted by Kodi reach this worker. The
// reference mix and object positions have no path back to AudioEngine.
class SourceMonitor
{
  using Clock = std::chrono::steady_clock;
  using Units = std::vector<std::vector<uint8_t>>;
  struct Burst
  {
    uint64_t epoch, sequence;
    Units units;
    CAEStreamInfo::DataType type;
    uint32_t rate;
    AE::DialnormReport dialnorm;
    double delay;
    Clock::time_point submitted;
  };

public:
  static void Submit(uint64_t epoch, uint64_t sequence, Units&& units,
                     const CAEStreamInfo& info, double delay)
  {
    static SourceMonitor observer;
    std::unique_lock lock(observer.m_mutex, std::try_to_lock);
    if (!lock || !info.m_sampleRate)
      return;
    if (observer.m_queue.size() == 24)
      observer.m_queue.clear();
    observer.m_queue.push_back({epoch, sequence, std::move(units), info.m_type,
                                info.m_sampleRate, info.m_dialnorm, delay, Clock::now()});
    observer.m_ready.notify_one();
  }

private:
  std::mutex m_mutex;
  std::condition_variable m_ready;
  std::deque<Burst> m_queue;
  std::jthread m_worker{[this](std::stop_token stop) { Run(stop); }};

  void Run(std::stop_token stop)
  {
    using namespace std::chrono_literals;
    std::unique_ptr<Session> session;
    std::shared_ptr<const SceneLayout> room;
    MeterQueue<Snapshot> meters;
    uint64_t epoch{}, previous{};
    CAEStreamInfo::DataType type{};
    uint32_t rate{};
    bool synced{};
    while (!stop.stop_requested())
    {
      std::unique_lock lock(m_mutex);
      if (!m_ready.wait_for(lock, 200ms, [this] { return !m_queue.empty(); }))
      {
        lock.unlock();
        if (epoch != MonitorEpoch())
          session.reset();
        continue;
      }
      Burst b = std::move(m_queue.front());
      m_queue.pop_front();
      lock.unlock();
      if (b.epoch != MonitorEpoch() || Clock::now() - b.submitted > 500ms)
        continue;

      if (epoch != b.epoch || type != b.type || rate != b.rate)
      {
        epoch = b.epoch;
        type = b.type;
        rate = b.rate;
        meters.Clear();
        synced = false;
        session = std::make_unique<Session>();
        const char* codec = type == CAEStreamInfo::STREAM_TYPE_TRUEHD ? "truehd" :
                            type == CAEStreamInfo::STREAM_TYPE_EAC3 ? "eac3" :
                            type == CAEStreamInfo::STREAM_TYPE_AC3 ? "ac3" : "dts";
        const auto base = CSpecialProtocol::TranslatePath("special://profile/");
        const auto tuning = TUNING::Load(base,TUNING::REFERENCE);
        room = TUNING::DisplayLayout(tuning, TUNING::REFERENCE);
        const bool custom = room && tuning.contains("room");
        const auto path = TUNING::Path(base,TUNING::REFERENCE).string();
        if (!session->Open(codec, rate, custom ? path : "/usr/share/omniphony/config/speakers.yaml",
                           custom ? path : "/usr/share/omniphony/config/7.1.yaml",
                           std::string_view(codec) == "dts" ?
                             "/usr/lib/omniphony/libharletty_dts_bridge.so" :
                             "/usr/lib/omniphony/libharletty_dolby_bridge.so", false, 0, false, custom ? room.get() : nullptr))
          session.reset();
      }
      else if (session && previous + 1 != b.sequence)
      {
        // The player never waits for the worker. After a lost burst the
        // decoder must not apply prediction state from an unrelated unit.
        session->Reset();
        meters.Clear();
        synced = false;
      }
      previous = b.sequence;
      if (!session)
        continue;

      Snapshot frame;
      frame.generation = epoch;
      frame.referenceMix = true;
      frame.room = room;
      frame.rate = rate;
      frame.channels = session->Channels();
      for (uint32_t i = 0; i < frame.channels; ++i)
        frame.labels[i] = session->Label(i);
      if (b.dialnorm.field == AE::DialnormReport::Field::DOLBY)
      {
        frame.dialnorm = -b.dialnorm.level;
        frame.correctionDb = b.dialnorm.applied ? 31 - b.dialnorm.level : 0;
      }
      uint32_t samples = 0;
      double energy = 0;
      decltype(frame.objects) objects;
      for (const auto& unit : b.units)
      {
        // Opening the panel mid-movie can land on a TrueHD minor sync.
        if (!synced && type == CAEStreamInfo::STREAM_TYPE_TRUEHD &&
            (unit.size() < 8 || unit[4] != 0xf8 || unit[5] != 0x72 ||
             unit[6] != 0x6f || unit[7] != 0xba))
          continue;
        synced = true;
        if (!session->Packet(unit.data(), unit.size(), session->Consumed() * 1000000 / rate))
        {
          session->Reset();
          meters.Clear();
          synced = false;
          break;
        }
        if (!session->Frames())
          continue;
        const auto count = std::min<uint32_t>(session->Objects(objects.data(), objects.size()),
                                              objects.size());
        for (uint32_t i = 0; i < count; ++i)
        {
          const auto& obj = objects[i];
          if (i >= frame.count || frame.objects[i].id != obj.id ||
              (!obj.muted && (frame.objects[i].muted || obj.peak >= frame.objects[i].peak)))
            frame.objects[i] = obj;
        }
        frame.count = count;
        for (size_t i = 0; i < session->Frames() * frame.channels; ++i)
        {
          const float sample = session->Data()[i];
          auto& peak = frame.levels[i % frame.channels];
          peak = std::max(peak, std::abs(sample));
          energy += double(sample) * sample;
        }
        samples += session->Frames();
      }
      if (!samples || !synced)
        continue;
      frame.rms = std::sqrt(energy / (samples * frame.channels));
      for (uint32_t i = 0; i < frame.count; ++i)
      {
        const auto& obj = frame.objects[i];
        if (!obj.muted && obj.peak > .00001f && obj.gain_db > -128.f)
          ++frame.audible;
      }
      const double age = std::chrono::duration<double>(Clock::now() - b.submitted).count();
      if (const auto* due = meters.Submit(frame, samples, rate, std::max(0., b.delay - age)))
        PublishMonitor(*due);
    }
  }
};
}
