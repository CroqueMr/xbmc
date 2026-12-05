/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ProcessingLut.h"
#include "CB1PeakExpansion.h"
#include "CB1ProcessingTweaks.h"
extern "C"
{
#include "dvbridge_policy.h"
}

namespace CB1::Processing
{
// The C renderer only borrows the samples; each C++ render snapshot keeps the
// owning immutable profile alive, including a queued or rolled-back frame.
struct Config : dvbridge_curve_config
{
  std::shared_ptr<const Lut1D> lutOwner{};
  LutXY lldvPrimaries{};
};
}
