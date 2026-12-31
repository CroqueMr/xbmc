/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDAudioCodecPassthrough.h"
#ifdef CB1_HAS_OMNIPHONY
#include "OmniphonyMonitor.h"
#endif

#include "DVDCodecs/DVDCodecs.h"
#include "DVDStreamInfo.h"
#include "ServiceBroker.h"
#include "cores/AudioEngine/Utils/PackerMAT.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "utils/log.h"

#include <algorithm>

extern "C"
{
#include <libavcodec/avcodec.h>
}

namespace
{
constexpr auto TRUEHD_BUF_SIZE = 61440;
constexpr unsigned int EAC3_BURST_PAYLOAD_SIZE =
    OUT_FRAMESTOBYTES(EAC3_FRAME_SIZE) - IEC61937_DATA_OFFSET;
}

CDVDAudioCodecPassthrough::CDVDAudioCodecPassthrough(CProcessInfo &processInfo, CAEStreamInfo::DataType streamType) :
  CDVDAudioCodec(processInfo)
{
  m_format.m_streamInfo.m_type = streamType;
  m_deviceIsRAW = processInfo.WantsRawPassthrough();

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
  {
    m_trueHDBuffer.resize(TRUEHD_BUF_SIZE);

    if (!m_deviceIsRAW)
      m_packerMAT = std::make_unique<CPackerMAT>();
  }
}

CDVDAudioCodecPassthrough::~CDVDAudioCodecPassthrough(void)
{
  Dispose();
}

bool CDVDAudioCodecPassthrough::Open(CDVDStreamInfo &hints, CDVDCodecOptions &options)
{
  m_parser.SetCoreOnly(false);
  // After a seek, TrueHD data can contain bytes that pass as an E-AC3 header.
  m_parser.SetExpectedType(m_format.m_streamInfo.m_type);
  m_parser.SetDTSHDMA(m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA);
  switch (m_format.m_streamInfo.m_type)
  {
    case CAEStreamInfo::STREAM_TYPE_AC3:
      m_codecName = "pt-ac3";
      break;

    case CAEStreamInfo::STREAM_TYPE_EAC3:
      m_codecName = "pt-eac3";
      break;

    case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
      m_codecName = "pt-dtshd";
      break;

    case CAEStreamInfo::STREAM_TYPE_DTSHD:
      m_codecName = "pt-dtshd";
      break;

    case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
      m_codecName = "pt-dts";
      m_parser.SetCoreOnly(true);
      break;

    case CAEStreamInfo::STREAM_TYPE_TRUEHD:
      m_codecName = "pt-truehd";
      CLog::LogF(LOGDEBUG, "passthrough output device is {}", m_deviceIsRAW ? "RAW" : "IEC");
      break;

    default:
      return false;
  }

  m_dataSize = 0;
  m_bufferSize = 0;
  m_backlogSize = 0;
  m_assembleEac3 = m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 && !m_deviceIsRAW;
  m_eac3Timestamps.clear();
  m_eac3InputBytes = 0;
  m_eac3FramesPerBurst = 0;
  m_eac3Frames = 0;
  m_currentPts = DVD_NOPTS_VALUE;
  m_nextPts = DVD_NOPTS_VALUE;
  // Keep references to the native settings so changes take effect on the next packet.
  // A codec can be destroyed while Kodi is dispatching settings callbacks.
  m_dolbyDialnorm.reset();
  m_atmosDialnorm.reset();
  m_trueHdDialnorm.reset();
  m_dtsDialnorm.reset();
  m_knownJoc = false;
  if (const auto component = CServiceBroker::GetSettingsComponent())
  {
    const auto settings = component->GetSettings();
    const auto getBool = [&settings](const char* id)
    { return std::dynamic_pointer_cast<const CSettingBool>(settings->GetSetting(id)); };

    if (hints.codec == AV_CODEC_ID_AC3 || hints.codec == AV_CODEC_ID_EAC3)
      m_dolbyDialnorm = getBool(CSettings::SETTING_AUDIOOUTPUT_DOLBYDIALNORM);
    if (hints.codec == AV_CODEC_ID_EAC3)
    {
      m_knownJoc = hints.profile == AV_PROFILE_EAC3_DDP_ATMOS;
      m_atmosDialnorm = getBool(CSettings::SETTING_AUDIOOUTPUT_ATMOSDIALNORM);
    }
    if (hints.codec == AV_CODEC_ID_TRUEHD)
      m_trueHdDialnorm = getBool(CSettings::SETTING_AUDIOOUTPUT_TRUEHDDIALNORM);
    if (hints.codec == AV_CODEC_ID_DTS)
      m_dtsDialnorm = getBool(CSettings::SETTING_AUDIOOUTPUT_DTSDIALNORM);
  }
  return true;
}

void CDVDAudioCodecPassthrough::Dispose()
{
  if (m_buffer)
  {
    delete[] m_buffer;
    m_buffer = NULL;
  }

  free(m_backlogBuffer);
  m_backlogBuffer = nullptr;
  m_backlogBufferSize = 0;

  m_bufferSize = 0;
}

bool CDVDAudioCodecPassthrough::AddData(const DemuxPacket &packet)
{
  const bool dolby = m_dolbyDialnorm && m_dolbyDialnorm->GetValue();
  m_parser.SetAtmosDialnorm(m_atmosDialnorm && m_atmosDialnorm->GetValue());
  m_parser.SetDialnorm(dolby, m_knownJoc,
                       m_trueHdDialnorm && m_trueHdDialnorm->GetValue(),
                       m_dtsDialnorm && m_dtsDialnorm->GetValue());
  if (m_backlogSize)
  {
    m_dataSize = m_bufferSize;
    unsigned int consumed = m_parser.AddData(m_backlogBuffer, m_backlogSize, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
    if (consumed != m_backlogSize)
    {
      memmove(m_backlogBuffer, m_backlogBuffer+consumed, m_backlogSize-consumed);
    }
    m_backlogSize -= consumed;
  }
  else if (m_assembleEac3 && !packet.pData)
  {
    m_dataSize = m_bufferSize;
    m_parser.ReadBufferedDolbyFrame(&m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);
  }

  unsigned char *pData(const_cast<uint8_t*>(packet.pData));
  int iSize(packet.iSize);

  if (pData && m_assembleEac3 && iSize > 0)
  {
    if (packet.pts != DVD_NOPTS_VALUE)
      m_eac3Timestamps.emplace_back(m_eac3InputBytes, packet.pts);
    m_eac3InputBytes += iSize;
  }
  else if (pData)
  {
    if (m_currentPts == DVD_NOPTS_VALUE)
    {
      if (m_nextPts != DVD_NOPTS_VALUE)
      {
        m_currentPts = m_nextPts;
        m_nextPts = packet.pts;
      }
      else if (packet.pts != DVD_NOPTS_VALUE)
      {
        m_currentPts = packet.pts;
      }
    }
    else
    {
      m_nextPts = packet.pts;
    }
  }

  if (pData && !m_backlogSize && !(m_assembleEac3 && m_dataSize))
  {
    if (iSize <= 0)
      return true;

    m_dataSize = m_bufferSize;
    int used = m_parser.AddData(pData, iSize, &m_buffer, &m_dataSize);
    m_bufferSize = std::max(m_bufferSize, m_dataSize);

    if (used != iSize)
    {
      if (m_backlogBufferSize < static_cast<unsigned int>(iSize - used))
      {
        m_backlogBufferSize = std::max(TRUEHD_BUF_SIZE, iSize - used);
        m_backlogBuffer = static_cast<uint8_t*>(realloc(m_backlogBuffer, m_backlogBufferSize));
      }
      m_backlogSize = iSize - used;
      memcpy(m_backlogBuffer, pData + used, m_backlogSize);
    }
  }
  else if (pData)
  {
    if (m_backlogBufferSize < (m_backlogSize + iSize))
    {
      m_backlogBufferSize = std::max(TRUEHD_BUF_SIZE, static_cast<int>(m_backlogSize + iSize));
      m_backlogBuffer = static_cast<uint8_t*>(realloc(m_backlogBuffer, m_backlogBufferSize));
    }
    memcpy(m_backlogBuffer + m_backlogSize, pData, iSize);
    m_backlogSize += iSize;
  }

  if (m_assembleEac3)
  {
    // The parser may output a frame from the previous demux packet. Match
    // timestamps to the start of the parsed frame, before grouping it.
    const uint64_t frameOffset =
        m_eac3InputBytes - m_backlogSize - m_parser.GetBufferSize() - m_dataSize;
    while (m_eac3Timestamps.size() > 1 && m_eac3Timestamps[1].first <= frameOffset)
      m_eac3Timestamps.pop_front();

    m_currentPts = DVD_NOPTS_VALUE;
    if (m_dataSize && !m_eac3Timestamps.empty() && m_eac3Timestamps.front().first <= frameOffset)
    {
      m_currentPts = m_eac3Timestamps.front().second;
      m_eac3Timestamps.pop_front();
    }
  }

  if (!m_dataSize)
    return true;

  const auto& streamInfo = m_parser.GetStreamInfo();
  if (m_format.m_streamInfo.m_type != streamInfo.m_type ||
      m_format.m_sampleRate != m_parser.GetSampleRate())
    m_eac3FramesPerBurst = 0;

  m_format.m_dataFormat = AE_FMT_RAW;
  m_format.m_streamInfo = streamInfo;
  m_format.m_sampleRate = m_parser.GetSampleRate();
  m_format.m_frameSize = 1;
  CAEChannelInfo layout;
  for (unsigned int i = 0; i < m_parser.GetChannels(); i++)
  {
    layout += AE_CH_RAW;
  }
  m_format.m_channelLayout = layout;

#ifdef CB1_HAS_OMNIPHONY
  const auto epoch = KODI::AUDIO::OMNIPHONY::MonitorEpoch();
  if (epoch != m_collecting.epoch)
    m_collecting = {epoch, {}};
  if (epoch && streamInfo.m_type != CAEStreamInfo::STREAM_TYPE_MLP)
  {
    if (m_dataSize <= 65536 && m_collecting.units.size() < 64)
      m_collecting.units.emplace_back(m_buffer, m_buffer + m_dataSize);
    else
      m_collecting = {};
  }
#endif

  if (m_assembleEac3 && m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_EAC3)
  {
    PackEAC3();
#ifdef CB1_HAS_OMNIPHONY
    if (!m_dataSize && !m_eac3Frames)
      m_collecting = {};
#endif
  }

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
  {
    if (m_trueHDBuffer.empty())
    {
      m_trueHDBuffer.resize(TRUEHD_BUF_SIZE);

      if (!m_deviceIsRAW && !m_packerMAT)
        m_packerMAT = std::make_unique<CPackerMAT>();
    }

    if (m_deviceIsRAW) // RAW
    {
      m_dataSize = PackTrueHD();
    }
    else // IEC
    {
      if (m_packerMAT->PackTrueHD(m_buffer, m_dataSize))
      {
        m_trueHDBuffer = m_packerMAT->GetOutputFrame();
        m_dataSize = TRUEHD_BUF_SIZE;
      }
      else
        m_dataSize = 0;
    }
  }

  return true;
}

void CDVDAudioCodecPassthrough::PackEAC3()
{
  const unsigned int framesPerBurst = m_format.m_streamInfo.m_repeat;
  if (m_eac3FramesPerBurst != framesPerBurst)
  {
    m_eac3Frames = 0;
    m_eac3FramesPerBurst = framesPerBurst;
    m_eac3SyncFramesLeft = 6;
  }
  if (framesPerBurst <= 1)
    return;

  // ActiveAE accounts for one 1536-sample period per E-AC-3 packet.
  m_format.m_streamInfo.m_repeat = 1;
  // A seek can land inside a converter frame set. Bound the search so an
  // encoder that omits its converter sync flags can still play.
  const bool waitForSync = m_eac3SyncFramesLeft &&
                           !CAEStreamParser::Eac3StartsBurst(m_buffer, m_dataSize) &&
                           --m_eac3SyncFramesLeft;
  if (!waitForSync)
  {
    m_eac3SyncFramesLeft = 0;
    if (m_eac3Frames == 0)
    {
      m_eac3Buffer.clear();
      m_eac3Pts = m_currentPts;
    }
    else if (m_eac3Pts == DVD_NOPTS_VALUE && m_currentPts != DVD_NOPTS_VALUE)
    {
      const double elapsed = m_format.m_streamInfo.GetDuration() * m_eac3Frames / framesPerBurst;
      m_eac3Pts = m_currentPts - DVD_MSEC_TO_TIME(elapsed);
    }

    if (m_eac3Buffer.size() + m_dataSize <= EAC3_BURST_PAYLOAD_SIZE)
    {
      // A single arrow is only meaningful for a uniform burst.
      if (!m_eac3Frames)
        m_eac3Dialnorm = m_format.m_streamInfo.m_dialnorm;
      else if (m_eac3Dialnorm != m_format.m_streamInfo.m_dialnorm)
        m_eac3Dialnorm = {};
      m_eac3Buffer.insert(m_eac3Buffer.end(), m_buffer, m_buffer + m_dataSize);
      if (++m_eac3Frames == framesPerBurst)
      {
        m_eac3Frames = 0;
        m_format.m_streamInfo.m_dialnorm = m_eac3Dialnorm;
        m_currentPts = m_eac3Pts;
        m_dataSize = static_cast<unsigned int>(m_eac3Buffer.size());
        return;
      }
    }
    else
    {
      m_eac3Frames = 0;
      m_eac3SyncFramesLeft = 6;
    }
  }

  m_dataSize = 0;
}

unsigned int CDVDAudioCodecPassthrough::PackTrueHD()
{
  unsigned int dataSize{0};

  if (m_trueHDoffset == 0)
    m_trueHDframes = 0;

  memcpy(m_trueHDBuffer.data() + m_trueHDoffset, m_buffer, m_dataSize);

  m_trueHDoffset += m_dataSize;
  m_trueHDframes++;

  if (m_trueHDframes == 24)
  {
    dataSize = m_trueHDoffset;
    m_trueHDoffset = 0;
    m_trueHDframes = 0;
    return dataSize;
  }

  return 0;
}

void CDVDAudioCodecPassthrough::GetData(DVDAudioFrame &frame)
{
  frame.nb_frames = GetData(frame.data);
  frame.framesOut = 0;

  if (frame.nb_frames == 0)
    return;

#ifdef CB1_HAS_OMNIPHONY
  if (m_collecting.epoch || m_submitted.epoch)
  {
    ++m_monitorSequence;
    m_submitted = std::exchange(m_collecting, {});
  }
#endif
  frame.passthrough = true;
  frame.format = m_format;
  frame.planes = 1;
  frame.bits_per_sample = 8;
  frame.duration = DVD_MSEC_TO_TIME(frame.format.m_streamInfo.GetDuration());
  frame.pts = m_currentPts;
  m_currentPts = DVD_NOPTS_VALUE;
}

int CDVDAudioCodecPassthrough::GetData(uint8_t** dst)
{
  if (!m_dataSize)
  {
    // A demux packet can contain several E-AC-3 frames. Drain its backlog
    // before waiting for another packet to complete a burst.
    unsigned int previousBufferedBytes;
    do
    {
      previousBufferedBytes = m_backlogSize + m_parser.GetBufferSize();
      AddData(DemuxPacket());
    } while (!m_dataSize && m_assembleEac3 &&
             m_backlogSize + m_parser.GetBufferSize() < previousBufferedBytes);
  }

  if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
    *dst = m_trueHDBuffer.data();
  else if (m_format.m_streamInfo.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 &&
           m_eac3FramesPerBurst > 1)
    *dst = m_eac3Buffer.data();
  else
    *dst = m_buffer;

  int bytes = m_dataSize;
  m_dataSize = 0;
  return bytes;
}

#ifdef CB1_HAS_OMNIPHONY
void CDVDAudioCodecPassthrough::SubmitMonitor(double delay)
{
  using namespace KODI::AUDIO::OMNIPHONY;
  if (m_submitted.epoch && m_submitted.epoch == MonitorEpoch() && !m_submitted.units.empty())
    SourceMonitor::Submit(m_submitted.epoch, m_monitorSequence, std::move(m_submitted.units),
                          m_format.m_streamInfo, delay);
}
#endif

void CDVDAudioCodecPassthrough::Reset()
{
#ifdef CB1_HAS_OMNIPHONY
  m_collecting = {};
  m_submitted = {};
#endif
  m_trueHDoffset = 0;
  // A seek starts a new timeline, even if the TrueHD timing counters happen to match.
  if (m_packerMAT)
    m_packerMAT = std::make_unique<CPackerMAT>();

  m_eac3Timestamps.clear();
  m_eac3InputBytes = 0;
  m_eac3FramesPerBurst = 0;
  m_eac3Frames = 0;
  m_dataSize = 0;
  m_bufferSize = 0;
  m_backlogSize = 0;
  m_currentPts = DVD_NOPTS_VALUE;
  m_nextPts = DVD_NOPTS_VALUE;
  m_parser.Reset();
}

int CDVDAudioCodecPassthrough::GetBufferSize()
{
  return (int)m_parser.GetBufferSize();
}
