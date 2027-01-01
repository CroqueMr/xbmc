/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file GUIColorManager.h
\brief
*/

/*!
 \ingroup textures
 \brief
 */

#include "utils/ColorUtils.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

class CXBMCTinyXML;

class CGUIColorManager
{
public:
  CGUIColorManager(void);
  virtual ~CGUIColorManager(void);

  void Load(const std::string &colorFile);

  KODI::UTILS::COLOR::Color GetColor(const std::string& color) const;

  void Clear();

#ifdef HAVE_DVBRIDGE
  const std::string& GetCB1Palette() const { return m_cb1Palette; }
  const std::string& GetCB1PlayerPanel() const { return m_cb1PlayerPanel; }
  bool HasCB1WindowBorders() const { return m_cb1WindowBorders; }
#endif

  /*! \brief Load a colors list from a XML file
    \param filePath The path to the XML file
    \param colors The vector to populate
    \param sortColors if true the colors will be sorted in a hue scale
    \return true if success, otherwise false
  */
  bool LoadColorsListFromXML(
      const std::string& filePath,
      std::vector<std::pair<std::string, KODI::UTILS::COLOR::ColorInfo>>& colors,
      bool sortColors);

protected:
  bool LoadXML(CXBMCTinyXML& xmlDoc);

  std::map<std::string, KODI::UTILS::COLOR::Color> m_colors;
#ifdef HAVE_DVBRIDGE
  std::string m_cb1Palette{"Ink"};
  std::string m_cb1PlayerPanel{"Ink/cb1-switch-flat.png"};
  bool m_cb1WindowBorders{false};
#endif
};
