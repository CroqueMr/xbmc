/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogSelect.h"

#include "CB1TabFont.h"
#include "cores/VideoPlayer/OmniphonyControl.h"


#include "FileItem.h"
#include "FileItemList.h"
#include "ServiceBroker.h"
#include "guilib/GUIMessage.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#ifdef HAVE_DVBRIDGE
#include "GUIDialogTextViewer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUICoverage.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIFontManager.h"
#include "guilib/GUIIncludes.h"
#include "windowing/GraphicContext.h"
#endif

#include <algorithm>
#include <memory>
#include <utility>

#define CONTROL_HEADING         1
#define CONTROL_NUMBER_OF_ITEMS 2
#define CONTROL_SIMPLE_LIST     3
#define CONTROL_DETAILED_LIST   6
#define CONTROL_EXTRA_BUTTON    5
#define CONTROL_EXTRA_BUTTON2 8
#define CONTROL_CANCEL_BUTTON   7

#ifdef HAVE_DVBRIDGE
constexpr int CONTROL_LLDV_DETAILS = 9;
#endif

CGUIDialogSelect::CGUIDialogSelect() : CGUIDialogSelect(WINDOW_DIALOG_SELECT) {}

CGUIDialogSelect::CGUIDialogSelect(int windowId)
  : CGUIDialogBoxBase(windowId, "DialogSelect.xml"),
    m_vecList(std::make_unique<CFileItemList>()),
    m_bButtonEnabled(false),
    m_bButton2Enabled(false),
    m_bButtonPressed(false),
    m_bButton2Pressed(false),
    m_useDetails(false),
    m_multiSelection(false)
{
  m_bConfirmed = false;
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogSelect::~CGUIDialogSelect(void) = default;

#ifdef HAVE_DVBRIDGE
void CGUIDialogSelect::Process(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  m_motion.Process(*this, currentTime);
  if (GetProperty("CB1.PlaybackModes").asBoolean())
  {
    // The help strip is outside the animated panel.
    if (auto* footer = GetControl(9103))
      footer->SetVisible(!m_motion.Active());
  }
  m_motion.Begin(false);
  CGUIDialogBoxBase::Process(currentTime, dirtyregions);
  m_motion.End(&m_renderRegion);
}

void CGUIDialogSelect::Render()
{
  const CScopedGUICoverage coverage(GetProperty("CB1.PlaybackModes").asBoolean());
  m_motion.Begin(true);
  CGUIDialogBoxBase::Render();
  m_motion.End();
}

std::unique_ptr<TiXmlElement> CGUIDialogSelect::Prepare(
    const std::unique_ptr<TiXmlElement>& rootElement)
{
  if (!GetProperty("CB1.PlaybackModes").asBoolean())
    return CGUIDialogBoxBase::Prepare(rootElement);
  if (!rootElement)
    return nullptr;

  // This closed app include graph has no conditional includes or skin defaults.
  auto preparedRoot = std::make_unique<TiXmlElement>(*rootElement);
  CGUIIncludes includes;
  includes.Load("special://xbmc/media/cb1/IncludesDVProcessInfo.xml");
  includes.Resolve(preparedRoot.get());
  return preparedRoot;
}
#endif

bool CGUIDialogSelect::OnAction(const CAction& action)
{
#ifdef HAVE_DVBRIDGE
  if (NavigatePlaybackModes(action.GetID()))
    return true;
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO || action.GetID() == ACTION_PLAYBACK_MODE_MENU)
  {
    if (GetProperty("CB1.PlaybackModes").asBoolean())
    {
      m_bConfirmed = false;
      Close(false);
    }
    // Neither shortcut should replace an unrelated selection dialog.
    return true;
  }
#endif
  return CGUIDialogBoxBase::OnAction(action);
}

#ifdef HAVE_DVBRIDGE
bool CGUIDialogSelect::CanSwitchPlaybackProfiles() const
{
  if (!DVBRIDGE::ProcessingTweaksEnabled())
    return false;
  if (GetProperty("CB1.PlaybackCurves").asBoolean())
    return true;
  if (m_audioCircuits)
    return m_audioFocus >= 0 && m_audioFocus < m_audioCircuits->Size() &&
           m_audioCircuits->Get(m_audioFocus)->GetProperty("CB1.HasCurves").asBoolean();
  const auto* circuits = m_cb1ShowingUpscalers ? m_cb1OtherItems.get() : m_vecList.get();
  const int row = m_cb1ShowingUpscalers ? m_cb1OtherFocus : m_viewControl.GetSelectedItem();
  return circuits && row >= 0 && row < circuits->Size() &&
      circuits->Get(row)->GetProperty("CB1.HasCurves").asBoolean();
}

bool CGUIDialogSelect::NavigatePlaybackModes(int action)
{
  if (!GetProperty("CB1.PlaybackModes").asBoolean())
    return false;
  if (m_audioCircuits && !GetProperty("CB1.SwitchTabs").asBoolean())
    return false;
  using namespace CB1::ToneCurves;
  using enum QuickSwitchPage;
  const bool inProfiles = GetProperty("CB1.PlaybackCurves").asBoolean();
  const auto page = m_audioCircuits ? Audio : inProfiles ? Curves : m_cb1ShowingUpscalers ? Upscalers : Circuits;
  const auto next = QuickSwitchNavigation(page, CanSwitchPlaybackProfiles(),
      HasPlaybackUpscalers() || GetProperty("CB1.SwitchHasUpscalers").asBoolean(), action,
      GetProperty("CB1.SwitchHasAudio").asBoolean());
  if (next == None)
    return false;
  if (m_audioCircuits)
    ShowPlaybackAudio(false);
  if (!inProfiles && next == Audio)
  {
    if (m_cb1ShowingUpscalers)
      SwitchPlaybackPage(false);
    ShowPlaybackAudio(true);
    return true;
  }
  if (!inProfiles && (next == Circuits || next == Upscalers))
  {
    SwitchPlaybackPage(next == Upscalers);
    return true;
  }
  m_playbackPage = next;
  m_playbackFocus = m_cb1ShowingUpscalers ? m_cb1OtherFocus : m_viewControl.GetSelectedItem();
  m_bConfirmed = false;
  Close(true);
  return true;
}

void CGUIDialogSelect::FrameMove()
{
  CGUIDialogBoxBase::FrameMove();
  if (m_bConfirmed || m_vecList->IsEmpty())
    return;
  if (m_audioCircuits)
  {
    RefreshPlaybackAudio();
    const bool profiles = CanSwitchPlaybackProfiles();
    if (GetProperty("CB1.SwitchProfiles").asBoolean() != profiles)
      SetProperty("CB1.SwitchProfiles", profiles);
    return;
  }
  if (!m_cb1ShowingUpscalers && m_playbackRefresh && m_playbackRefresh(*m_vecList))
    m_playbackRefresh = {};
  if (GetProperty("CB1.PlaybackModes").asBoolean())
  {
    const bool profiles = CanSwitchPlaybackProfiles();
    if (GetProperty("CB1.PlaybackCurves").asBoolean() && !profiles)
    {
      NavigatePlaybackModes(ACTION_NAV_BACK);
      return;
    }
    if (GetProperty("CB1.SwitchProfiles").asBoolean() != profiles)
      SetProperty("CB1.SwitchProfiles", profiles);
  }
  if (m_cb1ShowingUpscalers || m_vecList->IsEmpty())
    return;
  if (!m_playbackReceipt)
    return;
  const int received = m_playbackReceipt();
  if (received == m_activePlaybackRow)
    return;
  const auto update = [this](int row, bool active) {
    if (row < 0 || row >= m_vecList->Size())
      return;
    const auto& item = m_vecList->Get(row);
    item->Select(active);
    if (item->GetProperty("disabled").asBoolean())
      return;
    const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
    item->SetProperty("CB1.SwitchStatus", active ? strings.Get(40878) : std::string{});
    item->SetProperty("CB1.TextColor", active ? "CB1Accent" : "FFF2F5F6");
  };
  update(m_activePlaybackRow, false);
  update(received, true);
  m_activePlaybackRow = received;
}
#endif

bool CGUIDialogSelect::OnMessage(CGUIMessage& message)
{
  switch (message.GetMessage())
  {
  case GUI_MSG_WINDOW_DEINIT:
    {
      CGUIDialogBoxBase::OnMessage(message);

      m_bButtonEnabled = false;
      m_bButton2Enabled = false;
      m_useDetails = false;
      m_multiSelection = false;

      // construct selected items list
      m_selectedItems.clear();
      m_selectedItem = nullptr;
      for (int i = 0 ; i < m_vecList->Size() ; i++)
      {
        CFileItemPtr item = m_vecList->Get(i);
        if (item->IsSelected())
        {
          m_selectedItems.push_back(i);
          if (!m_selectedItem)
            m_selectedItem = item;
        }
      }
      m_vecList->Clear();
#ifdef HAVE_DVBRIDGE
      m_cb1OtherItems.reset();
      m_cb1SelectUpscaler = {};
#endif
      return true;
    }
    break;

  case GUI_MSG_WINDOW_INIT:
    {
#ifdef HAVE_DVBRIDGE
      const bool playback = GetProperty("CB1.PlaybackModes").asBoolean();
      const std::string file = playback ?
          "special://xbmc/media/cb1/DialogPlaybackModes.xml" : "DialogSelect.xml";
      if (GetProperty("xmlfile").asString() != file)
      {
        FreeResources(true);
        SetProperty("xmlfile", file);
      }
      if (playback)
      {
#ifdef CB1_HAS_OMNIPHONY
        if ((m_openOnPlaybackAudio || GetProperty("CB1.SwitchTabs").asBoolean()) &&
            KODI::AUDIO::OMNIPHONY::Library().Compatible())
        {
          m_audioOwner = KODI::AUDIO::OMNIPHONY::Read().serial;
          SetProperty("CB1.SwitchHasAudio", m_audioOwner != 0);
        }
#endif
        const RESOLUTION_INFO resolution(1920, 1080);
        SetCoordsRes(resolution);
        g_fontManager.LoadTTF("CB1.SwitchBody", "special://xbmc/media/Fonts/arial.ttf",
                            0xfff2f5f6, 0, 21, 0, false, 1.0f, 1.0f, &resolution);
        g_fontManager.LoadTTF("CB1.SwitchTitle", "special://xbmc/media/Fonts/arial.ttf",
                            0xfff2f5f6, 0, 26, FONT_STYLE_BOLD, false, 1.0f, 1.0f, &resolution);
        CB1::LoadTabFont("CB1.SwitchTab", 18, "special://xbmc/media/Fonts/arial.ttf", resolution);
        g_fontManager.LoadTTF("CB1.SwitchHelp", "special://xbmc/media/Fonts/arial.ttf",
                            0xffc2cccf, 0, 18, 0, false, 1.0f, 1.0f, &resolution);
        g_fontManager.LoadTTF("CB1.SwitchBodyCompact", "special://xbmc/media/Fonts/arial.ttf",
                            0xfff2f5f6, 0, 17, 0, false, 1.0f, 1.0f, &resolution);
        g_fontManager.LoadTTF("CB1.SwitchTitleCompact", "special://xbmc/media/Fonts/arial.ttf",
                            0xfff2f5f6, 0, 21, FONT_STYLE_BOLD, false, 1.0f, 1.0f, &resolution);
        g_fontManager.LoadTTF("CB1.SwitchSymbol", "special://xbmc/media/Fonts/arial.ttf",
                            0xffc2cccf, 0, 18, 0, false, 1.0f, 1.0f, &resolution);
        g_fontManager.LoadTTF("CB1.SwitchHelpCompact", "special://xbmc/media/Fonts/arial.ttf",
                            0xffc2cccf, 0, 15, 0, false, 1.0f, 1.0f, &resolution);
      }
#endif
      m_bButtonPressed = false;
      m_bButton2Pressed = false;
      m_bConfirmed = false;
      CGUIDialogBoxBase::OnMessage(message);
      return true;
    }
    break;


  case GUI_MSG_CLICKED:
    {
      int iControl = message.GetSenderId();
#ifdef HAVE_DVBRIDGE
      if (iControl == CONTROL_LLDV_DETAILS || iControl == CONTROL_EXTRA_BUTTON)
      {
        const auto details = GetProperty("CB1.LldvDetails").asString();
        if (!details.empty())
        {
          auto* viewer = CServiceBroker::GetGUI()->GetWindowManager()
                             .GetWindow<CGUIDialogTextViewer>(WINDOW_DIALOG_TEXT_VIEWER);
          if (viewer)
          {
            viewer->SetHeading(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(41320));
            viewer->SetText(details);
            viewer->UseMonoFont(false);
            for (const char* field : {"CB1.LldvDetailLabels", "CB1.LldvDetailValues", "CB1.LldvDetailNote"})
              viewer->SetProperty(field, GetProperty(field));
            viewer->Open();
            for (const char* field : {"CB1.LldvDetailLabels", "CB1.LldvDetailValues", "CB1.LldvDetailNote"})
              viewer->SetProperty(field, CVariant{});
          }
          return true;
        }
      }
#endif
      if (m_viewControl.HasControl(CONTROL_SIMPLE_LIST))
      {
        int iAction = message.GetParam1();
        if (ACTION_SELECT_ITEM == iAction || ACTION_MOUSE_LEFT_CLICK == iAction)
        {
          int iSelected = m_viewControl.GetSelectedItem();
          if (iSelected >= 0 && iSelected < m_vecList->Size())
          {
            CFileItemPtr item(m_vecList->Get(iSelected));
            if (item->GetProperty("disabled").asBoolean())
              return true;
#ifdef HAVE_DVBRIDGE
#ifdef CB1_HAS_OMNIPHONY
            if (m_audioCircuits)
            {
              using namespace KODI::AUDIO::OMNIPHONY;
              const auto scene = Read();
              if (scene.serial == m_audioOwner && iSelected >= 0 && iSelected <= MONITOR)
                Choose(iSelected, m_audioOwner);
              else if (scene.serial == m_audioOwner && iSelected == MONITOR + 1 && !Busy() && scene.requested == scene.active)
                SaveDefault(scene.active, m_audioOwner == MusicSerial());
              return true;
            }
#endif
            if (m_cb1ShowingUpscalers && m_cb1SelectUpscaler)
            {
              if (item->HasProperty("CB1.UpscalerMethod"))
                m_cb1SelectUpscaler(
                    static_cast<int>(item->GetProperty("CB1.UpscalerMethod").asInteger()));
              return true;
            }
#endif
            if (m_multiSelection)
              item->Select(!item->IsSelected());
            else
            {
              for (int i = 0 ; i < m_vecList->Size() ; i++)
                m_vecList->Get(i)->Select(false);
              item->Select(true);
              OnSelect(iSelected);
            }
          }
        }
      }
      if (iControl == CONTROL_EXTRA_BUTTON2)
      {
        m_bButton2Pressed = true;
        if (m_multiSelection)
          m_bConfirmed = true;
        Close();
      }
      if (iControl == CONTROL_EXTRA_BUTTON)
      {
        m_selectedItem = nullptr;
        m_bButtonPressed = true;
        if (m_multiSelection)
          m_bConfirmed = true;
        Close();
      }
      else if (iControl == CONTROL_CANCEL_BUTTON)
      {
        m_selectedItem = nullptr;
        m_vecList->Clear();
        m_selectedItems.clear();
        m_bConfirmed = false;
        Close();
      }
    }
    break;
  case GUI_MSG_SETFOCUS:
    {
      if (m_viewControl.HasControl(message.GetControlId()))
      {
        if (m_vecList->IsEmpty())
        {
          if (m_bButtonEnabled)
            SET_CONTROL_FOCUS(CONTROL_EXTRA_BUTTON, 0);
          else
            SET_CONTROL_FOCUS(CONTROL_CANCEL_BUTTON, 0);
          return true;
        }
        if (m_viewControl.GetCurrentControl() != message.GetControlId())
        {
          m_viewControl.SetFocused();
          return true;
        }
      }
    }
    break;
  }

  return CGUIDialogBoxBase::OnMessage(message);
}

void CGUIDialogSelect::OnSelect(int idx)
{
  m_bConfirmed = true;
  Close();
}

bool CGUIDialogSelect::OnBack(int actionID)
{
#ifdef HAVE_DVBRIDGE
  if (NavigatePlaybackModes(ACTION_NAV_BACK))
    return true;
#endif
  m_selectedItem = nullptr;
  m_vecList->Clear();
  m_selectedItems.clear();
  m_bConfirmed = false;
  return CGUIDialogBoxBase::OnBack(actionID);
}

void CGUIDialogSelect::Reset()
{
#ifdef HAVE_DVBRIDGE
  m_playbackPage = CB1::ToneCurves::QuickSwitchPage::None;
  m_playbackFocus = m_activePlaybackRow = -1;
  m_playbackReceipt = {};
  m_playbackRefresh = {};
  m_openOnPlaybackUpscalers = false;
  m_openOnPlaybackAudio = false;
  m_audioCircuits.reset();
  m_audioOwner = 0;
  SetProperty("CB1.SwitchHasAudio", CVariant{});
  SetProperty("CB1.SwitchAudio", CVariant{});
  SetProperty("CB1.SwitchProfiles", CVariant{});
  SetProperty("CB1.SwitchHasUpscalers", CVariant{});
#endif
  m_bButtonEnabled = false;
  m_bButtonPressed = false;
  m_bButton2Enabled = false;
  m_bButton2Pressed = false;

  m_useDetails = false;
  m_multiSelection = false;
  m_focusToButton = false;
  m_selectedItem = nullptr;
  m_vecList->Clear();
  m_selectedItems.clear();
#ifdef HAVE_DVBRIDGE
  m_cb1OtherItems.reset();
  m_cb1SelectUpscaler = {};
  m_cb1ShowingUpscalers = false;
  SetProperty("CB1.SwitchTabs", CVariant{});
  SetProperty("CB1.SwitchUpscalers", CVariant{});
#endif
}

int CGUIDialogSelect::Add(const std::string& strLabel)
{
  CFileItemPtr pItem(new CFileItem(strLabel));
  m_vecList->Add(pItem);
  return m_vecList->Size() - 1;
}

int CGUIDialogSelect::Add(const CFileItem& item)
{
  m_vecList->Add(std::make_shared<CFileItem>(item));
  return m_vecList->Size() - 1;
}

void CGUIDialogSelect::SetItems(const CFileItemList& pList)
{
  m_vecList->Clear();
  m_vecList->Append(pList);

  m_viewControl.SetItems(*m_vecList);
}

int CGUIDialogSelect::GetSelectedItem() const
{
  return !m_selectedItems.empty() ? m_selectedItems[0] : -1;
}

const CFileItemPtr CGUIDialogSelect::GetSelectedFileItem() const
{
  if (m_selectedItem)
    return m_selectedItem;
  return std::make_shared<CFileItem>();
}

const std::vector<int>& CGUIDialogSelect::GetSelectedItems() const
{
  return m_selectedItems;
}

void CGUIDialogSelect::EnableButton(bool enable, int label)
{
  m_bButtonEnabled = enable;
  m_buttonLabel = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(label);
}

void CGUIDialogSelect::EnableButton(bool enable, const std::string& label)
{
  m_bButtonEnabled = enable;
  m_buttonLabel = label;
}

void CGUIDialogSelect::EnableButton2(bool enable, int label)
{
  m_bButton2Enabled = enable;
  m_button2Label = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(label);
}

void CGUIDialogSelect::EnableButton2(bool enable, const std::string& label)
{
  m_bButton2Enabled = enable;
  m_button2Label = label;
}

bool CGUIDialogSelect::IsButtonPressed()
{
  return m_bButtonPressed;
}

bool CGUIDialogSelect::IsButton2Pressed()
{
  return m_bButton2Pressed;
}

void CGUIDialogSelect::Sort(bool bSortOrder /*=true*/)
{
  m_vecList->Sort(SortBy::LABEL, bSortOrder ? SortOrder::ASCENDING : SortOrder::DESCENDING);
}

void CGUIDialogSelect::SetSelected(int iSelected)
{
  if (iSelected < 0 || iSelected >= m_vecList->Size() ||
      m_vecList->Get(iSelected).get() == NULL)
    return;

  // only set m_iSelected if there is no multi-select
  // or if it doesn't have a valid value yet
  // or if the current value is bigger than the new one
  // so that we always focus the item nearest to the beginning of the list
  if (!m_multiSelection || !m_selectedItem ||
      (!m_selectedItems.empty() && m_selectedItems.back() > iSelected))
    m_selectedItem = m_vecList->Get(iSelected);
  m_vecList->Get(iSelected)->Select(true);
  m_selectedItems.push_back(iSelected);
}

void CGUIDialogSelect::SetSelected(const std::string &strSelectedLabel)
{
  for (int index = 0; index < m_vecList->Size(); index++)
  {
    if (strSelectedLabel == m_vecList->Get(index)->GetLabel())
    {
      SetSelected(index);
      return;
    }
  }
}

void CGUIDialogSelect::SetSelected(const std::vector<int>& selectedIndexes)
{
  for (auto i : selectedIndexes)
    SetSelected(i);
}

void CGUIDialogSelect::SetSelected(const std::vector<std::string> &selectedLabels)
{
  for (const auto& label : selectedLabels)
    SetSelected(label);
}

void CGUIDialogSelect::SetUseDetails(bool useDetails)
{
  m_useDetails = useDetails;
}

void CGUIDialogSelect::SetMultiSelection(bool multiSelection)
{
  m_multiSelection = multiSelection;
}

void CGUIDialogSelect::SetButtonFocus(bool buttonFocus)
{
  m_focusToButton = buttonFocus;
}

CGUIControl *CGUIDialogSelect::GetFirstFocusableControl(int id)
{
  if (m_viewControl.HasControl(id))
    id = m_viewControl.GetCurrentControl();
  return CGUIDialogBoxBase::GetFirstFocusableControl(id);
}

void CGUIDialogSelect::OnWindowLoaded()
{
  CGUIDialogBoxBase::OnWindowLoaded();
  m_viewControl.Reset();
  m_viewControl.SetParentWindow(GetID());
  m_viewControl.AddView(GetControl(CONTROL_SIMPLE_LIST));
  m_viewControl.AddView(GetControl(CONTROL_DETAILED_LIST));
}

#ifdef HAVE_DVBRIDGE
void CGUIDialogSelect::SetPlaybackUpscalers(const CFileItemList& items,
                                             int selected,
                                             const std::string& input,
                                             const std::string& output,
                                             std::function<void(int)> selectUpscaler)
{
  if (items.IsEmpty())
    return;
  const int focus = std::clamp(selected, 0, items.Size() - 1);
  if (selected >= 0 && selected < items.Size())
    items.Get(selected)->Select(true);

  if (m_cb1ShowingUpscalers)
  {
    SetProperty("CB1.SwitchInput", input);
    SetProperty("CB1.SwitchOutput", output);
    SetItems(items);
    m_viewControl.SetSelectedItem(focus);
    return;
  }

  m_cb1OtherItems = std::make_unique<CFileItemList>();
  m_cb1OtherItems->Append(items);
  m_cb1OtherFocus = focus;
  m_cb1SelectUpscaler = std::move(selectUpscaler);
  m_cb1OtherInput = input;
  m_cb1OtherOutput = output;
  SetProperty("CB1.SwitchTabs", true);
  SetProperty("CB1.SwitchUpscalers", false);
  SetProperty("CB1.SwitchHasUpscalers", true);
}

void CGUIDialogSelect::ShowPlaybackAudio(bool show)
{
#ifdef CB1_HAS_OMNIPHONY
  if (show == static_cast<bool>(m_audioCircuits))
    return;
  if (show)
  {
    m_audioFocus = std::max(0, m_viewControl.GetSelectedItem());
    m_audioInput = GetProperty("CB1.SwitchInput").asString();
    m_audioOutput = GetProperty("CB1.SwitchOutput").asString();
    m_audioCircuits = std::move(m_vecList);
    m_vecList = std::make_unique<CFileItemList>();
    m_audioCurrent = m_audioDefault = -1;
    RefreshPlaybackAudio();
  }
  else
  {
    m_vecList = std::move(m_audioCircuits);
    SetProperty("CB1.SwitchInput", m_audioInput);
    SetProperty("CB1.SwitchOutput", m_audioOutput);
  }
  SetProperty("CB1.SwitchAudio", show);
  m_selectedItems.clear();
  m_selectedItem.reset();
  ResizePlaybackPanel();
  m_viewControl.SetItems(*m_vecList);
  m_viewControl.SetSelectedItem(std::max(0, show ? m_audioCurrent : m_audioFocus));
#endif
}

void CGUIDialogSelect::RefreshPlaybackAudio()
{
#ifdef CB1_HAS_OMNIPHONY
  using namespace KODI::AUDIO::OMNIPHONY;
  const auto scene = Read();
  if (scene.serial != m_audioOwner)
  {
    Close();
    return;
  }
  const int preferred = DefaultMode(m_audioOwner == MusicSerial());
  const auto& strings = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  const bool first = m_vecList->IsEmpty();
  if (first)
  {
    for (int id : {44802, 44803, 44804, 44859, 44806})
      m_vecList->Add(std::make_shared<CFileItem>(strings.Get(id)));
  }
  const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
  const bool busy = KODI::AUDIO::OMNIPHONY::Busy();
  if (first || scene.active != m_audioCurrent || preferred != m_audioDefault ||
      scene.generation != m_audioGeneration || now >= m_audioRefresh || busy != m_audioBusy)
  {
    m_audioGeneration = scene.generation;
    m_audioRefresh = now + 500;
    m_audioBusy = busy;
    const auto signal = GetSignal(m_audioOwner);
    SetProperty("CB1.SwitchInput", signal.input.empty() ? std::string{"—"} : signal.input);
    SetProperty("CB1.SwitchOutput", signal.output.empty() ? std::string{"—"} : signal.output);
    m_audioCurrent = scene.active;
    m_audioDefault = preferred;
    for (int row = 0; row < m_vecList->Size(); ++row)
    {
      const bool save = row == MONITOR + 1;
      const auto item = m_vecList->Get(row);
      const bool active = row == scene.active;
      const bool disabled = busy || (save ? scene.requested != scene.active : !signal.switchable);
      item->Select(active);
      item->SetProperty("disabled", disabled);
      item->SetProperty("CB1.TextColor", disabled ? "FFBEC7CB" : active ? "CB1Accent" : "FFF2F5F6");
      item->SetProperty("CB1.SwitchStatus", save ? (preferred == MONITOR ? "Monitor" : strings.Get(preferred == 0 ? 44802 : preferred == 1 ? 44813 : 44821)) :
          disabled ? strings.Get(40851) : active ? strings.Get(40878) : std::string{});
      item->SetLabel2(strings.Get(row == MONITOR ? 44860 : !signal.switchable ? 44808 :
                                  !scene.reason.empty() ? 44809 : save ? 44840 : 44807));
    }
  }
#endif
}

void CGUIDialogSelect::SwitchPlaybackPage(bool upscalers)
{
  if (!m_cb1OtherItems || upscalers == m_cb1ShowingUpscalers)
    return;
  const int nextFocus = m_cb1OtherFocus;
  m_cb1OtherFocus = std::max(0, m_viewControl.GetSelectedItem());
  m_vecList.swap(m_cb1OtherItems);
  auto oldInput = GetProperty("CB1.SwitchInput").asString();
  auto oldOutput = GetProperty("CB1.SwitchOutput").asString();
  SetProperty("CB1.SwitchInput", m_cb1OtherInput);
  SetProperty("CB1.SwitchOutput", m_cb1OtherOutput);
  m_cb1OtherInput = std::move(oldInput);
  m_cb1OtherOutput = std::move(oldOutput);
  m_cb1ShowingUpscalers = upscalers;
  SetProperty("CB1.SwitchUpscalers", upscalers);
  m_selectedItems.clear();
  m_selectedItem.reset();
  ResizePlaybackPanel();
  m_viewControl.SetItems(*m_vecList);
  m_viewControl.SetSelectedItem(std::clamp(nextFocus, 0, m_vecList->Size() - 1));
}

void CGUIDialogSelect::ResizePlaybackPanel()
{
  if (GetProperty("CB1.PlaybackModes").asBoolean())
  {
    constexpr int listTop = 144;
    constexpr int footerGap = 10;
    constexpr int footerHeight = 32;
    constexpr int footerBottom = 24;
    constexpr int padding = 24;
    constexpr int rowHeight = 38;
    constexpr int margin = 40;
    const bool hasFooter = std::any_of(m_vecList->begin(), m_vecList->end(),
                                       [](const auto& item) { return !item->GetLabel2().empty(); });
    const int spacing = listTop + padding;
    const int bottomMargin = hasFooter ? footerBottom + footerHeight + footerGap : margin;
    const int maxRows =
        std::max(1, (GetCoordsRes().iHeight - margin - bottomMargin - spacing) / rowHeight);
    const int visibleRows = m_cb1ShowingUpscalers ? std::min(maxRows, 9) : maxRows;
    const float rowsHeight = rowHeight * std::clamp(m_vecList->Size(), 1, visibleRows);
    const float height = spacing + rowsHeight;
    if (auto* group = GetControl(9100))
    {
      group->SetPosition(group->GetXPosition(), GetCoordsRes().iHeight - bottomMargin - height);
      group->SetHeight(height);
    }
    if (auto* background = GetControl(9101)) background->SetHeight(height);
    for (int id : {CONTROL_SIMPLE_LIST, CONTROL_DETAILED_LIST})
      if (auto* list = GetControl(id)) list->SetHeight(rowsHeight);
  }
}
#endif

void CGUIDialogSelect::OnInitWindow()
{
#ifdef HAVE_DVBRIDGE
  ResizePlaybackPanel();
#endif
  m_viewControl.SetItems(*m_vecList);
  m_selectedItems.clear();
  for(int i = 0 ; i < m_vecList->Size(); i++)
  {
    auto item = m_vecList->Get(i);
    if (item->IsSelected())
    {
      m_selectedItems.push_back(i);
      if (m_selectedItem == nullptr)
        m_selectedItem = item;
    }
  }
  m_viewControl.SetCurrentView(m_useDetails ? CONTROL_DETAILED_LIST : CONTROL_SIMPLE_LIST);

  SET_CONTROL_LABEL(
      CONTROL_NUMBER_OF_ITEMS,
      StringUtils::Format("{} {}", m_vecList->Size(),
                          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(127)));

  if (m_multiSelection)
    EnableButton(true, 186);

  if (m_bButtonEnabled)
  {
    SET_CONTROL_LABEL(CONTROL_EXTRA_BUTTON, m_buttonLabel);
    SET_CONTROL_VISIBLE(CONTROL_EXTRA_BUTTON);
  }
  else
    SET_CONTROL_HIDDEN(CONTROL_EXTRA_BUTTON);

  if (m_bButton2Enabled)
  {
    SET_CONTROL_LABEL(CONTROL_EXTRA_BUTTON2, m_button2Label);
    SET_CONTROL_VISIBLE(CONTROL_EXTRA_BUTTON2);
  }
  else
    SET_CONTROL_HIDDEN(CONTROL_EXTRA_BUTTON2);

  SET_CONTROL_LABEL(CONTROL_CANCEL_BUTTON,
                    CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(222));

  CGUIDialogBoxBase::OnInitWindow();
#ifdef HAVE_DVBRIDGE
  // Profile selection reopens this dialog. Crossing tabs is not a new panel.
  if (m_continuingQuickSwitch && GetProperty("CB1.PlaybackModes").asBoolean())
    ResetAnimation(ANIM_TYPE_WINDOW_OPEN);
  m_continuingQuickSwitch = false;
  m_motion.OnOpen(*this);
#endif

  // focus one of the buttons if explicitly requested
  // ATTENTION: this must be done after calling CGUIDialogBoxBase::OnInitWindow()
  if (m_focusToButton)
  {
    if (m_bButtonEnabled)
      SET_CONTROL_FOCUS(CONTROL_EXTRA_BUTTON, 0);
    else
      SET_CONTROL_FOCUS(CONTROL_CANCEL_BUTTON, 0);
  }

  // if nothing is selected, select first item
#ifdef HAVE_DVBRIDGE
  if (m_playbackFocus >= 0)
    m_viewControl.SetSelectedItem(m_playbackFocus);
  else
#endif
    m_viewControl.SetSelectedItem(std::max(GetSelectedItem(), 0));
#ifdef HAVE_DVBRIDGE
  if (m_openOnPlaybackAudio && m_audioOwner)
    ShowPlaybackAudio(true);
  else if (m_openOnPlaybackUpscalers)
    SwitchPlaybackPage(true);
#endif
}

void CGUIDialogSelect::OnDeinitWindow(int nextWindowID)
{
#ifdef HAVE_DVBRIDGE
  m_continuingQuickSwitch = GetProperty("CB1.PlaybackModes").asBoolean() &&
                            m_playbackPage != CB1::ToneCurves::QuickSwitchPage::None;
  m_motion.Reset();
#endif
  m_viewControl.Clear();
  CGUIDialogBoxBase::OnDeinitWindow(nextWindowID);
}

void CGUIDialogSelect::OnWindowUnload()
{
  CGUIDialogBoxBase::OnWindowUnload();
  m_viewControl.Reset();
}
