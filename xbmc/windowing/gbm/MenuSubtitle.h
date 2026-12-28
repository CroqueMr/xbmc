/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_gl.h"
#include "utils/Geometry.h"

#include <cmath>

namespace KODI::WINDOWING::GBM
{
// Keep the original quad and interpolation. Only the SDR cue under the
// disc menu can be restricted to the union of its glyph and bitmap pages.
inline void DrawMenuSubtitle(CRect bounds, int width, int height, bool directHDR10, const void* indices)
{
  if (!(bounds.Width() > 0 && bounds.Height() > 0))
  {
    glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, indices);
    return;
  }

  // Include the linear filter footprint. GUI coordinates start at the top,
  // which is row zero in the intermediate and the last row on direct scanout.
  bounds.SetRect(std::floor(bounds.x1) - 1, std::floor(bounds.y1) - 1,
                 std::ceil(bounds.x2) + 1, std::ceil(bounds.y2) + 1);
  bounds.Intersect(CRect(0, 0, width, height));
  if (directHDR10)
    bounds.SetRect(bounds.x1, height - bounds.y2, bounds.x2, height - bounds.y1);

  GLint previous[4];
  glGetIntegerv(GL_SCISSOR_BOX, previous);
  const bool enabled = glIsEnabled(GL_SCISSOR_TEST);
  if (enabled)
    bounds.Intersect(CRect(previous[0], previous[1], previous[0] + previous[2],
                           previous[1] + previous[3]));
  else
    glEnable(GL_SCISSOR_TEST);

  glScissor(bounds.x1, bounds.y1, bounds.Width(), bounds.Height());
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, indices);
  glScissor(previous[0], previous[1], previous[2], previous[3]);
  if (!enabled)
    glDisable(GL_SCISSOR_TEST);
}
} // namespace KODI::WINDOWING::GBM
