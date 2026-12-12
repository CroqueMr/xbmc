/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "cores/VideoPlayer/DVDOverlayContainer.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRenderer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "windowing/WinSystem.h"

#include <memory>
#include <vector>

#include <gtest/gtest.h>

class TestOverlayRenderer : public testing::Test
{
  class WindowSystem : public CWinSystemBase
  {
  public:
    bool CreateNewWindow(const std::string&, bool, RESOLUTION_INFO&) override { return true; }
    bool ResizeWindow(int, int, int, int) override { return true; }
    bool SetFullScreen(bool, RESOLUTION_INFO&, bool) override { return true; }
    void Register(IDispResource*) override {}
    void Unregister(IDispResource*) override {}
  };

  class GUI : public CGUIComponent
  {
  public:
    GUI() : CGUIComponent(false)
    {
      m_pWindowManager = std::make_unique<CGUIWindowManager>();
      CServiceBroker::RegisterGUI(this);
    }
  };

  void SetUp() override
  {
    m_previousWindowSystem = CServiceBroker::GetWinSystem();
    m_previousGUI = CServiceBroker::GetGUI();
    CServiceBroker::RegisterWinSystem(&m_windowSystem);
    m_gui = std::make_unique<GUI>();
  }

  void TearDown() override
  {
    m_gui.reset();
    if (m_previousGUI)
      CServiceBroker::RegisterGUI(m_previousGUI);
    if (m_previousWindowSystem)
      CServiceBroker::RegisterWinSystem(m_previousWindowSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

  WindowSystem m_windowSystem;
  CWinSystemBase* m_previousWindowSystem{};
  CGUIComponent* m_previousGUI{};
  std::unique_ptr<GUI> m_gui;
};

namespace
{
class TestRenderer : public OVERLAY::CRenderer
{
public:
  VecOverlays Selected(int index) const
  {
    VecOverlays result;
    for (const auto& element : m_buffers[index])
      result.push_back(element.overlay_dvd);
    return result;
  }

  double Timestamp(int index, size_t overlay) const { return m_buffers[index][overlay].pts; }
};

std::shared_ptr<CDVDOverlay> Cue(DVDOverlayType type, double start, double stop)
{
  auto cue = std::make_shared<CDVDOverlay>(type);
  cue->iPTSStartTime = start;
  cue->iPTSStopTime = stop;
  return cue;
}
} // namespace

TEST_F(TestOverlayRenderer, RefreshPausedSubtitles)
{
  for (const auto type : {DVDOVERLAY_TYPE_TEXT, DVDOVERLAY_TYPE_SSA, DVDOVERLAY_TYPE_IMAGE})
  {
    CDVDOverlayContainer container;
    TestRenderer renderer;
    const auto first = Cue(type, 9000000, 11000000);
    container.ProcessAndAddOverlayIfValid(first);
    renderer.SetSubtitlesEnabled(true);
    renderer.UpdateOverlays(container, 10000000, 0);
    ASSERT_EQ(renderer.Selected(0), VecOverlays{first});

    renderer.SetSubtitlesEnabled(false);
    renderer.UpdateOverlays(container, 10000000, 0);
    EXPECT_TRUE(renderer.Selected(0).empty());

    renderer.SetSubtitlesEnabled(true);
    renderer.UpdateOverlays(container, 10000000, 0);
    ASSERT_EQ(renderer.Selected(0), VecOverlays{first});
    EXPECT_DOUBLE_EQ(renderer.Timestamp(0, 0), 10000000);

    container.ClearSubtitles();
    renderer.UpdateOverlays(container, 10000000, 0);
    EXPECT_TRUE(renderer.Selected(0).empty());

    const auto second = Cue(type, 8000000, 12000000);
    container.ProcessAndAddOverlayIfValid(second);
    renderer.UpdateOverlays(container, 10000000, 0);
    ASSERT_EQ(renderer.Selected(0), VecOverlays{second});
    EXPECT_DOUBLE_EQ(renderer.Timestamp(0, 0), 10000000);

    renderer.UpdateOverlays(container, 10500000, 1);
    EXPECT_EQ(renderer.Selected(1), VecOverlays{second});
    renderer.SetSubtitlesEnabled(false);
    renderer.UpdateOverlays(container, 10500000, 1);
    EXPECT_TRUE(renderer.Selected(1).empty());
  }
}

TEST_F(TestOverlayRenderer, UsesPresentedTimestampAndPreservesForcedOverlays)
{
  CDVDOverlayContainer container;
  TestRenderer renderer;
  const auto current = Cue(DVDOVERLAY_TYPE_IMAGE, 7000000, 9000000);
  const auto future = Cue(DVDOVERLAY_TYPE_IMAGE, 12000000, 14000000);
  const auto forced = Cue(DVDOVERLAY_TYPE_IMAGE, 10000000, 11000000);
  forced->bForced = true;
  forced->SetDiscMenu(true);
  container.ProcessAndAddOverlayIfValid(current);
  container.ProcessAndAddOverlayIfValid(future);
  container.ProcessAndAddOverlayIfValid(forced);
  renderer.SetSubtitleDelay(2000000);
  renderer.SetSubtitlesEnabled(true);

  renderer.UpdateOverlays(container, 10000000, 0);
  ASSERT_EQ(renderer.Selected(0), (VecOverlays{current, forced}));
  EXPECT_DOUBLE_EQ(renderer.Timestamp(0, 0), 8000000);
  EXPECT_DOUBLE_EQ(renderer.Timestamp(0, 1), 10000000);

  renderer.SetSubtitlesEnabled(false);
  renderer.UpdateOverlays(container, 10000000, 0);
  EXPECT_EQ(renderer.Selected(0), VecOverlays{forced});
  renderer.SetSubtitlesEnabled(true);
  renderer.UpdateOverlays(container, 10000000, 0);
  EXPECT_EQ(renderer.Selected(0), (VecOverlays{current, forced}));

  renderer.UpdateOverlays(container, 11000000, 0);
  EXPECT_TRUE(renderer.Selected(0).empty());
  renderer.UpdateOverlays(container, DVD_NOPTS_VALUE, 0);
  EXPECT_TRUE(renderer.Selected(0).empty());
  renderer.UpdateOverlays(container, 14000000, 1);
  EXPECT_EQ(renderer.Selected(1), VecOverlays{future});
}

TEST_F(TestOverlayRenderer, RefreshesBitmapGroups)
{
  CDVDOverlayContainer container;
  TestRenderer renderer;
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->iPTSStartTime = 9000000;
  group->iPTSStopTime = 11000000;
  group->m_overlays = {Cue(DVDOVERLAY_TYPE_IMAGE, 9000000, 11000000),
                       Cue(DVDOVERLAY_TYPE_IMAGE, 9000000, 11000000)};
  container.ProcessAndAddOverlayIfValid(group);
  renderer.SetSubtitlesEnabled(true);
  renderer.UpdateOverlays(container, 10000000, 0);
  EXPECT_EQ(renderer.Selected(0), group->m_overlays);

  renderer.SetSubtitlesEnabled(false);
  renderer.UpdateOverlays(container, 10000000, 0);
  EXPECT_TRUE(renderer.Selected(0).empty());
}
