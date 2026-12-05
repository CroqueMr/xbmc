/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "input/actions/ActionIDs.h"

#include <cstdint>

namespace CB1::ToneCurves
{
enum class QuickSwitchPage { None, Circuits, Curves, Upscalers };

constexpr QuickSwitchPage QuickSwitchNavigation(QuickSwitchPage page, bool profiles,
                                                bool upscalers, int action)
{
  using enum QuickSwitchPage;
  if (action == ACTION_NAV_BACK)
    return page == Curves ? Circuits : None;
  if (action != ACTION_MOVE_LEFT && action != ACTION_MOVE_RIGHT)
    return None;
  if (page == Curves)
    return action == ACTION_MOVE_RIGHT && upscalers ? Upscalers : Circuits;
  if (page == Upscalers)
    return action == ACTION_MOVE_LEFT && profiles ? Curves : Circuits;
  if (action == ACTION_MOVE_RIGHT && profiles)
    return Curves;
  if (upscalers)
    return Upscalers;
  return profiles ? Curves : None;
}

constexpr bool CurveMenuCurrent(uint64_t opened, uint64_t current)
{
  return opened != 0 && opened == current;
}
}
