/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

namespace DVBRIDGE
{
enum class OutputMode : int
{
  Standard = 0, HDR10 = 1, Disabled = 2, EnhancedDV = 3, MasterReference = 4,
  AdaptiveB = 5, SDR = 6, PlayerLed = 7
};

enum class OutputTransport : int { Auto, TVLed, LLDV };

struct DolbyVisionEdid
{
  bool tvLed{};
  bool lldv{};
};

constexpr OutputTransport ResolveOutputTransport(int preference, bool tvLed, bool lldv)
{
  if (preference == static_cast<int>(OutputTransport::TVLed))
    return OutputTransport::TVLed;
  if (preference == static_cast<int>(OutputTransport::LLDV))
    return OutputTransport::LLDV;
  if (tvLed)
    return OutputTransport::TVLed;
  return lldv ? OutputTransport::LLDV : OutputTransport::Auto;
}

constexpr OutputTransport TransportForMode(OutputMode mode)
{
  switch (mode)
  {
    case OutputMode::Standard:
    case OutputMode::EnhancedDV:
    case OutputMode::MasterReference:
    case OutputMode::AdaptiveB:
      return OutputTransport::TVLed;
    case OutputMode::PlayerLed:
      return OutputTransport::LLDV;
    default:
      return OutputTransport::Auto;
  }
}

constexpr bool AllowsTransport(OutputTransport preference, OutputTransport circuit)
{
  return preference == OutputTransport::Auto || circuit == OutputTransport::Auto ||
         preference == circuit;
}

constexpr OutputMode ResolveDolbyVisionDefault(OutputMode saved, OutputTransport preference)
{
  if (AllowsTransport(preference, TransportForMode(saved)))
    return saved;
  return preference == OutputTransport::LLDV ? OutputMode::PlayerLed : OutputMode::MasterReference;
}
}
