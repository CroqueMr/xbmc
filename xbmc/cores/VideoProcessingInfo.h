/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <optional>
#include <string>

enum class VideoOutputType { SDR, HDR10, HLG, DolbyVision, HDR10Plus };
enum class VideoSdrSource { Unknown, HLG, HDR10Plus };
enum class VideoProcessingReason { None, NoDVTransport, NoHDR10Transport,
  NoGPUProcessing, SourceIneligible, TVProfileRequired, ActivationFailed, RestoreFailed,
  NoHDR10PlusTransport, SDRTargetInvalid, ProcessingPending, NoPlayerLedTransport,
  HDR10LinkDepthTooLow, TVLedModeRejected, InsufficientAIMemory, HDR10PlusAuthoredGuidance };
enum class VideoCreativeStatus { Invalid, Unsupported, Neutral, Ready };

// How the decoder tagged the picture: FFmpeg AVColor* codes, -1 when unknown.
struct VideoSourceTags
{
  int primaries{-1}, transfer{-1};
  bool primariesGuessed{}, fullRange{};
  std::string enhancement; // "FEL" or "MEL" from Kodi's RPU check, empty without an EL
};

// RPU level values beyond L1/L5/L6, as FFmpeg parsed the latest sampled picture.
// Presence is the matching bit of the parsed block set.
struct VideoDVLevels
{
  static constexpr unsigned MaxTrims = 32;
  struct Target
  {
    uint8_t index{}, primaries{};
    uint16_t maxPQ{}, minPQ{};
  };
  std::array<uint16_t, MaxTrims> l2{}; // target_max_pq of each trim pass
  std::array<uint8_t, MaxTrims> l8{}; // target_display_index of each trim pass
  std::array<Target, MaxTrims> l10{};
  unsigned l2Count{}, l8Count{}, l10Count{};
  std::array<uint16_t, 3> l3{}; // min/max/avg PQ offsets, 2048 is neutral
  std::array<uint16_t, 2> l4{}; // anchor PQ and power
  unsigned l9{}; // source_primary_index
  unsigned contentType{}, whitepoint{};
  bool referenceMode{};
  unsigned dmMode{}, dmVersion{}; // L254
  unsigned runMode{}, runVersion{}; // L255
};

// Native playback facts. Renderer objects and full metadata buffers stay with their owners.
struct VideoProcessingInfo
{
  struct Identity
  {
    uint64_t stream{}, picture{}, revision{};
    bool Valid() const { return stream && picture && revision; }
  };
  struct Pending
  {
    Identity identity{};
    int requested{}, effective{}, atomicError{};
    std::string stage;
    VideoProcessingReason reason{VideoProcessingReason::None};
    unsigned retryCount{};
    bool restored{};
    bool hdr10AI{}, sdrExpanded{};
  } transaction;
  struct PlayerLed
  {
    enum TrimGroup : unsigned { SOP = 1, Colour = 2, Mid = 4, Clip = 8, Detail = 16 };
    std::array<unsigned, 2> scenePQ{}; // effective max/avg after L3
    unsigned trimGroups{};
    bool cm4Appended{};
    unsigned edidVersion{};
    std::array<double, 6> primaries{};
    std::array<double, 6> reportedPrimaries{};
    bool forcedTransport{};
    enum class Encoding { YCbCr422, RGB, YCbCr444 };
    Encoding encoding{Encoding::YCbCr422};
    uint32_t connectorId{};
    uint64_t edidGeneration{};
    unsigned transportBit{};
    bool manualTarget{};
  };
  struct Output
  {
    unsigned flags{}, bits{};
    float target{};
    bool level6{};
    int requested{}, effective{1}, method{}, panel{}, gamut{};
    double manualPeak{}, displayBlack{}, sdrGamma{};
    unsigned sdrHDRInputUsed{}; // MDCV min/max, MaxCLL fallback, HDR10+ max/avg: bits 1/2/4/8/16.
    std::array<float,4> sdrHDRInputValues{}; // Imported scene_max RGB and scene_avg, in nits.
    uint64_t revision{}, stream{}, picture{};
    uint64_t selectionRevision{}; // Accepted selector, independent of the render configuration generation.
    uint32_t format{};
    unsigned width{}, height{};
    float refresh{};
    bool fallback{}, authoredLegacy{}, ignoreL5{};
    VideoProcessingReason reason{VideoProcessingReason::None};
    unsigned minimumLinkBits{};
    bool creativeKnown{}, creativeL2BypassedByProfile{};
    uint32_t creativeApplied{}, creativeEdited{};
    int creativeStatus{}, creativeReason{};
    bool iptTransport{};
    int felUpscaling{-1};
    bool hdr10AI{}, emittedL1Known{}, sdrExpanded{};
    bool hdr10PlusDV{}, untranslatedCurve{}, untranslatedSaturation{};
    unsigned guidedSourceFields{}, guidedEstimatedFields{};
    std::array<unsigned,6> aiL1L3{};
    std::string aiModel{};
    std::array<unsigned,3> aiBaseline{};
    std::array<unsigned,3> emittedL1{};
    std::string engine, circuit, toneCurve{};
    uint64_t toneCurveId{}, toneCurveRevision{};
    std::optional<bool> nativeCurveGeometry{};
    int nativeCurveCircuit{-1}, nativeCurveReason{};
    int renderingCircuit{};
    std::optional<PlayerLed> lldv{};
    std::optional<std::array<unsigned, 2>> hdr10ScenePQ{};
    VideoSdrSource sdrSource{VideoSdrSource::Unknown};
  } output;
  std::optional<VideoOutputType> outputType;
  int nativeHDR10PlusFallbackLabel{};
  int p20FallbackLabel{};
  uint64_t informationGeneration{};
  bool referenceWarning{};
  unsigned profile{}, level{}, major{}, minor{}, compatibility{};
  bool multiview{}, packedViews{}, rightEye{};
  std::string DolbyProfile() const
  {
    if (!profile)
      return {};
    auto name = std::to_string(profile);
    if (profile == 8 || profile == 10 || profile == 20)
      name += "." + std::to_string(compatibility);
    return name;
  }
  bool bl{}, el{}, rpu{}, metadata{}, cm4{}, fel{};
  bool l1{}, l5{}, l6{};
  std::array<unsigned,3> pq{};
  std::array<unsigned,4> area{};
  unsigned maxMaster{}, minMaster{}, maxCLL{}, maxFALL{};
  VideoDVLevels levels;
  unsigned framebufferBits{}, sourceBits{};
  int sourceFormat{-1};
  VideoSourceTags tags;
  int dropped{}, skipped{};
  bool counters{}, sourceMastering{}, sourceLight{};
  double sourceMax{}, sourceMin{};
  unsigned sourceCLL{}, sourceFALL{};
  std::bitset<256> blocks, appliedBlocks, transmittedBlocks;
  std::array<unsigned, 2> AppliedScenePQ() const
  {
    if (output.lldv)
      return output.lldv->scenePQ;
    return output.hdr10ScenePQ.value_or(std::array<unsigned, 2>{pq[1], pq[2]});
  }
  const std::bitset<256>& AppliedBlocks() const { return appliedBlocks; }
  const std::bitset<256>& TransmittedBlocks() const { return transmittedBlocks; }
};
