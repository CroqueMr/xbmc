/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIFixedListContainer.h"

#include "FileItem.h"
#include "GUIListItemLayout.h"
#include "URL.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"
#include "GUIMessage.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"

#include <algorithm>
#include <charconv>
#include <functional>

CGUIFixedListContainer::CGUIFixedListContainer(int parentID,
                                               int controlID,
                                               float posX,
                                               float posY,
                                               float width,
                                               float height,
                                               ORIENTATION orientation,
                                               const CScroller& scroller,
                                               int preloadItems,
                                               int fixedPosition,
                                               int startCursorRange,
                                               int endCursorRange,
                                               FixedListAlignY alignY)
  : CGUIBaseContainer(
        parentID, controlID, posX, posY, width, height, orientation, scroller, preloadItems)
{
  ControlType = GUICONTAINER_FIXEDLIST;
  m_type = VIEW_TYPE_LIST;
  m_fixedCursor = fixedPosition;
  m_startCursorRange = startCursorRange;
  m_endCursorRange = endCursorRange;
  m_alignY = alignY;
  SetCursor(m_fixedCursor);
}

CGUIFixedListContainer::~CGUIFixedListContainer(void) = default;

void CGUIFixedListContainer::SetItemFilters(
    const KODI::GUILIB::GUIINFO::CGUIInfoLabel& hideWatched,
    const KODI::GUILIB::GUIINFO::CGUIInfoLabel& excludePaths)
{
  m_hideWatched = hideWatched;
  m_excludePaths = excludePaths;
}

void CGUIFixedListContainer::FilterItems()
{
  // Filter a private list of references at provider refresh, before restoring
  // focus. Never mutate the library, the favourites or the shared file items.
  if (m_hideWatched.IsEmpty() && m_excludePaths.IsEmpty())
    return;
  const bool hideWatched = m_hideWatched.GetLabel(m_parentID) == "1";
  const auto& value = m_excludePaths.GetLabel(m_parentID);
  if (!hideWatched && value.empty())
    return;
  std::vector<std::string> folders;
  for (const auto& encoded : StringUtils::Split(value, '|'))
  {
    if (!encoded.empty())
      folders.emplace_back(CURL::Decode(encoded));
  }
  std::erase_if(m_items, [&](const auto& row)
  {
    if (!row || !row->IsFileItem())
      return false;
    const auto& file = static_cast<const CFileItem&>(*row);
    const auto* tag = file.GetVideoInfoTag();
    if (hideWatched && (tag ? tag->GetPlayCount() > 0 && !tag->GetResumePoint().IsSet()
                            : file.GetProperty("watched").asBoolean()))
      return true;
    if (folders.empty())
      return false;
    std::string path = file.GetProperty("librarypath").asString();
    if (path.empty())
      path = tag && !tag->GetPath().empty() ? tag->GetPath() : file.GetPath();
    return std::any_of(folders.begin(), folders.end(),
                       [&](const auto& dir) { return URIUtils::PathHasParent(path, dir); });
  });
}

float CGUIFixedListContainer::ItemWidth(int index) const
{
  const float step = m_layout->Size(HORIZONTAL);
  if (index < 0 || index >= static_cast<int>(m_items.size()))
    return step;
  const auto& text = m_itemWidth.GetItemLabel(m_items[index].get());
  int span{};
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, span);
  if (result.ec != std::errc{} || result.ptr != end || span < step || span > m_width)
    return step;
  return static_cast<float>(span);
}

float CGUIFixedListContainer::DrawOffset(int offset, int cacheBefore) const
{
  // Keep the original item-index scrollbar. Interpolate within the outgoing
  // item's actual span, including on a reversal midway through a slide.
  const float step = m_layout->Size(HORIZONTAL);
  const int anchor = offset + m_fixedCursor;
  float start = m_fixedCursor * step - (m_scroller.GetValue() / step - offset) * ItemWidth(anchor);
  for (int i = offset - cacheBefore; i < anchor; ++i)
    start -= ItemWidth(i);
  return start;
}

bool CGUIFixedListContainer::OnAction(const CAction &action)
{
  switch (action.GetID())
  {
  case ACTION_PAGE_UP:
    {
      SelectItem(std::max(GetSelectedItem() - GetPageSize(), 0));
      return true;
    }
    break;
  case ACTION_PAGE_DOWN:
    {
      SelectItem(std::min(GetSelectedItem() + GetPageSize(), static_cast<int>(m_items.size()) - 1));
      return true;
    }
    break;
    // smooth scrolling (for analog controls)
  case ACTION_SCROLL_UP:
    {
      m_analogScrollCount += action.GetAmount() * action.GetAmount();
      bool handled = false;
      while (m_analogScrollCount > 0.4f)
      {
        handled = true;
        m_analogScrollCount -= 0.4f;
        Scroll(-1);
      }
      return handled;
    }
    break;
  case ACTION_SCROLL_DOWN:
    {
      m_analogScrollCount += action.GetAmount() * action.GetAmount();
      bool handled = false;
      while (m_analogScrollCount > 0.4f)
      {
        handled = true;
        m_analogScrollCount -= 0.4f;
        Scroll(1);
      }
      return handled;
    }
    break;
  }
  return CGUIBaseContainer::OnAction(action);
}

bool CGUIFixedListContainer::OnMessage(CGUIMessage& message)
{
  if (message.GetControlId() == GetID() && message.GetMessage() == GUI_MSG_PAGE_CHANGE &&
      message.GetSenderId() == m_pageControl && IsVisible())
  {
    const int maxOffset = std::max(static_cast<int>(GetRows()) - GetPageSize(), 0);
    const int pageOffset = std::min(std::max(message.GetParam1(), 0), maxOffset);
    const int currentPageOffset =
        m_lastPageControlOffset.value_or(std::min(std::max(GetOffset(), 0), maxOffset));
    const int targetItem = GetSelectedItem() + pageOffset - currentPageOffset;
    if (pageOffset != currentPageOffset)
      StartPageChangeTimer();
    SelectItem(std::min(std::max(targetItem, 0), static_cast<int>(m_items.size()) - 1));
    m_lastPageControlOffset = pageOffset;
    return true;
  }

  return CGUIBaseContainer::OnMessage(message);
}

bool CGUIFixedListContainer::MoveUp(bool wrapAround)
{
  int item = GetSelectedItem();
  if (item > 0)
    SelectItem(item - 1);
  else if (wrapAround)
  {
    SelectItem((int)m_items.size() - 1);
    SetContainerMoving(-1);
  }
  else
    return false;
  return true;
}

bool CGUIFixedListContainer::MoveDown(bool wrapAround)
{
  int item = GetSelectedItem();
  if (item < (int)m_items.size() - 1)
    SelectItem(item + 1);
  else if (wrapAround)
  { // move first item in list
    SelectItem(0);
    SetContainerMoving(1);
  }
  else
    return false;
  return true;
}

void CGUIFixedListContainer::Scroll(int amount)
{
  // increase or decrease the offset within [-minCursor, m_items.size() - maxCursor]
  int minCursor, maxCursor;
  GetCursorRange(minCursor, maxCursor);
  const int nextCursor = GetCursor() + amount;
  int offset = GetOffset() + amount;
  if (offset < -minCursor)
  {
    offset = -minCursor;
    SetCursor(nextCursor < minCursor ? minCursor : nextCursor);
  }
  if (offset > (int)m_items.size() - 1 - maxCursor)
  {
    offset = m_items.size() - 1 - maxCursor;
    SetCursor(nextCursor > maxCursor ? maxCursor : nextCursor);
  }
  ScrollToOffset(offset);
}

int CGUIFixedListContainer::PageStart(int item) const
{
  const int count = m_endCursorRange + 1;
  if (!HasItemWidth())
    return item - item % count;

  // Widths include the trailing gutter. Anchor mixed pages to their
  // first item so reversing from a partial page finds the exact same group.
  const float available = m_width - 2 * m_fixedCursor * m_layout->Size(HORIZONTAL);
  int start = 0;
  float used = 0;
  for (int i = 0; i <= item; ++i)
  {
    const float span = ItemWidth(i);
    if (used + span > available || i - start == count)
    {
      start = i;
      used = 0;
    }
    used += span;
  }
  return start;
}

bool CGUIFixedListContainer::GetOffsetRange(int& minOffset, int& maxOffset) const
{
  if (m_pageScroll)
  {
    minOffset = -m_fixedCursor;
    maxOffset = std::max(static_cast<int>(m_items.size()) - 1, 0) - m_fixedCursor;
    return true;
  }
  GetCursorRange(minOffset, maxOffset);
  minOffset = -minOffset;
  maxOffset = m_items.size() - maxOffset - 1;
  return true;
}

void CGUIFixedListContainer::ValidateOffset()
{
  if (!m_layout) return;
  // ensure our fixed cursor position is valid
  if (m_fixedCursor >= m_itemsPerPage)
    m_fixedCursor = m_itemsPerPage - 1;
  if (m_fixedCursor < 0)
    m_fixedCursor = 0;
  // compute our minimum and maximum cursor positions
  int minCursor, maxCursor;
  GetCursorRange(minCursor, maxCursor);
  // assure our cursor is between these limits
  SetCursor(std::max(GetCursor(), minCursor));
  SetCursor(std::min(GetCursor(), maxCursor));
  int minOffset, maxOffset;
  GetOffsetRange(minOffset, maxOffset);
  // and finally ensure our offset is valid
  // don't validate offset if we are scrolling in case the tween image exceed <0, 1> range
  if (GetOffset() > maxOffset || (!m_scroller.IsScrolling() && m_scroller.GetValue() > maxOffset * m_layout->Size(m_orientation)))
  {
    SetOffset(std::max(-minCursor, maxOffset));
    m_scroller.SetValue(GetOffset() * m_layout->Size(m_orientation));
  }
  if (GetOffset() < minOffset || (!m_scroller.IsScrolling() && m_scroller.GetValue() < minOffset * m_layout->Size(m_orientation)))
  {
    SetOffset(minOffset);
    m_scroller.SetValue(GetOffset() * m_layout->Size(m_orientation));
  }
}

int CGUIFixedListContainer::GetCursorFromPoint(const CPoint &point, CPoint *itemPoint) const
{
  if (!m_focusedLayout || !m_layout)
    return -1;
  int minCursor, maxCursor;
  GetCursorRange(minCursor, maxCursor);
  if (HasItemWidth())
  {
    if (point.y < 0 || point.y >= m_height)
      return -1;
    float x = point.x - m_fixedCursor * m_layout->Size(HORIZONTAL);
    for (int cursor = m_fixedCursor; x >= 0 && cursor <= maxCursor; ++cursor)
    {
      const auto width = ItemWidth(GetOffset() + cursor);
      if (x < width)
      {
        if (itemPoint)
          *itemPoint = CPoint(x, point.y);
        return cursor;
      }
      x -= width;
    }
    return -1;
  }
  // see if the point is either side of our focus range
  float start = (minCursor + 0.2f) * m_layout->Size(m_orientation);
  float end = (maxCursor - 0.2f) * m_layout->Size(m_orientation) + m_focusedLayout->Size(m_orientation);
  float pos = (m_orientation == VERTICAL) ? point.y : point.x;
  if (pos >= start && pos <= end)
  { // select the appropriate item
    pos -= minCursor * m_layout->Size(m_orientation);
    for (int row = minCursor; row <= maxCursor; row++)
    {
      const CGUIListItemLayout *layout = (row == GetCursor()) ? m_focusedLayout : m_layout;
      if (pos < layout->Size(m_orientation))
      {
        if (!InsideLayout(layout, point))
          return -1;
        return row;
      }
      pos -= layout->Size(m_orientation);
    }
  }
  return -1;
}

bool CGUIFixedListContainer::SelectItemFromPoint(const CPoint &point)
{
  if (HasItemWidth())
  {
    const int cursor = GetCursorFromPoint(point);
    if (cursor < 0)
      return false;
    SetCursor(cursor);
    return true;
  }

  if (!m_focusedLayout || !m_layout)
    return false;

  MarkDirtyRegion();

  const float mouse_scroll_speed = 0.25f;
  const float mouse_max_amount = 1.5f;
  float sizeOfItem = m_layout->Size(m_orientation);
  int minCursor, maxCursor;
  GetCursorRange(minCursor, maxCursor);
  float start = (minCursor + 0.2f) * sizeOfItem;
  float end = (maxCursor - 0.2f) * sizeOfItem + m_focusedLayout->Size(m_orientation);
  float pos = (m_orientation == VERTICAL) ? point.y : point.x;
  if (pos < start && GetOffset() > -minCursor)
  { // scroll backward
    if (!InsideLayout(m_layout, point))
      return false;
    float amount = std::min((start - pos) / sizeOfItem, mouse_max_amount);
    m_analogScrollCount += amount * amount * mouse_scroll_speed;
    if (m_analogScrollCount > 1)
    {
      ScrollToOffset(GetOffset() - 1);
      m_analogScrollCount = 0;
    }
    return true;
  }
  else if (pos > end && GetOffset() + maxCursor < (int)m_items.size() - 1)
  {
    if (!InsideLayout(m_layout, point))
      return false;
    // scroll forward
    float amount = std::min((pos - end) / sizeOfItem, mouse_max_amount);
    m_analogScrollCount += amount * amount * mouse_scroll_speed;
    if (m_analogScrollCount > 1)
    {
      ScrollToOffset(GetOffset() + 1);
      m_analogScrollCount = 0;
    }
    return true;
  }
  else
  { // select the appropriate item
    int cursor = GetCursorFromPoint(point);
    if (cursor < 0)
      return false;
    // calling SelectItem() here will focus the item and scroll, which isn't really what we're after
    SetCursor(cursor);
    return true;
  }
}

void CGUIFixedListContainer::SelectItem(int item)
{
  // Check that GetOffset() is valid
  ValidateOffset();
  // only select an item if it's in a valid range
  if (item >= 0 && item < (int)m_items.size())
  {
    m_lastPageControlOffset.reset();

    // Select the item requested - we first set the cursor position
    // which may be different at either end of the list, then the offset
    int minCursor, maxCursor;
    GetCursorRange(minCursor, maxCursor);

    int cursor;
    if (m_pageScroll && m_layout)
      cursor = m_fixedCursor + item - PageStart(item);
    else if ((int)m_items.size() - 1 - item <= maxCursor - m_fixedCursor)
      cursor = std::max(m_fixedCursor, maxCursor + item - (int)m_items.size() + 1);
    else if (item <= m_fixedCursor - minCursor)
      cursor = std::min(m_fixedCursor, minCursor + item);
    else
      cursor = m_fixedCursor;
    if (cursor != GetCursor())
      SetContainerMoving(cursor - GetCursor());
    SetCursor(cursor);
    ScrollToOffset(item - GetCursor());
    MarkDirtyRegion();
  }
}

void CGUIFixedListContainer::UpdatePageControl(int offset)
{
  const int maxOffset = std::max(static_cast<int>(GetRows()) - GetPageSize(), 0);
  const int pageOffset = std::min(std::max(offset, 0), maxOffset);
  if (m_pageControl && m_lastPageControlOffset != pageOffset)
  {
    CGUIMessage msg(GUI_MSG_ITEM_SELECT, GetID(), m_pageControl, pageOffset);
    SendWindowMessage(msg);
    m_lastPageControlOffset = pageOffset;
  }
}

bool CGUIFixedListContainer::HasPreviousPage() const
{
  return (GetOffset() > 0);
}

bool CGUIFixedListContainer::HasNextPage() const
{
  return (GetOffset() < static_cast<int>(m_items.size()) - GetPageSize() &&
          static_cast<int>(m_items.size()) >= GetPageSize());
}

int CGUIFixedListContainer::GetCurrentPage() const
{
  const int pageSize = GetPageSize();
  int offset = CorrectOffset(GetOffset(), GetCursor());
  if (offset + pageSize - GetCursor() >= static_cast<int>(GetRows())) // last page
    return (GetRows() + pageSize - 1) / pageSize;
  return offset / pageSize + 1;
}

void CGUIFixedListContainer::GetCursorRange(int &minCursor, int &maxCursor) const
{
  minCursor = std::max(m_fixedCursor - m_startCursorRange, 0);
  maxCursor = std::min(m_fixedCursor + m_endCursorRange, m_itemsPerPage);

  if (m_items.empty())
  {
    minCursor = m_fixedCursor;
    maxCursor = m_fixedCursor;
    return;
  }

  if (m_pageScroll)
  {
    minCursor = m_fixedCursor;
    return;
  }

  if (HasItemWidth() && m_layout)
  {
    // At the end, let focus walk through exactly the trailing items that fit.
    // The two symmetric margins can show a cropped neighbour.
    float available = m_width - 2 * m_fixedCursor * m_layout->Size(HORIZONTAL);
    const int limit = maxCursor;
    minCursor = maxCursor = m_fixedCursor;
    for (int i = static_cast<int>(m_items.size()) - 1; i >= 0 && maxCursor < limit; --i)
    {
      available -= ItemWidth(i);
      if (available < 0)
        break;
      if (i + 1 < static_cast<int>(m_items.size()))
        ++maxCursor;
    }
    return;
  }

  std::function<void(int& minCursor, int& maxCursor, int fixedCursor)> fn;

  switch (m_alignY)
  {
    case FixedListAlignY::CENTER:
      fn = [](int& minCursor, int& maxCursor, int fixedCursor)
      {
        if (maxCursor - fixedCursor > fixedCursor - minCursor)
          maxCursor--;
        else
          minCursor++;
      };
      break;
    case FixedListAlignY::TOP:
      fn = [](int& minCursor, int& maxCursor, int fixedCursor) { maxCursor--; };
      break;
    case FixedListAlignY::BOTTOM:
      fn = [](int& minCursor, int& maxCursor, int fixedCursor) { minCursor++; };
      break;
    default:
      // unknown value: nothing can be done, exit to avoid an infinite loop.
      return;
  }

  while (maxCursor - minCursor > static_cast<int>(m_items.size()) - 1)
    fn(minCursor, maxCursor, m_fixedCursor);
}
