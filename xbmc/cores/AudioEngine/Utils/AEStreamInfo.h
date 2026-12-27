/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEAudioSourceInfo.h"
#include "AEChannelInfo.h"
#include "AEPackIEC61937.h"
#include <stdint.h>

/* ffmpeg re-defines this, so undef it to squash the warning */
#undef restrict

extern "C" {
#include <libavutil/crc.h>
}

class CAEStreamInfo
{
public:
  double GetDuration() const;
  bool operator==(const CAEStreamInfo& info) const;

  enum DataType
  {
    STREAM_TYPE_NULL,
    STREAM_TYPE_AC3,
    STREAM_TYPE_DTS_512,
    STREAM_TYPE_DTS_1024,
    STREAM_TYPE_DTS_2048,
    STREAM_TYPE_DTSHD,
    STREAM_TYPE_DTSHD_CORE,
    STREAM_TYPE_EAC3,
    STREAM_TYPE_MLP,
    STREAM_TYPE_TRUEHD,
    STREAM_TYPE_DTSHD_MA
  };
  DataType m_type = STREAM_TYPE_NULL;
  unsigned int m_sampleRate;
  unsigned int m_channels;
  bool m_dataIsLE = true;
  unsigned int m_dtsPeriod = 0;
  unsigned int m_repeat = 0;
  unsigned int m_frameSize = 0;
  AE::DialnormReport m_dialnorm; // Per packet, not part of format negotiation.
};

class CAEStreamParser
{
public:

  CAEStreamParser();
  ~CAEStreamParser() = default;

  int AddData(uint8_t *data, unsigned int size, uint8_t **buffer = NULL, unsigned int *bufferSize = 0);

  void ReadBufferedDolbyFrame(uint8_t** buffer, unsigned int* bufferSize);
  static bool Eac3StartsBurst(const uint8_t* frame, unsigned int size);
  void SetDialnorm(bool dolby, bool knownJoc, bool trueHd, bool dts)
  {
    m_dolbyDialnorm = dolby;
    m_knownJoc = knownJoc;
    m_trueHdDialnorm = trueHd;
    m_dtsDialnorm = dts;
  }
  void SetAtmosDialnorm(bool value) { m_atmosDialnorm = value; }
  void SetCoreOnly(bool value) { m_coreOnly = value; }
  /*!
   \brief Only sync on streams of the same family (AC3/E-AC3, DTS, TrueHD) as type.
   STREAM_TYPE_NULL (the default) accepts any family.
   */
  void SetExpectedType(CAEStreamInfo::DataType type)
  {
    m_expectedType = type;
    m_info.m_dialnorm = {};
    m_dolbyJocSeen = false;
  }
  void SetDTSHDMA(bool value) { m_dtsHDMA = value; }
  unsigned int IsValid() const { return m_hasSync; }
  unsigned int GetSampleRate() const { return m_info.m_sampleRate; }
  unsigned int GetChannels() const { return m_info.m_channels; }
  unsigned int GetFrameSize() const { return m_fsize; }
  // unsigned int GetDTSBlocks() const { return m_dtsBlocks; }
  unsigned int GetDTSPeriod() const { return m_info.m_dtsPeriod; }
  unsigned int GetEAC3BlocksDiv() const { return m_info.m_repeat; }
  enum CAEStreamInfo::DataType GetDataType() const { return m_info.m_type; }
  bool IsLittleEndian() const { return m_info.m_dataIsLE; }
  unsigned int GetBufferSize() const { return m_bufferSize; }
  CAEStreamInfo& GetStreamInfo() { return m_info; }
  void Reset();

private:
  uint8_t m_buffer[MAX_IEC61937_PACKET];
  unsigned int m_bufferSize = 0;
  unsigned int m_skipBytes = 0;

  typedef unsigned int (CAEStreamParser::*ParseFunc)(uint8_t *data, unsigned int size);

  CAEStreamInfo m_info;
  bool m_coreOnly = false;
  CAEStreamInfo::DataType m_expectedType = CAEStreamInfo::STREAM_TYPE_NULL;
  unsigned int m_needBytes = 0;
  ParseFunc m_syncFunc;
  bool m_hasSync = false;

  unsigned int m_skipCount = 0;
  unsigned int m_coreSize = 0;         /* core size for dtsHD */
  bool m_dtsHDMA = false; /* stream is dtsHD MA for this parser's lifetime */
  unsigned int m_dtsBlocks = 0;
  unsigned int m_fsize = 0;
  int m_substreams = 0;       /* used for TrueHD  */
  AVCRC m_crcTrueHD[1024];  /* TrueHD crc table */

  bool m_dolbyDialnorm = false;
  bool m_atmosDialnorm = false;
  bool m_knownJoc = false;
  bool m_dolbyJocSeen = false;
  bool m_trueHdDialnorm = false;
  bool m_dtsDialnorm = false;

  void NeutralizeTrueHdDialnorm(uint8_t* data, unsigned int size);
  void GetPacket(uint8_t **buffer, unsigned int *bufferSize);
  unsigned int DetectType(uint8_t *data, unsigned int size);
  bool AllowsAC3() const;
  bool AllowsDTS() const;
  bool AllowsTrueHD() const;
  bool TrySyncAC3(uint8_t* data, unsigned int size, bool resyncing);
  bool CollectEac3Dependents(const uint8_t* data,
                             unsigned int size,
                             unsigned int blocks,
                             unsigned int sampleRate);
  unsigned int SyncAC3(uint8_t *data, unsigned int size);
  unsigned int SyncDTS(uint8_t *data, unsigned int size);
  unsigned int SyncTrueHD(uint8_t *data, unsigned int size);

  static unsigned int GetTrueHDChannels(const uint16_t chanmap);
};

