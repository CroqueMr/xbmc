/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <cmath>
#include <string_view>

namespace DVBRIDGE
{
// P20.0 carries IPT-PQ rather than a directly displayable base layer.
constexpr bool P20IPT(unsigned profile, unsigned compatibility)
{
  return profile == 20 && compatibility == 0;
}

constexpr bool P20Layout(unsigned compatibility, unsigned compression, bool base, bool enhancement,
                         bool rpu)
{
  return (compatibility == 0 || compatibility == 4) && compression == 0 && base && !enhancement &&
         rpu;
}

inline double P20CompatibleRate(double fps)
{
  if (std::abs(fps - 48.0) < 0.01)
    return 60.0;
  if (std::abs(fps - 48000.0 / 1001) < 0.01)
    return 60000.0 / 1001;
  return 0.0;
}

constexpr bool P20SingleView(std::string_view mode)
{
  return mode.empty() || mode == "mono";
}

template<typename Config>
constexpr bool P20Configuration(const Config& config)
{
  return P20Layout(config.dv_bl_signal_compatibility_id, config.dv_md_compression,
                   config.bl_present_flag, config.el_present_flag, config.rpu_present_flag);
}

template<typename Picture>
bool P20CompatibilityOnly(const Picture& picture)
{
  const auto& source = picture.doviSourceInfo;
  // In stereo or without verified single-view metadata,
  // Profile 20 negotiates only a reconstructed HDR10/SDR output or HLG.
  return source.profile == 20 &&
         (!source.p20Dolby || !P20SingleView(picture.stereoMode) ||
          !picture.doviSourceBinding.Valid() ||
          picture.doviMetadata.Binding() != picture.doviSourceBinding ||
          !picture.doviMetadata.Data());
}
} // namespace DVBRIDGE
