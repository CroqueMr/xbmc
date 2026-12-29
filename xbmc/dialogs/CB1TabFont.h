/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LangInfo.h"
#include "filesystem/File.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIFontManager.h"

namespace CB1
{
// Match the skin's section tabs. Its bundled face only covers Latin glyphs.
inline void LoadTabFont(const char* name, int size, const std::string& fallback,
                        const RESOLUTION_INFO& resolution)
{
  const auto language = g_langInfo.GetLocale().GetLanguageCode();
  const std::string face = "special://skin/fonts/AbyssTabs.ttf";
  const bool useSkin = (language == "en" || language == "fr") && XFILE::CFile::Exists(face);
  g_fontManager.LoadTTF(name, useSkin ? face : fallback, 0xfff4f6f6, 0, size,
                        useSkin ? FONT_STYLE_NORMAL : FONT_STYLE_BOLD, false, 1.0f, 1.0f, &resolution);
}
} // namespace CB1
