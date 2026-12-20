/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/SDROutputGamut.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>

namespace KODI::WINDOWING::GBM
{
using KODI::UTILS::SDROutputGamut;
using KODI::UTILS::SDROutputRange;
using KODI::UTILS::WantsSDRBT2020;

inline constexpr const char* SDR_BT2020_DEEP_COLOR = "CB1_SDR_BT2020_DEEP_COLOR";
inline constexpr uint64_t SDR_HDMI_RGB8 = 2;
inline constexpr uint64_t SDR_HDMI_RGB10 = 3;
inline constexpr const char* SDR_HDMI_FORMAT = "CB1_SDR_HDMI_FORMAT";
constexpr unsigned SDRHDMIFormatForSettings(unsigned format, unsigned depth)
{
  if (format == 2)
    return depth == 8 ? 2 : depth == 10 ? 3 : 1;
  return depth ? depth : format == 1 ? 4 : 0;
}

// Internal presentation modes. Keep these out of the saved format/depth settings.
inline constexpr unsigned SDR_LIMITED_RGB8 = 0x108;
inline constexpr unsigned SDR_LIMITED_RGB10 = 0x10a;

constexpr bool SDRHDMIPreencoded(unsigned mode)
{
  return mode == SDR_LIMITED_RGB8 || mode == SDR_LIMITED_RGB10;
}

constexpr unsigned SDRHDMIExactDepth(unsigned mode)
{
  if (SDRHDMIPreencoded(mode))
    return mode == SDR_LIMITED_RGB8 ? 8 : 10;
  return mode == 8 || mode == 2 ? 8 : mode == 10 || mode == 3 ? 10 : 0;
}

constexpr bool SDRHDMIYcbcr(unsigned mode)
{
  return mode >= 1 && mode <= 3;
}

constexpr const char* SDRHDMIColorFormatName(unsigned mode)
{
  return SDRHDMIYcbcr(mode) ? "YUV 4:4:4" : "RGB";
}

constexpr uint64_t SDRHDMINativeGuard(unsigned mode)
{
  if (SDRHDMIPreencoded(mode))
    return mode == SDR_LIMITED_RGB8 ? 7 : 8;
  return mode == 8 ? 5 : mode == 10 ? 6 : mode;
}

constexpr uint64_t SDRHDMIAMDGuard(unsigned mode)
{
  if (SDRHDMIYcbcr(mode))
    return mode + 3;
  return mode == 4 ? 7 : mode == 8 ? SDR_HDMI_RGB8 : mode == 10 ? SDR_HDMI_RGB10 : 0;
}


constexpr uint64_t SDRHDMIGuard(unsigned depth)
{
  return depth == 8 ? SDR_HDMI_RGB8 : depth == 10 ? SDR_HDMI_RGB10 : 0;
}

constexpr unsigned SDRHDMIDepthForGuard(uint64_t guard)
{
  return guard == SDR_HDMI_RGB8 ? 8 : guard == SDR_HDMI_RGB10 ? 10 : 0;
}

// Auto can raise a low ceiling only when the driver can validate the actual
// HDMI stream. Legacy drivers keep their existing explicit-depth behavior.
constexpr std::optional<uint64_t> SelectSDRBT2020MaxBpc(
    uint64_t ceiling, bool automatic, bool strict,
    std::optional<std::pair<uint64_t, uint64_t>> limits)
{
  if (!strict)
    return ceiling != 0 && ceiling < 10 ? std::nullopt : std::optional{ceiling};
  if (!ceiling || !limits || limits->second < 10)
    return {};
  if (automatic)
    ceiling = std::max<uint64_t>(10, ceiling);
  if (ceiling < 10 || (!automatic && ceiling < limits->first))
    return {};
  return std::clamp(ceiling, limits->first, limits->second);
}
} // namespace KODI::WINDOWING::GBM
