/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <optional>

#include <libplacebo/colorspace.h>
extern "C"
{
#include <libavutil/pixfmt.h>
}

namespace CB1::ToneCurves
{
// Match the YUV matrices admitted by the managed SDR renderer.
inline pl_color_system SDRMatrix(AVColorSpace matrix, bool sd)
{
  switch (matrix)
  {
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M: return PL_COLOR_SYSTEM_BT_601;
    case AVCOL_SPC_BT2020_NCL: return PL_COLOR_SYSTEM_BT_2020_NC;
    case AVCOL_SPC_BT709: return PL_COLOR_SYSTEM_BT_709;
    case AVCOL_SPC_UNSPECIFIED: return sd ? PL_COLOR_SYSTEM_BT_601 : PL_COLOR_SYSTEM_BT_709;
    default: return PL_COLOR_SYSTEM_UNKNOWN;
  }
}

inline pl_color_primaries SDRPrimaries(AVColorPrimaries primaries, bool sd)
{
  switch (primaries)
  {
    case AVCOL_PRI_BT709: return PL_COLOR_PRIM_BT_709;
    case AVCOL_PRI_BT470M: return PL_COLOR_PRIM_BT_470M;
    case AVCOL_PRI_BT470BG: return PL_COLOR_PRIM_BT_601_625;
    case AVCOL_PRI_SMPTE170M:
    case AVCOL_PRI_SMPTE240M: return PL_COLOR_PRIM_BT_601_525;
    case AVCOL_PRI_BT2020: return PL_COLOR_PRIM_BT_2020;
    case AVCOL_PRI_FILM: return PL_COLOR_PRIM_FILM_C;
    case AVCOL_PRI_SMPTE431: return PL_COLOR_PRIM_DCI_P3;
    case AVCOL_PRI_SMPTE432: return PL_COLOR_PRIM_DISPLAY_P3;
    case AVCOL_PRI_JEDEC_P22: return PL_COLOR_PRIM_EBU_3213;
    case AVCOL_PRI_UNSPECIFIED: return sd ? PL_COLOR_PRIM_BT_601_525 : PL_COLOR_PRIM_BT_709;
    default: return PL_COLOR_PRIM_UNKNOWN;
  }
}

inline pl_color_transfer SDRTransfer(AVColorTransferCharacteristic transfer)
{
  switch (transfer)
  {
    case AVCOL_TRC_UNSPECIFIED: return PL_COLOR_TRC_GAMMA24;
    case AVCOL_TRC_BT709:
    case AVCOL_TRC_SMPTE170M:
    case AVCOL_TRC_SMPTE240M:
    case AVCOL_TRC_BT2020_10:
    case AVCOL_TRC_BT2020_12: return PL_COLOR_TRC_BT_1886;
    case AVCOL_TRC_GAMMA22: return PL_COLOR_TRC_GAMMA22;
    case AVCOL_TRC_GAMMA28: return PL_COLOR_TRC_GAMMA28;
    case AVCOL_TRC_IEC61966_2_1: return PL_COLOR_TRC_SRGB;
    default: return PL_COLOR_TRC_UNKNOWN;
  }
}

struct SDRSourceColor
{
  pl_color_system matrix;
  pl_color_primaries primaries;
  pl_color_transfer transfer;
};

inline std::optional<SDRSourceColor> ResolveSDRSourceColor(AVColorSpace matrix,
                                                         AVColorPrimaries primaries,
                                                         AVColorTransferCharacteristic transfer,
                                                         bool sd)
{
  const SDRSourceColor color{SDRMatrix(matrix, sd), SDRPrimaries(primaries, sd),
                             SDRTransfer(transfer)};
  if (color.matrix == PL_COLOR_SYSTEM_UNKNOWN || color.primaries == PL_COLOR_PRIM_UNKNOWN ||
      color.transfer == PL_COLOR_TRC_UNKNOWN)
    return std::nullopt;

  return color;
}
}
