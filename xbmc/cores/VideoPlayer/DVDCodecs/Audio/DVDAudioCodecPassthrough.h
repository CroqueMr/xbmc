/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDAudioCodec.h"
#include "OmniphonyRuntime.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"

#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <utility>
#include <vector>

class CProcessInfo;
class CSettingBool;
class CPackerMAT;

class CDVDAudioCodecPassthrough : public CDVDAudioCodec
{
public:
  CDVDAudioCodecPassthrough(CProcessInfo &processInfo, CAEStreamInfo::DataType streamType);
  ~CDVDAudioCodecPassthrough() override;

  bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) override;
  void Dispose() override;
  bool AddData(const DemuxPacket &packet) override;
  void GetData(DVDAudioFrame &frame) override;
  void Reset() override;
  AEAudioFormat GetFormat() override { return m_format; }
  bool NeedPassthrough() override { return true; }
  std::string GetName() override { return m_codecName; }
  int GetBufferSize() override;
#ifdef CB1_HAS_OMNIPHONY
  void SubmitMonitor(double delay);
#endif

private:
  int GetData(uint8_t** dst);
  void PackEAC3();
  unsigned int PackTrueHD();
#ifdef CB1_HAS_OMNIPHONY
  // Preserve the elementary frames, including Kodi's DialNorm decisions, before MAT/IEC packing.
  struct MonitorPacket
  {
    uint64_t epoch{};
    std::vector<std::vector<uint8_t>> units;
  } m_collecting, m_submitted;
  uint64_t m_monitorSequence{};
#endif
  CAEStreamParser m_parser;
  std::shared_ptr<const CSettingBool> m_dolbyDialnorm;
  std::shared_ptr<const CSettingBool> m_atmosDialnorm;
  std::shared_ptr<const CSettingBool> m_trueHdDialnorm;
  std::shared_ptr<const CSettingBool> m_dtsDialnorm;
  bool m_knownJoc = false;
  uint8_t* m_buffer = nullptr;
  unsigned int m_bufferSize = 0;
  unsigned int m_dataSize = 0;
  AEAudioFormat m_format;
  uint8_t *m_backlogBuffer = nullptr;
  unsigned int m_backlogBufferSize = 0;
  unsigned int m_backlogSize = 0;
  double m_currentPts = DVD_NOPTS_VALUE;
  double m_nextPts = DVD_NOPTS_VALUE;
  std::string m_codecName;

  std::vector<uint8_t> m_eac3Buffer;
  std::deque<std::pair<uint64_t, double>> m_eac3Timestamps;
  uint64_t m_eac3InputBytes = 0;
  bool m_assembleEac3 = false;
  unsigned int m_eac3FramesPerBurst = 0;
  unsigned int m_eac3Frames = 0;
  AE::DialnormReport m_eac3Dialnorm;
  unsigned int m_eac3SyncFramesLeft = 0;
  double m_eac3Pts = DVD_NOPTS_VALUE;

  // TrueHD specifics
  std::unique_ptr<CPackerMAT> m_packerMAT;
  std::vector<uint8_t> m_trueHDBuffer;
  unsigned int m_trueHDoffset = 0;
  unsigned int m_trueHDframes = 0;
  bool m_deviceIsRAW{false};
};
