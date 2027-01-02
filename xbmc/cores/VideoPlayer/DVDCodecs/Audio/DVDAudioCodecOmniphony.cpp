/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "DVDAudioCodecOmniphony.h"
#ifdef CB1_HAS_OMNIPHONY
#include "ServiceBroker.h"
#include "cores/VideoPlayer/OmniphonyTuning.h"
#include "filesystem/SpecialProtocol.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoPlayer/DVDCodecs/DVDCodecs.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/log.h"
#include <cstring>
#include <filesystem>

extern "C"
{
#include <libavcodec/defs.h>
}

using namespace KODI::AUDIO::OMNIPHONY;

namespace
{
constexpr AEChannel LABELS[] = {
    AE_CH_FL, AE_CH_FR, AE_CH_FC, AE_CH_LFE, AE_CH_SL, AE_CH_SR, AE_CH_TFL, AE_CH_TFR,
    AE_CH_NULL, AE_CH_NULL, AE_CH_TBL, AE_CH_TBR, AE_CH_FLOC, AE_CH_FROC, AE_CH_BL, AE_CH_BR,
    AE_CH_BC, AE_CH_TC, AE_CH_NULL, AE_CH_NULL, AE_CH_NULL, AE_CH_NULL, AE_CH_TFC};

template<class T>
T Sample(const uint8_t* src, size_t index)
{
  T v;
  std::memcpy(&v, src + index * sizeof(T), sizeof(T));
  return v;
}
}

std::unique_ptr<CDVDAudioCodec> CDVDAudioCodecOmniphony::Create(CDVDStreamInfo& hints,
                                                              CProcessInfo& info)
{
  const int mode = Requested();
  if (Native(mode))
    return {};
  auto codec = std::make_unique<CDVDAudioCodecOmniphony>(info);
  codec->m_live.active = mode;
  CDVDCodecOptions options;
  CDVDStreamInfo copy(hints);
  if (!info.IsRealtimeStream() && codec->Open(copy, options))
    return codec;
  CLog::Log(LOGWARNING, "CB1 Omniphony: Kodi fallback on open, codec={} rate={} mode={}",
            hints.codec, hints.samplerate, mode);
  return {};
}

bool CDVDAudioCodecOmniphony::Open(CDVDStreamInfo& hints, CDVDCodecOptions&)
{
  if (!Library().Compatible() || hints.samplerate <= 0)
    return false;
  const char* codec = nullptr;
  switch (hints.codec)
  {
    case AV_CODEC_ID_AC3: codec = "ac3"; break;
    case AV_CODEC_ID_EAC3: codec = "eac3"; break;
    case AV_CODEC_ID_TRUEHD: codec = "truehd"; break;
    case AV_CODEC_ID_DTS: codec = "dts"; break;
    default: break;
  }
  m_raw = codec != nullptr;
  m_trueHD = hints.codec == AV_CODEC_ID_TRUEHD;
  const int layout = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
      CSettings::SETTING_AUDIOOUTPUT_CHANNELS);
  const bool headphones = m_live.active == BINAURAL;
  const std::string directory{"/usr/share/omniphony/config/"};
  std::string config = directory + (headphones ? "headphones.yaml" : "speakers.yaml");
  std::string speakers = directory + (headphones || layout >= AE_CH_LAYOUT_7_0 ? "7.1.yaml" : "5.1.yaml");
  const auto profile = CSpecialProtocol::TranslatePath("special://profile/");
  double tailMs = 0.;
  bool flat = false;
  const bool stereo = !headphones && layout == AE_CH_LAYOUT_2_0;
  const int routes = headphones ? 2 : stereo ? TUNING::STEREO : layout >= AE_CH_LAYOUT_7_0 ? 8 : 6;
  m_live.route = routes;
  m_live.dolby = m_raw && hints.codec != AV_CODEC_ID_DTS;
  if (stereo)
    m_live.stereo = std::make_shared<CAEStereoTrim>();
  if (headphones || stereo || layout == AE_CH_LAYOUT_5_1 || layout == AE_CH_LAYOUT_7_1)
  {
    const auto values = TUNING::Load(profile, routes);
    flat = TUNING::Flat(values, routes);
    if (TUNING::Ready(profile, routes, values))
    {
      if (values.at("revision")!=0)
      {
        const auto& p = values.at("processing");
        m_live.gain = {values["revision"].get<uint64_t>(), p["master"].get<float>(),
                       p["ceiling"].get<float>(), p["automatic"].get<bool>()};
        m_live.drc = p["drc"]=="heavy/RF" ? 2 : p["drc"]=="standard/line" ? 1 : 0;
        m_live.weight = p["weight"].get<float>();
        if (stereo)
        {
          for (size_t i = 0; i < 2; ++i)
          {
            const auto& row = values.at("controls").at(i ? "FR" : "FL");
            auto& channel = m_live.stereo->channel[i];
            channel.gain = std::pow(10.f, row.at("gain").get<float>() / 20.f);
            channel.delayMs = row.at("delay").get<float>();
          }
        }
        if (headphones)
        {
          m_live.brir = values.at("controls").at("source") == "brir";
          const auto& sensor = values.at("controls").at("tracking");
          m_sensor = sensor == "nx" ? 1 : sensor == "sony" ? 2 : 0;
        }
        else
          for (const auto& channel : values.at("controls"))
            tailMs = std::max(tailMs, channel.at("delay").get<double>());
        config = TUNING::Path(profile,routes).string();
        // BRIR emitters are selected inside the renderer, independently of the saved layout.
        const bool virtualRoom = headphones && !m_live.brir &&
                                 values.at("controls").at("mode") == "cascaded";
        if (virtualRoom)
          m_live.room = TUNING::DisplayLayout(values, routes);
        else if (!headphones && !stereo)
          m_live.room = TUNING::PhysicalLayout(values, routes);
        if ((!headphones && !stereo) || (virtualRoom && values.contains("room")))
          speakers = config;
        CLog::Log(LOGINFO, "CB1 Omniphony: configuration revision={} channels={}",
                  values.at("revision").get<uint64_t>(),routes);
      }
    }
    else
      CLog::Log(LOGWARNING, "CB1 Omniphony: missing or invalid tuning, using built-in configuration");
  }
  const std::string bridge = std::string("/usr/lib/omniphony/") +
      (hints.codec == AV_CODEC_ID_DTS ? "libharletty_dts_bridge.so" :
       m_raw ? "libharletty_dolby_bridge.so" : "libreference_bridge.so");
  std::error_code ec;
  if (!std::filesystem::is_regular_file(config, ec) || !std::filesystem::is_regular_file(speakers, ec) ||
      !std::filesystem::is_regular_file(bridge, ec) ||
      !m_renderer.Open(codec, hints.samplerate, config, speakers, bridge, headphones, tailMs, m_live.brir))
    return false;
  // Never apply calibrated speaker filters to the virtual headphone layout
  // or to a layout intended for downmix.
  if (!headphones && (layout == AE_CH_LAYOUT_5_1 || layout == AE_CH_LAYOUT_7_1))
  {
    ROOM::Bank bank;
    if (!ROOM::Decode(ROOM::Load(profile,m_renderer.Channels()), m_renderer.Channels(),bank))
      CLog::Log(LOGWARNING, "CB1 Omniphony: invalid room correction, playing uncorrected");
    else if (bank.aligned && (!flat || hints.samplerate != static_cast<int>(bank.rate)))
      CLog::Log(LOGWARNING, "CB1 Omniphony: bypassing measured alignment for a different rate or manual speaker settings");
    else if (!bank.fir.empty() && !bank.device.empty())
    {
      // The bank is prepared here but cannot be used until ActiveAE negotiates
      // this stream. The previous sink can still be stereo or passthrough.
      if (!m_renderer.Prepare(bank.rate,bank.fir,bank.tailFrames))
      {
        CLog::Log(LOGWARNING, "CB1 Omniphony: correction failed, reopening without filters");
        m_renderer.Discard();
        if (!m_renderer.Open(codec, hints.samplerate, config, speakers, bridge, false, tailMs))
          return false;
      }
      else
      {
        m_roomRevision = bank.revision;
        m_roomDevice = std::move(bank.device);
        m_codec = codec;
        m_config = config;
        m_bridge = bridge;
        m_speakers = speakers;
        m_tailMs = tailMs;
      }
    }
  }
  m_profile = hints.profile;
  if (hints.codec == AV_CODEC_ID_FLAC)
    m_flacLayout = hints.channellayout;
  m_native = CDVDFactoryCodec::CreateAudioCodec(hints, m_processInfo, false,
      m_processInfo.AllowDTSHDDecode(), CAEStreamInfo::STREAM_TYPE_NULL);
  if (!m_native || m_native->NeedPassthrough())
    return false;
  m_format.m_dataFormat = AE_FMT_FLOAT;
  m_format.m_sampleRate = m_renderer.Rate();
  m_format.m_frameSize = sizeof(float) * m_renderer.Channels();
  for (uint32_t i = 0; i < m_renderer.Channels(); ++i)
  {
    auto channel = LABELS[m_renderer.Label(i)];
    // ActiveAE's canonical six-channel stream carries the only surround
    // pair as back left/right. Seven-channel layouts retain both pairs.
    if (m_renderer.Channels() == 6)
    {
      if (channel == AE_CH_SL)
        channel = AE_CH_BL;
      if (channel == AE_CH_SR)
        channel = AE_CH_BR;
    }
    m_format.m_channelLayout += channel;
  }
  m_live.channels = m_renderer.Channels();
  m_live.rate = m_renderer.Rate();
  for (uint32_t i = 0; i < m_live.channels; ++i)
    m_live.labels[i] = m_renderer.Label(i);
  CLog::Log(LOGINFO, "CB1 Omniphony {}: renderer={} source={} rate={} channels={}",
            Version(), m_live.active, codec ? codec : "Kodi PCM", m_live.rate, m_live.channels);
  return true;
}

void CDVDAudioCodecOmniphony::Installed()
{
  const auto& tracker = m_renderer.Tracking();
  bool unavailable = m_sensor != 0;
#if ORENDER_ABI_MINOR >= 17
  if (m_sensor && tracker && Library().TrackerAvailable())
    unavailable = Library().tracking_select(tracker.get(), m_sensor) != 1;
#endif
  if (unavailable)
    CLog::Log(LOGWARNING, "CB1 Omniphony: tracker unavailable, keeping fixed headphone rendering");
  m_track = OpenTrack(m_live.active, {}, tracker, unavailable);
  Publish(m_track, m_live);
}

bool CDVDAudioCodecOmniphony::HasLivePose() const
{
#if ORENDER_ABI_MINOR >= 17
  const auto& tracker = m_renderer.Tracking();
  return m_sensor && !m_bypass && !m_ending && tracker &&
         Library().tracking_state(tracker.get()) == 2;
#else
  return false;
#endif
}

void CDVDAudioCodecOmniphony::CheckOutput(bool ready)
{
  if (!HasCorrection())
    return;
  if (ready && SpeakerDevice(m_renderer.Channels()) == m_roomDevice)
  {
    if (!m_live.correction)
    {
      m_live.correction = m_roomRevision;
      Publish(m_track, m_live);
      CLog::Log(LOGINFO, "CB1 Omniphony: room correction revision={} layout={} rate={}",
                m_roomRevision, m_renderer.Channels(), m_renderer.Rate());
    }
    return;
  }

  // Never send filters to a fallback sink. Disarm once, before consuming
  // the packet, and wait for a new stream before trying to arm again.
  CLog::Log(LOGINFO, "CB1 Omniphony: PCM output changed, disabling speaker correction");
  m_roomDevice.clear();
  m_live.correction = 0;
  Reset();
  m_renderer.Discard();
  if (!m_renderer.Open(m_codec, m_live.rate, m_config, m_speakers, m_bridge, false, m_tailMs))
    Revert("room-device");
}

void CDVDAudioCodecOmniphony::Dispose()
{
  m_renderer.Discard();
  if (m_native)
    m_native->Dispose();
}

void CDVDAudioCodecOmniphony::Reset()
{
  m_native->Reset();
  if (!m_bypass)
    m_renderer.Reset();
  m_ending = m_ready = m_proved = false;
  m_probe.clear();
  m_pendingBytes = 0;
  m_timeline = {};
  m_slice = 0;
  m_inputSamples = m_outputSamples = 0;
  m_loggedDrain = false;
  m_meters.Clear();
  m_live.rms = 0;
  ++m_live.generation;
  m_live.sequence = 0;
  m_live.count = m_live.audible = 0;
  m_live.levels.fill(0);
  if (!m_bypass)
    Publish(m_track, m_live);
  CLog::Log(LOGDEBUG, "CB1 Omniphony: reset renderer and audio clock");
}

void CDVDAudioCodecOmniphony::Revert(const char* reason)
{
  m_bypass = true;
  m_ready = false;
  Fallback(m_track, reason);
  // Release the engine link to the tracking helper on a native PCM fallback.
  m_renderer.Discard();
  CLog::Log(LOGWARNING, "CB1 Omniphony: falling back to Kodi PCM ({})", reason);
}

// Keep Kodi's original packets (including side data) until a bridge has
// actually produced samples. A false-positive codec probe can then be replayed.
void CDVDAudioCodecOmniphony::Remember(const std::shared_ptr<CDVDMsgDemuxerPacket>& message)
{
  if (m_bypass || !m_raw || m_proved)
    return;
  const auto* packet = message->GetPacket();
  if (packet->iSize > 0)
  {
    m_probe.emplace_back(message);
    m_pendingBytes += packet->iSize;
  }
}

void CDVDAudioCodecOmniphony::NativeData(DVDAudioFrame& frame)
{
  for (;;)
  {
    if (m_ending && m_probe.empty())
      m_native->EndInput();
    m_native->GetData(frame);
    if (frame.nb_frames || m_probe.empty())
      return;
    if (!m_native->AddData(*m_probe.front()->GetPacket()))
      return;
    m_probe.pop_front();
  }
}

bool CDVDAudioCodecOmniphony::AddData(const DemuxPacket& packet)
{
  if (!m_bypass && m_track)
  {
    PendingGain(m_track, m_live.route, m_pendingGain);
    if (m_pendingGain.revision > m_live.gain.revision &&
        m_renderer.UpdateGain(m_live.gain, m_pendingGain))
      m_live.gain = m_pendingGain;
  }
  if (m_slice)
    return false;
  if (m_bypass || !m_raw)
    return m_probe.empty() && m_native->AddData(packet);
  if (!packet.pData || packet.iSize <= 0)
    return true;
  const double pts = packet.pts != DVD_NOPTS_VALUE ? packet.pts : packet.dts;
  const uint64_t before = m_renderer.Consumed();
  if (!m_renderer.Packet(packet.pData, packet.iSize, static_cast<int64_t>(pts)))
  {
    Revert("packet");
    return !m_probe.empty() || m_native->AddData(packet);
  }
  // After a seek TrueHD discards access units until major sync. Start the
  // clock at the first decoded unit, including samples held by the DSP.
  const double timestamp = pts == DVD_NOPTS_VALUE ? std::nan("") : pts;
  const double consumed = before * static_cast<double>(DVD_TIME_BASE) / m_renderer.Rate();
  if (!m_live.dolby && m_profile == AV_PROFILE_DTS)
    m_timeline.ObserveDTSCore(timestamp, consumed);
  else if (!m_trueHD || before || m_renderer.Consumed())
    m_timeline.Observe(timestamp, packet.duration, consumed);

  m_ready = m_renderer.Frames() != 0;
  if (m_ready && !m_proved)
  {
    m_proved = true;
    m_probe.clear();
  }
  else if (!m_proved)
  {
    // A major sync can arrive on the 128th unit. Allow for whole units
    // consumed by priming (at least 40 samples per TrueHD access unit).
    const size_t priming = m_trueHD ? m_renderer.Latency() / 40 : 0;
    if (m_probe.size() >= 128 + priming || m_pendingBytes >= 1024 * 1024)
      Revert("probe");
  }
  return true;
}

bool CDVDAudioCodecOmniphony::RenderPCM(const DVDAudioFrame& frame)
{
  const auto channels = frame.format.m_channelLayout.Count();
  if (!channels || channels > 16 || frame.nb_frames > 16384 ||
      frame.format.m_sampleRate != m_renderer.Rate() || frame.passthrough)
    return false;
  const auto format = frame.format.m_dataFormat;
  const bool planar = AE_IS_PLANAR(format);
  m_pcm.resize(frame.nb_frames * channels);
  std::array<uint8_t,16> labels;
  for (unsigned ch = 0; ch < channels; ++ch)
  {
    const auto name = frame.format.m_channelLayout[ch];
    auto it = std::find(std::begin(LABELS), std::end(LABELS), name);
    if (it == std::end(LABELS) || name == AE_CH_NULL)
      return false;
    labels[ch] = it - LABELS;
    const auto src = frame.data[planar ? ch : 0];
    if (!src)
      return false;
    for (unsigned n = 0; n < frame.nb_frames; ++n)
    {
      const auto i = n * channels + ch;
      const auto offset = planar ? n : i;
      switch (format)
      {
        case AE_FMT_FLOATP: case AE_FMT_FLOAT: m_pcm[i] = Sample<float>(src, offset); break;
        case AE_FMT_DOUBLEP: case AE_FMT_DOUBLE: m_pcm[i] = Sample<double>(src, offset); break;
        case AE_FMT_S16NEP: case AE_FMT_S16NE: m_pcm[i] = Sample<int16_t>(src, offset) / 32768.f; break;
        case AE_FMT_S32NEP: case AE_FMT_S32NE: m_pcm[i] = Sample<int32_t>(src, offset) / 2147483648.f; break;
        case AE_FMT_U8P: case AE_FMT_U8: m_pcm[i] = (src[offset] - 128) / 128.f; break;
        default: return false;
      }
    }
  }
  return m_renderer.PCM(m_pcm.data(), frame.nb_frames, labels.data(), channels);
}

void CDVDAudioCodecOmniphony::GetData(DVDAudioFrame& frame)
{
  if (m_bypass)
    return NativeData(frame);
  frame.nb_frames = frame.framesOut = 0;
  if (!m_slice && !m_ready && !m_raw)
  {
    if (m_ending)
      m_native->EndInput();
    // Never expose the decoder buffer during renderer priming. Even at EOF,
    // a short block can be absorbed in full before the next block is ready.
    for (;;)
    {
      DVDAudioFrame decoded{};
      m_native->GetData(decoded);
      if (!decoded.nb_frames)
        break;
      const double usPerSample = static_cast<double>(DVD_TIME_BASE) / m_renderer.Rate();
      m_timeline.Observe(decoded.pts == DVD_NOPTS_VALUE ? std::nan("") : decoded.pts,
                         decoded.nb_frames * usPerSample, m_renderer.Consumed() * usPerSample);
      if (m_flacLayout)
      {
        auto layout = CAEUtil::GetAEChannelLayout(m_flacLayout);
        if (layout.Count() == decoded.format.m_channelLayout.Count())
          decoded.format.m_channelLayout = layout;
      }
      if (!RenderPCM(decoded))
      {
        Revert("layout");
        frame = decoded;
        return;
      }
      m_inputSamples += decoded.nb_frames;
      if (m_renderer.Frames())
      {
        m_ready = true;
        break;
      }
    }
  }
  if (!m_slice && !m_ready)
  {
    if (!m_ending)
      return;
    if (!m_renderer.Finish() || (!m_proved && !m_probe.empty() && !m_renderer.Frames()))
    {
      Revert("drain");
      return NativeData(frame);
    }
    if (!m_loggedDrain && !m_renderer.Frames())
    {
      CLog::Log(LOGINFO, "CB1 Omniphony: drained {} input={} output={} latency={} rate={}",
                m_raw ? "bridge" : "PCM", m_inputSamples, m_outputSamples, m_renderer.Latency(),
                m_renderer.Rate());
      m_loggedDrain = true;
    }
    if (m_renderer.Frames())
    {
      m_proved = true;
      m_probe.clear();
    }
  }
  m_ready = false;
  if (!m_renderer.Frames())
    return;
  const auto pos = m_renderer.Position() + m_slice;
  const double us = static_cast<double>(DVD_TIME_BASE) / m_renderer.Rate();
  frame.pts = m_timeline.At(pos * us, DVD_NOPTS_VALUE, .5 * us);
  frame.nb_frames = m_timeline.Limit(pos,m_renderer.Frames()-m_slice,m_renderer.Rate());
  frame.data[0] = reinterpret_cast<uint8_t*>(m_renderer.Data()+m_slice*m_renderer.Channels());
  frame.planes = 1;
  frame.format = m_format;
  frame.passthrough = false;
  frame.bits_per_sample = 32;
  frame.framesize = m_format.m_frameSize;
  frame.profile = GetProfile();
  frame.audio_service_type = GetAudioServiceType();
  frame.matrix_encoding = AV_MATRIX_ENCODING_NONE;
  frame.hasDownmix = false;
  frame.duration = frame.nb_frames * static_cast<double>(DVD_TIME_BASE) / m_renderer.Rate();
  Monitor(m_slice,frame.nb_frames);
  m_outputSamples += frame.nb_frames;
  m_slice += frame.nb_frames;
  if (m_slice == m_renderer.Frames())
    m_slice = 0;
}

void CDVDAudioCodecOmniphony::Monitor(size_t offset, size_t frames)
{
  const bool enabled = Monitoring();
  const bool changed = m_live.latency != m_renderer.Latency() || m_listening != enabled;
  m_live.latency = m_renderer.Latency();
  if (!enabled && !changed)
    return;
  if (enabled != m_listening)
  {
    m_meters.Clear();
    ++m_live.generation;
    m_live.sequence = 0;
    m_live.rms = 0;
  }
  m_listening = enabled;
  m_live.levels.fill(0);
  m_live.count = m_renderer.Objects(m_live.objects.data(), enabled ? m_live.objects.size() : 0);
  m_live.audible = 0;
  for (uint32_t i = 0; i < m_live.count; ++i)
  {
    const auto& object = m_live.objects[i];
    if (!object.muted && object.peak > .00001f && object.gain_db > -128.f)
      ++m_live.audible;
  }
  if (enabled)
  {
    m_renderer.GainMeter(m_live);
    double energy = 0;
    for (size_t f = offset; f < offset + frames; ++f)
      for (uint32_t i = 0; i < m_live.channels; ++i)
      {
        const float sample = m_renderer.Data()[f * m_live.channels + i];
        energy += static_cast<double>(sample) * static_cast<double>(sample);
        m_live.levels[i] = std::max(m_live.levels[i], std::abs(sample));
      }
    m_live.rms = static_cast<float>(std::sqrt(energy / (frames * m_live.channels)));
    ++m_live.sequence;
  }
  else
    Publish(m_track, m_live);
}

void CDVDAudioCodecOmniphony::ResetMeters()
{
  if (!m_meters.Empty())
  {
    m_meters.Clear();
    ++m_live.generation;
    m_live.sequence = 0;
    Snapshot blank = m_live;
    blank.rms = 0;
    blank.count = blank.audible = 0;
    blank.levels.fill(0);
    Publish(m_track, blank);
  }
}

void CDVDAudioCodecOmniphony::PresentMeters(double queuedSeconds)
{
  if (const auto* due = m_meters.Advance(m_live.rate, queuedSeconds))
    Publish(m_track, *due);
}

void CDVDAudioCodecOmniphony::Submitted(uint32_t samples, double queuedSeconds)
{
  if (m_listening && !m_bypass)
  {
    if (const auto* due = m_meters.Submit(m_live, samples, m_live.rate, queuedSeconds,
                                           MergePeaks<Snapshot>))
      Publish(m_track, *due);
  }
}

std::string CDVDAudioCodecOmniphony::GetName()
{
  return m_bypass ? m_native->GetName() : "Omniphony";
}

int CDVDAudioCodecOmniphony::GetProfile()
{
  return m_raw && !m_bypass ? m_profile : m_native->GetProfile();
}

AEAudioFormat CDVDAudioCodecOmniphony::GetFormat()
{
  return m_bypass ? m_native->GetFormat() : m_format;
}
#endif
