/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
\file GUIFixedListContainer.h
\brief
*/

#include "GUIBaseContainer.h"
#include "guiinfo/GUIInfoLabel.h"

enum class FixedListAlignY
{
  CENTER = 0,
  TOP,
  BOTTOM,
};

/*!
 \ingroup controls
 \brief
 */
class CGUIFixedListContainer : public CGUIBaseContainer
{
public:
  CGUIFixedListContainer(int parentID,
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
                         FixedListAlignY alignY);
  ~CGUIFixedListContainer(void) override;
  CGUIFixedListContainer* Clone() const override { return new CGUIFixedListContainer(*this); }

  // The XML layout width is the minimum step. Item widths include the gutter.
  void SetPageScroll(bool enabled) { m_pageScroll = enabled && m_orientation == HORIZONTAL; }
  bool IsPageScroll() const { return m_pageScroll; }
  void SetItemWidth(const KODI::GUILIB::GUIINFO::CGUIInfoLabel& width) { m_itemWidth = width; }
  bool HasItemWidth() const { return m_orientation == HORIZONTAL && !m_itemWidth.IsEmpty(); }
  void SetItemFilters(const KODI::GUILIB::GUIINFO::CGUIInfoLabel& hideWatched,
                      const KODI::GUILIB::GUIINFO::CGUIInfoLabel& excludePaths);
  void FilterItems();
  float ItemWidth(int index) const;
  float DrawOffset(int offset, int cacheBefore) const;

  bool OnAction(const CAction &action) override;
  bool OnMessage(CGUIMessage& message) override;

protected:
  void Scroll(int amount) override;
  bool MoveDown(bool wrapAround) override;
  bool MoveUp(bool wrapAround) override;
  bool GetOffsetRange(int &minOffset, int &maxOffset) const override;
  void ValidateOffset() override;
  bool SelectItemFromPoint(const CPoint &point) override;
  int GetCursorFromPoint(const CPoint &point, CPoint *itemPoint = NULL) const override;
  void SelectItem(int item) override;
  void UpdatePageControl(int offset) override;
  bool HasNextPage() const override;
  bool HasPreviousPage() const override;
  int GetCurrentPage() const override;

private:
  /*!
   \brief Get the minimal and maximal cursor positions in the list

   As the fixed list cursor position may vary at the ends of the list based
   on the cursor range, this function computes the minimal and maximal positions
   based on the number of items in the list
   \param minCursor the minimal cursor position
   \param maxCursor the maximal cursor position
   \sa m_fixedCursor, m_cursorRange
   */
  void GetCursorRange(int &minCursor, int &maxCursor) const;

  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_itemWidth;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_hideWatched;
  KODI::GUILIB::GUIINFO::CGUIInfoLabel m_excludePaths;
  int m_fixedCursor; ///< default position the skinner wishes to use for the focused item
  int m_startCursorRange; ///< range that the focused item can vary when at the beginning end of the list
  int m_endCursorRange; ///< range that the focused item can vary when at the end of the list
  bool m_pageScroll{false};
  int PageStart(int item) const;
  FixedListAlignY m_alignY; //!< Vertical alignment of the items
};

