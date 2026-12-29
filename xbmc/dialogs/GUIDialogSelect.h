/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GUIDialogBoxBase.h"
#include "view/GUIViewControl.h"

#ifdef HAVE_DVBRIDGE
#include "CB1PlaybackMotion.h"
#include "DVPlaybackCurveMenu.h"
#endif

#include <functional>
#include <string>
#include <vector>

class CFileItem;
class CFileItemList;

class CGUIDialogSelect : public CGUIDialogBoxBase
{
public:
  CGUIDialogSelect();
  explicit CGUIDialogSelect(int windowid);
  ~CGUIDialogSelect(void) override;
  bool OnAction(const CAction& action) override;
  bool OnMessage(CGUIMessage& message) override;
  bool OnBack(int actionID) override;

  void Reset();
  int  Add(const std::string& strLabel);
  int  Add(const CFileItem& item);
  void SetItems(const CFileItemList& items);
  const CFileItemPtr GetSelectedFileItem() const;
  int GetSelectedItem() const;
  const std::vector<int>& GetSelectedItems() const;
  void EnableButton(bool enable, int label);
  void EnableButton(bool enable, const std::string& label);
  void EnableButton2(bool enable, int label);
  void EnableButton2(bool enable, const std::string& label);
  bool IsButtonPressed();
  bool IsButton2Pressed();
  void Sort(bool bSortOrder = true);
  void SetSelected(int iSelected);
  void SetSelected(const std::string &strSelectedLabel);
  void SetSelected(const std::vector<int>& selectedIndexes);
  void SetSelected(const std::vector<std::string> &selectedLabels);
  void SetUseDetails(bool useDetails);
  void SetMultiSelection(bool multiSelection);
  void SetButtonFocus(bool buttonFocus);
#ifdef HAVE_DVBRIDGE
  void TransitionFrom(CGUIWindow& source) { m_motion.From(source); }
  void SetPlaybackUpscalers(const CFileItemList& items,
                            int selected,
                            const std::string& input,
                            const std::string& output,
                            std::function<void(int)> selectUpscaler);
  bool IsPlaybackUpscalerPage() const { return m_cb1ShowingUpscalers; }
  bool HasPlaybackUpscalers() const { return m_cb1ShowingUpscalers || m_cb1OtherItems != nullptr; }
  void OpenOnPlaybackAudio(bool open) { m_openOnPlaybackAudio = open; }
  void OpenOnPlaybackUpscalers(bool open) { m_openOnPlaybackUpscalers = open; }
#endif

#ifdef HAVE_DVBRIDGE
  CB1::ToneCurves::QuickSwitchPage PlaybackPageRequested() const { return m_playbackPage; }
  int PlaybackFocus() const { return m_playbackFocus; }
  void SetPlaybackFocus(int row) { m_playbackFocus = row; }
  void SetPlaybackReceipt(std::function<int()> receipt) { m_playbackReceipt = std::move(receipt); }
  void SetPlaybackRefresh(std::function<bool(CFileItemList&)> refresh)
  {
    m_playbackRefresh = std::move(refresh);
  }
  void FrameMove() override;
#endif

protected:
#ifdef HAVE_DVBRIDGE
  std::unique_ptr<TiXmlElement> Prepare(const std::unique_ptr<TiXmlElement>& rootElement) override;
#endif
  CGUIControl *GetFirstFocusableControl(int id) override;
  void OnWindowLoaded() override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void OnWindowUnload() override;

  virtual void OnSelect(int idx);

  CFileItemPtr m_selectedItem;
  std::unique_ptr<CFileItemList> m_vecList;
  CGUIViewControl m_viewControl;

private:
  bool m_bButtonEnabled;
  bool m_bButton2Enabled;
  bool m_bButtonPressed;
  bool m_bButton2Pressed;
  std::string m_buttonLabel;
  std::string m_button2Label;
  bool m_useDetails;
  bool m_multiSelection;
  bool m_focusToButton{};

#ifdef HAVE_DVBRIDGE
  CB1::PanelMotion m_motion;
  bool m_continuingQuickSwitch{false};
  void Process(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;
  void Render() override;
  bool NavigatePlaybackModes(int action);
  CB1::ToneCurves::QuickSwitchPage m_playbackPage{CB1::ToneCurves::QuickSwitchPage::None};
  int m_playbackFocus{-1};
  int m_activePlaybackRow{-1};
  bool m_openOnPlaybackUpscalers{false};
  bool CanSwitchPlaybackProfiles() const;
  std::function<int()> m_playbackReceipt;
  std::function<bool(CFileItemList&)> m_playbackRefresh;
  void SwitchPlaybackPage(bool upscalers);
  void ResizePlaybackPanel();
  std::unique_ptr<CFileItemList> m_cb1OtherItems;
  std::function<void(int)> m_cb1SelectUpscaler;
  std::string m_cb1OtherInput, m_cb1OtherOutput;
  int m_cb1OtherFocus{};
  bool m_cb1ShowingUpscalers{};
  void ShowPlaybackAudio(bool show);
  void RefreshPlaybackAudio();
  bool m_openOnPlaybackAudio{};
  uint64_t m_audioOwner{}, m_audioGeneration{};
  int64_t m_audioRefresh{};
  bool m_audioBusy{};
  int m_audioFocus{};
  int m_audioCurrent{-1};
  int m_audioDefault{-1};
  std::string m_audioInput, m_audioOutput;
  std::unique_ptr<CFileItemList> m_audioCircuits;
#endif
  std::vector<int> m_selectedItems;
};
