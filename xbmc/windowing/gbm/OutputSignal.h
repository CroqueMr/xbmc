/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <string>

namespace KODI::WINDOWING::GBM
{
// Format IDs shared with CB1_OUTPUT_STATE. Zero is unknown or automatic.
enum OutputFormat : unsigned { OUTPUT_RGB = 1, OUTPUT_444, OUTPUT_422, OUTPUT_420 };

struct OutputRequest
{
  unsigned format{};
  unsigned bits{};
  bool preferred{};
};

// Only populated on HDMI connectors exposing manual HDR10 without Auto.
struct ManualHDR10Formats
{
  bool tenBit{}, twelveBit{}, currentTiming{};

  bool Accepts(bool ten, bool twelve, bool allowModeSwitch) const
  {
    return (currentTiming || allowModeSwitch) && ((ten && tenBit) || (twelve && twelveBit));
  }
};

// Packed 4:2:2 keeps the 12-bit HDMI carrier even for 10 significant bits.
constexpr unsigned HdrReferenceGuard(unsigned scanout, bool y444)
{
  return y444 ? 5 : scanout == 10 ? 4 : scanout ? 2 : 1;
}

constexpr OutputRequest HdrRequest(uint64_t guard, bool packedTen)
{
  switch (guard)
  {
    case 2: return {OUTPUT_422, packedTen ? 10u : 12u};
    case 3: return {OUTPUT_444, 10};
    case 4: return {OUTPUT_422, 10};
    case 5: return {OUTPUT_444, 12};
    default: return {0, 10, true};
  }
}

struct OutputSignal
{
  unsigned format{};
  unsigned bits{};
  unsigned space{};
  unsigned range{};
  unsigned eotf{};
  bool packed{};
  bool hdmi{};
  bool readBack{};

  constexpr bool Mismatch(OutputRequest request) const
  {
    return readBack && ((request.format && request.format != format) ||
                        (request.bits && bits < request.bits));
  }
};

constexpr const char* OutputFormatName(unsigned format)
{
  switch (format)
  {
    case OUTPUT_RGB: return "RGB 4:4:4";
    case OUTPUT_444: return "YCbCr 4:4:4";
    case OUTPUT_422: return "YCbCr 4:2:2";
    case OUTPUT_420: return "YCbCr 4:2:0";
    default: return "";
  }
}

struct OutputSample
{
  std::string connection;
  OutputRequest request;
  OutputSignal link;
  unsigned width{}, height{};
  bool interlaced{};
  float refresh{};
  bool minimum{};

  bool Fallback() const
  {
    return request.preferred && !minimum && link.readBack && link.bits < request.bits;
  }

  bool ShowRequest(bool playerLed) const
  {
    if (request.format && request.format != link.format)
      return true;
    if (!request.bits)
      return false;
    // Auto accepts a deeper link. LLDV can carry a smaller payload in it.
    if (request.preferred || playerLed)
      return link.bits < request.bits;
    return link.bits != request.bits;
  }

  unsigned UsefulBits(bool playerLed) const
  {
    return playerLed && request.format == link.format && request.bits < link.bits ? request.bits : 0;
  }

  const char* ColourSpace() const
  {
    static constexpr const char* spaces[] = {"", "BT.601", "BT.709", "BT.2020"};
    return spaces[link.space];
  }
};

// One connector read returns the whole signal. Never reuse the previous sample
// across a modeset, unplug or an unknown version of the driver property.
constexpr OutputSignal DecodeOutput(uint64_t value)
{
  if (value >> 24 != 1 || (value & 0x00cc0000))
    return {};

  const auto word = static_cast<unsigned>(value);
  const unsigned source = (word >> 20) & 3;
  const unsigned format = word & 15;
  const unsigned bits = (word >> 4) & 31;
  const unsigned space = (word >> 9) & 7;
  const unsigned range = (word >> 12) & 3;
  const bool packed = word & (1u << 16);
  const bool hdmi = word & (1u << 17);
  if (!source || source > 2 || !format || format > OUTPUT_420 || space > 3 || range > 2 ||
      (bits != 6 && bits != 8 && bits != 10 && bits != 12 && bits != 16) ||
      (packed && (!hdmi || format != OUTPUT_422 || bits != 12)))
    return {};

  return {format, bits, space, range, (word >> 14) & 3, packed, hdmi, source == 2 && !packed};
}
} // namespace KODI::WINDOWING::GBM
