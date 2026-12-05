/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <string_view>

namespace CB1
{
constexpr bool IsLegacyCircuit(std::string_view selector, int value)
{
  return (selector == "dvbridge.outputmode" && (value == 3 || value == 5)) ||
         (selector == "dvbridge.hdr10source" && value == 2);
}

constexpr int NormalizeLegacySelector(std::string_view selector, int value, bool enabled)
{
  return !enabled && IsLegacyCircuit(selector, value) ?
      (selector == "dvbridge.outputmode" ? 4 : 0) : value;
}
}
