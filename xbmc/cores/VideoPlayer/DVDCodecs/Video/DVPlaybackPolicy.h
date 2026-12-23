/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "DVProfile20.h"
#include <atomic>
#include <cstdint>
#include <optional>

class CDVDStreamInfo;
class VideoPicture;

namespace DVBRIDGE
{
template<typename Stream>
bool StereoStream(const Stream& stream)
{
  return stream.dovi.dv_profile == 20
             ? stream.multiview || !P20SingleView(stream.stereo_mode)
             : !stream.stereo_mode.empty();
}

template<typename Stream>
bool DolbyStream(const Stream& stream)
{
  return stream.dovi.dv_profile && (stream.dovi.dv_profile != 20 ||
         (P20Configuration(stream.dovi) && !StereoStream(stream)));
}

inline constexpr int FEL_BASE_RETRY = -1;
inline constexpr char FEL_RETRY_OPEN[] = "cb1.fel.retry.open";

template<typename Stream>
bool CanRetryFELBase(const Stream& stream)
{
  return stream.dovi.dv_profile == 7 && stream.HasHDR10PlusCompatibleDolbyVisionBase() &&
         !stream.doviDeclaredEL && !stream.preferHybridHDR10Plus;
}

constexpr bool FELRetryCurrent(uint64_t failedOpen, uint64_t currentOpen, bool playing)
{
  return failedOpen && failedOpen == currentOpen && !playing;
}

enum class NativeHDRSignal { None, HDR10, HLG, Unknown };
inline std::atomic<int> modeChangeResolution{-1};
inline std::atomic<NativeHDRSignal> modeChangeNativeHDR{NativeHDRSignal::None};
// A synchronous GUI request must not replace a queued decoder request's intent.
inline thread_local std::optional<int> guiModeChangeResolution;
// Keep software metadata probes and ordinary HDR/SDR playback on Kodi's path.
constexpr bool Eligible(bool standardDVDisplay, bool transportAvailable,
                        bool dolbySource, bool softwareProbe, bool interlaced, bool stereo)
{
  return standardDVDisplay && transportAvailable && dolbySource &&
         !softwareProbe && !interlaced && !stereo;
}

bool WantsNativeOutput(const CDVDStreamInfo& stream);
bool RetainsDVSource(const CDVDStreamInfo& stream);
bool WantsNativeOutput(const VideoPicture* picture);
} // namespace DVBRIDGE
