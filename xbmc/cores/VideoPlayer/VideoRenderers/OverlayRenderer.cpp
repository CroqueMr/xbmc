/*
 *      Initial code sponsored by: Voddler Inc (voddler.com)
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OverlayRenderer.h"

#include "OverlayRendererUtil.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayImage.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayLibass.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayStereoUtils.h"
#include "cores/VideoPlayer/DVDOverlayContainer.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "windowing/gbm/WinSystemGbmDVContext.h"
#endif

#include <algorithm>
#include <mutex>
#include <utility>

using namespace KODI;
using namespace OVERLAY;

COverlay::COverlay()
{
  m_x = 0.0f;
  m_y = 0.0f;
  m_width = 0.0f;
  m_height = 0.0f;
  m_type = TYPE_NONE;
  m_align = ALIGN_SCREEN;
  m_pos = POSITION_RELATIVE;
}

COverlay::~COverlay() = default;

void OVERLAY::MarkDirty()
{
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
}

unsigned int CRenderer::m_textureid = 1;

CRenderer::CRenderer()
{
  CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->RegisterObserver(this);
}

CRenderer::~CRenderer()
{
  CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->UnregisterObserver(this);
  Flush();
}

void CRenderer::AddOverlay(std::shared_ptr<CDVDOverlay> o, double pts, int index)
{
  std::unique_lock lock(m_section);

  SElement   e;
  e.pts = pts;
  e.overlay_dvd = std::move(o);
  m_buffers[index].push_back(e);
}

void CRenderer::UpdateOverlays(CDVDOverlayContainer& container, double pts, int index)
{
  const bool enabled = m_subtitlesEnabled;
  const double delay = m_subtitleDelay;
  std::vector<SElement> overlays;
  {
    std::unique_lock lock(container);

    // Keep cues until they expire on screen, not when a future frame is decoded.
    if (pts != DVD_NOPTS_VALUE)
      container.CleanUp(pts - delay);

    const double fileOffset = container.GetSubtitleFileTimeOffset();
    const auto overlayTime = [&](const CDVDOverlay& overlay) {
      return overlay.ToOverlayPts(overlay.bForced ? pts : pts - delay, fileOffset);
    };

    for (const auto& overlay : *container.GetOverlays())
    {
      if (!overlay->bForced && !enabled)
        continue;

      // An untimed disc page can change while waiting for a picture.
      // Timed pages and subtitle cues still require the new video clock.
      if (pts == DVD_NOPTS_VALUE)
      {
        if (!overlay->IsDiscMenu() || !overlay->IsOverlayType(DVDOVERLAY_TYPE_GROUP) ||
            overlay->iPTSStartTime > 0 || overlay->iPTSStopTime != 0)
          continue;
      }
      else
      {
        const double overlayPts = overlayTime(*overlay);
        if (overlay->iPTSStartTime > overlayPts ||
            (overlay->iPTSStopTime != 0 && overlay->iPTSStopTime <= overlayPts))
          continue;
      }

      const auto add = [&](const std::shared_ptr<CDVDOverlay>& item)
      {
        SElement element;
        element.pts = pts == DVD_NOPTS_VALUE ? 0 : overlayTime(*item);
        element.overlay_dvd = item;
        overlays.push_back(std::move(element));
      };
      if (overlay->IsOverlayType(DVDOVERLAY_TYPE_GROUP))
      {
        for (const auto& item : static_cast<const CDVDOverlayGroup&>(*overlay).m_overlays)
          add(item);
      }
      else
        add(overlay);
    }
  }

  std::unique_lock lock(m_section);
  if (!std::equal(overlays.begin(), overlays.end(), m_lastOverlaySelection.begin(),
                  m_lastOverlaySelection.end(),
                  [](const SElement& next, const std::weak_ptr<CDVDOverlay>& last) {
                    return next.overlay_dvd == last.lock();
                  }))
  {
    m_lastOverlaySelection.clear();
    for (const auto& element : overlays)
      m_lastOverlaySelection.emplace_back(element.overlay_dvd);
    MarkDirty();
  }
  m_buffers[index] = std::move(overlays);
}

void CRenderer::Release(std::vector<SElement>& list)
{
  list.clear();
}

void CRenderer::UnInit()
{
  if (m_saveSubtitlePosition)
  {
    m_saveSubtitlePosition = false;
    CDisplaySettings::GetInstance().UpdateCalibrations();
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
  }

  Flush();
}

void CRenderer::Flush()
{
  std::unique_lock lock(m_section);

  for(std::vector<SElement>& buffer : m_buffers)
    Release(buffer);

  Reset();
}

void CRenderer::Reset()
{
  ReleaseCache();
  m_subtitlePosition = 0;
  m_subtitlePosResInfo = -1;
}

void CRenderer::Release(int idx)
{
  std::unique_lock lock(m_section);
  Release(m_buffers[idx]);
}

void CRenderer::ReleaseCache()
{
  m_textureCache.clear();
  m_textureid++;
}

void CRenderer::ReleaseUnused()
{
  for (auto it = m_textureCache.begin(); it != m_textureCache.end(); )
  {
    bool found = false;
    for (auto& buffer : m_buffers)
    {
      for (auto& dvdoverlay : buffer)
      {
        if (dvdoverlay.overlay_dvd && dvdoverlay.overlay_dvd->m_textureid == it->first)
        {
          found = true;
          break;
        }
      }
      if (found)
        break;
    }
    if (!found)
    {
      it = m_textureCache.erase(it);
    }
    else
      ++it;
  }
}

void CRenderer::Render(int idx, float depth)
{
  std::unique_lock lock(m_section);
  PrepareBitmapBounds(idx);

  // during HDR composite the m_isHDROverlay overlays render via
  // RenderHDROverlays instead
  const bool hdrComposite = CServiceBroker::GetWinSystem()->IsHdrComposite() &&
      !ShouldConvertPQPaletteToSRGB(true);
  const RenderStereoView stereoView =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView();

  std::vector<SElement>& list = m_buffers[idx];
#ifdef HAVE_DVBRIDGE
  auto* window = hdrComposite && !list.empty()
                     ? dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
                           CServiceBroker::GetWinSystem())
                     : nullptr;
  // The disc menu is above the subtitle track, but below Kodi's controls.
  const bool pqMenu = window && list.size() > 1 && window->UsesPremultipliedGui() &&
                      window->HasDVBridgeScreenshot() &&
                      std::any_of(list.begin(), list.end(), [&](const SElement& entry) {
                        const auto& d = entry.overlay_dvd;
                        return d && d->IsDiscMenu() && d->IsOverlayType(DVDOVERLAY_TYPE_IMAGE) &&
                               static_cast<const CDVDOverlayImage&>(*d).m_isHDROverlay &&
                               KODI::VIDEO::SUBTITLES::ShouldRenderStereoOverlay(
                                   d->m_stereoView, stereoView, m_stereomode);
                      });
#endif
  for(std::vector<SElement>::iterator it = list.begin(); it != list.end(); ++it)
  {
    if (it->overlay_dvd)
    {
      std::shared_ptr<COverlay> o = Convert(*it);
      if (!o)
        continue;

      if (!KODI::VIDEO::SUBTITLES::ShouldRenderStereoOverlay(it->overlay_dvd->m_stereoView,
                                                             stereoView, m_stereomode))
        continue;

      const bool pq = hdrComposite && o->m_isHDROverlay;
#ifdef HAVE_DVBRIDGE
      const bool behindMenu = pqMenu && !pq && o->m_source == DVDOverlaySource::SUBTITLE;
      if ((pq || behindMenu) && window && window->BeginDVPQSubtitle(behindMenu))
      {
        Render(o.get());
        window->EndDVPQSubtitle();
        continue;
      }
#endif
      if (!pq)
        Render(o.get());
    }
  }

  m_lastDrawnPlaneOffset = m_subtitlePlaneOffset;

  ReleaseUnused();
}

// drawn onto the back buffer right after the video, bypassing the GUI
// FBO's sRGB->HDR conversion
void CRenderer::RenderHDROverlays(int idx)
{
  if (!CServiceBroker::GetWinSystem()->IsHdrComposite() || ShouldConvertPQPaletteToSRGB(true))
    return;
#ifdef HAVE_DVBRIDGE
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
          CServiceBroker::GetWinSystem()); window && window->HasDVBridgeScreenshot() &&
      window->DVPQSubtitlesReady())
    return;
#endif

  std::unique_lock lock(m_section);
  PrepareBitmapBounds(idx);

  const RenderStereoView stereoView =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView();

  std::vector<SElement>& list = m_buffers[idx];
  for (std::vector<SElement>::iterator it = list.begin(); it != list.end(); ++it)
  {
    if (it->overlay_dvd)
    {
      std::shared_ptr<COverlay> o = Convert(*it);
      if (!o || !o->m_isHDROverlay)
        continue;

      if (!KODI::VIDEO::SUBTITLES::ShouldRenderStereoOverlay(it->overlay_dvd->m_stereoView,
                                                             stereoView, m_stereomode))
        continue;

      Render(o.get());
    }
  }

  ReleaseUnused();
}

SRenderState CRenderer::ComputeBaseState(const COverlay* o) const
{
  SRenderState state;
  state.x = o->m_x;
  state.y = o->m_y;
  state.width = o->m_width;
  state.height = o->m_height;

  COverlay::EPosition pos = o->m_pos;
  COverlay::EAlign align = o->m_align;

  if (pos == COverlay::POSITION_RELATIVE)
  {
    float scale_x = 1.0;
    float scale_y = 1.0;
    float scale_w = 1.0;
    float scale_h = 1.0;

    if (align == COverlay::ALIGN_SCREEN || align == COverlay::ALIGN_SUBTITLE)
    {
      scale_x = m_rv.Width();
      scale_y = m_rv.Height();
      scale_w = scale_x;
      scale_h = scale_y;
    }
    else if (align == COverlay::ALIGN_SCREEN_AR)
    {
      // Align to screen by keeping aspect ratio to fit into the screen area
      float source_width = o->m_source_width > 0 ? o->m_source_width : m_rs.Width();
      float source_height = o->m_source_height > 0 ? o->m_source_height : m_rs.Height();
      float ratio = std::min<float>(m_rv.Width() / source_width, m_rv.Height() / source_height);
      scale_x = m_rv.Width();
      scale_y = m_rv.Height();
      scale_w = ratio;
      scale_h = ratio;
    }
    else if (align == COverlay::ALIGN_VIDEO)
    {
      scale_x = m_rs.Width();
      scale_y = m_rs.Height();
      scale_w = scale_x;
      scale_h = scale_y;
    }

    state.x *= scale_x;
    state.y *= scale_y;
    state.width *= scale_w;
    state.height *= scale_h;

    pos = COverlay::POSITION_ABSOLUTE;
  }

  if (pos == COverlay::POSITION_ABSOLUTE)
  {
    if (align == COverlay::ALIGN_SCREEN || align == COverlay::ALIGN_SCREEN_AR ||
        align == COverlay::ALIGN_SUBTITLE)
    {
      if (align == COverlay::ALIGN_SUBTITLE)
      {
        RESOLUTION_INFO resInfo = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
        state.x += m_rv.x1 + m_rv.Width() * 0.5f;
        state.y += m_rv.y1 + (resInfo.iSubtitles - resInfo.Overscan.top);
      }
      else
      {
        state.x += m_rv.x1;
        state.y += m_rv.y1;
      }
    }
    else if (align == COverlay::ALIGN_VIDEO)
    {
      float scale_x = m_rd.Width() / m_rs.Width();
      float scale_y = m_rd.Height() / m_rs.Height();

      if (o->m_pos == COverlay::POSITION_ABSOLUTE)
      {
        state.x -= m_rs.x1;
        state.y -= m_rs.y1;
      }
      state.x = m_rd.x1 + state.x * scale_x;
      state.y = m_rd.y1 + state.y * scale_y;
      state.width *= scale_x;
      state.height *= scale_y;
    }
  }

  return state;
}

namespace
{
CRect BitmapOverlayRect(const COverlay* overlay, const SRenderState& state)
{
  const bool centered = overlay->m_pos == COverlay::POSITION_RELATIVE;
  const float x = state.x - (centered ? state.width * 0.5f : 0.0f);
  const float y = state.y - (centered ? state.height * 0.5f : 0.0f);
  return CRect(x, y, x + state.width, y + state.height);
}
}

void CRenderer::PrepareBitmapBounds(int idx)
{
  m_bitmapBounds = CRect();
  if (!m_bitmapOptions.HasGeometry())
    return;
  const auto view = CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView();
  for (auto& element : m_buffers[idx])
  {
    if (!element.overlay_dvd || element.overlay_dvd->GetSource() != DVDOverlaySource::SUBTITLE ||
        !element.overlay_dvd->IsOverlayType(DVDOVERLAY_TYPE_IMAGE) ||
        !KODI::VIDEO::SUBTITLES::ShouldRenderStereoOverlay(element.overlay_dvd->m_stereoView,
                                                          view, m_stereomode))
      continue;
    auto overlay = Convert(element);
    if (overlay)
    {
      const auto rect = BitmapOverlayRect(overlay.get(), ComputeBaseState(overlay.get()));
      if (m_bitmapBounds.IsEmpty()) m_bitmapBounds = rect;
      else m_bitmapBounds.Union(rect);
    }
  }
}

void CRenderer::Render(COverlay* o)
{
  SRenderState state = ComputeBaseState(o);
  if (o->m_isBitmap && o->m_source == DVDOverlaySource::SUBTITLE && m_bitmapOptions.HasGeometry())
  {
    const CRect rect = SUBTITLES::BitmapRect(BitmapOverlayRect(o, state), m_bitmapBounds,
                                            m_rd, m_rv, m_bitmapOptions, o->m_source);
    const bool centered = o->m_pos == COverlay::POSITION_RELATIVE;
    state = {rect.x1 + (centered ? rect.Width() * 0.5f : 0.0f),
             rect.y1 + (centered ? rect.Height() * 0.5f : 0.0f), rect.Width(), rect.Height()};
  }

  state.x += SubtitleDepth(); // Keep the selected-picture MVC plane offset unchanged.

  o->Render(state);
}

float CRenderer::SubtitleDepth() const
{
  // The setting is what places a subtitle the title says nothing about - an external file,
  // a 2D disc, a stream that carries no depth of its own.
  if (!m_subtitlePlaneOffset)
    return static_cast<float>(GetStereoscopicDepth());

  if (*m_subtitlePlaneOffset == 0 || m_rs.Width() <= 0.0f)
    return 0.0f;

  const RenderStereoView view{CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView()};
  if (view == RenderStereoView::OFF)
    return 0.0f;

  // The plane is drawn over the video and the offset is in the video's pixels, so the two
  // scale alike. Shifting the left eye's copy right and the right eye's left is what puts
  // the subtitle in front of the screen.
  const float scale{m_rd.Width() / m_rs.Width()};

  return (view == RenderStereoView::LEFT ? 1.0f : -1.0f) *
         static_cast<float>(*m_subtitlePlaneOffset) * scale;
}

bool CRenderer::HasVisibleOverlay(int idx, bool* discMenu) const
{
  if (discMenu)
    *discMenu = false;

  std::unique_lock lock(m_section);
  if (idx < 0 || idx >= MAX_RENDER_BUFFERS)
    return false;

  bool visible = false;
  for (const auto& e : m_buffers[idx])
  {
    if (!e.overlay_dvd)
      continue;

    const CDVDOverlay& o = *e.overlay_dvd;
    // PGS/DVB and DVD SPU: ProcessOverlays inserts these into m_buffers
    // only at PTS values where the bitmap is on screen, so finding one
    // here means it is visible.
    const bool bitmap = o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE) ||
                        o.IsOverlayType(DVDOVERLAY_TYPE_SPU);

    // libass (TEXT/SSA): the container stays in m_buffers for the whole
    // video (iPTSStopTime=DVD_NOPTS_VALUE). Visibility means
    // ass_render_frame returned images for the current PTS, cached by
    // PrepareOverlays in e.renderedImages.
    const bool text = (o.IsOverlayType(DVDOVERLAY_TYPE_TEXT) ||
                       o.IsOverlayType(DVDOVERLAY_TYPE_SSA)) && e.renderedImages;
    if (!bitmap && !text)
      continue;
    if (!discMenu)
      return true;

    visible = true;
    if (o.IsDiscMenu())
    {
      *discMenu = true;
      break;
    }
  }
  return visible;
}

void CRenderer::SetVideoRect(CRect &source, CRect &dest, CRect &view)
{
  if (m_rv != view) // Screen resolution is changed
  {
    m_rv = view;
    OnViewChange();
  }
  m_rs = source;
  m_rd = dest;
}

void CRenderer::OnViewChange()
{
  m_isSettingsChanged = true;
}

void CRenderer::SetStereoMode(const std::string &stereomode)
{
  m_stereomode = stereomode;
}

void CRenderer::SetSubtitleVerticalPosition(const int value, bool save)
{
  std::unique_lock lock(m_section);
  m_subtitlePosition = value;

  if (save && m_subtitleAlign == SUBTITLES::Align::MANUAL)
  {
    m_subtitlePosResInfo = POSRESINFO_SAVE_CHANGES;
    // We save the value to XML file settings when playback is stopped
    // to avoid saving to disk too many times
    m_saveSubtitlePosition = true;
  }
}

void CRenderer::ResetSubtitlePosition()
{
  // In the 'pos' var the vertical margin has been substracted because
  // we need to know the actual text baseline position on screen
  int pos{0};
  m_saveSubtitlePosition = false;
  RESOLUTION_INFO resInfo = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();

  if (m_subtitleAlign == SUBTITLES::Align::MANUAL)
  {
    // The position must be fixed to match the subtitle calibration bar
    m_subtitleVerticalMargin = static_cast<int>(
        static_cast<float>(resInfo.iHeight) / 100 *
        CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetVerticalMarginPerc());

    m_subtitlePosResInfo = resInfo.iSubtitles;
    pos = resInfo.iSubtitles - m_subtitleVerticalMargin;
  }
  else
  {
    // The position must be relative to the screen frame
    m_subtitleVerticalMargin = static_cast<int>(
        static_cast<float>(m_rv.Height()) / 100 *
        CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetVerticalMarginPerc());

    m_subtitlePosResInfo = static_cast<int>(m_rv.Height());
    pos = static_cast<int>(m_rv.Height()) - m_subtitleVerticalMargin + resInfo.Overscan.top;
  }

  // Update player value (and callback to CRenderer::SetSubtitleVerticalPosition)
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  appPlayer->SetSubtitleVerticalPosition(pos, false);
}

void CRenderer::CreateSubtitlesStyle()
{
  m_overlayStyle = std::make_shared<SUBTITLES::STYLE::style>();
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()};

  m_overlayStyle->fontName = settings->GetFontName();
  m_overlayStyle->fontSize = static_cast<double>(settings->GetFontSize());

  SUBTITLES::FontStyle fontStyle = settings->GetFontStyle();
  if (fontStyle == SUBTITLES::FontStyle::BOLD_ITALIC)
    m_overlayStyle->fontStyle = SUBTITLES::STYLE::FontStyle::BOLD_ITALIC;
  else if (fontStyle == SUBTITLES::FontStyle::BOLD)
    m_overlayStyle->fontStyle = SUBTITLES::STYLE::FontStyle::BOLD;
  else if (fontStyle == SUBTITLES::FontStyle::ITALIC)
    m_overlayStyle->fontStyle = SUBTITLES::STYLE::FontStyle::ITALIC;

  m_overlayStyle->fontColor = settings->GetFontColor();
  m_overlayStyle->fontBorderSize = settings->GetBorderSize();
  m_overlayStyle->fontBorderColor = settings->GetBorderColor();
  m_overlayStyle->fontOpacity = settings->GetFontOpacity();

  SUBTITLES::BackgroundType backgroundType = settings->GetBackgroundType();
  if (backgroundType == SUBTITLES::BackgroundType::NONE)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::OUTLINE_NO_SHADOW;
  else if (backgroundType == SUBTITLES::BackgroundType::SHADOW)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::OUTLINE;
  else if (backgroundType == SUBTITLES::BackgroundType::BOX)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::BOX;
  else if (backgroundType == SUBTITLES::BackgroundType::SQUAREBOX)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::SQUARE_BOX;

  m_overlayStyle->backgroundColor = settings->GetBackgroundColor();
  m_overlayStyle->backgroundOpacity = settings->GetBackgroundOpacity();

  m_overlayStyle->shadowColor = settings->GetShadowColor();
  m_overlayStyle->shadowOpacity = settings->GetShadowOpacity();
  m_overlayStyle->shadowSize = settings->GetShadowSize();

  SUBTITLES::Align subAlign = settings->GetAlignment();
  if (subAlign == SUBTITLES::Align::TOP_INSIDE || subAlign == SUBTITLES::Align::TOP_OUTSIDE)
    m_overlayStyle->alignment = SUBTITLES::STYLE::FontAlign::TOP_CENTER;
  else
    m_overlayStyle->alignment = SUBTITLES::STYLE::FontAlign::SUB_CENTER;

  m_overlayStyle->assOverrideFont = settings->IsOverrideFonts();

  SUBTITLES::OverrideStyles overrideStyles = settings->GetOverrideStyles();
  if (overrideStyles == SUBTITLES::OverrideStyles::POSITIONS)
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::POSITIONS;
  else if (overrideStyles == SUBTITLES::OverrideStyles::STYLES)
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::STYLES;
  else if (overrideStyles == SUBTITLES::OverrideStyles::STYLES_POSITIONS)
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::STYLES_POSITIONS;
  else
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::DISABLED;

  // Changing vertical margin while in playback causes side effects when you
  // rewind the video, displaying the previous text position (test Libass 15.2)
  // for now vertical margin setting will be disabled during playback
  m_overlayStyle->marginVertical =
      static_cast<int>(SUBTITLES::STYLE::VIEWPORT_HEIGHT / 100 *
                       static_cast<double>(settings->GetVerticalMarginPerc()));

  m_overlayStyle->blur = settings->GetBlurSize();
  m_overlayStyle->lineSpacing = settings->GetLineSpacing();
}

void CRenderer::PrepareOverlays(int idx)
{
  std::unique_lock lock(m_section);
  if (idx < 0 || idx >= MAX_RENDER_BUFFERS)
    return;

  if (m_bitmapSettingsChanged.exchange(false))
  {
    auto options = CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetBitmapOptions();
    // Authoring is decoder-latched. Reselect the subtitle stream to change it.
    options.authoring = m_bitmapOptions.authoring;
    if (!(options == m_bitmapOptions))
    {
      const bool recolor = options.sdrBrightness != m_bitmapOptions.sdrBrightness ||
                           options.sdrSaturation != m_bitmapOptions.sdrSaturation ||
                           options.hdrBrightness != m_bitmapOptions.hdrBrightness ||
                           options.hdrSaturation != m_bitmapOptions.hdrSaturation;
      m_bitmapOptions = options;
      if (recolor)
      {
        for (auto it = m_textureCache.begin(); it != m_textureCache.end();)
          if (it->second && it->second->m_isBitmap &&
              it->second->m_source == DVDOverlaySource::SUBTITLE)
            it = m_textureCache.erase(it);
          else
            ++it;
      }
      MarkDirty();
    }
  }

  UpdateSubtitleStyle();
  SubtitleResolution resolution;
  UpdateSubtitlePosition(resolution);

  bool doMarkDirty = false;
  size_t bitmapCount = 0;
  bool hasVisible = false;
  for (auto& e : m_buffers[idx])
  {
    // Clear last frame's cached output; libass may have invalidated the
    // pointer on its next ass_render_frame call.
    // (assDetectChange is consumed by ConvertLibass, not here.)
    e.renderedImages = nullptr;

    if (!e.overlay_dvd)
      continue;

    CDVDOverlay& o = *e.overlay_dvd;

    // Compare already uploaded bitmaps too: a menu can remove only part of its page.
    if (o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE) || o.IsOverlayType(DVDOVERLAY_TYPE_SPU))
    {
      if (bitmapCount == m_previousBitmapOverlays.size())
      {
        m_previousBitmapOverlays.push_back(&o);
        doMarkDirty = true;
      }
      else if (m_previousBitmapOverlays[bitmapCount] != &o)
      {
        m_previousBitmapOverlays[bitmapCount] = &o;
        doMarkDirty = true;
      }
      ++bitmapCount;
      hasVisible = true;
      if (o.m_textureid == 0)
        doMarkDirty = true;
      continue;
    }

    if (!o.IsOverlayType(DVDOVERLAY_TYPE_TEXT) && !o.IsOverlayType(DVDOVERLAY_TYPE_SSA))
      continue;

    CDVDOverlayLibass& ovAss = static_cast<CDVDOverlayLibass&>(o);
    if (!ovAss.GetLibassHandler())
      continue;

    const SUBTITLES::STYLE::renderOpts rOpts{GetRenderOptions(ovAss, *m_overlayStyle, resolution)};
    e.renderedFrameWidth = rOpts.frameWidth;
    e.renderedFrameHeight = rOpts.frameHeight;

    // Pull the libass output for this PTS. Cached on the SElement until
    // ConvertLibass consumes it later in this frame's GUI walk.
    int currentChange = 0;
    e.renderedImages =
        ovAss.GetLibassHandler()->RenderImage(e.pts, rOpts, m_overlayStyle, &currentChange);
    if (e.renderedImages)
      hasVisible = true;
    if (currentChange > 0)
    {
      // Persist on the overlay so a skipped GUI render does not drop the change.
      ovAss.m_pendingChange = currentChange;
      doMarkDirty = true;
    }
  }

  if (bitmapCount < m_previousBitmapOverlays.size())
  {
    m_previousBitmapOverlays.resize(bitmapCount);
    doMarkDirty = true;
  }

  // A title may vary the plane offset every frame, moving the subtitle in depth without
  // touching its bitmap, which nothing else here would notice. Compared against what was
  // drawn rather than what was last seen, so a skipped GUI walk keeps asking.
  if (hasVisible && m_subtitlePlaneOffset != m_lastDrawnPlaneOffset)
    doMarkDirty = true;

  if (doMarkDirty)
    MarkDirty();
}

std::shared_ptr<COverlay> CRenderer::ConvertLibass(SElement& e)
{
  // If no images not execute the renderer
  if (!e.renderedImages)
    return nullptr;

  CDVDOverlayLibass& o = static_cast<CDVDOverlayLibass&>(*e.overlay_dvd);

  if (o.m_textureid)
  {
    if (o.m_pendingChange == 0)
    {
      std::map<unsigned int, std::shared_ptr<COverlay>>::iterator it =
          m_textureCache.find(o.m_textureid);
      if (it != m_textureCache.end())
        return it->second;
    }
  }

  std::shared_ptr<COverlay> overlay =
      COverlay::Create(e.renderedImages, e.renderedFrameWidth, e.renderedFrameHeight);

  m_textureCache[m_textureid] = overlay;
  o.m_textureid = m_textureid;
  m_textureid++;
  o.m_pendingChange = 0; // consume
  return overlay;
}

std::shared_ptr<COverlay> CRenderer::Convert(SElement& e)
{
  if (!e.overlay_dvd)
    return nullptr;

  CDVDOverlay& o = *e.overlay_dvd;
  std::shared_ptr<COverlay> r = NULL;

  if (o.IsOverlayType(DVDOVERLAY_TYPE_TEXT) || o.IsOverlayType(DVDOVERLAY_TYPE_SSA))
  {
    CDVDOverlayLibass& ovAss = static_cast<CDVDOverlayLibass&>(o);
    if (!ovAss.GetLibassHandler())
      return nullptr;

    // Build the COverlay from libass output PrepareOverlays cached on e
    // earlier this frame; avoids re-entering libass during render.
    r = ConvertLibass(e);

    if (!r)
      return nullptr;
  }
  else if (o.m_textureid)
  {
    std::map<unsigned int, std::shared_ptr<COverlay>>::iterator it =
        m_textureCache.find(o.m_textureid);
    if (it != m_textureCache.end())
      r = it->second;
  }

#if defined(HAS_GLES) || defined(HAS_GL)
  if (r && o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE) &&
      static_cast<CDVDOverlayImage&>(o).m_isHDROverlay &&
      r->m_paletteOutputState != BitmapPaletteOutputState())
  {
    // Configure/Reset can retain the same decoded image across output changes.
    // Rebuild just its upload conversions, never the film/decoder pipeline.
    m_textureCache.erase(o.m_textureid);
    r.reset();
  }
#endif
  if (r)
    return r;

  if (o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE))
    r = COverlay::Create(static_cast<CDVDOverlayImage&>(o), m_rs);
  else if (o.IsOverlayType(DVDOVERLAY_TYPE_SPU))
    r = COverlay::Create(static_cast<CDVDOverlaySpu&>(o));

  if (r)
  {
    r->m_source = o.GetSource();
    r->m_isBitmap = o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE);
  }

  m_textureCache[m_textureid] = r;
  o.m_textureid = m_textureid;
  m_textureid++;

  return r;
}

void CRenderer::Notify(const Observable& obs, const ObservableMessage msg)
{
  switch (msg)
  {
    case ObservableMessageSettingsChanged:
    {
      m_isSettingsChanged = true;
      m_bitmapSettingsChanged = true;
      break;
    }
    case ObservableMessagePositionChanged:
    {
      std::unique_lock lock(m_section);
      m_subtitlePosResInfo = POSRESINFO_UNSET;
      break;
    }
    default:
      break;
  }
}

void CRenderer::LoadSettings()
{
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()};
  m_subtitleHorizontalAlign = settings->GetHorizontalAlignment();
  m_subtitleAlign = settings->GetAlignment();
  ResetSubtitlePosition();
}

SUBTITLES::STYLE::renderOpts CRenderer::GetRenderOptions(const CDVDOverlayLibass& overlay,
                                                         const SUBTITLES::STYLE::style& style,
                                                         const SubtitleResolution& resolution) const
{
  SUBTITLES::STYLE::renderOpts rOpts;

  // Three rects: source (subtitle canvas), video (playing size), frame
  // (render target; may exceed video to include letterbox bars so libass
  // can place subtitles in them).
  rOpts.sourceWidth = m_rs.Width();
  rOpts.sourceHeight = m_rs.Height();
  rOpts.videoWidth = m_rd.Width();
  rOpts.videoHeight = m_rd.Height();
  rOpts.frameWidth = m_rv.Width();
  rOpts.frameHeight = m_rv.Height();

  // Render subtitle of half-sbs and half-ou video in full screen, not in half screen
  if (m_stereomode == "left_right" || m_stereomode == "right_left")
  {
    // only half-sbs video, sbs video don't need to change source size
    if (rOpts.sourceWidth / rOpts.sourceHeight < 1.2f)
      rOpts.sourceWidth = m_rs.Width() * 2;
  }
  else if (m_stereomode == "top_bottom" || m_stereomode == "bottom_top")
  {
    // only half-ou video, ou video don't need to change source size
    if (rOpts.sourceWidth / rOpts.sourceHeight > 2.5f)
      rOpts.sourceHeight = m_rs.Height() * 2;
  }

  rOpts.m_par = resolution.pixelRatio;

  // rOpts.position and margins (set to style) can invalidate the text
  // positions to subtitles type that make use of margins to position text on
  // the screen (e.g. ASS/WebVTT) then we allow to set them when position
  // override setting is enabled only
  if (overlay.IsForcedMargins())
  {
    rOpts.marginsMode = SUBTITLES::STYLE::MarginsMode::DISABLED;
  }
  else if (m_subtitleAlign == SUBTITLES::Align::MANUAL)
  {
    // When vertical margins are used Libass apply a displacement in percentage
    // of the height available to line position, this displacement causes
    // problems with subtitle calibration bar on Video Calibration window,
    // so when you moving the subtitle bar of the GUI the text will no longer
    // match the bar, this calculation compensates for the displacement.
    // Note also that the displacement compensation will cause a different
    // default position of the text, different from the other alignment positions
    double posPx = static_cast<double>(m_subtitlePosition - resolution.overscanTop);

    int assPlayResY = overlay.GetLibassHandler()->GetPlayResY();
    double assVertMargin =
        static_cast<double>(style.marginVertical) * (static_cast<double>(assPlayResY) / 720);
    double vertMarginScaled = assVertMargin / assPlayResY * static_cast<double>(rOpts.frameHeight);

    double pos = posPx / (static_cast<double>(rOpts.frameHeight) - vertMarginScaled);
    rOpts.position = 100 - pos * 100;
  }
  else if (m_subtitleAlign == SUBTITLES::Align::BOTTOM_OUTSIDE)
  {
    // To keep consistent the position of text as other alignment positions
    // we avoid apply the displacement compensation
    double posPx =
        static_cast<double>(m_subtitlePosition + m_subtitleVerticalMargin - resolution.overscanTop);
    rOpts.position = 100 - posPx / static_cast<double>(rOpts.frameHeight) * 100;
  }
  else if (m_subtitleAlign == SUBTITLES::Align::BOTTOM_INSIDE ||
           m_subtitleAlign == SUBTITLES::Align::TOP_INSIDE)
  {
    rOpts.marginsMode = SUBTITLES::STYLE::MarginsMode::INSIDE_VIDEO;
  }

  // Set the horizontal text alignment (currently used to improve readability on CC subtitles only)
  // This setting influence style->alignment property
  if (overlay.IsTextAlignEnabled())
  {
    if (m_subtitleHorizontalAlign == SUBTITLES::HorizontalAlign::LEFT)
      rOpts.horizontalAlignment = SUBTITLES::STYLE::HorizontalAlign::LEFT;
    else if (m_subtitleHorizontalAlign == SUBTITLES::HorizontalAlign::RIGHT)
      rOpts.horizontalAlignment = SUBTITLES::STYLE::HorizontalAlign::RIGHT;
    else
      rOpts.horizontalAlignment = SUBTITLES::STYLE::HorizontalAlign::CENTER;
  }

  return rOpts;
}

void CRenderer::UpdateSubtitleStyle()
{
  if (!m_overlayStyle || m_isSettingsChanged)
  {
    m_isSettingsChanged = false;
    LoadSettings();
    CreateSubtitlesStyle();
  }
}

void CRenderer::UpdateSubtitlePosition(SubtitleResolution& resolution)
{
  CWinSystemBase* const winSystem{CServiceBroker::GetWinSystem()};
  RESOLUTION_INFO resInfo = winSystem->GetGfxContext().GetResInfo();
  resolution.pixelRatio = resInfo.fPixelRatio;
  resolution.overscanTop = resInfo.Overscan.top;

  // m_rv is set after this runs on the first frame of a playback.
  if (m_subtitleAlign != SUBTITLES::Align::MANUAL && m_rv.IsEmpty())
    return;

  // Keep track of subtitle position value change,
  // can be changed by GUI Calibration or by window mode/resolution change or
  // by user manual change (e.g. keyboard shortcut).
  // ResetSubtitlePosition() records the calibration line for MANUAL, the frame height
  // otherwise.
  const int posResInfo = m_subtitleAlign == SUBTITLES::Align::MANUAL
                             ? resInfo.iSubtitles
                             : static_cast<int>(m_rv.Height());
  if (m_subtitlePosResInfo != posResInfo)
  {
    if (m_subtitlePosResInfo == POSRESINFO_SAVE_CHANGES)
    {
      // m_subtitlePosition has been changed
      // and has been requested to save the value to resInfo
      resInfo.iSubtitles = m_subtitlePosition + m_subtitleVerticalMargin;
      winSystem->GetGfxContext().SetResInfo(winSystem->GetGfxContext().GetVideoResolution(),
                                            resInfo);
      m_subtitlePosResInfo = m_subtitlePosition + m_subtitleVerticalMargin;
    }
    else
      ResetSubtitlePosition();
  }
}
