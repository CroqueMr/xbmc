"""Check DTS passthrough admission when the demuxer has no profile yet."""

from pathlib import Path
import subprocess
import tempfile
import unittest


XBMC = Path(__file__).resolve().parents[1] / "xbmc"
UTILS = XBMC / "cores/AudioEngine/Utils"


class DTSPassthrough(unittest.TestCase):
    def test_unknown_profile_is_classified_by_the_stream_parser(self):
        sink = (XBMC / "cores/VideoPlayer/AudioSinkAE.cpp").read_text()
        start = sink.index("CAEStreamInfo::DataType CAudioSinkAE::GetPassthroughStreamType(")
        select = sink[start:sink.index("\n}", start) + 2]
        codec = (XBMC / "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodecPassthrough.cpp").read_text()
        start = codec.index("  m_parser.SetCoreOnly(false);")
        opening = codec[start:codec.index("  m_dataSize = 0;", start)]

        driver = r'''
#include "AEStreamInfo.h"
#include "utils/log.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <set>
#include <string>
#include <vector>

using Type = CAEStreamInfo::DataType;
enum AVCodecID { AV_CODEC_ID_AC3, AV_CODEC_ID_EAC3, AV_CODEC_ID_DTS, AV_CODEC_ID_TRUEHD };
constexpr int AV_PROFILE_UNKNOWN = -99, AV_PROFILE_DTS = 20,
              AV_PROFILE_DTS_HD_HRA = 50, AV_PROFILE_DTS_HD_MA = 60,
              AV_PROFILE_DTS_HD_MA_X = 61, AV_PROFILE_DTS_HD_MA_X_IMAX = 62;

struct AEAudioFormat
{
  int m_dataFormat{}, m_sampleRate{};
  CAEStreamInfo m_streamInfo{};
};

struct Sink
{
  std::set<Type> supported;
  bool coreFallback{};
  bool SupportsRaw(AEAudioFormat& format) const
  {
    return supported.contains(format.m_streamInfo.m_type);
  }
  bool UsesDtsCoreFallback() const { return coreFallback; }
};

struct CServiceBroker
{
  static inline Sink sink;
  static Sink* GetActiveAE() { return &sink; }
};

struct CAudioSinkAE
{
  Type GetPassthroughStreamType(AVCodecID codec, int samplerate, int profile);
};

@SELECT@

struct Codec
{
  CAEStreamParser m_parser;
  AEAudioFormat m_format;
  std::string m_codecName;
  bool m_deviceIsRAW{};
  bool Open(Type type)
  {
    m_format.m_streamInfo.m_type = type;
@OPEN@
    return true;
  }
};

// Structurally valid parser headers with inert payload; no encoded audio is required.
std::vector<uint8_t> Packet(uint32_t extension)
{
  std::vector<uint8_t> frame(96);
  const uint8_t core[]{0x7f, 0xfe, 0x80, 0x01, 0x00, 0x3c, 0x05, 0xf0, 0xb4, 0, 0, 0, 0};
  std::copy(std::begin(core), std::end(core), frame.begin());
  if (extension)
  {
    // DTS-HD substream, 10-byte header, 32-byte extension.
    const uint8_t hd[]{0x64, 0x58, 0x20, 0x25, 0, 0x01, 0x20, 0x03, 0xe0, 0};
    frame.resize(128);
    std::copy(std::begin(hd), std::end(hd), frame.begin() + 96);
    for (unsigned i = 0; i < 4; ++i)
      frame[106 + i] = extension >> (24 - 8 * i);
  }
  return frame;
}

void CheckPacket(Type selected, uint32_t extension, Type expected, unsigned length)
{
  Codec codec;
  assert(codec.Open(selected));
  const auto packet = Packet(extension);
  std::vector<uint8_t> stream;
  for (int i = 0; i < 3; ++i)
    stream.insert(stream.end(), packet.begin(), packet.end());

  for (int pass = 0; pass < 2; ++pass)
  {
    uint8_t* output = nullptr;
    unsigned int size = 0;
    for (unsigned int offset = 0; offset < stream.size() && !size;)
    {
      const auto count = std::min<unsigned>(17, stream.size() - offset);
      const auto consumed = codec.m_parser.AddData(stream.data() + offset, count, &output, &size);
      assert(consumed > 0);
      offset += consumed;
    }
    assert(codec.m_parser.GetDataType() == expected);
    assert(size == length);
    assert(std::equal(packet.begin(), packet.begin() + length, output));
    delete[] output;
    codec.m_parser.Reset();
  }
}

int main()
{
  using S = CAEStreamInfo;
  CAudioSinkAE audio;
  auto select = [&](int profile) { return audio.GetPassthroughStreamType(AV_CODEC_ID_DTS, 48000, profile); };
  const std::set<Type> all{S::STREAM_TYPE_DTS_512, S::STREAM_TYPE_DTS_1024,
      S::STREAM_TYPE_DTS_2048, S::STREAM_TYPE_DTSHD_CORE,
      S::STREAM_TYPE_DTSHD, S::STREAM_TYPE_DTSHD_MA};
  CServiceBroker::sink.supported = all;

  const auto unknown = select(AV_PROFILE_UNKNOWN);
  assert(unknown == S::STREAM_TYPE_DTSHD);
  CheckPacket(unknown, 0x41a29547, S::STREAM_TYPE_DTSHD_MA, 128);
  CheckPacket(unknown, 0x655e315e, S::STREAM_TYPE_DTSHD, 128);
  CheckPacket(unknown, 0, S::STREAM_TYPE_DTS_512, 96);
  assert(select(AV_PROFILE_DTS) == S::STREAM_TYPE_DTSHD_CORE);
  assert(select(AV_PROFILE_DTS_HD_HRA) == S::STREAM_TYPE_DTSHD);
  assert(select(AV_PROFILE_DTS_HD_MA) == S::STREAM_TYPE_DTSHD_MA);
  assert(select(AV_PROFILE_DTS_HD_MA_X) == S::STREAM_TYPE_DTSHD_MA);
  assert(select(AV_PROFILE_DTS_HD_MA_X_IMAX) == S::STREAM_TYPE_DTSHD_MA);

  // An unknown profile may resolve to any DTS variant. Do not select
  // unrestricted parsing for a device that cannot carry one of them.
  for (auto unsupported : {S::STREAM_TYPE_DTS_512, S::STREAM_TYPE_DTS_1024,
                            S::STREAM_TYPE_DTS_2048, S::STREAM_TYPE_DTSHD,
                            S::STREAM_TYPE_DTSHD_MA})
  {
    CServiceBroker::sink.supported = all;
    CServiceBroker::sink.supported.erase(unsupported);
    assert(select(AV_PROFILE_UNKNOWN) == S::STREAM_TYPE_DTSHD_CORE);
  }
  CServiceBroker::sink.supported = {S::STREAM_TYPE_DTSHD_CORE};
  assert(select(AV_PROFILE_UNKNOWN) == S::STREAM_TYPE_DTSHD_CORE);
  CheckPacket(select(AV_PROFILE_UNKNOWN), 0x41a29547, S::STREAM_TYPE_DTSHD_CORE, 96);
  assert(select(AV_PROFILE_DTS_HD_MA) == S::STREAM_TYPE_NULL);
  CServiceBroker::sink.coreFallback = true;
  assert(select(AV_PROFILE_DTS_HD_MA) == S::STREAM_TYPE_DTSHD_CORE);
  CServiceBroker::sink.supported = {S::STREAM_TYPE_DTSHD, S::STREAM_TYPE_DTSHD_MA};
  assert(select(AV_PROFILE_UNKNOWN) == S::STREAM_TYPE_NULL);
  CServiceBroker::sink.supported.clear();
  assert(select(AV_PROFILE_UNKNOWN) == S::STREAM_TYPE_NULL);
}
'''
        driver = driver.replace("@SELECT@", select).replace("@OPEN@", opening)
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            (work / "utils").mkdir()
            (work / "utils/log.h").write_text(
                "#pragma once\n#include <string>\nenum { LOGINFO, LOGERROR, LOGDEBUG };\n"
                "struct CLog { template<class... T> static void Log(T&&...) {} "
                "template<class... T> static void LogF(T&&...) {} };\n"
            )
            binary = work / "dts"
            subprocess.run(
                ["g++", "-std=c++20", "-I", str(work), "-I", str(UTILS), "-x", "c++", "-",
                 str(UTILS / "AEStreamInfo.cpp"), "-lavutil", "-o", str(binary)],
                input=driver, text=True, check=True,
            )
            subprocess.run([binary], check=True)


if __name__ == "__main__":
    unittest.main()
