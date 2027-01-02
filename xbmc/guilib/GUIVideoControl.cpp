/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIVideoControl.h"

#include "GUIComponent.h"
#include "GUITexture.h"
#include "GUIWindowManager.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "input/actions/ActionIDs.h"
#include "input/mouse/MouseEvent.h"
#include "utils/ColorUtils.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>

using namespace KODI;

CGUIVideoControl::CGUIVideoControl(int parentID, int controlID, float posX, float posY, float width, float height)
    : CGUIControl(parentID, controlID, posX, posY, width, height)
{
  ControlType = GUICONTROL_VIDEO;
}

CGUIVideoControl::~CGUIVideoControl(void) = default;

void CGUIVideoControl::Process(unsigned int currentTime, CDirtyRegionList &dirtyregions)
{
  //! @todo Proper processing which marks when its actually changed. Just mark always for now.
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  // Only fire for single-plane renderers where video draws via the GUI walk.
  // See CGUIWindowFullScreen::Process for full rationale.
  if (!appPlayer->IsRenderingVideoLayer())
    MarkDirtyRegion();

  if (!m_viewZoom.IsEmpty())
  {
    const int percent = std::clamp(m_viewZoom.GetIntValue(GetParentID()), 100, 400);
    if (percent != m_zoomPercent)
    {
      m_zoomPercent = percent;
      m_inset.ScrollTo((percent - 100) / 200.0f);
    }
    m_inset.Update(currentTime);
  }

  CGUIControl::Process(currentTime, dirtyregions);
}

void CGUIVideoControl::Render()
{
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
      RENDER_ORDER_FRONT_TO_BACK)
    return;
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer->IsRenderingVideo())
  {
    if (!appPlayer->IsPausedPlayback())
    {
      auto& appComponents = CServiceBroker::GetAppComponents();
      const auto appPower = appComponents.GetComponent<CApplicationPowerHandling>();
      appPower->ResetScreenSaver();
    }

    auto& graphics = CServiceBroker::GetWinSystem()->GetGfxContext();
    auto& windowedVideo = CServiceBroker::GetGUI()->GetWindowManager().GetWindowedVideoComposite();
    const bool composited = windowedVideo.Active() && !appPlayer->IsRenderingVideoLayer();
    const auto opacity = graphics.MergeAlpha(0xFF000000) >> 24;
    const float depth = graphics.GetTransformDepth();
    const float inset = appPlayer->IsRenderingVideoLayer() ? 0.0f : m_inset.GetValue();
    CRect clip;
    if (composited || inset > 0)
    {
      CRect local(m_posX, m_posY, m_posX + m_width, m_posY + m_height);
      if (!local.IsEmpty())
      {
        CRect uv(0, 0, 1, 1);
        graphics.ClipRect(local, uv);
        if (!local.IsEmpty())
          clip = graphics.GenerateAABB(local);
      }
      clip.Intersect(GetRenderRegion());
      clip.Intersect(graphics.GetScissors());
    }
    // Zoom the picture about its centre, keeping this control's original aperture.
    graphics.SetViewWindow(m_posX - inset * m_width, m_posY - inset * m_height,
                           m_posX + (1 + inset) * m_width, m_posY + (1 + inset) * m_height);
    TransformMatrix mat;
    graphics.SetTransform(mat, 1.0, 1.0);

    KODI::UTILS::COLOR::Color alpha = composited ? opacity : graphics.MergeAlpha(0xFF000000) >> 24;
    const bool curvePreview = appPlayer->CurvePreviewToken() && GetID() == 90 &&
        (GetParentID() == 12991 || GetParentID() == 12994);
    if (appPlayer->IsRenderingVideoLayer() || curvePreview)
    {
      CRect old = CServiceBroker::GetWinSystem()->GetGfxContext().GetScissors();
      CRect region = GetRenderRegion();
      region.Intersect(old);
      CServiceBroker::GetWinSystem()->GetGfxContext().SetScissors(region);

      // with dual pass rendering, we need to "clear" with a quad, as we need to conserve the already rendered layers
      if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
          RENDER_ORDER_BACK_TO_FRONT)
        CGUITexture::DrawQuad(region, 0x00000000, nullptr, nullptr, -1.0f, false);
      else if (CServiceBroker::GetWinSystem()->GetGfxContext().GetRenderOrder() ==
               RENDER_ORDER_ALL_BACK_TO_FRONT)
        CServiceBroker::GetWinSystem()->GetGfxContext().Clear(0);
      CServiceBroker::GetWinSystem()->GetGfxContext().SetScissors(old);
    }
    else
    {
      if (composited)
      {
        windowedVideo.BeginControl(graphics.GetViewWindow(), clip, depth, static_cast<uint8_t>(opacity));
        appPlayer->Render(false, alpha);
        windowedVideo.EndControl();
      }
      else if (inset <= 0)
        appPlayer->Render(false, alpha);
      else if (!clip.IsEmpty())
      {
        // Direct rendering bypasses GUI texture clipping. Keep the parent aperture.
        const CRect previous = graphics.GetScissors();
        graphics.SetScissors(clip);
        appPlayer->Render(false, alpha);
        graphics.SetScissors(previous);
      }
    }

    graphics.RemoveTransform();
  }
  CGUIControl::Render();
}

void CGUIVideoControl::RenderEx()
{
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer->IsRenderingVideo())
    appPlayer->Render(false, 255, false);

  CGUIControl::RenderEx();
}

EVENT_RESULT CGUIVideoControl::OnMouseEvent(const CPoint& point, const MOUSE::CMouseEvent& event)
{
  const auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (!appPlayer->IsPlayingVideo())
    return EVENT_RESULT_UNHANDLED;
  if (event.m_id == ACTION_MOUSE_LEFT_CLICK)
  { // switch to fullscreen
    CGUIMessage message(GUI_MSG_FULLSCREEN, GetID(), GetParentID());
    CServiceBroker::GetGUI()->GetWindowManager().SendMessage(message);
    return EVENT_RESULT_HANDLED;
  }
  return EVENT_RESULT_UNHANDLED;
}

bool CGUIVideoControl::CanFocus() const
{ // unfocusable
  return false;
}

bool CGUIVideoControl::CanFocusFromPoint(const CPoint &point) const
{ // mouse is allowed to focus this control, but it doesn't actually receive focus
  return IsVisible() && HitTest(point);
}
