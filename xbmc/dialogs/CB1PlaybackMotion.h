// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "guilib/GUITexture.h"

#include <cstdint>
#include <memory>

class CGUIWindow;

namespace CB1
{
// The receiving dialog owns the transition. Never retain the previous dialog or video frame.
class PanelMotion
{
public:
  void From(CGUIWindow& source);
  void Reset();
  bool Active() const { return m_surface != nullptr; }
  void Process(CGUIWindow& window, unsigned int now);
  void OnOpen(CGUIWindow& window);
  void Begin(bool drawSurface);
  void End(CRect* region = nullptr);

private:
  CRect m_origin;
  unsigned int m_start{0};
  std::unique_ptr<CGUITexture> m_surface;
  float m_alpha{0};
};

class SeekCursor
{
public:
  void Update(CGUIWindow& window);

private:
  unsigned int m_start{0};
  unsigned int m_lastFrame{0};
  int m_step{0};
  int64_t m_caption{0};
  float m_from{0};
  float m_position{0};
  bool m_reduced{false};
};
} // namespace CB1
