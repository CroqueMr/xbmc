/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoPlayerAudio.h"
#include "DVDCodecs/Audio/DVDAudioCodecOmniphony.h"
#ifdef CB1_HAS_OMNIPHONY
#include "DVDCodecs/Audio/DVDAudioCodecPassthrough.h"
#endif

#include "DVDCodecs/Audio/DVDAudioCodec.h"
#include "DVDCodecs/DVDFactoryCodec.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/MathUtils.h"
#include "utils/log.h"

#include <mutex>

#ifdef TARGET_RASPBERRY_PI
#include "platform/linux/RBP.h"
#endif

#include <sstream>
#include <iomanip>
#include <math.h>

using namespace std::chrono_literals;

class CDVDMsgAudioCodecChange : public CDVDMsg
{
public:
  CDVDMsgAudioCodecChange(const CDVDStreamInfo& hints, std::unique_ptr<CDVDAudioCodec> codec,
                          std::string fallback)
    : CDVDMsg(GENERAL_STREAMCHANGE), m_codec(std::move(codec)), m_hints(hints),
      m_fallback(std::move(fallback))
  {}
  ~CDVDMsgAudioCodecChange() override = default;

  std::unique_ptr<CDVDAudioCodec> m_codec;
  CDVDStreamInfo  m_hints;
  std::string m_fallback;
};

CVideoPlayerAudio::CVideoPlayerAudio(CDVDClock* pClock,
                                     CDVDMessageQueue& parent,
                                     CProcessInfo& processInfo,
                                     double messageQueueTimeSize)
  : CThread("VideoPlayerAudio"),
    IDVDStreamPlayerAudio(processInfo),
    m_messageQueue("audio"),
    m_messageParent(parent),
    m_audioSink(pClock)
{
  m_pClock = pClock;
  m_audioClock = 0;
  m_speed = DVD_PLAYSPEED_NORMAL;
  m_stalled = true;
  m_paused = false;
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
  m_synctype = SYNC_DISCON;
  m_prevsynctype = -1;
  m_prevskipped = false;
  m_maxspeedadjust = 0.0;

  // allows max bitrate of 18 Mbit/s (TrueHD max peak) during m_messageQueueTimeSize seconds
  m_messageQueue.SetMaxDataSize(18 * messageQueueTimeSize / 8 * 1024 * 1024);
  m_messageQueue.SetMaxTimeSize(messageQueueTimeSize);

  m_disconAdjustTimeMs = processInfo.GetMaxPassthroughOffSyncDuration();
}

CVideoPlayerAudio::~CVideoPlayerAudio()
{
  StopThread();

  // close the stream, and don't wait for the audio to be finished
  // CloseStream(true);
}

bool CVideoPlayerAudio::OpenStream(CDVDStreamInfo hints)
{
  CLog::Log(LOGINFO, "Finding audio codec for: {}", hints.codec);
  bool allowpassthrough = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  if (m_processInfo.IsRealtimeStream())
    allowpassthrough = false;

  CAEStreamInfo::DataType streamType =
      m_audioSink.GetPassthroughStreamType(hints.codec, hints.samplerate, hints.profile);
  std::unique_ptr<CDVDAudioCodec> codec;
  std::string fallback;
#ifdef CB1_HAS_OMNIPHONY
  codec = CDVDAudioCodecOmniphony::Create(hints, m_processInfo);
  if (!codec && !KODI::AUDIO::OMNIPHONY::Native(KODI::AUDIO::OMNIPHONY::Requested()))
    fallback = m_processInfo.IsRealtimeStream() ? "realtime" : "unavailable";
#endif
  if (!codec)
    codec = CDVDFactoryCodec::CreateAudioCodec(
        hints, m_processInfo, allowpassthrough, m_processInfo.AllowDTSHDDecode(), streamType);
  if(!codec)
  {
    CLog::Log(LOGERROR, "Unsupported audio codec");
    return false;
  }

  if(m_messageQueue.IsInited())
    m_messageQueue.Put(std::make_shared<CDVDMsgAudioCodecChange>(hints, std::move(codec), std::move(fallback)), 0);
  else
  {
    OpenStream(hints, std::move(codec), std::move(fallback));
    m_messageQueue.Init();
    CLog::Log(LOGINFO, "Creating audio thread");
    Create();
  }
  return true;
}

void CVideoPlayerAudio::OpenStream(CDVDStreamInfo& hints, std::unique_ptr<CDVDAudioCodec> codec, std::string fallback)
{
  m_pAudioCodec = std::move(codec);
#ifdef CB1_HAS_OMNIPHONY
  if (auto* omni = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get()))
    omni->Installed();
  else
    KODI::AUDIO::OMNIPHONY::OpenTrack(KODI::AUDIO::OMNIPHONY::KODI_AUDIO, std::move(fallback));
#endif

  m_processInfo.ResetAudioCodecInfo();

  /* store our stream hints */
  m_streaminfo = hints;
  m_audioStats = BitstreamStats{};
  m_audioStats.Start();
  m_audioSource.Reset(hints.GetAudioSourceInfo());
  m_audioSourceLogged = false;
  m_processInfo.SetAudioSourceInfo(m_audioSource.Get());
  CLog::Log(LOGINFO, "Audio source: codec={} profile={} rate={} bits={} channels={} layout={:#x}",
            hints.codec, hints.profile, hints.samplerate, hints.bitspersample,
            hints.channels, hints.channellayout);

  /* update codec information from what codec gave out, if any */
  int channelsFromCodec   = m_pAudioCodec->GetFormat().m_channelLayout.Count();
  int samplerateFromCodec = m_pAudioCodec->GetFormat().m_sampleRate;

  if (channelsFromCodec > 0)
    m_streaminfo.channels = channelsFromCodec;
  if (samplerateFromCodec > 0)
    m_streaminfo.samplerate = samplerateFromCodec;

  /* check if we only just got sample rate, in which case the previous call
   * to CreateAudioCodec() couldn't have started passthrough */
  if (hints.samplerate != m_streaminfo.samplerate)
    SwitchCodecIfNeeded();

  m_audioClock = 0;
  m_hasAudioTimestamp = false;
  m_stalled = m_messageQueue.GetPacketCount(CDVDMsg::DEMUXER_PACKET) == 0;

  m_prevsynctype = -1;
  m_synctype = SYNC_DISCON;
  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK))
    m_synctype = SYNC_RESAMPLE;
  else if (m_processInfo.IsRealtimeStream())
    m_synctype = SYNC_RESAMPLE;

  if (m_synctype == SYNC_DISCON)
    CLog::LogF(LOGINFO, "Allowing max Out-Of-Sync Value of {} ms", m_disconAdjustTimeMs);

  m_prevskipped = false;

  m_maxspeedadjust = 5.0;

  m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
  m_syncState = IDVDStreamPlayer::SYNC_STARTING;
}

void CVideoPlayerAudio::CloseStream(bool bWaitForBuffers)
{
  bool bWait = bWaitForBuffers && m_speed > 0 && !CServiceBroker::GetActiveAE()->IsSuspended();

  // wait until buffers are empty
  if (bWait)
  {
#ifdef CB1_HAS_OMNIPHONY
    m_messageQueue.Put(std::make_shared<CDVDMsg>(CDVDMsg::AUDIO_DRAIN_DECODER), 0);
#endif
    m_messageQueue.WaitUntilEmpty();
  }

  // send abort message to the audio queue
  m_messageQueue.Abort();

  CLog::Log(LOGINFO, "Waiting for audio thread to exit");

  // shut down the adio_decode thread and wait for it
  StopThread(); // will set this->m_bStop to true
  m_audioSource.Reset({});
  m_processInfo.SetAudioSourceInfo({});

  // destroy audio device
  CLog::Log(LOGINFO, "Closing audio device");
  if (bWait)
  {
    m_bStop = false;
    m_audioSink.Drain();
    m_bStop = true;
  }
  else
  {
    m_audioSink.Flush();
  }

  m_audioSink.Destroy(true);

  // uninit queue
  m_messageQueue.End();

  CLog::Log(LOGINFO, "Deleting audio codec");
  if (m_pAudioCodec)
  {
    m_pAudioCodec->Dispose();
    m_pAudioCodec.reset();
  }
}

void CVideoPlayerAudio::OnStartup()
{
}

void CVideoPlayerAudio::UpdatePlayerInfo()
{
  std::ostringstream s;
  s << "aq:" << std::setw(2) << std::min(99, m_messageQueue.GetLevel());
  s << "% " << std::fixed << std::setprecision(3) << m_messageQueue.GetTimeSize();
  s << "s, Kb/s:" << std::fixed << std::setprecision(2) << m_audioStats.GetBitrate() / 1024.0;

  // print a/v discontinuity adjustments counter when audio is not resampled (passthrough mode)
  if (m_synctype == SYNC_DISCON)
    s << ", a/v corrections (" << m_disconAdjustTimeMs << "ms): " << m_disconAdjustCounter;

  //print the inverse of the resample ratio, since that makes more sense
  //if the resample ratio is 0.5, then we're playing twice as fast
  else if (m_synctype == SYNC_RESAMPLE)
    s << ", rr:" << std::fixed << std::setprecision(5) << 1.0 / m_audioSink.GetResampleRatio();

  SInfo info;
  info.info        = s.str();
  info.pts         = m_audioSink.GetPlayingPts();
  info.passthrough = m_pAudioCodec && m_pAudioCodec->NeedPassthrough();

  {
    std::unique_lock lock(m_info_section);
    m_info = info;
  }

  m_processInfo.SetAudioLiveBitRate(m_audioStats.GetBitrate());
  m_processInfo.SetAudioQueueLevel(std::min(99, m_messageQueue.GetLevel()));
  m_processInfo.SetAudioQueueDataLevel(std::min(99, m_messageQueue.GetLevel(true)));
}

void CVideoPlayerAudio::Process()
{
  CLog::Log(LOGINFO, "running thread: CVideoPlayerAudio::Process()");

  DVDAudioFrame audioframe;
  audioframe.nb_frames = 0;
  audioframe.framesOut = 0;
  m_disconAdjustCounter = 0;

  bool onlyPrioMsgs = false;
#ifdef CB1_HAS_OMNIPHONY
  bool discontinuity = false;
  std::chrono::steady_clock::time_point poseWaitStart{};
#endif

  while (!m_bStop)
  {
    std::shared_ptr<CDVDMsg> pMsg;
    auto timeout = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::duration<double, std::ratio<1>>(m_audioSink.GetCacheTime()));

    // read next packet and return -1 on error
    int priority = 1;
    //Do we want a new audio frame?
    if (m_syncState == IDVDStreamPlayer::SYNC_STARTING ||              /* when not started */
        m_processInfo.IsTempoAllowed(static_cast<float>(m_speed)/DVD_PLAYSPEED_NORMAL) ||
        m_speed <  DVD_PLAYSPEED_PAUSE  || /* when rewinding */
        (m_speed >  DVD_PLAYSPEED_NORMAL && m_audioClock < m_pClock->GetClock())) /* when behind clock in ff */
      priority = 0;

    if (m_syncState == IDVDStreamPlayer::SYNC_WAITSYNC)
      priority = 1;

    if (m_paused)
      priority = 1;

    const bool pendingSink = audioframe.nb_frames > audioframe.framesOut &&
                             !m_audioSink.IsValidFormat(audioframe);
    if (onlyPrioMsgs || pendingSink)
    {
      priority = 1;
      timeout = pendingSink ? 10ms : 0ms;
    }

#ifdef CB1_HAS_OMNIPHONY
    bool hasRenderLead = false;
    // At EOF there are no new submissions to clock the last buffered
    // meters. Keep watching the sink while the rest of the film drains.
    if (!m_paused && m_speed == DVD_PLAYSPEED_NORMAL &&
        m_syncState == IDVDStreamPlayer::SYNC_INSYNC && m_pAudioCodec &&
        m_pAudioCodec->IsOmniphony())
    {
      auto* omni = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get());
      // A binaural block uses the orientation at decode time. Bound only
      // this stream's render lead, excluding device and transport delays.
      // Keep at least one full ActiveAE buffer in reserve.
      // GENERAL_RESYNC sets SYNC_INSYNC before the sink finishes catching up.
      hasRenderLead = omni && m_syncTimer.IsTimePast() &&
                      audioframe.nb_frames <= audioframe.framesOut &&
                      omni->HasLivePose() && m_audioSink.IsValidFormat(audioframe) &&
                      m_audioSink.GetCacheTime() > 0.105;
      if (omni && omni->HasMeterTail())
      {
        omni->PresentMeters(m_audioSink.GetDelay() / DVD_TIME_BASE);
        timeout = std::min(timeout, 10ms);
      }
    }
    if (!hasRenderLead)
      poseWaitStart = {};
    else if (poseWaitStart == std::chrono::steady_clock::time_point{})
      poseWaitStart = std::chrono::steady_clock::now();

    // If the device stops draining, allow normal sink recovery to proceed.
    const bool pacePose = hasRenderLead &&
                          std::chrono::steady_clock::now() - poseWaitStart < 800ms;
    if (pacePose)
    {
      priority = 1;
      timeout = 5ms;
    }
#endif
    MsgQueueReturnCode ret = m_messageQueue.Get(pMsg, timeout, priority);
#ifdef CB1_HAS_OMNIPHONY
    if (pacePose && ret == MSGQ_TIMEOUT)
      continue;
#endif

    onlyPrioMsgs = false;

    if (MSGQ_IS_ERROR(ret))
    {
      if (!m_messageQueue.ReceivedAbortRequest())
        CLog::Log(LOGERROR, "MSGQ_IS_ERROR returned true ({})", ret);

      break;
    }
    else if (ret == MSGQ_TIMEOUT)
    {
      if (ProcessDecoderOutput(audioframe))
      {
        onlyPrioMsgs = true;
        continue;
      }

      // if we only wanted priority messages, this isn't a stall
      if (priority)
        continue;

      if (m_processInfo.IsTempoAllowed(static_cast<float>(m_speed)/DVD_PLAYSPEED_NORMAL) &&
          !m_stalled && m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
      {
        // while AE sync is active, we still have time to fill buffers
        if (m_syncTimer.IsTimePast())
        {
          CLog::Log(LOGINFO, "CVideoPlayerAudio::Process - stream stalled");
          m_stalled = true;
        }
      }
      if (timeout == 0ms)
        CThread::Sleep(10ms);

      continue;
    }

    // handle messages
    if (pMsg->IsType(CDVDMsg::GENERAL_SYNCHRONIZE))
    {
      if (std::static_pointer_cast<CDVDMsgGeneralSynchronize>(pMsg)->Wait(100ms, SYNCSOURCE_AUDIO))
        CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_SYNCHRONIZE");
      else
        m_messageQueue.Put(pMsg, 1); // push back as prio message, to process other prio messages
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESYNC))
    { //player asked us to set internal clock
      double pts = std::static_pointer_cast<CDVDMsgDouble>(pMsg)->m_value;
      CLog::Log(LOGDEBUG,
                "CVideoPlayerAudio - CDVDMsg::GENERAL_RESYNC({:f}), level: {}, cache: {:f}", pts,
                m_messageQueue.GetLevel(), m_audioSink.GetDelay());

      double delay = m_audioSink.GetDelay();
      if (pts > m_audioClock - delay + 0.5 * DVD_TIME_BASE)
      {
        m_audioSink.Flush();
#ifdef CB1_HAS_OMNIPHONY
        if (auto* omni = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get()))
          omni->ResetMeters();
#endif
      }
      m_audioClock = pts + delay;
      if (m_speed != DVD_PLAYSPEED_PAUSE)
        m_audioSink.Resume();
      m_syncState = IDVDStreamPlayer::SYNC_INSYNC;
      m_syncTimer.Set(3000ms);
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_RESET))
    {
      if (m_pAudioCodec)
        m_pAudioCodec->Reset();
      m_audioSink.Flush();
#ifdef CB1_HAS_OMNIPHONY
      KODI::AUDIO::OMNIPHONY::ResetMonitor();
#endif
      PublishDialnorm({});
      m_stalled = true;
      m_audioClock = 0;
      m_hasAudioTimestamp = false;
      audioframe.nb_frames = 0;
      m_syncState = IDVDStreamPlayer::SYNC_STARTING;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_FLUSH))
    {
      bool sync = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      m_audioSink.Flush();
#ifdef CB1_HAS_OMNIPHONY
      KODI::AUDIO::OMNIPHONY::ResetMonitor();
#endif
      PublishDialnorm({});
      m_stalled = true;
      m_audioClock = 0;
      m_hasAudioTimestamp = false;
      audioframe.nb_frames = 0;

      if (sync)
      {
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        m_audioSink.Pause();
      }

      if (m_pAudioCodec)
        m_pAudioCodec->Reset();
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_EOF) || pMsg->IsType(CDVDMsg::AUDIO_DRAIN_DECODER))
    {
#ifdef CB1_HAS_OMNIPHONY
      if (auto* wrapper = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get()))
      {
        wrapper->EndInput();
        // A stopped or suspended sink must not block shutdown.
        const auto limit = std::chrono::steady_clock::now() + 2s;
        while (!m_bStop && !m_messageQueue.ReceivedAbortRequest() &&
               !m_messageQueue.GetPacketCount(CDVDMsg::GENERAL_FLUSH) &&
               std::chrono::steady_clock::now() < limit &&
               ProcessDecoderOutput(audioframe))
        {
          if (audioframe.framesOut < audioframe.nb_frames)
            CThread::Sleep(2ms);
        }
      }
      // A short final buffer can never fill 75% of the sink cache.
      if (pMsg->IsType(CDVDMsg::AUDIO_DRAIN_DECODER) &&
          m_syncState == IDVDStreamPlayer::SYNC_STARTING && m_audioSink.GetCacheTime() > 0 &&
          m_audioSink.IsValidFormat(audioframe) && !m_messageQueue.GetPacketCount(CDVDMsg::GENERAL_FLUSH))
        SignalStarted(audioframe);
#endif
      if (pMsg->IsType(CDVDMsg::AUDIO_DRAIN_DECODER))
        continue;
      m_audioSink.Drain();
      // ActiveAE drains its stream before the device finishes playing the submitted samples.
      const auto tail = std::chrono::ceil<std::chrono::milliseconds>(
          std::chrono::duration<double>(m_audioSink.GetDelay() / DVD_TIME_BASE));
      CThread::Sleep(tail);
      if (!m_bStop)
        m_audioSink.Pause();
      CLog::Log(LOGDEBUG, "VideoPlayerAudio: drained PCM for playlist handoff");
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_SETSPEED))
    {
      double speed = std::static_pointer_cast<CDVDMsgInt>(pMsg)->m_value;

      if (m_processInfo.IsTempoAllowed(static_cast<float>(speed)/DVD_PLAYSPEED_NORMAL))
      {
        if (speed != m_speed)
        {
          if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
          {
            m_audioSink.Resume();
            m_stalled = false;
          }
        }
      }
      else
      {
        m_audioSink.Pause();
      }
      m_speed = (int)speed;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_STREAMCHANGE))
    {
      auto msg = std::static_pointer_cast<CDVDMsgAudioCodecChange>(pMsg);
      audioframe.nb_frames = audioframe.framesOut = 0;
      OpenStream(msg->m_hints, std::move(msg->m_codec), std::move(msg->m_fallback));
      msg->m_codec = NULL;
    }
    else if (pMsg->IsType(CDVDMsg::GENERAL_PAUSE))
    {
      m_paused = std::static_pointer_cast<CDVDMsgBool>(pMsg)->m_value;
      CLog::Log(LOGDEBUG, "CVideoPlayerAudio - CDVDMsg::GENERAL_PAUSE: {}", m_paused);
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_REQUEST_STATE))
    {
      SStateMsg msg;
      msg.player = VideoPlayer_AUDIO;
      msg.syncState = m_syncState;
      m_messageParent.Put(
          std::make_shared<CDVDMsgType<SStateMsg>>(CDVDMsg::PLAYER_REPORT_STATE, msg));
    }
    else if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* pPacket = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacket();
      bool bPacketDrop = std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg)->GetPacketDrop();

      if (bPacketDrop)
      {
#ifdef CB1_HAS_OMNIPHONY
        discontinuity = true;
#endif
        if (m_syncState != IDVDStreamPlayer::SYNC_STARTING)
        {
          m_audioSink.Drain();
          m_audioSink.Flush();
          audioframe.nb_frames = 0;
        }
        m_hasAudioTimestamp = false;
        m_syncState = IDVDStreamPlayer::SYNC_STARTING;
        continue;
      }

      if (!m_processInfo.IsTempoAllowed(static_cast<float>(m_speed) / DVD_PLAYSPEED_NORMAL) &&
          m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
      {
#ifdef CB1_HAS_OMNIPHONY
        discontinuity = true;
#endif
        continue;
      }

#ifdef CB1_HAS_OMNIPHONY
      if (auto* omni = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get()))
      {
        if (discontinuity)
          omni->Reset();
        if (omni->HasCorrection())
        {
          DVDAudioFrame output{};
          output.format = omni->GetFormat();
          output.bits_per_sample = 32;
          output.passthrough = false;
          bool configured = m_audioSink.IsValidFormat(output);
          if (!configured)
          {
            if (m_speed)
              m_audioSink.Drain();
            m_audioSink.Destroy(false);
            if (m_audioSink.Create(output, m_streaminfo.codec, m_synctype == SYNC_RESAMPLE))
            {
              configured = CServiceBroker::GetActiveAE()->ConfirmSinkConfiguration();
              m_prevsynctype = -1;
              if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
                m_audioSink.Resume();
            }
          }
          omni->CheckOutput(configured);
        }
        omni->Remember(std::static_pointer_cast<CDVDMsgDemuxerPacket>(pMsg));
      }
      discontinuity = false;
#endif
      if (!m_pAudioCodec->AddData(*pPacket))
      {
        m_messageQueue.PutBack(pMsg);
        onlyPrioMsgs = true;
        continue;
      }

      m_audioStats.AddSampleBytes(pPacket->iSize);
      bool sourceChanged = false;
      if (pPacket->pData && pPacket->iSize > 0)
        sourceChanged = m_audioSource.Observe({pPacket->pData, size_t(pPacket->iSize)});
      if (!m_pAudioCodec->NeedPassthrough())
        sourceChanged = m_audioSource.UpdateProfile(m_pAudioCodec->GetProfile()) || sourceChanged;
      if (sourceChanged)
      {
        const auto& source = m_audioSource.Get();
        m_processInfo.SetAudioSourceInfo(source);
        if (!m_audioSourceLogged && (source.presentation > 0 || source.dialnorm))
        {
          CLog::Log(LOGINFO, "Audio metadata: source={} presentation={} bed={} objects={} dialnorm={}",
                    AE::SourceTitle(source), source.presentation, source.bedChannels, source.objects,
                    AE::Dialnorm(source));
          m_audioSourceLogged = true;
        }
      }
      UpdatePlayerInfo();

      if (ProcessDecoderOutput(audioframe))
      {
        onlyPrioMsgs = true;
      }
    }
    else if (pMsg->IsType(CDVDMsg::PLAYER_DISPLAY_RESET))
    {
      m_displayReset = true;
    }
  }
}

bool CVideoPlayerAudio::ProcessDecoderOutput(DVDAudioFrame &audioframe)
{
  const bool newFrame = audioframe.nb_frames <= audioframe.framesOut;
  if (newFrame)
  {
    audioframe.hasDownmix = false;

    m_pAudioCodec->GetData(audioframe);

    if (audioframe.nb_frames == 0)
    {
      return false;
    }

    audioframe.hasTimestamp = true;
    if (audioframe.pts == DVD_NOPTS_VALUE)
    {
      audioframe.pts = m_audioClock;
      audioframe.hasTimestamp = false;
    }
    else
    {
      m_audioClock = audioframe.pts;
      m_hasAudioTimestamp = true;
    }

    if (audioframe.format.m_sampleRate && m_streaminfo.samplerate != (int) audioframe.format.m_sampleRate)
    {
      // The sample rate has changed or we just got it for the first time
      // for this stream. See if we should enable/disable passthrough due
      // to it.
      m_streaminfo.samplerate = audioframe.format.m_sampleRate;
      if (SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // if stream switches to realtime, disable pass through
    // or switch to resample
    if (m_processInfo.IsRealtimeStream() && m_synctype != SYNC_RESAMPLE)
    {
      m_synctype = SYNC_RESAMPLE;
      if (SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // Display reset event has occurred
    // See if we should enable passthrough
    if (m_displayReset)
    {
      if (SwitchCodecIfNeeded())
      {
        audioframe.nb_frames = 0;
        return false;
      }
    }

    // demuxer reads metatags that influence channel layout
    if (!m_pAudioCodec->IsOmniphony() && m_streaminfo.codec == AV_CODEC_ID_FLAC && m_streaminfo.channellayout)
      audioframe.format.m_channelLayout = CAEUtil::GetAEChannelLayout(m_streaminfo.channellayout);

    // downmix
    double clev = audioframe.hasDownmix ? audioframe.centerMixLevel : M_SQRT1_2;
    double curDB = 20 * log10(clev);
    audioframe.centerMixLevel = pow(10, (curDB + m_processInfo.GetVideoSettings().m_CenterMixLevel) / 20);
    audioframe.hasDownmix = true;
  }

  // A display reset can temporarily reject a stream. Retain this frame for retry.
  if (!m_audioSink.IsValidFormat(audioframe))
  {
    if (!newFrame && CServiceBroker::GetActiveAE()->IsSuspended())
      return true;

    if (m_speed)
      m_audioSink.Drain();

    m_audioSink.Destroy(false);
#ifdef CB1_HAS_OMNIPHONY
    if (auto* omni = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get()))
      omni->ResetMeters();
#endif

    if (!m_audioSink.Create(audioframe, m_streaminfo.codec, m_synctype == SYNC_RESAMPLE))
    {
      if (newFrame)
        CLog::Log(LOGERROR, "{} - failed to create audio renderer; decoded frame retained for retry",
                  __FUNCTION__);
      return true;
    }

    if (!newFrame)
      CLog::Log(LOGINFO, "{} - audio renderer recovered with pending decoded frame", __FUNCTION__);

    m_prevsynctype = -1;

    if (m_syncState == IDVDStreamPlayer::SYNC_INSYNC)
      m_audioSink.Resume();
  }

  m_audioSink.SetDynamicRangeCompression(
      static_cast<long>(m_processInfo.GetVideoSettings().m_VolumeAmplification * 100));

  SetSyncType(audioframe.passthrough);

  if (m_synctype == SYNC_DISCON)
  {
    double syncerror = m_audioSink.GetSyncError();

    if (std::abs(syncerror) > DVD_MSEC_TO_TIME(m_disconAdjustTimeMs))
    {
      double correction = m_pClock->ErrorAdjust(syncerror, "CVideoPlayerAudio::OutputPacket");
      if (correction != 0)
      {
        m_audioSink.SetSyncErrorCorrection(-correction);
        m_disconAdjustCounter++;
      }
    }
  }

  int framesOutput =
      m_audioSink.AddPackets(audioframe, m_pAudioCodec ? m_pAudioCodec->StereoTrim() : nullptr);

  // guess next pts
  m_audioClock += audioframe.duration * ((double)framesOutput / audioframe.nb_frames);

  audioframe.framesOut += framesOutput;
  if (framesOutput > 0 && audioframe.framesOut == audioframe.nb_frames)
  {
    PublishDialnorm(audioframe.passthrough ? audioframe.format.m_streamInfo.m_dialnorm
                                           : AE::DialnormReport{});
#ifdef CB1_HAS_OMNIPHONY
    if (audioframe.passthrough && KODI::AUDIO::OMNIPHONY::MonitorEpoch())
    {
      if (auto* raw = dynamic_cast<CDVDAudioCodecPassthrough*>(m_pAudioCodec.get()))
        raw->SubmitMonitor(m_audioSink.GetDelay() / DVD_TIME_BASE);
    }
    if (m_pAudioCodec->IsOmniphony() && KODI::AUDIO::OMNIPHONY::Monitoring())
    {
      if (auto* omni = dynamic_cast<CDVDAudioCodecOmniphony*>(m_pAudioCodec.get()))
        omni->Submitted(audioframe.nb_frames, m_audioSink.GetDelay() / DVD_TIME_BASE);
    }
#endif
  }

  // signal to our parent that we have initialized
  if (m_syncState == IDVDStreamPlayer::SYNC_STARTING)
  {
    double cachetotal = m_audioSink.GetCacheTotal();
    double cachetime = m_audioSink.GetCacheTime();
    if (cachetime >= cachetotal * 0.75)
    {
      SignalStarted(audioframe);
    }
  }

  return true;
}

void CVideoPlayerAudio::SignalStarted(const DVDAudioFrame& audioframe)
{
  m_syncState = IDVDStreamPlayer::SYNC_WAITSYNC;
  m_stalled = false;
  SStartMsg msg;
  msg.player = VideoPlayer_AUDIO;
  msg.cachetotal = m_audioSink.GetMaxDelay() * DVD_TIME_BASE;
  msg.cachetime = m_audioSink.GetDelay();
  msg.timestamp =
      (audioframe.hasTimestamp || m_hasAudioTimestamp) ? audioframe.pts : DVD_NOPTS_VALUE;
  m_messageParent.Put(std::make_shared<CDVDMsgType<SStartMsg>>(CDVDMsg::PLAYER_STARTED, msg));

  m_streaminfo.channels = audioframe.format.m_channelLayout.Count();
  m_processInfo.SetAudioChannels(audioframe.format.m_channelLayout);
  m_processInfo.SetAudioSampleRate(audioframe.format.m_sampleRate);
  m_processInfo.SetAudioBitsPerSample(audioframe.bits_per_sample);
  m_processInfo.SetAudioDecoderName(m_pAudioCodec->GetName());
  m_messageParent.Put(std::make_shared<CDVDMsg>(CDVDMsg::PLAYER_AVCHANGE));
}

void CVideoPlayerAudio::SetSyncType(bool passthrough)
{
  if (passthrough && m_synctype == SYNC_RESAMPLE)
    m_synctype = SYNC_DISCON;

  //if SetMaxSpeedAdjust returns false, it means no video is played and we need to use clock feedback
  double maxspeedadjust = 0.0;
  if (m_synctype == SYNC_RESAMPLE)
    maxspeedadjust = m_maxspeedadjust;

  m_pClock->SetMaxSpeedAdjust(maxspeedadjust);

  if (m_synctype != m_prevsynctype)
  {
    const char *synctypes[] = {"clock feedback", "resample", "invalid"};
    int synctype = (m_synctype >= 0 && m_synctype <= 1) ? m_synctype : 2;
    CLog::Log(LOGDEBUG, "CVideoPlayerAudio:: synctype set to {}: {}", m_synctype,
              synctypes[synctype]);
    m_prevsynctype = m_synctype;
    if (m_synctype == SYNC_RESAMPLE)
      m_audioSink.SetResampleMode(1);
    else
      m_audioSink.SetResampleMode(0);
  }
}

void CVideoPlayerAudio::OnExit()
{
#ifdef TARGET_WINDOWS
  CoUninitialize();
#endif

  CLog::Log(LOGINFO, "thread end: CVideoPlayerAudio::OnExit()");
}

void CVideoPlayerAudio::SetSpeed(int speed)
{
  if(m_messageQueue.IsInited())
    m_messageQueue.Put(std::make_shared<CDVDMsgInt>(CDVDMsg::PLAYER_SETSPEED, speed), 1);
  else
    m_speed = speed;
}

void CVideoPlayerAudio::Flush(bool sync)
{
  m_messageQueue.Flush();
  m_messageQueue.Flush(CDVDMsg::AUDIO_DRAIN_DECODER);
  m_messageQueue.Put(std::make_shared<CDVDMsgBool>(CDVDMsg::GENERAL_FLUSH, sync), 1);

  m_audioSink.AbortAddPackets();
}

bool CVideoPlayerAudio::AcceptsData() const
{
  bool full = m_messageQueue.IsFull();
  return !full;
}

void CVideoPlayerAudio::PublishDialnorm(const AE::DialnormReport& report)
{
  if (m_audioSource.UpdateDialnorm(report))
    m_processInfo.SetAudioSourceInfo(m_audioSource.Get());
}

bool CVideoPlayerAudio::SwitchCodecIfNeeded()
{
  if (m_displayReset)
    CLog::Log(LOGINFO, "CVideoPlayerAudio: display reset occurred, checking for passthrough");
  else
    CLog::Log(LOGDEBUG, "CVideoPlayerAudio: stream props changed, checking for passthrough");

  m_displayReset = false;
#ifdef CB1_HAS_OMNIPHONY
  if (m_pAudioCodec && m_pAudioCodec->IsOmniphony())
    return false;
#endif

  bool allowpassthrough = !CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(CSettings::SETTING_VIDEOPLAYER_USEDISPLAYASCLOCK);
  if (m_processInfo.IsRealtimeStream() || m_synctype == SYNC_RESAMPLE)
    allowpassthrough = false;

  CAEStreamInfo::DataType streamType = m_audioSink.GetPassthroughStreamType(
      m_streaminfo.codec, m_streaminfo.samplerate, m_streaminfo.profile);
  std::unique_ptr<CDVDAudioCodec> codec = CDVDFactoryCodec::CreateAudioCodec(
      m_streaminfo, m_processInfo, allowpassthrough, m_processInfo.AllowDTSHDDecode(), streamType);

  if (!codec || codec->NeedPassthrough() == m_pAudioCodec->NeedPassthrough())
  {
    // passthrough state has not changed
    return false;
  }

  m_pAudioCodec = std::move(codec);
  PublishDialnorm({});
  m_hasAudioTimestamp = false;

  return true;
}

std::string CVideoPlayerAudio::GetPlayerInfo()
{
  std::unique_lock lock(m_info_section);
  return m_info.info;
}

int CVideoPlayerAudio::GetAudioChannels()
{
  return m_streaminfo.channels;
}

bool CVideoPlayerAudio::IsPassthrough() const
{
  std::unique_lock lock(m_info_section);
  return m_info.passthrough;
}
