/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace KODI::VIDEO::UPSCALER
{
constexpr AVColorSpace ResolveSourceMatrix(AVColorSpace matrix, unsigned int width, unsigned int height)
{
  if (matrix != AVCOL_SPC_UNSPECIFIED)
    return matrix;

  return width > 1024 || height >= 600 ? AVCOL_SPC_BT709 : AVCOL_SPC_BT470BG;
}

// Shared colour-domain admission for the menu and the actual decoded picture.
constexpr bool NativeSpatialTagsSupported(bool hdr, int bits, int primaries, int transfer)
{
  if (hdr)
    return primaries == AVCOL_PRI_BT2020 &&
           ((transfer == AVCOL_TRC_SMPTE2084 && bits == 10) ||
            (transfer == AVCOL_TRC_ARIB_STD_B67 && (bits == 8 || bits == 10)));
  if (bits != 8 && bits != 10)
    return false;
  switch (primaries)
  {
    case AVCOL_PRI_UNSPECIFIED:
    case AVCOL_PRI_BT709:
    case AVCOL_PRI_SMPTE170M:
    case AVCOL_PRI_BT470BG:
    case AVCOL_PRI_BT2020: break;
    default: return false;
  }
  switch (transfer)
  {
    case AVCOL_TRC_UNSPECIFIED:
    case AVCOL_TRC_BT709:
    case AVCOL_TRC_SMPTE170M:
    case AVCOL_TRC_BT2020_10:
    case AVCOL_TRC_BT2020_12:
    case AVCOL_TRC_GAMMA22:
    case AVCOL_TRC_GAMMA28:
    case AVCOL_TRC_IEC61966_2_1: return true;
    default: return false;
  }
}
} // namespace KODI::VIDEO::UPSCALER
