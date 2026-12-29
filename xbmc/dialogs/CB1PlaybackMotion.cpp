// SPDX-License-Identifier: GPL-2.0-or-later
#include "CB1PlaybackMotion.h"

#include "GUIInfoManager.h"
#include "SeekHandler.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/DataCacheCore.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIWindow.h"
#include "utils/StringUtils.h"
#include "utils/TimeUtils.h"
#include "utils/TransformMatrix.h"
#include "utils/Variant.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>

namespace
{
bool Reduced(CGUIWindow& window)
{
  return CServiceBroker::GetGUI()->GetInfoManager().EvaluateBool("Skin.HasSetting(Abyss.Reduce)",
                                                                window.GetID());
}

CRect PanelBounds(CGUIWindow& window)
{
  int id;
  if (window.GetProperty("CB1.PlaybackModes").asBoolean())
    id = 9100;
  else if (window.GetProperty("DV.Analyzer").asBoolean())
    id = 9602;
  else if (window.GetProperty("DV.Enhanced").asBoolean())
  {
    auto* dv = window.GetControl(9500);
    id = dv && dv->IsVisible() ? 9600 : 9601;
  }
  else
    return {};

  if (const auto* panel = window.GetControl(id))
  {
    const float x = panel->GetXPosition();
    const float y = panel->GetYPosition();
    return {x, y, x + panel->GetWidth(), y + panel->GetHeight()};
  }
  return {};
}

float EaseOut(float t)
{
  const float remaining = 1.0f - std::clamp(t, 0.0f, 1.0f);
  return 1.0f - remaining * remaining * remaining;
}
} // namespace

void CB1::PanelMotion::From(CGUIWindow& source)
{
  // Remote can select Analyzer immediately after opening Player Info in the same frame.
  if (!source.HasProcessed() || source.IsAnimating(ANIM_TYPE_WINDOW_OPEN) || Reduced(source))
    return;
  const CRect bounds = m_surface ? m_surface->GetRenderRect() : PanelBounds(source);
  Reset();
  m_origin = bounds;
  m_start = CTimeUtils::GetFrameTime();
}

void CB1::PanelMotion::Reset()
{
  m_origin = {};
  if (m_surface)
    m_surface->FreeResources();
  m_surface.reset();
}

void CB1::PanelMotion::OnOpen(CGUIWindow& window)
{
  if (m_origin.IsEmpty())
    return;
  if (PanelBounds(window).IsEmpty() || CTimeUtils::GetFrameTime() - m_start > 400)
    Reset();
  else
    window.ResetAnimation(ANIM_TYPE_WINDOW_OPEN);
}

void CB1::PanelMotion::Process(CGUIWindow& window, unsigned int now)
{
  if (m_origin.IsEmpty())
    return;

  const CRect target = PanelBounds(window);
  // A cancelled menu must not animate the next unrelated selection dialog.
  if (target.IsEmpty() || (!m_surface && now - m_start > 400))
  {
    Reset();
    return;
  }
  if (!m_surface)
  {
    const auto& palette = CServiceBroker::GetGUI()->GetColorManager().GetCB1Palette();
    CTextureInfo skin("special://xbmc/media/cb1/" + palette + "/cb1-switch-panel.png");
    skin.border = CRect(30, 30, 30, 30);
    m_surface.reset(CGUITexture::CreateTexture(m_origin.x1, m_origin.y1, m_origin.Width(),
                                               m_origin.Height(), skin));
    m_start = now;
  }

  window.MarkDirtyRegion();
  const float t = (now - m_start) / 180.f;
  if (t >= 1.f || !m_surface)
  {
    Reset();
    return;
  }

  // Morph only the nine-slice surface. Text and analyzer stay at native scale.
  const float progress = EaseOut(t);
  const auto mix = [progress](float a, float b) { return a + (b - a) * progress; };
  m_surface->SetPosition(mix(m_origin.x1, target.x1), mix(m_origin.y1, target.y1));
  m_surface->SetWidth(mix(m_origin.Width(), target.Width()));
  m_surface->SetHeight(mix(m_origin.Height(), target.Height()));
  m_alpha = EaseOut((t - 0.28f) / 0.72f);
  m_surface->SetAlpha(static_cast<unsigned char>(255 * (1.f - m_alpha * m_alpha)));
  m_surface->Process(now);
}

// Child controls cache their absolute transforms during Process. Apply the same
// transform there and in Render for the directly drawn analyzer.
void CB1::PanelMotion::Begin(bool drawSurface)
{
  if (!m_surface)
    return;
  if (drawSurface)
    m_surface->Render();
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  gfx.AddTransform(TransformMatrix::CreateFader(m_alpha));
  gfx.AddTransform(TransformMatrix::CreateTranslation(0, 7 * (1.f - m_alpha)));
}

void CB1::PanelMotion::End(CRect* region)
{
  if (!m_surface)
    return;
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  gfx.RemoveTransform();
  gfx.RemoveTransform();
  if (region)
    region->Union(gfx.GenerateAABB(m_surface->GetRenderRect()));
}

void CB1::SeekCursor::Update(CGUIWindow& window)
{
  // Opt in only through the skin's track, fill and cursor. Keep Kodi's mouse slider
  // and seek handler authoritative, including stacked movies and delayed steps.
  auto* track = window.GetControl(9870);
  auto* fill = window.GetControl(9871);
  auto* cursor = window.GetControl(9872);
  if (!track || !fill || !cursor || !track->IsVisible())
  {
    m_lastFrame = 0;
    return;
  }
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const double duration = g_application.GetTotalTime();
  if (!player || duration <= 0 || track->GetWidth() < cursor->GetWidth())
    return;

  const auto now = CTimeUtils::GetFrameTime();
  const int step = player->GetSeekHandler().GetSeekSize();
  const double time = g_application.GetTime();
  const auto fraction = [duration](double timeSec)
  {
    return static_cast<float>(std::clamp(timeSec / duration, 0.0, 1.0));
  };
  if (!m_lastFrame || !window.HasProcessed() || now - m_lastFrame > 400)
  {
    m_reduced = Reduced(window);
    m_caption = 0;
    m_step = 0;
    m_position = fraction(time);
    m_start = now - 196;
  }
  m_lastFrame = now;
  if (step != m_step && step != 0)
  {
    m_from = m_position;
    m_start = now;
  }
  m_step = step;
  const float target = fraction(time + step);
  const float mix = m_reduced ? 1.f : EaseOut((now - m_start) / 196.f);
  m_position = mix < 1.f ? m_from + (target - m_from) * mix : target;
  const float progress = track->GetWidth() * std::clamp(m_position, 0.f, 1.f);
  fill->SetWidth(std::max(progress, 0.01f));
  const float center = cursor->GetWidth() * 0.5f;
  cursor->SetPosition(progress - center, cursor->GetYPosition());
  if (auto* anchor = window.GetControl(9875))
    anchor->SetPosition(track->GetWidth() * fraction(time) - anchor->GetWidth() / 2,
                        anchor->GetYPosition());
  if (auto* bubble = window.GetControl(9873); bubble && bubble->GetWidth() <= track->GetWidth())
  {
    const float x = std::clamp(center - bubble->GetWidth() * 0.5f, center - progress,
                               center + track->GetWidth() - progress - bubble->GetWidth());
    bubble->SetPosition(x, bubble->GetYPosition());
    if (step != 0 || bubble->IsVisible())
    {
      const auto seconds = step ? step : CServiceBroker::GetDataCacheCore().GetSeekOffSet() / 1000;
      if (seconds && seconds != m_caption)
      {
        if (auto* text = dynamic_cast<CGUILabelControl*>(window.GetControl(9874)))
        {
          const bool minutes = seconds % 60 == 0;
          text->SetLabel(StringUtils::Format("{:+} {}", minutes ? seconds / 60 : seconds,
                                             minutes ? "min" : "s"));
          m_caption = seconds;
        }
      }
    }
  }
}
