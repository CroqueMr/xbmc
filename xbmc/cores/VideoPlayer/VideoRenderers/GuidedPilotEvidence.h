/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <cstdint>

namespace CB1
{
struct GuidedPilotEvidence
{
  uint64_t period{}, lastPicture{}, lost{}, samples{}, over{};
  bool Page(uint64_t picture)
  {
    if (lastPicture && picture > lastPicture)
      lost += picture - lastPicture - 1;
    lastPicture = std::max(lastPicture,picture);
    return lost >= 2;
  }
  bool Sample(uint64_t gpuNs, uint64_t hostNs)
  {
    ++samples;
    if (std::max(gpuNs,hostNs) > period - (period+4)/5) ++over;
    return samples >= 2 && over == samples;
  }
};
}
