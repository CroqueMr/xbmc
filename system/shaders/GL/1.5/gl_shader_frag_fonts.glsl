/*
 *  Copyright (C) 2010-2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#version 150

uniform sampler2D m_samp0;
in vec2 m_cord0;
in vec4 m_colour;
out vec4 fragColor;

// SM_FONTS shader
void main()
{
  fragColor = m_colour;
  fragColor.a *= texture(m_samp0, m_cord0).r;
#if defined(KODI_LIMITED_RANGE)
  const KODI_RANGE_PRECISION vec2 levels = KODI_LIMITED_RANGE;
  fragColor.rgb *= levels.x;
  fragColor.rgb += levels.y;
#endif
}
