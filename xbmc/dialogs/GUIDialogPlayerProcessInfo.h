/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/GUIDialog.h"
#ifdef HAVE_DVBRIDGE
#include "CB1PlaybackMotion.h"
#include "utils/DVRenderUsage.h"

#if defined(HAVE_GBM)
#include <future>
#endif
#include <memory>
#include <string>

class CVideoAnalyzerPanel;
#endif

class CGUIDialogPlayerProcessInfo : public CGUIDialog
{
public:
  CGUIDialogPlayerProcessInfo(void);
  ~CGUIDialogPlayerProcessInfo(void) override;

#ifdef HAVE_DVBRIDGE
  void TransitionFrom(CGUIWindow& source) { m_motion.From(source); }
  void TransitionToQuickSwitch();
  bool ShowScope(bool analyzer, bool audio = false, bool expanded = false);
  bool AudioScope() const;
  bool ExpandedScope() const;
  using CGUIDialog::AllocResources;
  void AllocResources(bool forceLoad = false) override;
#endif
  bool OnAction(const CAction &action) override;
  bool OnMessage(CGUIMessage& message) override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;

private:
#ifdef HAVE_DVBRIDGE
  void OnWindowUnload() override;
  std::string m_panelTexture;
  CB1::PanelMotion m_motion;
  void Render() override;
  std::unique_ptr<CVideoAnalyzerPanel> m_analyzer;
  void RefreshInfo();
  void UpdatePanelHeight();
  DVBRIDGE::RenderUsage m_renderUsage;
  std::string m_processingProfileName;
#ifdef HAVE_GBM
  std::optional<double> SampleNvidiaRenderUsage();
  std::string m_nvidiaRenderPci;
  std::future<std::optional<double>> m_nvidiaRenderJob;
  std::optional<double> m_nvidiaRenderUsage;
  std::chrono::steady_clock::time_point m_nvidiaRenderNext{};
  std::chrono::steady_clock::time_point m_nvidiaRenderReadAt{};
#endif
#endif
  unsigned int m_nextRefresh{0};
};
