/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "settings/lib/SettingType.h"

#include <algorithm>
#include <string_view>

namespace CB1
{
constexpr bool IsResettableSetting(std::string_view id, SettingType type)
{
  if (type == SettingType::Action)
    return false;

  // Remote access is a separate opt-in and not a playback preference.
  if (id=="dvbridge.studio")
    return false;

  if (id.starts_with("dvbridge."))
  {
    // Preserve display targets when resetting playback defaults.
    constexpr std::string_view profile[] = {
        "dvbridge.tvpeak", "dvbridge.tvpanel", "dvbridge.tvgamut", "dvbridge.expertpeak",
        "dvbridge.expertgamut", "dvbridge.expertblack", "dvbridge.expertblackcustom",
        "dvbridge.expertblackcustomset", "dvbridge.displaytargetpeak",
        "dvbridge.displaytargetblack", "dvbridge.displaytargetgamut",
        "dvbridge.displaytargetlldv", "dvbridge.tvprofilemigrated"};
    return std::ranges::find(profile, id) == std::ranges::end(profile);
  }

  // Explicit CB1 additions outside the dvbridge namespace; native Kodi settings are excluded.
  constexpr std::string_view owned[] = {
      "videoplayer.upscaler1080pandabove", "videoplayer.upscalerbelow1080p",
      "videoplayer.upscalerfolderrule", "videoplayer.upscalingrule", "videoplayer.upscalerdefault",
      "videoplayer.upscalerupto30fps", "videoplayer.upscalerabove30fps",
      "videoplayer.upscalerfolderpath", "videoplayer.upscalerfoldermethod",
      "subtitles.bitmapauthoring", "subtitles.bitmapplacement", "subtitles.bitmapoffset",
      "subtitles.bitmapzoom", "subtitles.bitmapsdrbrightness", "subtitles.bitmapsdrsaturation",
      "subtitles.bitmaphdrbrightness", "subtitles.bitmaphdrsaturation", "audiooutput.dolbydialnorm",
      "audiooutput.atmosdialnorm", "audiooutput.truehddialnorm", "audiooutput.dtsdialnorm", "videoscreen.colorrange",
      "videoscreen.colorformat", "videoscreen.maxbpc", "debug.cb1logdetail"};
  return std::ranges::find(owned, id) != std::ranges::end(owned);
}
} // namespace CB1
