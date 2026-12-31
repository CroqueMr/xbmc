/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "AEStreamInfo.h"

#include "utils/log.h"

#include <algorithm>
#include <bit>
#include <string.h>

#define DTS_PREAMBLE_14BE 0x1FFFE800
#define DTS_PREAMBLE_14LE 0xFF1F00E8
#define DTS_PREAMBLE_16BE 0x7FFE8001
#define DTS_PREAMBLE_16LE 0xFE7F0180
#define DTS_PREAMBLE_HD 0x64582025
#define DTS_PREAMBLE_XCH 0x5a5a5a5a
#define DTS_PREAMBLE_XXCH 0x47004a03
#define DTS_PREAMBLE_X96K 0x1d95f262
#define DTS_PREAMBLE_XBR 0x655e315e
#define DTS_PREAMBLE_LBR 0x0a801921
#define DTS_PREAMBLE_XLL 0x41a29547
#define DTS_SFREQ_COUNT 16
#define MAX_EAC3_BLOCKS 6
#define UNKNOWN_DTS_EXTENSION 255

static const uint16_t AC3Bitrates[] = {32,  40,  48,  56,  64,  80,  96,  112, 128, 160,
                                       192, 224, 256, 320, 384, 448, 512, 576, 640};
static const uint16_t AC3FSCod[] = {48000, 44100, 32000, 0};
static const uint8_t AC3BlkCod[] = {1, 2, 3, 6};
static const uint8_t AC3Channels[] = {2, 1, 2, 3, 3, 4, 4, 5};
static const uint8_t DTSChannels[] = {1, 2, 2, 2, 2, 3, 3, 4, 4, 5, 6, 6, 6, 7, 8, 8};
static const uint8_t THDChanMap[] = {2, 1, 1, 2, 2, 2, 2, 1, 1, 2, 2, 1, 1};

static const uint32_t DTSSampleRates[DTS_SFREQ_COUNT] = {0,     8000,  16000, 32000, 64000,  128000,
                                                         11025, 22050, 44100, 88200, 176400, 12000,
                                                         24000, 48000, 96000, 192000};

CAEStreamParser::CAEStreamParser() : m_syncFunc(&CAEStreamParser::DetectType)
{
  av_crc_init(m_crcTrueHD, 0, 16, 0x2D, sizeof(m_crcTrueHD));
}

double CAEStreamInfo::GetDuration() const
{
  double duration = 0;
  switch (m_type)
  {
    case STREAM_TYPE_AC3:
      duration = 1536.0 / m_sampleRate;
      break;
    case STREAM_TYPE_EAC3:
      duration = 6144.0 / m_sampleRate / 4;
      break;
    case STREAM_TYPE_TRUEHD:
      int rate;
      if (m_sampleRate == 48000 || m_sampleRate == 96000 || m_sampleRate == 192000)
        rate = 192000;
      else
        rate = 176400;
      duration = 3840.0 / rate;
      break;
    case STREAM_TYPE_DTS_512:
    case STREAM_TYPE_DTSHD_CORE:
    case STREAM_TYPE_DTSHD:
    case STREAM_TYPE_DTSHD_MA:
      duration = 512.0 / m_sampleRate;
      break;
    case STREAM_TYPE_DTS_1024:
      duration = 1024.0 / m_sampleRate;
      break;
    case STREAM_TYPE_DTS_2048:
      duration = 2048.0 / m_sampleRate;
      break;
    default:
      CLog::Log(LOGERROR, "CAEStreamInfo::GetDuration - invalid stream type");
      break;
  }
  return duration * 1000;
}

bool CAEStreamInfo::operator==(const CAEStreamInfo& info) const
{
  if (m_type != info.m_type)
    return false;
  if (m_dataIsLE != info.m_dataIsLE)
    return false;
  if (m_repeat != info.m_repeat)
    return false;
  return true;
}

void CAEStreamParser::Reset()
{
  m_info.m_dialnorm = {};
  m_skipBytes = 0;
  m_bufferSize = 0;
  m_needBytes = 0;
  m_hasSync = false;
}

int CAEStreamParser::AddData(uint8_t* data,
                             unsigned int size,
                             uint8_t** buffer,
                             unsigned int* bufferSize)
{
  if (size == 0)
  {
    if (bufferSize)
      *bufferSize = 0;
    return 0;
  }

  if (m_skipBytes)
  {
    unsigned int canSkip = std::min(size, m_skipBytes);
    unsigned int room = sizeof(m_buffer) - m_bufferSize;
    unsigned int copy = std::min(room, canSkip);

    memcpy(m_buffer + m_bufferSize, data, copy);
    m_bufferSize += copy;
    m_skipBytes -= copy;

    if (m_skipBytes)
    {
      if (bufferSize)
        *bufferSize = 0;
      return copy;
    }

    GetPacket(buffer, bufferSize);
    return copy;
  }
  else
  {
    unsigned int consumed = 0;
    unsigned int offset = 0;
    unsigned int room = sizeof(m_buffer) - m_bufferSize;
    while (true)
    {
      if (!size)
      {
        if (bufferSize)
          *bufferSize = 0;
        return consumed;
      }

      unsigned int copy = std::min(room, size);
      memcpy(m_buffer + m_bufferSize, data, copy);
      m_bufferSize += copy;
      consumed += copy;
      data += copy;
      size -= copy;
      room -= copy;

      if (m_needBytes > m_bufferSize)
        continue;

      m_needBytes = 0;
      offset = (this->*m_syncFunc)(m_buffer, m_bufferSize);

      if (m_hasSync)
        break;
      else
      {
        // lost sync
        m_syncFunc = &CAEStreamParser::DetectType;
        m_info.m_type = CAEStreamInfo::STREAM_TYPE_NULL;
        m_info.m_repeat = 1;

        // if the buffer is full, or the offset < the buffer size
        if (m_bufferSize == sizeof(m_buffer) || offset < m_bufferSize)
        {
          m_bufferSize -= offset;
          room += offset;
          memmove(m_buffer, m_buffer + offset, m_bufferSize);
        }
      }
    }

    // if we got here, we acquired sync on the buffer

    // align the buffer
    if (offset)
    {
      m_bufferSize -= offset;
      memmove(m_buffer, m_buffer + offset, m_bufferSize);
    }

    // bytes to skip until the next packet
    m_skipBytes = std::max(0, (int)m_fsize - (int)m_bufferSize);
    if (m_skipBytes)
    {
      if (bufferSize)
        *bufferSize = 0;
      return consumed;
    }

    if (!m_needBytes)
      GetPacket(buffer, bufferSize);
    else if (bufferSize)
      *bufferSize = 0;

    return consumed;
  }
}

void CAEStreamParser::ReadBufferedDolbyFrame(uint8_t** buffer, unsigned int* bufferSize)
{
  if (m_hasSync && m_syncFunc == &CAEStreamParser::SyncAC3 && !m_skipBytes &&
      m_bufferSize >= 8 && m_bufferSize >= m_needBytes)
  {
    m_needBytes = 0;
    if (TrySyncAC3(m_buffer, m_bufferSize, false) && !m_needBytes && m_fsize &&
        m_fsize <= m_bufferSize)
    {
      GetPacket(buffer, bufferSize);
      return;
    }
  }
  *bufferSize = 0;
}

namespace
{
constexpr unsigned int AC3_CRC_POLYNOMIAL = 0x18005;

unsigned int Ac3FrameSize(unsigned int rateCode, unsigned int sizeCode)
{
  const unsigned int bitrate = AC3Bitrates[sizeCode >> 1];
  return 2 * (rateCode == 1 ? 320 * bitrate / 147 + (sizeCode & 1)
                            : bitrate * (rateCode == 0 ? 2 : 3));
}

class HeaderBits
{
public:
  HeaderBits(const uint8_t* data, unsigned int limit, unsigned int position = 0)
    : m_data(data), m_limit(limit), m_position(position)
  {
  }

  unsigned int Read(unsigned int count)
  {
    if (!Skip(count))
      return 0;

    unsigned int value = 0;
    for (unsigned int bit = m_position - count; bit < m_position; ++bit)
      value = (value << 1) | ((m_data[bit / 8] >> (7 - bit % 8)) & 1);
    return value;
  }

  bool Skip(unsigned int count)
  {
    if (!Valid() || count > m_limit - m_position)
    {
      m_valid = false;
      return false;
    }
    m_position += count;
    return true;
  }

  void SkipOptional(unsigned int count)
  {
    if (Read(1))
      Skip(count);
  }

  unsigned int Position() const { return m_position; }
  bool Valid() const { return m_valid && m_position <= m_limit; }

private:
  const uint8_t* m_data;
  unsigned int m_limit;
  unsigned int m_position;
  bool m_valid = true;
};

void SetHeaderBits(uint8_t* data, unsigned int position, unsigned int count, unsigned int value)
{
  for (unsigned int offset = 0; offset < count; ++offset)
  {
    const unsigned int bit = position + offset;
    const unsigned int mask = 1U << (7 - bit % 8);
    data[bit / 8] = (data[bit / 8] & ~mask) | (((value >> (count - offset - 1)) & 1) * mask);
  }
}

uint16_t SwapCrc(uint16_t crc)
{
  return (crc >> 8) | (crc << 8);
}

// AC-3 CRC1 precedes the data it protects. Multiply the residual by the inverse
// of the distance from CRC1 to the end of the first protected region.
unsigned int MultiplyAc3Crc(unsigned int a, unsigned int b)
{
  unsigned int result = 0;
  while (a)
  {
    if (a & 1)
      result ^= b;
    a >>= 1;
    b <<= 1;
    if (b & (1 << 16))
      b ^= AC3_CRC_POLYNOMIAL;
  }
  return result;
}

unsigned int Ac3CrcInverse(unsigned int bits)
{
  unsigned int result = 1;
  unsigned int power = AC3_CRC_POLYNOMIAL >> 1;
  while (bits)
  {
    if (bits & 1)
      result = MultiplyAc3Crc(result, power);
    power = MultiplyAc3Crc(power, power);
    bits >>= 1;
  }
  return result;
}

// Follow the E-AC-3 BSI fields up to addbsi (ETSI TS 102 366, Annex E).
// Do not rewrite any additional BSI: the absence of the JOC bit does not
// establish that the remaining encoder metadata is safe to modify.
bool ReadEac3BsiWithoutExtensions(HeaderBits& bits,
                                  unsigned int mode,
                                  bool lfe,
                                  unsigned int rateCode,
                                  unsigned int blocks,
                                  unsigned int streamType,
                                  bool* startsBurst = nullptr,
                                  bool* joc = nullptr)
{
  if (streamType == 1)
    bits.SkipOptional(16); // chanmape and chanmap
  if (bits.Read(1)) // mixmdate
  {
    if (mode > 2)
      bits.Skip(2 + ((mode & 1) ? 6 : 0) + ((mode & 4) ? 6 : 0));
    if (lfe)
      bits.SkipOptional(5);
    if (streamType == 0)
    {
      bits.SkipOptional(6); // program scale
      if (!mode)
        bits.SkipOptional(6);
      bits.SkipOptional(6); // external program scale
      switch (bits.Read(2))
      {
        case 1:
          bits.Skip(5);
          break;
        case 2:
          bits.Skip(12);
          break;
        case 3:
          bits.Skip((bits.Read(5) + 2) * 8);
          break;
      }
      if (mode < 2)
      {
        bits.SkipOptional(14);
        if (!mode)
          bits.SkipOptional(14);
      }
      if (bits.Read(1))
      {
        for (unsigned int i = 0; i < blocks; ++i)
        {
          if (blocks == 1 || bits.Read(1))
            bits.Skip(5);
        }
      }
    }
  }
  if (bits.Read(1)) // infomdate
  {
    bits.Skip(5 + (mode == 2 ? 4 : 0) + (mode >= 6 ? 2 : 0));
    bits.SkipOptional(8);
    if (!mode)
      bits.SkipOptional(8);
    if (rateCode != 3)
      bits.Skip(1);
  }
  const bool converterSync = blocks == 6 || (streamType != 1 && bits.Read(1));
  if (streamType == 2 && converterSync)
    bits.Skip(6); // frmsizecod
  const bool additionalBsi = bits.Read(1);
  if (startsBurst)
    *startsBurst = bits.Valid() && converterSync;
  if (additionalBsi && joc)
  {
    const unsigned int bytes = bits.Read(6) + 1;
    const unsigned int flags = bits.Read(8);
    bits.Skip((bytes - 1) * 8);
    *joc = bits.Valid() && bytes > 1 && (flags & 1);
  }
  return bits.Valid() && !additionalBsi;
}

bool Eac3HasJoc(const uint8_t* data, unsigned int size)
{
  for (unsigned int offset = 0; size - offset >= 8;)
  {
    const uint8_t* frame = data + offset;
    const unsigned int bsid = frame[5] >> 3;
    if (frame[0] != 0x0b || frame[1] != 0x77 || bsid > 16)
      return false;
    if (bsid <= 10 && ((frame[4] >> 6) == 3 || (frame[4] & 63) > 37))
      return false;
    const unsigned int bytes = bsid > 10 ?
        2 * ((((frame[2] & 7) << 8) | frame[3]) + 1) :
        Ac3FrameSize(frame[4] >> 6, frame[4] & 63);
    if (bytes < 8 || bytes > size - offset)
      return false;
    offset += bytes;
    if (bsid <= 10)
      continue;

    const unsigned int streamType = frame[2] >> 6;
    const unsigned int rateCode = frame[4] >> 6;
    const unsigned int code = (frame[4] >> 4) & 3;
    if (streamType == 3 || (rateCode == 3 && code == 3))
      return false;
    const unsigned int mode = (frame[4] >> 1) & 7;
    const unsigned int blocks = rateCode == 3 ? 6 : AC3BlkCod[code];
    HeaderBits bits(frame, (bytes - 2) * 8, 45);
    bits.Skip(5); // dialnorm
    bits.SkipOptional(8);
    if (!mode)
    {
      bits.Skip(5);
      bits.SkipOptional(8);
    }
    bool joc = false;
    ReadEac3BsiWithoutExtensions(bits, mode, (frame[4] & 1) != 0, rateCode, blocks,
                                 streamType, nullptr, &joc);
    if (joc && av_crc(av_crc_get_table(AV_CRC_16_ANSI), 0, frame + 2, bytes - 2) == 0)
      return true;
  }
  return false;
}

bool NeutralizeDolbyFrame(uint8_t* frame,
                          unsigned int size,
                          const uint8_t* primary,
                          bool joc,
                          AE::DialnormReport& report)
{
  if (size < 12 || frame[0] != 0x0b || frame[1] != 0x77)
    return false;

  const unsigned int bsid = frame[5] >> 3;
  if (bsid > 16)
    return false;

  const bool dependent = frame != primary;
  const bool enhanced = bsid > 10;
  if (!enhanced)
  {
    const unsigned int rateCode = frame[4] >> 6;
    const unsigned int sizeCode = frame[4] & 63;
    if (dependent || rateCode == 3 || sizeCode > 37 || Ac3FrameSize(rateCode, sizeCode) != size)
      return false;
  }

  const unsigned int mode = enhanced ? (frame[4] >> 1) & 7 : frame[6] >> 5;
  unsigned int first = 45;
  if (!enhanced)
    first = 52 + ((mode & 1) && mode != 1 ? 2 : 0) + (mode & 4 ? 2 : 0) +
            (mode == 2 ? 2 : 0);

  HeaderBits bits(frame, (size - 2) * 8, first);
  const unsigned int firstValue = bits.Read(5);
  bits.SkipOptional(8); // compre and compr
  if (!enhanced)
  {
    bits.SkipOptional(8); // langcode and langcod
    bits.SkipOptional(7); // audprodie, mixlevel and roomtyp
  }
  const unsigned int second = bits.Position();
  const unsigned int secondValue = mode ? 31 : bits.Read(5);
  if (!mode && enhanced)
    bits.SkipOptional(8);
  if (!bits.Valid())
    return false;

  const AVCRC* crcContext = av_crc_get_table(AV_CRC_16_ANSI);
  if (av_crc(crcContext, 0, frame + 2, size - 2) != 0)
    return false;

  // Only the independent programme supplies the displayed value.
  if (!dependent)
  {
    report.field = AE::DialnormReport::Field::DOLBY;
    report.level = firstValue ? static_cast<uint8_t>(firstValue) : 31;
    if (!mode && !joc)
      report.second = secondValue ? static_cast<uint8_t>(secondValue) : 31;
  }

  if (enhanced)
  {
    const unsigned int streamType = frame[2] >> 6;
    const unsigned int substream = (frame[2] >> 3) & 7;
    const unsigned int rateCode = frame[4] >> 6;
    const unsigned int code = (frame[4] >> 4) & 3;
    if (streamType == 3 || (streamType == 1) != dependent || (!dependent && substream) ||
        (rateCode == 3 && code == 3))
      return false;
    const unsigned int blocks = rateCode == 3 ? 6 : AC3BlkCod[code];
    if (!joc)
    {
      HeaderBits channelMap = bits;
      if (!ReadEac3BsiWithoutExtensions(bits, mode, (frame[4] & 1) != 0, rateCode,
                                       blocks, streamType))
        return false;

      // Skip fields and auxiliary data can carry protected EMDF even without JOC.
      // Recalculating CRC2 cannot repair protection that covers the original dialnorm.
      if (!bits.Skip(blocks == 6 ? 10 : 8) || (frame[size - 3] & 0x02)) // auxdatae
        return false;
      const bool skipFields = bits.Read(1);
      if (!bits.Valid())
        return false;
      if (skipFields)
      {
        // A single Blu-ray surround extension may carry programme loudness
        // in audio blocks. Leave those blocks intact and update only the BSI.
        const bool ac3FiveOne = dependent && (primary[5] >> 3) <= 10 &&
                                 (primary[6] >> 5) == 7 && (primary[6] & 1);
        const bool onlyDependent = substream == 0 && (frame[6] & 0x20);
        constexpr unsigned int sideAndRear = 0x1a00; // Ls, Rs, Lrs, Rrs
        if (!ac3FiveOne || !onlyDependent || AC3Channels[mode] != 4 || (frame[4] & 1) ||
            !channelMap.Read(1) || channelMap.Read(16) != sideAndRear)
          return false;
      }
    }
  }

  // For explicitly enabled DD+ Atmos, follow Pannal's independent-substream
  // approach. Leave dependent object-audio data and its dialnorm intact.
  if ((joc && dependent) || (firstValue == 31 && (joc || secondValue == 31)))
    return true;

  SetHeaderBits(frame, first, 5, 31);
  if (!mode && !joc)
    SetHeaderBits(frame, second, 5, 31);

  // E-AC-3 protects everything after the sync word. AC-3 splits the frame at 5/8.
  unsigned int crc2Start = 2;
  if (!enhanced)
  {
    crc2Start = ((size >> 2) + (size >> 4)) << 1;
    const uint16_t crc1 = MultiplyAc3Crc(
        Ac3CrcInverse(crc2Start * 8 - 16),
        SwapCrc(av_crc(crcContext, 0, frame + 4, crc2Start - 4)));
    frame[2] = crc1 >> 8;
    frame[3] = crc1 & 0xff;
  }
  uint16_t crc2 = SwapCrc(av_crc(crcContext, 0, frame + crc2Start, size - crc2Start - 2));
  if (crc2 == 0x0b77)
  {
    frame[size - 3] ^= 1;
    crc2 ^= 0x8005;
  }
  frame[size - 2] = crc2 >> 8;
  frame[size - 1] = crc2 & 0xff;
  if (!dependent)
    report.applied = report.level != 31 || (report.second && report.second != 31);
  return true;
}

void NeutralizeDolbyDialnorm(uint8_t* packet,
                             const uint8_t* original,
                             unsigned int size,
                             bool joc,
                             AE::DialnormReport& report)
{
  if (size < 12)
    return;

  unsigned int offset = 0;
  if ((packet[5] >> 3) <= 10)
  {
    // On Blu-ray the AC-3 core can be followed by E-AC-3 channel extensions.
    // Its two CRCs cover only the core, not the entire programme.
    const unsigned int rateCode = packet[4] >> 6;
    const unsigned int sizeCode = packet[4] & 63;
    if (joc || rateCode == 3 || sizeCode > 37)
      return;
    offset = Ac3FrameSize(rateCode, sizeCode);
    if (offset > size || !NeutralizeDolbyFrame(packet, offset, packet, false, report))
      return;
  }

  // CollectEac3Dependents has checked IDs and timing. Keep the whole programme
  // intact if any substream is incomplete, protected or corrupt.
  while (size - offset >= 12)
  {
    uint8_t* frame = packet + offset;
    const unsigned int bytes = 2 * ((((frame[2] & 7) << 8) | frame[3]) + 1);
    const bool finalDependent = (frame[6] & 0x20) != 0; // compre, ETSI TS 102 366 E.2.8.5
    if (bytes > size - offset || (offset && finalDependent != (bytes == size - offset)) ||
        !NeutralizeDolbyFrame(frame, bytes, packet, joc, report))
      break;
    offset += bytes;
  }
  if (offset && offset != size)
  {
    memcpy(packet, original, offset);
    report.applied = false;
  }
}

uint16_t DtsHeaderCrc(const uint8_t* data, unsigned int length)
{
  uint16_t crc = 0xffff;
  for (unsigned int i = 0; i < length; ++i)
  {
    crc ^= static_cast<uint16_t>(data[i]) << 8;
    for (unsigned int bit = 0; bit < 8; ++bit)
      crc = (crc << 1) ^ (crc & 0x8000 ? 0x1021 : 0);
  }
  return crc;
}

void NeutralizeDtsExtension(uint8_t* data, unsigned int size, AE::DialnormReport& report)
{
  HeaderBits prefix(data, size * 8);
  if (prefix.Read(32) != DTS_PREAMBLE_HD)
    return;
  prefix.Skip(8);
  const unsigned int index = prefix.Read(2);
  const bool wide = prefix.Read(1);
  const unsigned int frameSizeBits = wide ? 20 : 16;
  const unsigned int headerSize = prefix.Read(wide ? 12 : 8) + 1;
  const unsigned int frameSize = prefix.Read(frameSizeBits) + 1;
  if (!prefix.Valid() || headerSize < 7 || headerSize > frameSize || frameSize != size ||
      DtsHeaderCrc(data + 5, headerSize - 5) != 0)
    return;

  HeaderBits bits(data, (headerSize - 2) * 8, prefix.Position());
  const bool staticFields = bits.Read(1);
  if (staticFields)
  {
    bits.Skip(5); // reference clock and frame duration
    bits.SkipOptional(36); // timestamp
    if (bits.Read(3) != 0 || bits.Read(3) != 0)
      return; // one presentation and one asset
    const unsigned int mask = bits.Read(index + 1);
    bits.Skip(std::popcount(mask) * 8);
    if (bits.Read(1))
      return; // mixing metadata
  }
  bits.Skip(frameSizeBits); // asset size
  const unsigned int descriptorStart = bits.Position();
  const unsigned int descriptorSize = bits.Read(9) + 1;
  const unsigned int descriptorEnd = descriptorStart + descriptorSize * 8;
  if (descriptorEnd > (headerSize - 2) * 8)
    return;
  HeaderBits asset(data, descriptorEnd, bits.Position());
  asset.Skip(3); // asset index
  if (staticFields)
  {
    asset.SkipOptional(4); // type
    asset.SkipOptional(24); // language
    if (asset.Read(1))
      asset.Skip((asset.Read(10) + 1) * 8); // text
    asset.Skip(9); // bit depth and maximum sample rate
    const unsigned int channels = asset.Read(8) + 1;
    if (asset.Read(1)) // one-to-one channels to speakers
    {
      asset.Skip((channels > 2 ? 1 : 0) + (channels > 6 ? 1 : 0));
      if (asset.Read(1))
        asset.Skip((asset.Read(2) + 1) * 4); // speaker activity mask
      if (asset.Read(3))
        return; // speaker remapping
    }
    else
      asset.Skip(3); // representation type
  }
  asset.SkipOptional(8); // DRC
  if (!asset.Read(1))
    return;
  const unsigned int dialnorm = asset.Position();
  const unsigned int level = asset.Read(5);
  if (!asset.Valid())
    return;
  report = {AE::DialnormReport::Field::DTS_HD, static_cast<uint8_t>(level), 0, level != 0};
  if (!level)
    return;
  SetHeaderBits(data, dialnorm, 5, 0);
  const uint16_t crc = DtsHeaderCrc(data + 5, headerSize - 7);
  data[headerSize - 2] = crc >> 8;
  data[headerSize - 1] = crc & 0xff;
}

void NeutralizeDtsDialnorm(uint8_t* data, unsigned int size, AE::DialnormReport& report)
{
  if (size < 16)
    return;
  HeaderBits bits(data, size * 8);
  if (bits.Read(32) != DTS_PREAMBLE_16BE)
    return;
  bits.Skip(6);
  const bool crcPresent = bits.Read(1);
  bits.Skip(7);
  const unsigned int coreSize = bits.Read(14) + 1;
  if (coreSize < 16 || coreSize > size)
    return;

  // The core DNG can be changed only when the core header has no CRC.
  if (!crcPresent)
  {
    bits.Skip(15 + 5 + 8 + 1);
    const unsigned int versionPosition = bits.Position();
    const unsigned int version = bits.Read(4);
    bits.Skip(2 + 3 + 1 + 1);
    // ETSI TS 102 114: version 6 adds 16 dB attenuation even when DIALNORM is zero.
    if (version == 6)
      SetHeaderBits(data, versionPosition, 4, 7);
    if (version == 6 || version == 7)
    {
      const auto position = bits.Position();
      const uint8_t level = bits.Read(4) + (version == 6 ? 16 : 0);
      SetHeaderBits(data, position, 4, 0);
      report = {AE::DialnormReport::Field::DTS_CORE, level, 0, level != 0};
    }
  }
  if (coreSize < size)
    NeutralizeDtsExtension(data + coreSize, size - coreSize, report);
}
} // namespace

bool CAEStreamParser::Eac3StartsBurst(const uint8_t* frame, unsigned int size)
{
  if (size < 8 || frame[0] != 0x0b || frame[1] != 0x77 || (frame[5] >> 3) <= 10)
    return false;

  const unsigned int streamType = frame[2] >> 6;
  const unsigned int substream = (frame[2] >> 3) & 7;
  const unsigned int frameSize = 2 * ((((frame[2] & 7) << 8) | frame[3]) + 1);
  if ((streamType != 0 && streamType != 2) || substream || frameSize < 8 || frameSize > size)
    return false;

  const unsigned int rateCode = frame[4] >> 6;
  const unsigned int code = (frame[4] >> 4) & 3;
  const unsigned int blocks = rateCode == 3 ? 6 : AC3BlkCod[code];
  const unsigned int mode = (frame[4] >> 1) & 7;
  HeaderBits bits(frame, (frameSize - 2) * 8, 45);
  bits.Skip(5); // dialnorm
  bits.SkipOptional(8);
  if (!mode)
  {
    bits.Skip(5);
    bits.SkipOptional(8);
  }
  bool startsBurst = false;
  ReadEac3BsiWithoutExtensions(bits, mode, (frame[4] & 1) != 0, rateCode, blocks, streamType, &startsBurst);
  return startsBurst;
}

void CAEStreamParser::NeutralizeTrueHdDialnorm(uint8_t* data, unsigned int size)
{
  // A major sync describes the following minor units as well.
  if (size < 8 || data[4] != 0xf8 || data[5] != 0x72 || data[6] != 0x6f || data[7] != 0xba)
    return;
  auto& report = m_info.m_dialnorm;
  report = {};
  if (size < 36 || !(data[21] & 0x80) || !(data[29] & 1) || !(data[30] >> 4))
    return;

  const unsigned int majorEnd = 34 + 2 * (data[30] >> 4);
  if (majorEnd > size || (((data[0] & 15U) << 8) | data[1]) * 2 != size)
    return;

  const auto majorCrc = [this, data, majorEnd]()
  {
    return av_crc(m_crcTrueHD, 0, data + 4, majorEnd - 8) ^
           ((data[majorEnd - 3] << 8) | data[majorEnd - 4]);
  };
  if (majorCrc() != static_cast<unsigned int>((data[majorEnd - 1] << 8) | data[majorEnd - 2]))
    return;

  const uint8_t level = ((data[30] & 15) << 1) | (data[31] >> 7);
  report.field = AE::DialnormReport::Field::DOLBY;
  report.level = level ? level : 31;

  // Evolution data can authenticate the major header beyond its CRC.
  if ((data[14] & 0x10) || level == 31)
    return;

  data[30] |= 15;
  data[31] |= 0x80;
  const uint16_t crc = majorCrc();
  data[majorEnd - 2] = crc & 0xff;
  data[majorEnd - 1] = crc >> 8;
  report.applied = report.level != 31;
}

void CAEStreamParser::GetPacket(uint8_t** buffer, unsigned int* bufferSize)
{
  // if the caller wants the packet
  if (buffer)
  {
    // if it is dtsHD and we only want the core, just fetch that
    unsigned int size = m_fsize;
    if (m_info.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_CORE)
      size = m_coreSize;

    // make sure the buffer is allocated and big enough
    if (!*buffer || !bufferSize || *bufferSize < size)
    {
      delete[] * buffer;
      *buffer = new uint8_t[size];
    }

    // copy the data into the buffer and update the size
    memcpy(*buffer, m_buffer, size);
    if (!m_dolbyJocSeen && m_info.m_type == CAEStreamInfo::STREAM_TYPE_EAC3)
      m_dolbyJocSeen = m_knownJoc || Eac3HasJoc(m_buffer, size);
    const bool joc = m_knownJoc || m_dolbyJocSeen;
    if (m_info.m_type != CAEStreamInfo::STREAM_TYPE_TRUEHD || !m_trueHdDialnorm)
      m_info.m_dialnorm = {};
    if ((joc ? m_atmosDialnorm : m_dolbyDialnorm) &&
        (m_info.m_type == CAEStreamInfo::STREAM_TYPE_AC3 ||
         m_info.m_type == CAEStreamInfo::STREAM_TYPE_EAC3))
      NeutralizeDolbyDialnorm(*buffer, m_buffer, size, joc, m_info.m_dialnorm);
    else if (m_trueHdDialnorm && m_info.m_type == CAEStreamInfo::STREAM_TYPE_TRUEHD)
      NeutralizeTrueHdDialnorm(*buffer, size);
    else if (m_dtsDialnorm && m_info.m_type >= CAEStreamInfo::STREAM_TYPE_DTS_512 &&
             (m_info.m_type <= CAEStreamInfo::STREAM_TYPE_DTSHD_CORE ||
              m_info.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD_MA))
      NeutralizeDtsDialnorm(*buffer, size, m_info.m_dialnorm);
    if (bufferSize)
      *bufferSize = size;
  }

  // remove the parsed data from the buffer
  m_bufferSize -= m_fsize;
  memmove(m_buffer, m_buffer + m_fsize, m_bufferSize);
  m_fsize = 0;
  m_coreSize = 0;
}

bool CAEStreamParser::AllowsAC3() const
{
  return m_expectedType == CAEStreamInfo::STREAM_TYPE_NULL ||
         m_expectedType == CAEStreamInfo::STREAM_TYPE_AC3 ||
         m_expectedType == CAEStreamInfo::STREAM_TYPE_EAC3;
}

bool CAEStreamParser::AllowsTrueHD() const
{
  return m_expectedType == CAEStreamInfo::STREAM_TYPE_NULL ||
         m_expectedType == CAEStreamInfo::STREAM_TYPE_TRUEHD;
}

bool CAEStreamParser::AllowsDTS() const
{
  // Every type outside the AC3 and TrueHD families is a DTS variant.
  return m_expectedType == CAEStreamInfo::STREAM_TYPE_NULL || (!AllowsAC3() && !AllowsTrueHD());
}

// SYNC FUNCTIONS

// This function looks for sync words across the types in parallel, and only does an exhaustive
// test if it finds a syncword. Once sync has been established, the relevant sync function sets
// m_syncFunc to itself. This function will only be called again if total sync is lost, which
// allows it to switch stream types on the fly much like a real receiver does. With an expected
// type set (see SetExpectedType), it only switches between types of that family.
unsigned int CAEStreamParser::DetectType(uint8_t* data, unsigned int size)
{
  unsigned int skipped = 0;
  unsigned int possible = 0;

  while (size > 8)
  {
    // if it could be DTS
    unsigned int header = data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3];
    if (AllowsDTS() && (header == DTS_PREAMBLE_14LE || header == DTS_PREAMBLE_14BE ||
                        header == DTS_PREAMBLE_16LE || header == DTS_PREAMBLE_16BE))
    {
      unsigned int skip = SyncDTS(data, size);
      if (m_hasSync || m_needBytes)
        return skipped + skip;
      else
        possible = skipped;
    }

    // if it could be AC3
    if (AllowsAC3() && data[0] == 0x0b && data[1] == 0x77)
    {
      unsigned int skip = SyncAC3(data, size);
      if (m_hasSync || m_needBytes)
        return skipped + skip;
      else
        possible = skipped;
    }

    // if it could be TrueHD
    if (AllowsTrueHD() && data[4] == 0xf8 && data[5] == 0x72 && data[6] == 0x6f && data[7] == 0xba)
    {
      unsigned int skip = SyncTrueHD(data, size);
      if (m_hasSync || m_needBytes)
        return skipped + skip;
      else
        possible = skipped;
    }

    // move along one byte
    --size;
    ++skipped;
    ++data;
  }

  return possible ? possible : skipped;
}

bool CAEStreamParser::CollectEac3Dependents(const uint8_t* data,
                                             unsigned int size,
                                             unsigned int blocks,
                                             unsigned int sampleRate)
{
  unsigned int bytes = m_fsize;
  for (unsigned int id = 0; id < 8; ++id)
  {
    if (size < bytes + 8)
    {
      m_needBytes = bytes + 8;
      m_fsize = 0;
      return false;
    }

    const uint8_t* frame = data + bytes;
    const unsigned int bsid = frame[5] >> 3;
    if (frame[0] != 0x0b || frame[1] != 0x77 || bsid <= 10 || bsid > 16 ||
        frame[2] >> 3 != (8u | id))
      break;
    const unsigned int rateCode = frame[4] >> 6;
    const unsigned int code = (frame[4] >> 4) & 3;
    if (rateCode == 3 && code == 3)
      break;
    const unsigned int rate = rateCode == 3 ? AC3FSCod[code] >> 1 : AC3FSCod[rateCode];
    const unsigned int dependentBlocks = rateCode == 3 ? 6 : AC3BlkCod[code];
    if (rate != sampleRate || dependentBlocks != blocks)
      break;

    const unsigned int dependentBytes = 2 * ((((frame[2] & 7) << 8) | frame[3]) + 1);
    if (dependentBytes < 8)
      break;
    bytes += dependentBytes;
    if (size < bytes)
    {
      m_needBytes = bytes;
      m_fsize = 0;
      return false;
    }
    // ETSI TS 102 366 E.2.8.5 marks the final dependent with compre.
    if (frame[6] & 0x20)
      break;
  }
  m_fsize = bytes;
  return true;
}

bool CAEStreamParser::TrySyncAC3(uint8_t* data, unsigned int size, bool resyncing)
{
  if (size < 8)
    return false;

  // look for an ac3 sync word
  if (data[0] != 0x0b || data[1] != 0x77)
    return false;

  uint8_t bsid = data[5] >> 3;
  uint8_t acmod = data[6] >> 5;
  uint8_t lfeon;

  int8_t pos = 4;
  if ((acmod & 0x1) && (acmod != 0x1))
    pos -= 2;
  if (acmod & 0x4)
    pos -= 2;
  if (acmod == 0x2)
    pos -= 2;
  if (pos < 0)
    lfeon = (data[7] & 0x64) ? 1 : 0;
  else
    lfeon = ((data[6] >> pos) & 0x1) ? 1 : 0;

  if (bsid > 0x11 || acmod > 7)
    return false;

  if (bsid <= 10)
  {
    // Normal AC-3

    uint8_t fscod = data[4] >> 6;
    uint8_t frmsizecod = data[4] & 0x3F;
    if (fscod == 3 || frmsizecod > 37)
      return false;

    // get the details we need to check crc1 and framesize
    const unsigned int framesize = Ac3FrameSize(fscod, frmsizecod) / 2;

    m_fsize = framesize << 1;
    m_info.m_sampleRate = AC3FSCod[fscod];

    // dont do extensive testing if we have not lost sync
    if (m_info.m_type == CAEStreamInfo::STREAM_TYPE_AC3 && !resyncing &&
        m_expectedType != CAEStreamInfo::STREAM_TYPE_EAC3)
      return true;

    // A six-block AC-3 core can carry E-AC-3 dependent substreams.
    const unsigned int primaryBytes = m_fsize;
    const unsigned int coreRate = m_info.m_sampleRate >> (bsid > 8 ? bsid - 8 : 0);
    if (!CollectEac3Dependents(data, size, 6, coreRate))
      return true;
    if (m_fsize > primaryBytes)
    {
      m_hasSync = true;
      m_syncFunc = &CAEStreamParser::SyncAC3;
      m_info.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;
      m_info.m_sampleRate = coreRate;
      m_info.m_channels = AC3Channels[acmod] + lfeon;
      m_info.m_frameSize = m_fsize;
      m_info.m_repeat = 1;
      return true;
    }
    m_info.m_frameSize = 0;

    unsigned int crc_size;
    // if we have enough data, validate the entire packet, else try to validate crc2 (5/8 of the packet)
    if (framesize <= size)
      crc_size = framesize - 1;
    else
      crc_size = (framesize >> 1) + (framesize >> 3) - 1;

    if (crc_size <= size)
      if (av_crc(av_crc_get_table(AV_CRC_16_ANSI), 0, &data[2], crc_size * 2))
        return false;

    // if we get here, we can sync
    m_hasSync = true;
    m_info.m_channels = AC3Channels[acmod] + lfeon;
    m_syncFunc = &CAEStreamParser::SyncAC3;
    m_info.m_type = CAEStreamInfo::STREAM_TYPE_AC3;
    m_info.m_frameSize += m_fsize;
    m_info.m_repeat = 1;

    CLog::Log(LOGINFO, "CAEStreamParser::TrySyncAC3 - AC3 stream detected ({} channels, {}Hz)",
              m_info.m_channels, m_info.m_sampleRate);
    return true;
  }
  else
  {
    // Enhanced AC-3
    uint8_t strmtyp = data[2] >> 6;
    if (strmtyp == 1 || strmtyp == 3)
      return false;

    unsigned int framesize = (((data[2] & 0x7) << 8) | data[3]) + 1;
    uint8_t fscod = (data[4] >> 6) & 0x3;
    uint8_t cod = (data[4] >> 4) & 0x3;
    uint8_t acmod = (data[4] >> 1) & 0x7;
    uint8_t lfeon = data[4] & 0x1;
    uint8_t blocks;

    if (fscod == 0x3)
    {
      if (cod == 0x3)
        return false;

      blocks = 6;
      m_info.m_sampleRate = AC3FSCod[cod] >> 1;
    }
    else
    {
      blocks = AC3BlkCod[cod];
      m_info.m_sampleRate = AC3FSCod[fscod];
    }

    m_fsize = framesize << 1;
    m_info.m_repeat = MAX_EAC3_BLOCKS / blocks;

    if (!CollectEac3Dependents(data, size, blocks, m_info.m_sampleRate))
      return true;

    m_info.m_frameSize = m_fsize;
    if (m_info.m_type == CAEStreamInfo::STREAM_TYPE_EAC3 && m_hasSync && !resyncing)
      return true;

    // if we get here, we can sync
    m_hasSync = true;
    m_info.m_channels = AC3Channels[acmod] + lfeon;
    m_syncFunc = &CAEStreamParser::SyncAC3;
    m_info.m_type = CAEStreamInfo::STREAM_TYPE_EAC3;

    CLog::Log(LOGINFO, "CAEStreamParser::TrySyncAC3 - E-AC3 stream detected ({} channels, {}Hz)",
              m_info.m_channels, m_info.m_sampleRate);
    return true;
  }
}

unsigned int CAEStreamParser::SyncAC3(uint8_t* data, unsigned int size)
{
  unsigned int skip = 0;

  for (; size - skip > 7; ++skip, ++data)
  {
    bool resyncing = (skip != 0);
    if (TrySyncAC3(data, size - skip, resyncing))
      return skip;
  }

  // if we get here, the entire packet is invalid and we have lost sync
  CLog::Log(LOGINFO, "CAEStreamParser::SyncAC3 - AC3 sync lost");
  m_hasSync = false;
  return skip;
}

unsigned int CAEStreamParser::SyncDTS(uint8_t* data, unsigned int size)
{
  if (size < 13)
  {
    if (m_needBytes < 13)
      m_needBytes = 14;
    return 0;
  }

  unsigned int skip = 0;
  for (; size - skip > 13; ++skip, ++data)
  {
    unsigned int header = data[0] << 24 | data[1] << 16 | data[2] << 8 | data[3];
    unsigned int hd_sync = 0;
    unsigned int dtsBlocks;
    unsigned int amode;
    unsigned int sfreq;
    unsigned int target_rate;
    unsigned int extension = 0;
    unsigned int ext_type = UNKNOWN_DTS_EXTENSION;
    unsigned int lfe;
    int bits;

    switch (header)
    {
      // 14bit BE
      case DTS_PREAMBLE_14BE:
        if (data[4] != 0x07 || (data[5] & 0xf0) != 0xf0)
          continue;
        dtsBlocks = (((data[5] & 0x7) << 4) | ((data[6] & 0x3C) >> 2)) + 1;
        m_fsize = (((((data[6] & 0x3) << 8) | data[7]) << 4) | ((data[8] & 0x3C) >> 2)) + 1;
        amode = ((data[8] & 0x3) << 4) | ((data[9] & 0xF0) >> 4);
        target_rate = ((data[10] & 0x3e) >> 1);
        extension = ((data[11] & 0x1));
        ext_type = ((data[11] & 0xe) >> 1);
        sfreq = data[9] & 0xF;
        lfe = (data[12] & 0x18) >> 3;
        m_info.m_dataIsLE = false;
        bits = 14;
        break;

      // 14bit LE
      case DTS_PREAMBLE_14LE:
        if (data[5] != 0x07 || (data[4] & 0xf0) != 0xf0)
          continue;
        dtsBlocks = (((data[4] & 0x7) << 4) | ((data[7] & 0x3C) >> 2)) + 1;
        m_fsize = (((((data[7] & 0x3) << 8) | data[6]) << 4) | ((data[9] & 0x3C) >> 2)) + 1;
        amode = ((data[9] & 0x3) << 4) | ((data[8] & 0xF0) >> 4);
        target_rate = ((data[11] & 0x3e) >> 1);
        extension = ((data[10] & 0x1));
        ext_type = ((data[10] & 0xe) >> 1);
        sfreq = data[8] & 0xF;
        lfe = (data[13] & 0x18) >> 3;
        m_info.m_dataIsLE = true;
        bits = 14;
        break;

      // 16bit BE
      case DTS_PREAMBLE_16BE:
        dtsBlocks = (((data[4] & 0x1) << 7) | ((data[5] & 0xFC) >> 2)) + 1;
        m_fsize = (((((data[5] & 0x3) << 8) | data[6]) << 4) | ((data[7] & 0xF0) >> 4)) + 1;
        amode = ((data[7] & 0x0F) << 2) | ((data[8] & 0xC0) >> 6);
        sfreq = (data[8] & 0x3C) >> 2;
        target_rate = ((data[8] & 0x03) << 3) | ((data[9] & 0xe0) >> 5);
        extension = (data[10] & 0x10) >> 4;
        ext_type = (data[10] & 0xe0) >> 5;
        lfe = (data[10] >> 1) & 0x3;
        m_info.m_dataIsLE = false;
        bits = 16;
        break;

      // 16bit LE
      case DTS_PREAMBLE_16LE:
        dtsBlocks = (((data[5] & 0x1) << 7) | ((data[4] & 0xFC) >> 2)) + 1;
        m_fsize = (((((data[4] & 0x3) << 8) | data[7]) << 4) | ((data[6] & 0xF0) >> 4)) + 1;
        amode = ((data[6] & 0x0F) << 2) | ((data[9] & 0xC0) >> 6);
        sfreq = (data[9] & 0x3C) >> 2;
        target_rate = ((data[9] & 0x03) << 3) | ((data[8] & 0xe0) >> 5);
        extension = (data[11] & 0x10) >> 4;
        ext_type = (data[11] & 0xe0) >> 5;
        lfe = (data[11] >> 1) & 0x3;
        m_info.m_dataIsLE = true;
        bits = 16;
        break;

      default:
        continue;
    }

    if (sfreq == 0 || sfreq >= DTS_SFREQ_COUNT)
      continue;

    // make sure the framesize is sane
    if (m_fsize < 96 || m_fsize > 16384)
      continue;

    CAEStreamInfo::DataType dataType{CAEStreamInfo::STREAM_TYPE_NULL};
    switch (dtsBlocks << 5)
    {
      case 512:
        dataType = CAEStreamInfo::STREAM_TYPE_DTS_512;
        break;
      case 1024:
        dataType = CAEStreamInfo::STREAM_TYPE_DTS_1024;
        break;
      case 2048:
        dataType = CAEStreamInfo::STREAM_TYPE_DTS_2048;
        break;
    }

    if (dataType == CAEStreamInfo::STREAM_TYPE_NULL)
      continue;

    // adjust the fsize for 14 bit streams
    if (bits == 14)
      m_fsize = m_fsize / 14 * 16;

    // we need enough data to check for DTS-HD
    if (size - skip < m_fsize + 10)
    {
      // we can assume DTS sync at this point
      m_syncFunc = &CAEStreamParser::SyncDTS;
      m_needBytes = m_fsize + 10;
      m_fsize = 0;

      return skip;
    }

    // look for DTS-HD
    hd_sync = (data[m_fsize] << 24) | (data[m_fsize + 1] << 16) | (data[m_fsize + 2] << 8) |
              data[m_fsize + 3];
    if (hd_sync == DTS_PREAMBLE_HD)
    {
      int hd_size;
      bool blownup = (data[m_fsize + 5] & 0x20) != 0;
      if (blownup)
        hd_size = (((data[m_fsize + 6] & 0x01) << 19) | (data[m_fsize + 7] << 11) |
                   (data[m_fsize + 8] << 3) | ((data[m_fsize + 9] & 0xe0) >> 5)) +
                  1;
      else
        hd_size = (((data[m_fsize + 6] & 0x1f) << 11) | (data[m_fsize + 7] << 3) |
                   ((data[m_fsize + 8] & 0xe0) >> 5)) +
                  1;

      int header_size;
      if (blownup)
        header_size = (((data[m_fsize + 5] & 0x1f) << 7) | ((data[m_fsize + 6] & 0xfe) >> 1)) + 1;
      else
        header_size = (((data[m_fsize + 5] & 0x1f) << 3) | ((data[m_fsize + 6] & 0xe0) >> 5)) + 1;

      if (size - skip < m_fsize + header_size + 4)
      {
        m_syncFunc = &CAEStreamParser::SyncDTS;
        m_needBytes = m_fsize + header_size + 4;
        m_fsize = 0;

        return skip;
      }

      hd_sync = data[m_fsize + header_size] << 24 | data[m_fsize + header_size + 1] << 16 |
                data[m_fsize + header_size + 2] << 8 | data[m_fsize + header_size + 3];

      // set the type according to core or not
      if (m_coreOnly)
        dataType = CAEStreamInfo::STREAM_TYPE_DTSHD_CORE;
      // At its peak bit rate an MA stream lets XLL frames straddle substream frames, so the word
      // after the header is then XLL payload, not a sync word. That payload is low-entropy and
      // regularly contains 0x5a5a5a5a, the XCH sync. Taking it as an HRA stream switches the
      // packer to a 2048 period whose burst the frame does not fit. One parser serves one stream
      // (Reset() only flushes), so once the stream is known to be MA - from the codec, which has
      // it from the demuxer's profile, or from an XLL sync seen here - it stays MA.
      else if (hd_sync == DTS_PREAMBLE_XLL || m_dtsHDMA)
      {
        dataType = CAEStreamInfo::STREAM_TYPE_DTSHD_MA;
        m_dtsHDMA = true;
        m_skipCount = 0;
      }
      else if (hd_sync == DTS_PREAMBLE_XCH || hd_sync == DTS_PREAMBLE_XXCH ||
               hd_sync == DTS_PREAMBLE_X96K || hd_sync == DTS_PREAMBLE_XBR ||
               hd_sync == DTS_PREAMBLE_LBR)
      {
        // DTS-HD is only confirmed if no other preceding format detected or format is
        // already DTS-HD or it's the third DTS-HD syncword, with no DTS-HD MA in between.
        if (m_info.m_type == CAEStreamInfo::STREAM_TYPE_NULL ||
            m_info.m_type == CAEStreamInfo::STREAM_TYPE_DTSHD || m_skipCount > 1)
        {
          dataType = CAEStreamInfo::STREAM_TYPE_DTSHD;
        }
        else
        {
          m_skipCount++;
          dataType = m_info.m_type;
        }
      }
      else if (m_info.m_type != CAEStreamInfo::STREAM_TYPE_NULL)
        dataType = m_info.m_type;
      else
        continue;

      m_coreSize = m_fsize;
      m_fsize += hd_size;
    }
    // While acquiring, a core frame counts only if the next frame starts where it ends. A flush
    // can leave a core cut from its extension, and taking that for a plain DTS stream switches
    // the output format and back again.
    else if (!m_hasSync && hd_sync != header)
      continue;

    unsigned int sampleRate = DTSSampleRates[sfreq];
    if (!m_hasSync || skip || dataType != m_info.m_type || sampleRate != m_info.m_sampleRate ||
        dtsBlocks != m_dtsBlocks)
    {
      m_hasSync = true;
      m_info.m_type = dataType;
      m_info.m_sampleRate = sampleRate;
      m_dtsBlocks = dtsBlocks;
      m_info.m_channels = DTSChannels[amode] + (lfe ? 1 : 0);
      m_syncFunc = &CAEStreamParser::SyncDTS;
      m_info.m_frameSize = m_fsize;
      m_info.m_repeat = 1;

      if (dataType == CAEStreamInfo::STREAM_TYPE_DTSHD_MA)
      {
        m_info.m_channels += 2; // FIXME: this needs to be read out, not sure how to do that yet
        m_info.m_dtsPeriod = (192000 * (8 >> 1)) * (m_dtsBlocks << 5) / m_info.m_sampleRate;
      }
      else if (dataType == CAEStreamInfo::STREAM_TYPE_DTSHD)
      {
        m_info.m_dtsPeriod = (192000 * (2 >> 1)) * (m_dtsBlocks << 5) / m_info.m_sampleRate;
      }
      else
      {
        m_info.m_dtsPeriod =
            (m_info.m_sampleRate * (2 >> 1)) * (m_dtsBlocks << 5) / m_info.m_sampleRate;
      }

      std::string type;
      switch (dataType)
      {
        case CAEStreamInfo::STREAM_TYPE_DTSHD:
          type = "dtsHD";
          break;
        case CAEStreamInfo::STREAM_TYPE_DTSHD_MA:
          type = "dtsHD MA";
          break;
        case CAEStreamInfo::STREAM_TYPE_DTSHD_CORE:
          type = "dtsHD (core)";
          break;
        default:
          type = "dts";
          break;
      }

      if (extension)
      {
        switch (ext_type)
        {
          case 0:
            type += " XCH";
            break;
          case 2:
            type += " X96";
            break;
          case 6:
            type += " XXCH";
            break;
          default:
            type += " ext unknown";
            break;
        }
      }

      CLog::Log(LOGINFO,
                "CAEStreamParser::SyncDTS - {} stream detected ({} channels, {}Hz, {}bit {}, "
                "period: {}, syncword: 0x{:x}, target rate: 0x{:x}, framesize {}))",
                type, m_info.m_channels, m_info.m_sampleRate, bits, m_info.m_dataIsLE ? "LE" : "BE",
                m_info.m_dtsPeriod, hd_sync, target_rate, m_fsize);
    }

    return skip;
  }

  // lost sync
  CLog::Log(LOGINFO, "CAEStreamParser::SyncDTS - DTS sync lost");
  m_hasSync = false;
  return skip;
}

inline unsigned int CAEStreamParser::GetTrueHDChannels(const uint16_t chanmap)
{
  int channels = 0;
  for (int i = 0; i < 13; ++i)
    channels += THDChanMap[i] * ((chanmap >> i) & 1);
  return channels;
}

unsigned int CAEStreamParser::SyncTrueHD(uint8_t* data, unsigned int size)
{
  unsigned int left = size;
  unsigned int skip = 0;

  // if MLP
  for (; left; ++skip, ++data, --left)
  {
    if (left < 8)
    {
      // Let type detection keep scanning after a rejected TrueHD sync.
      if (!m_hasSync)
        return size;
      m_needBytes = 8;
      return skip;
    }

    // if its a major audio unit
    uint16_t length = ((data[0] & 0x0F) << 8 | data[1]) << 1;
    uint32_t syncword = ((((data[4] << 8 | data[5]) << 8) | data[6]) << 8) | data[7];
    if (syncword == 0xf8726fba)
    {
      // we need 32 bytes to sync on a master audio unit
      if (length < 32)
        continue;
      if (left < 32)
      {
        m_needBytes = 32;
        return skip;
      }

      // get the rate and ensure its valid
      int rate = (data[8] & 0xf0) >> 4;
      if (rate == 0xF)
        continue;

      unsigned int major_sync_size = 28;
      if (data[29] & 1)
      {
        // extension(s) present, look up count
        int extension_count = data[30] >> 4;
        major_sync_size += 2 + extension_count * 2;
      }

      if (length < 4 + major_sync_size)
        continue;
      if (left < 4 + major_sync_size)
      {
        m_needBytes = 4 + major_sync_size;
        return skip;
      }

      // verify the crc of the audio unit
      uint16_t crc = av_crc(m_crcTrueHD, 0, data + 4, major_sync_size - 4);
      crc ^= (data[4 + major_sync_size - 3] << 8) | data[4 + major_sync_size - 4];
      if (((data[4 + major_sync_size - 1] << 8) | data[4 + major_sync_size - 2]) != crc)
        continue;

      // get the sample rate and substreams, we have a valid master audio unit
      m_info.m_sampleRate = (rate & 0x8 ? 44100 : 48000) << (rate & 0x7);
      m_substreams = (data[20] & 0xF0) >> 4;

      // get the number of encoded channels
      uint16_t channel_map = ((data[10] & 0x1F) << 8) | data[11];
      if (!channel_map)
        channel_map = (data[9] << 1) | (data[10] >> 7);
      m_info.m_channels = CAEStreamParser::GetTrueHDChannels(channel_map);

      if (!m_hasSync)
        CLog::Log(LOGINFO,
                  "CAEStreamParser::SyncTrueHD - TrueHD stream detected ({} channels, {}Hz)",
                  m_info.m_channels, m_info.m_sampleRate);

      m_hasSync = true;
      m_fsize = length;
      m_info.m_type = CAEStreamInfo::STREAM_TYPE_TRUEHD;
      m_syncFunc = &CAEStreamParser::SyncTrueHD;
      m_info.m_frameSize = length;
      m_info.m_repeat = 1;
      return skip;
    }
    else
    {
      // we cant sink to a subframe until we have the information from a master audio unit
      if (!m_hasSync)
        continue;

      // Every minor header starts with two words. A substream can add an optional word.
      unsigned int headerBytes = 4;
      for (int i = 0; i < m_substreams; ++i)
      {
        if (headerBytes + 2 > std::min<unsigned int>(left, length))
        {
          headerBytes += 2;
          break;
        }
        headerBytes += data[headerBytes] & 0x80 ? 4 : 2;
      }

      if (headerBytes <= length && headerBytes > left)
      {
        m_needBytes = headerBytes;
        return skip;
      }

      uint8_t check = 0;
      if (headerBytes <= length)
      {
        for (unsigned int i = 0; i < headerBytes; ++i)
          check ^= data[i];
      }

      // if the parity nibble does not match
      if ((((check >> 4) ^ check) & 0xF) != 0xF)
      {
        // lost sync
        m_hasSync = false;
        CLog::Log(LOGINFO, "CAEStreamParser::SyncTrueHD - Sync Lost");
        continue;
      }
      else
      {
        m_fsize = length;
        return skip;
      }
    }
  }

  // lost sync
  m_hasSync = false;
  return skip;
}
