/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GUIBaseContainer.h"
#include "GUIControlGroup.h"
#include "GUIInfoManager.h"
#include "GUIListItem.h"
#include "GUITexture.h"
#include "ServiceBroker.h"
#include "guilib/GUIComponent.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <memory>

// CB1 Skins' 1080p library layout. Both views keep their native selection and input.
class CGUIPosterMotion final : public CGUIControlGroup
{
public:
  CGUIPosterMotion(int parent, int id, float width, float height, const std::string& enabled,
                   const std::string& rows)
    : CGUIControlGroup(parent, id, 0, 0, width, height)
  {
    auto& info = CServiceBroker::GetGUI()->GetInfoManager();
    m_enabled = info.Register(enabled, parent);
    if (!rows.empty())
      m_rows = info.Register(rows, parent);
  }

  CGUIPosterMotion(const CGUIPosterMotion& other)
    : CGUIControlGroup(other), m_enabled(other.m_enabled), m_rows(other.m_rows)
  {
  }

  CGUIPosterMotion* Clone() const override { return new CGUIPosterMotion(*this); }

  void FreeResources(bool immediately = false) override
  {
    Reset();
    CGUIControlGroup::FreeResources(immediately);
  }

  void Process(unsigned int now, CDirtyRegionList& dirty) override
  {
    auto* panel = dynamic_cast<CGUIBaseContainer*>(GetControl(51));
    auto* table = m_rows ? panel : dynamic_cast<CGUIBaseContainer*>(GetControl(50));
    const bool list = m_rows ? m_rows->Get(m_parentID) : table && table->IsVisible();
    auto* view = list ? table : panel;
    if (!view || !view->IsVisible() || !m_enabled)
    {
      Reset();
      CGUIControlGroup::Process(now, dirty);
      return;
    }

    const auto selected = view->GetListItem(0);
    const bool sameItem = selected && m_item.lock() == selected;
    const bool change = sameItem && list != m_list && m_enabled->Get(m_parentID);
    if (change)
    {
      // The shows provider switches layouts on a single panel.
      if (m_rows)
        view->UpdateVisibility(nullptr);
      view->RestorePosterCursor(list ? m_row : m_slot);
    }
    else if (!sameItem || list != m_list)
      Reset();
    if (!m_moving && !change)
      m_position = list ? 1.f : 0.f;
    if (change || m_moving)
    {
      // A repeated press changes only the direction on this timeline.
      const unsigned int elapsed = m_moving ? std::min(now - m_time, DURATION_MS) : 1;
      const float step = static_cast<float>(elapsed) / DURATION_MS;
      m_position = std::clamp(m_position + (list ? step : -step), 0.f, 1.f);
      m_moving = m_position > 0 && m_position < 1;
      MarkDirtyRegion();
    }

    m_time = now;
    m_list = list;
    m_item = selected;

    // Process the destination even while covered, so its layout and artwork are ready.
    auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
    TransformMatrix fade;
    fade.SetFader(list ? Smooth(m_position, .44f, .92f) : 1 - Smooth(m_position, 0, .23f));
    gfx.AddTransform(fade);
    CGUIControlGroup::Process(now, dirty);
    gfx.RemoveTransform();
    const int cursor = view->GetCursor();
    if (list)
      m_row = cursor;
    else
      m_slot = cursor;

    if (!m_moving)
    {
      m_cards.reset();
      return;
    }
    if (!m_cards)
      Capture(*view);
    Layout(now);
    m_renderRegion.Union(gfx.GenerateAABB(CRect(0, 198, m_width, m_height)));
  }

  void Render() override
  {
    CGUIControlGroup::Render();
    if (!m_cards)
      return;
    for (int i = 0; i < GRID_SLOTS; ++i)
    {
      if (i != m_slot)
        (*m_cards)[i].Render();
    }
    if (m_slot >= 0 && m_slot < GRID_SLOTS)
      (*m_cards)[m_slot].Render();
  }

private:
  static constexpr unsigned int DURATION_MS{440};
  static constexpr int GRID_SLOTS{12};
  static constexpr int LIST_ROWS{9};

  struct Card
  {
    std::unique_ptr<CGUITexture> poster;
    std::unique_ptr<CGUITexture> thumb;

    ~Card()
    {
      if (poster)
        poster->FreeResources();
      if (thumb)
        thumb->FreeResources();
    }

    void Render() const
    {
      if (poster)
        poster->Render();
      if (thumb)
        thumb->Render();
    }
  };

  static float Smooth(float p, float a, float b)
  {
    const float t = std::clamp((p - a) / (b - a), 0.f, 1.f);
    return t * t * (3 - 2 * t);
  }

  void Reset()
  {
    m_moving = false;
    m_slot = m_row = -1;
    m_cards.reset();
    m_item.reset();
  }

  static std::unique_ptr<CGUITexture> Texture(const std::string& file, bool thumb)
  {
    if (file.empty())
      return {};
    CTextureInfo info(file);
    info.useLarge = true;
    info.diffuse = thumb ? "abyss/tile.png" : "abyss/poster.png";
    auto texture = std::unique_ptr<CGUITexture>(
        CGUITexture::CreateTexture(0, 0, thumb ? 108 : 264, thumb ? 60 : 395, info));
    CAspectRatio aspect(CAspectRatio::SCALE);
    aspect.scaleDiffuse = false;
    texture->SetAspectRatio(aspect);
    // Share native artwork requests even when starting from a small thumbnail.
    texture->AllocResources();
    return texture;
  }

  void Capture(const CGUIBaseContainer& view)
  {
    m_cards = std::make_unique<std::array<Card, GRID_SLOTS>>();
    for (int i = 0; i < GRID_SLOTS; ++i)
    {
      const int offset = i - m_slot;
      const auto item = view.GetListItem(offset);
      if (!item)
        continue;
      auto& card = (*m_cards)[i];
      auto poster = item->GetArt("poster");
      if (poster.empty())
        poster = item->GetArt("tvshow.poster");
      if (poster.empty())
        poster = item->GetArt("thumb");
      card.poster = Texture(poster, false);
      if (offset && m_row + offset >= 0 && m_row + offset < LIST_ROWS)
      {
        auto thumb = item->GetArt("thumb");
        if (thumb.empty())
          thumb = item->GetArt("landscape");
        if (thumb.empty())
          thumb = item->GetArt("fanart");
        card.thumb = Texture(thumb, true);
      }
    }
  }

  static void Place(CGUITexture* texture, const CRect& rect, float alpha, unsigned int now)
  {
    if (!texture)
      return;
    texture->SetPosition(rect.x1, rect.y1);
    texture->SetWidth(rect.Width());
    texture->SetHeight(rect.Height());
    texture->SetAlpha(static_cast<unsigned char>(255 * std::clamp(alpha, 0.f, 1.f)));
    texture->Process(now);
  }

  void Layout(unsigned int now)
  {
    const float p = m_position;
    const float overlay = m_list ? 1 - Smooth(p, .80f, 1) : Smooth(p, 0, .16f);
    for (int i = 0; i < GRID_SLOTS; ++i)
    {
      auto& card = (*m_cards)[i];
      const float x = 100 + 291 * (i % 6);
      const float y = 218 + 515 * (i / 6);
      if (i == m_slot)
      {
        const float q = Smooth(p, .04f, .94f);
        const float z = Smooth(p, 0, .8f);
        const float left = std::lerp(x, 238.f, q);
        const float top = std::lerp(y, 266.f, q) - 80 * q * (1 - q);
        Place(card.poster.get(), {left, top, left + 264 + 77 * z, top + 395 + 117 * z}, overlay, now);
        continue;
      }

      const int row = m_row + i - m_slot;
      const bool shared = row >= 0 && row < LIST_ROWS;
      const float delay = .021f * i;
      const float move = Smooth(p, delay, delay + .65f);
      const float shrink = Smooth(p, delay, delay + .465f);
      const float mix = Smooth(p, delay + .31f, delay + .55f);
      const float cx = std::lerp(x + 132, 840.f, move);
      const float cy = std::lerp(y + 197.5f, 305.f + row * (m_rows ? 90 : 82), move);
      const float w = std::lerp(132.f, 54.f, shrink);
      const float h = std::lerp(197.5f, 30.f, shrink);
      const CRect rect(cx - w, cy - h, cx + w, cy + h);
      const float alpha = overlay * (shared ? 1.f : 1 - Smooth(p, .10f + delay, .47f + delay));
      Place(card.thumb.get(), rect, mix * alpha, now);
      const bool ready = card.thumb && card.thumb->ReadyToRender();
      Place(card.poster.get(), rect, alpha * (ready ? 1 - mix : 1), now);
    }
  }

  INFO::InfoPtr m_enabled;
  INFO::InfoPtr m_rows;
  std::weak_ptr<CGUIListItem> m_item;
  std::unique_ptr<std::array<Card, GRID_SLOTS>> m_cards;
  int m_slot{-1};
  int m_row{-1};
  unsigned int m_time{0};
  float m_position{0};
  bool m_list{false};
  bool m_moving{false};
};
