/* SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <memory>

class CVideoAnalyzerPanel
{
public:
  CVideoAnalyzerPanel();
  ~CVideoAnalyzerPanel();
  void Move(int step);
  bool IsAudio() const;
  void Select(bool audio, bool expanded);
  bool Update(unsigned int time);
  void Render();

private:
  struct View;
  std::unique_ptr<View> m_view;
};
