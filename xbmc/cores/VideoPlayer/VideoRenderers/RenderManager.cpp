/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "RenderManager.h"

#ifdef HAVE_DVBRIDGE
#include "UpscalerSettings.h"
#endif
#ifdef HAVE_DVBRIDGE
#include "NativePeakLookahead.h"
#endif

/* to use the same as player */
#include "../VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayImage.h"
#include "RenderFactory.h"
#include "RenderFlags.h"
#include "ServiceBroker.h"
#include "application/Application.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/capture/CaptureBlit.h"
#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CaptureService.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "threads/SingleLock.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include "guilib/GUIComponent.h"
#include "guilib/GUITexture.h"
#include "guilib/GUIWindowManager.h"
#ifdef CB1_HAS_HDR10_AI
#include "guilib/WindowIDs.h"
#if defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GLES)
#include "HwDecRender/RendererVAAPIGLES.h"
#elif defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GL)
#include "HwDecRender/RendererVAAPIGL.h"
#endif
#endif
#ifdef HAVE_DVBRIDGE
#include "cores/DataCacheCore.h"
#if defined(HAVE_GBM) && defined(HAS_GLES)
#include "LinuxRendererGLES.h"
#endif
#include "cores/VideoPlayer/DVDCodecs/Video/DVOutputSettings.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "settings/DisplaySettings.h"
#endif
#if defined(HAVE_GBM)
#include "windowing/gbm/WinSystemGbmDVContext.h"
#endif

using namespace std::chrono_literals;

void CRenderManager::CClockSync::Reset()
{
  m_error = 0;
  m_errCount = 0;
  m_syncOffset = 0;
  m_hasOffset = false;
  m_enabled = false;
  m_cb1Phase = false;
#ifdef HAVE_DVBRIDGE
  m_cb1Latency.Reset();
  m_cb1LatencyActive = false;
#endif
}

CRenderManager::CRenderManager(CDVDClock& clock, IRenderMsg* player, CDVDOverlayContainer& overlays)
  : m_overlayContainer(overlays),
    m_dvdClock(clock),
    m_playerPort(player)
{
}

CRenderManager::~CRenderManager()
{
  delete m_pRenderer;
}

void CRenderManager::GetVideoRect(CRect& source, CRect& dest, CRect& view) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->GetVideoRect(source, dest, view);
}

float CRenderManager::GetAspectRatio() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetAspectRatio();
  else
    return 1.0f;
}

unsigned int CRenderManager::GetOrientation() const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->GetOrientation();
  else
    return 0;
}

void CRenderManager::SetVideoSettings(const CVideoSettings& settings)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
  {
    m_pRenderer->SetVideoSettings(settings);
  }
}

bool CRenderManager::Configure(const VideoPicture& picture, float fps, unsigned int orientation,
                               int buffers, bool* retryAfterSync)
{
  if (retryAfterSync)
    *retryAfterSync = false;

  // check if something has changed
  {
    std::unique_lock lock(m_statelock);

    if (!m_bRenderGUI)
      return true;

    if (m_renderState == STATE_CONFIGURED && m_pRenderer != nullptr &&
        m_picture.IsSameParams(picture) && m_orientation == orientation &&
        m_NumberBuffers == buffers && !m_pRenderer->ConfigChanged(picture))
    {
      if (m_fps != fps)
      {
        CLog::Log(LOGDEBUG, "CRenderManager::Configure - framerate changed from {:4.2f} to {:4.2f}",
                  m_fps, fps);
        m_fps = fps;
        m_pRenderer->SetFps(fps);
        RequestResolutionUpdate();
        // Clear stale vsync/late-frame state from the old framerate; CheckEnableClockSync() will recalibrate on the next FrameMove on the main thread.
        std::unique_lock lock2(m_presentlock);
        m_clockSync.Reset();
        m_dvdClock.SetVsyncAdjust(0);
        m_lateframes = -1;
      }
      return true;
    }
  }

  CLog::Log(LOGDEBUG,
            "CRenderManager::Configure - change configuration. {}x{}. display: {}x{}. framerate: "
            "{:4.2f}.",
            picture.iWidth, picture.iHeight, picture.iDisplayWidth, picture.iDisplayHeight, fps);

  // make sure any queued frame was fully presented
  {
    std::unique_lock lock(m_presentlock);
    XbmcThreads::EndTime<> endtime(5000ms);
#ifdef CB1_HAS_HDR10_AI
    // The decoder cannot supply the next lookahead picture until Configure returns.
    m_aiDraining = true;
#endif
    m_forceNext = true;
    while (m_presentstep != PRESENT_IDLE && !endtime.IsTimePast())
    {
#ifdef CB1_HAS_HDR10_AI
      // Only the video worker can consume GENERAL_RESYNC after the first presentation.
      if (retryAfterSync && !m_showVideo && m_aiGuiReady && m_pRenderer &&
          m_pRenderer->HDR10AILookahead())
      {
        *retryAfterSync = true;
        break;
      }
#endif
      m_presentevent.wait(lock, endtime.GetTimeLeft());
    }
    m_forceNext = false;
#ifdef CB1_HAS_HDR10_AI
    m_aiDraining = false;
#endif
    if (m_presentstep != PRESENT_IDLE)
    {
      if (!retryAfterSync || !*retryAfterSync)
        CLog::Log(LOGWARNING, "CRenderManager::Configure - timeout waiting for state");
      return false;
    }
  }

  {
    std::unique_lock lock(m_statelock);
#ifdef CB1_HAS_HDR10_AI
    m_aiSameInputReconfigure = m_renderState == STATE_CONFIGURED &&
        m_picture.IsSameParams(picture) && m_orientation == orientation && m_NumberBuffers == buffers;
#endif
    m_picture.SetParams(picture);
    m_nativeDVRate = false;
    m_p20MonoRate = false;
#ifdef HAVE_DVBRIDGE
    m_nativeDVRate = DVBRIDGE::WantsNativeOutput(&picture);
    m_p20MonoRate = picture.doviSourceInfo.profile == 20 && picture.doviSourceInfo.p20Dolby;
    // A late switch from stereo to one eye can leave the display at 120 Hz.
    // Request a timing change without authorising DV on the current mode.
    if (!m_nativeDVRate && m_p20MonoRate && picture.stereoMode.empty() &&
        DVBRIDGE::P20CompatibleRate(fps) > 0.0)
    {
      const auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
          CServiceBroker::GetWinSystem());
      if (window)
      {
        const auto preferences = DVBRIDGE::FrameOutputSettings();
        const auto reason = window->SelectedDVOutput(&picture).reason;
        const auto caps = window->GetDVOutputCapabilities(&picture, true);
        if (preferences.hdr10TransportFallback || preferences.output == DVBRIDGE::OutputMode::HDR10)
          m_nativeDVRate = !caps.stereoSource && caps.hdr10 && !caps.HDR10DepthLimited() &&
                           reason == DVBRIDGE::OutputReason::NoHDR10Transport;
        else if (DVBRIDGE::TransportForMode(preferences.output) == DVBRIDGE::OutputTransport::TVLed)
          m_nativeDVRate = !caps.stereoSource && caps.nativeDV &&
                           reason == DVBRIDGE::OutputReason::NoDVTransport;
      }
    }
#endif
    m_fps = fps;
    m_orientation = orientation;
    m_NumberBuffers  = buffers;
    m_renderState = STATE_CONFIGURING;
    m_stateEvent.Reset();
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_pConfigPicture = std::make_unique<VideoPicture>();
    m_pConfigPicture->CopyRef(picture);

    std::unique_lock lock2(m_presentlock);
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  const bool finished = m_stateEvent.Wait(1000ms);
  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED)
  {
    if (!finished)
      CancelPendingConfigure();
    CLog::Log(LOGWARNING, "CRenderManager::Configure - {}",
              finished ? "failed to configure" : "timeout waiting for configure");
    return false;
  }

  return true;
}

// The caller holds m_statelock. A late GUI tick must not configure a cancelled picture.
void CRenderManager::CancelPendingConfigure()
{
  if (m_renderState != STATE_CONFIGURING)
    return;

  std::unique_lock lock(m_presentlock);
  m_pConfigPicture.reset();
  m_renderState = STATE_UNCONFIGURED;
  m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();
  m_stateEvent.Set();
}

bool CRenderManager::Configure()
{
  // lock all interfaces
  std::unique_lock lock(m_statelock);
  std::unique_lock lock2(m_presentlock);
  std::unique_lock lock3(m_datalock);
  if (m_renderState != STATE_CONFIGURING)
    return false;

#if defined(CB1_HAS_HDR10_AI) && defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GLES)
  auto* vaapi = dynamic_cast<CRendererVAAPIGLES*>(m_pRenderer);
  using DVHandoff = CRendererVAAPIGLES::DVHandoff;
  const auto retained = vaapi ? vaapi->RetainDVOutput(*m_pConfigPicture, m_fps, m_orientation)
                              : DVHandoff::None;
#elif defined(CB1_HAS_HDR10_AI) && defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GL)
  auto* vaapi = dynamic_cast<CRendererVAAPIGL*>(m_pRenderer);
  using DVHandoff = CRendererVAAPIGL::DVHandoff;
  const auto retained = vaapi ? vaapi->RetainDVOutput(*m_pConfigPicture, m_fps, m_orientation)
                              : DVHandoff::None;
#endif
  if (m_pRenderer)
  {
#ifdef CB1_HAS_HDR10_AI
    if (m_aiSameInputReconfigure)
      m_pRenderer->PreserveHDR10AIOutputOnReconfigure(*m_pConfigPicture);
#endif
    DeleteRenderer();
  }

#if defined(HAVE_DVBRIDGE) && defined(HAVE_GBM) && (defined(HAS_GLES) || defined(HAS_GL))
  // The old renderer can request an asynchronous restore in its destructor.
  // Leave this picture queued until the GUI presents the restored output.
  if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
          CServiceBroker::GetWinSystem()); window && window->DeferRendererForOutputRestore())
    return false;
#endif

  CreateRenderer();
  if (m_pRenderer)
  {
    m_pRenderer->SetVideoSettings(m_playerPort->GetVideoSettings());
    m_pRenderer->SetContainerCrop(m_pConfigPicture->containerCrop);
  }
  bool result;
#if defined(CB1_HAS_HDR10_AI) && defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GLES)
  if (retained == DVHandoff::Native || retained == DVHandoff::HDR10)
  {
    auto* successor = dynamic_cast<CRendererVAAPIGLES*>(m_pRenderer);
    result = successor && successor->ConfigureWithHandoff(*m_pConfigPicture, m_fps, m_orientation,
                                                          retained);
  }
  else
#elif defined(CB1_HAS_HDR10_AI) && defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GL)
  if (retained == DVHandoff::Native || retained == DVHandoff::HDR10)
  {
    auto* successor = dynamic_cast<CRendererVAAPIGL*>(m_pRenderer);
    result = successor && successor->ConfigureWithHandoff(*m_pConfigPicture, m_fps, m_orientation,
                                                          retained);
  }
  else
#endif
    result = m_pRenderer && m_pRenderer->Configure(*m_pConfigPicture, m_fps, m_orientation);

#if defined(CB1_HAS_HDR10_AI) && defined(HAVE_LIBVA) && defined(HAVE_GBM) && \
    (defined(HAS_GLES) || defined(HAS_GL))
  if (retained == DVHandoff::HDR10 && !result)
  {
    auto* window = CServiceBroker::GetWinSystem();
    window->SetGuiCompositing(0);
    window->SetHDR(nullptr);
    window->SetColorimetry(nullptr);
    window->SetVideoOutput(nullptr);
  }
  else if (retained != DVHandoff::None && !result)
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
            CServiceBroker::GetWinSystem()))
      window->StopDVBridgePlayback();
#endif
  if (result)
  {
    CRenderInfo info = m_pRenderer->GetRenderInfo();
    int renderbuffers = info.max_buffer_size;
    m_QueueSize = renderbuffers;
    if (m_NumberBuffers > 0)
      m_QueueSize = std::min(m_NumberBuffers, renderbuffers);

    if(m_QueueSize < 2)
    {
      m_QueueSize = 2;
      CLog::Log(LOGWARNING, "CRenderManager::Configure - queue size too small ({}, {}, {})",
                m_QueueSize, renderbuffers, m_NumberBuffers);
    }

    m_pRenderer->SetBufferSize(m_QueueSize);
    m_pRenderer->Update();

    m_playerPort->UpdateRenderInfo(info);
    m_playerPort->UpdateGuiRender(true);
    m_playerPort->UpdateVideoRender(m_pRenderer->VideoBypassesFramebuffer());

    m_queued.clear();
    for (auto& slot : m_Queue) slot.sourceSideData.reset();
#ifdef CB1_HAS_HDR10_AI
    ResetHDR10AIQueue();
#endif
    m_discard.clear();
    m_free.clear();
    m_presentsource = 0;
    m_presentedOverlaysValid = false;
    m_presentsourcePast = -1;
    for (int i=1; i < m_QueueSize; i++)
      m_free.push_back(i);

    m_bRenderGUI = true;
    RequestResolutionUpdate();
    m_presentstep = PRESENT_IDLE;
    m_presentpts = DVD_NOPTS_VALUE;
    m_lateframes = -1;
    m_presentevent.notifyAll();
    m_renderedDebugOverlay = false;
    m_renderDebug = false;
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
    m_overlays.Reset();
    OVERLAY::MarkDirty();
    m_overlays.SetStereoMode(m_picture.stereoMode);

    m_renderState = STATE_CONFIGURED;

    CLog::Log(LOGDEBUG, "CRenderManager::Configure - {}", m_QueueSize);
  }
  else
  {
    m_renderState = STATE_UNCONFIGURED;
    m_presentstep = PRESENT_IDLE;
    m_presentevent.notifyAll();
  }

  m_pConfigPicture.reset();

  m_stateEvent.Set();
  m_playerPort->VideoParamsChange();
  return result;
}

bool CRenderManager::IsConfigured() const
{
  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_CONFIGURED)
    return true;
  else
    return false;
}

void CRenderManager::ShowVideo(bool enable)
{
  m_showVideo = enable;
  if (!enable)
    DiscardBuffer();
}

void CRenderManager::FrameWait(std::chrono::milliseconds duration)
{
  XbmcThreads::EndTime<> timeout{duration};
  std::unique_lock lock(m_presentlock);
  while(m_presentstep == PRESENT_IDLE && !timeout.IsTimePast())
    m_presentevent.wait(lock, timeout.GetTimeLeft());
}

bool CRenderManager::IsPresenting()
{
  if (!IsConfigured())
    return false;

  std::unique_lock lock(m_presentlock);
  if (!m_presentTimer.IsTimePast())
    return true;
  else
    return false;
}

#ifdef CB1_HAS_HDR10_AI
bool CRenderManager::PrepareHDR10AILookahead(std::unique_lock<CCriticalSection>& lock)
{
  if (!m_pRenderer || !m_pRenderer->HDR10AIQueueEligible())
  {
    m_aiStartupBuffered = false;
    m_aiQueuePreparationStale = false;
    return m_aiQueueReady = true;
  }
  // Let the video worker start its clock after the first committed AI image.
  if (m_aiGuiReady && !m_showVideo && m_pRenderer->HDR10AILookahead())
  {
    if (m_pRenderer->HDR10AIFrameCommitted()) return m_aiQueueReady;
    m_aiStartPts = DVD_NOPTS_VALUE;
    m_aiGuiReady = false;
  }
  // Reuse only existing slots whose renderer fence has already completed.
  if (m_pRenderer->HDR10AILookahead()) ReleaseDiscardedBuffers(true);
  auto queue = m_queued;
  bool paused = m_pRenderer->HDR10AILookahead() && m_showVideo &&
      m_aiStartPts != DVD_NOPTS_VALUE && m_dvdClock.IsPaused();
  const bool pending = m_presentstep == PRESENT_FRAME &&
      (m_pRenderer->HDR10AIFramePending()
#ifdef HAVE_DVBRIDGE
       || m_cb1PresentPending
#endif
      );
  const bool selected = m_presentstep == PRESENT_FLIP && m_pRenderer->HDR10AILookahead();
  // A switch can start after selection. The new analysis still owns that
  // picture until its first commit, even before the renderer has drawn it.
  const bool primingSelected = m_presentstep == PRESENT_FRAME && m_aiSwitchPriming &&
                               !m_aiGuiReady;
#ifdef HAVE_DVBRIDGE
  // Recaching can stop the clock between priming and selecting the same first picture.
  if (paused && (selected || primingSelected) && m_aiQueueReady && !m_aiGuiReady &&
      !m_pRenderer->HDR10AIFrameCommitted())
  {
    const auto speed = CServiceBroker::GetDataCacheCore().GetSpeed();
    // A user pause during priming can reach FLIP after analysis finished.
    // Complete just that draw. The presentation clock stays paused.
    if (speed == 1.0f ||
        (speed == 0.0f && selected && m_aiSwitchPriming && !m_cb1PresentPending))
      paused = false;
  }
#endif
  // A seek can retain the old scanout, but only the new queue may prime AI.
  if (primingSelected || (m_aiStartPts != DVD_NOPTS_VALUE && (paused || pending || selected)))
    queue.push_front(m_presentsource);
  if (queue.empty()) { m_aiStartupBuffered = false; return false; }
  uint64_t deadline = 0;
  if (m_pRenderer->HDR10AILookahead() && m_aiStartPts != DVD_NOPTS_VALUE)
  {
    UpdateDisplayLatency();
    const double refresh =
        DVD_TIME_BASE / CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
    const auto successor = std::next(queue.begin());
    const auto& head = m_Queue[queue.front()];
    double cutoff = head.pts;
    double playing = m_dvdClock.GetClock();
    bool cb1Async = false;
#ifdef HAVE_DVBRIDGE
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(CServiceBroker::GetWinSystem()))
    {
      cb1Async = window->CB1AsyncPlayback() && !m_dvdClock.IsPaused() &&
          m_dvdClock.GetClockSpeed() == 1.0;
      if (cb1Async)
        if (const auto age = window->CB1PresentationAge()) playing -= *age;
    }
#endif
    if (std::isfinite(refresh) && refresh > 0)
    {
      const double end = successor != queue.end() ? m_Queue[*successor].pts :
          head.pts + std::max(0.0,head.duration);
      // Match source selection, including its synchronization lead.
      const double tolerance = m_lateframes <= 6 ? 0.98 : 0.0;
      const double lead = m_clockSync.m_enabled ? refresh / 2 - m_clockSync.m_syncOffset : 0;
      cutoff = end + tolerance * refresh - lead;
    }
    const double remaining = std::max(0.0,
        cutoff - playing - (cb1Async ? std::min(0.0, m_displayLatency.load())
                                    : m_displayLatency.load()));
    const double speed = m_dvdClock.GetClockSpeed();
    // Charge starvation only after the admitted presentation cutoff.
    const double delay = std::isfinite(speed) && speed > 0 ?
        remaining / speed : 0;
    deadline = DVBRIDGE::DiagnosticNowMs() + static_cast<uint64_t>(std::ceil(delay / 1000.0));
  }
  return ExecuteHDR10AIQueuePreparation(queue,paused,deadline,lock);
}

bool CRenderManager::ExecuteHDR10AIQueuePreparation(
    const std::deque<int>& queue, bool paused, uint64_t deadline,
    std::unique_lock<CCriticalSection>& lock)
{
  auto* renderer = m_pRenderer;
  const bool lookahead = renderer->HDR10AILookahead();
  const auto generation = m_aiQueueGeneration;
  const double startPts = m_Queue[queue.front()].pts + m_Queue[queue.front()].duration;
  auto preparation = renderer->CaptureHDR10AIQueue(queue, m_aiEnd || m_aiDraining, paused, deadline);
  m_aiStartupBuffered = preparation.buffered;
  if (preparation.execute)
  {
    m_aiGUIOwnsRenderer = true;
#if defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
    const bool switchHead = m_presentstep == PRESENT_READY ||
        (!m_cb1PresentPending && (m_presentstep == PRESENT_FLIP || m_presentstep == PRESENT_FRAME) &&
         queue.front() == m_presentsource);
    // The first preparation can already spend a refresh on the new profile.
    if (lookahead && DVBRIDGE::curveSwitchReceipt.load(std::memory_order_relaxed) &&
        m_showVideo && m_aiGuiReady && !m_aiSwitchPriming && !paused &&
        !m_forceNext && switchHead &&
        CServiceBroker::GetDataCacheCore().GetSpeed() == 1.0f)
    {
      auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
          CServiceBroker::GetWinSystem());
      m_aiSwitchPreparing = window && window->HDR10AISelectionPending();
    }
#endif
    // Renderer destruction/flush and all GL calls remain GUI-thread owned.
    // The callback owns its pictures/layers and reads no renderer slots.
    lock.unlock();
    HDR10AIQueuePreparation::Outcome outcome{};
    try { outcome = preparation.execute(); }
    catch (...)
    {
      lock.lock();
      m_aiSwitchPreparing = m_aiStartupBuffered = false;
      throw;
    }
    lock.lock();
    m_aiSwitchPreparing = false;
    if (generation != m_aiQueueGeneration || renderer != m_pRenderer ||
        !preparation.publish || !preparation.publish(outcome))
    {
      m_aiQueuePreparationStale = true;
      m_aiStartupBuffered = false;
      // Reject only unsubmitted output; accepted KMS work keeps its owner.
#ifdef HAVE_DVBRIDGE
      if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
              CServiceBroker::GetWinSystem()))
        window->DiscardDVBridgeFrame();
      m_cb1PresentPending = false;
#endif
      // A rejected selection must not be prepended again on the next tick.
      m_presentstep = m_queued.empty() ? PRESENT_IDLE : PRESENT_READY;
      return m_aiQueueReady = false;
    }
    m_aiStartupBuffered = preparation.buffered && outcome.lookahead;
    // After rejection, fresh pending analysis is not yet a new selected frame.
    bool reprime = !lookahead;
    if (!outcome.lookahead || !lookahead)
      m_aiSwitchPriming = false;
#if defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
    // A profile switch also rebuilds the analysis window. Buffer A/V until its first commit.
    if (lookahead && outcome.lookahead && m_showVideo && m_aiGuiReady && !paused &&
        !m_forceNext && switchHead)
    {
      auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
          CServiceBroker::GetWinSystem());
      if (window && window->GeneratedFirstDraw() &&
          CServiceBroker::GetDataCacheCore().GetSpeed() == 1.0f)
      {
        reprime = true;
        m_aiSwitchPriming = true;
        m_aiFullscreenWanted = false;
      }
    }
#endif
    if (outcome.lookahead && reprime)
    {
      m_aiStartPts = DVD_NOPTS_VALUE;
      m_aiGuiReady = false;
      m_lateframes = 0;
    }
    if (outcome.ready) m_aiQueuePreparationStale = false;
    m_aiQueueReady = outcome.ready;
  }
  else
  {
    m_aiQueueReady = preparation.ready;
    if (preparation.ready) m_aiQueuePreparationStale = false;
  }
  if (m_aiQueueReady && m_aiStartPts == DVD_NOPTS_VALUE)
  {
    m_aiStartPts = startPts;
    // A new AI epoch must select its primed head, not redraw the retained native frame.
    if (m_pRenderer->HDR10AILookahead() && m_presentstep == PRESENT_FRAME && !m_aiSwitchPriming)
      m_presentstep = PRESENT_READY;
  }
  return m_aiQueueReady;
}

void CRenderManager::ReleaseDiscardedBuffers(bool onlySignaled)
{
  for (auto it = m_discard.begin(); it != m_discard.end();)
  {
    // Early retirement cannot invalidate the selected/uncommitted picture.
    if (onlySignaled && *it == m_presentsource)
    {
      ++it;
      continue;
    }
    if (!m_pRenderer->NeedBuffer(*it) || (!onlySignaled && !m_bRenderGUI))
    {
      m_pRenderer->ReleaseBuffer(*it);
      m_Queue[*it].sourceSideData.reset();
      m_overlays.Release(*it);
      m_free.push_back(*it);
      it = m_discard.erase(it);
    }
    else ++it;
  }
}

bool CRenderManager::HDR10AILookahead()
{
  std::unique_lock lock(m_presentlock);
  return m_pRenderer && m_pRenderer->HDR10AILookahead();
}

bool CRenderManager::GetHDR10AIStartTime(double& pts)
{
  std::unique_lock lock(m_presentlock);
  if (!m_pRenderer || !m_pRenderer->HDR10AIQueueEligible() ||
      m_aiStartPts == DVD_NOPTS_VALUE ||
      (m_pRenderer->HDR10AILookahead() && m_aiFullscreenRequested ?
          !m_aiGuiReady : !m_aiQueueReady))
    return false;
  pts = m_aiStartPts;
  return true;
}

bool CRenderManager::PrepareHDR10AIStartup(bool fullscreen)
{
  std::unique_lock lock(m_presentlock);
  if (!m_pRenderer || !m_pRenderer->HDR10AILookahead()) return true;
  if (!m_aiFullscreenRequested)
  {
    m_aiFullscreenRequested = true;
    m_aiFullscreenWanted = fullscreen;
    if (m_aiFullscreenWanted)
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_SWITCHTOFULLSCREEN);
  }
  return m_aiGuiReady && !m_aiSwitchPreparing;
}

bool CRenderManager::HDR10AIPriming()
{
  std::unique_lock lock(m_presentlock);
  return m_pRenderer && m_pRenderer->HDR10AILookahead() &&
      m_aiFullscreenRequested && !m_aiGuiReady;
}

bool CRenderManager::HDR10AIReprimingBuffered()
{
  std::unique_lock lock(m_presentlock);
  return m_pRenderer && m_pRenderer->HDR10AILookahead() && m_showVideo &&
         m_aiFullscreenRequested && (!m_aiGuiReady || m_aiSwitchPreparing) && m_aiStartupBuffered &&
         !m_queued.empty() && !m_aiDraining && !m_forceNext;
}

bool CRenderManager::HDR10AIStartupBuffered()
{
  std::unique_lock lock(m_presentlock);
  return m_pRenderer && m_pRenderer->HDR10AIQueueEligible() && m_pRenderer->HDR10AILookahead() &&
      !m_showVideo && m_aiFullscreenRequested && m_aiStartupBuffered;
}

void CRenderManager::EndHDR10AIQueue()
{
  std::unique_lock lock(m_presentlock);
  m_aiEnd = true;
}

void CRenderManager::ResetHDR10AIQueue()
{
  ++m_aiQueueGeneration;
  m_aiStartupBuffered = false;
  if (m_clockSync.m_cb1Phase)
  {
    m_clockSync.Reset();
    m_dvdClock.SetVsyncAdjust(0);
  }
#ifdef HAVE_DVBRIDGE
  else if (m_aiStartPts != DVD_NOPTS_VALUE)
  {
    // Pausing ends phase tracking before a seek discards its scanout queue.
    m_clockSync.m_cb1Latency.Reset();
    m_clockSync.m_cb1LatencyActive = false;
  }
#endif
  m_aiStartPts = DVD_NOPTS_VALUE;
  m_aiEnd = false;
  m_aiDraining = false;
  m_aiQueueReady = true;
  m_aiFullscreenRequested = m_aiGuiReady = m_aiFullscreenWanted = false;
  m_aiSwitchPriming = false;
  m_aiSwitchPreparing = false;
}
#endif

void CRenderManager::FrameMove()
{
#ifdef HAVE_DVBRIDGE
  if (m_dvdClock.IsPaused() && DVBRIDGE::RefreshPausedStudioFrame())
    CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
#endif
  if (m_discMenuOnly)
  {
    m_playerPort->UpdateGuiRender(true);
    m_playerPort->UpdateVideoRender(false);
  }

  bool firstFrame = false;
  UpdateResolution();

  {
    std::unique_lock lock(m_statelock);

    if (m_renderState == STATE_UNCONFIGURED)
      return;
    else if (m_renderState == STATE_CONFIGURING)
    {
      lock.unlock();
      if (!Configure())
        return;
#ifdef HAVE_DVBRIDGE
      if (m_nativeDVRate) UpdateResolution();
#endif
      UpdateLatencyTweak();
      firstFrame = true;
      FrameWait(50ms);
    }

    CheckEnableClockSync();
  }
  {
    std::unique_lock lock2(m_presentlock);
#ifdef HAVE_DVBRIDGE
    m_pRenderer->UpdateVideoRenderLayer();
    {
      auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(CServiceBroker::GetWinSystem());
      m_cb1OutputPending = m_pRenderer->VideoRenderLayerPending() ||
                           (window && window->HasPendingCB1VideoPresentation());
      if (m_cb1PresentPending && (!window || !window->CB1FramePending()))
      {
        m_cb1PresentPending = false;
        m_presentstep = m_queued.empty() ? PRESENT_IDLE : PRESENT_READY;
      }
#ifdef CB1_HAS_HDR10_AI
      // After a seek Render cannot submit the discarded selection. Configure
      // must finish before the decoder can supply the next lookahead picture.
      if (m_aiDraining && m_queued.empty() && !m_cb1PresentPending && !m_cb1OutputPending &&
          !m_showVideo && !m_aiGuiReady && m_aiStartPts == DVD_NOPTS_VALUE &&
          m_pRenderer->HDR10AILookahead())
      {
        if (m_presentstep == PRESENT_FRAME)
          m_presentstep = PRESENT_IDLE;
        if (m_presentstep == PRESENT_IDLE)
          m_presentevent.notifyAll();
      }
#endif
    }
#endif
#ifdef CB1_HAS_HDR10_AI
    // Release the first real presentation before preparing a speculative next head.
    if (!m_aiGuiReady && m_aiFullscreenRequested && m_aiStartPts != DVD_NOPTS_VALUE && m_resolutionUpdate == ResolutionUpdate::IDLE &&
        m_pRenderer->HDR10AIFrameCommitted() && (!m_aiFullscreenWanted ||
        CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(WINDOW_FULLSCREEN_VIDEO)))
    {
#if defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
      // Warm the empty asynchronous queue after the synchronous switch page.
      // Only a contiguous PTS can extend the primed window. Matroska rounds to ms.
      auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
          CServiceBroker::GetWinSystem());
      if (m_aiSwitchPriming && m_presentstep == PRESENT_READY && !m_queued.empty() &&
          !m_forceNext && !m_aiDraining && m_dvdClock.IsPaused() &&
          CServiceBroker::GetDataCacheCore().GetSpeed() == 1.0f && window &&
          window->GeneratedSegmentClock() && !window->CB1AsyncPlayback() &&
          m_Queue[m_queued.front()].pts != DVD_NOPTS_VALUE &&
          std::abs(m_Queue[m_queued.front()].pts - m_aiStartPts) <= DVD_TIME_BASE * 0.001)
      {
        m_aiSwitchPriming = false;
        m_aiStartPts = DVD_NOPTS_VALUE;
      }
      else
#endif
      {
        m_aiGuiReady = true;
        m_presentevent.notifyAll();
      }
    }
    bool aiReselection = false;
    if (m_pRenderer->HDR10AIQueueEligible())
      if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
              CServiceBroker::GetWinSystem()))
        aiReselection = window->HDR10AISelectionPending();
    if (!m_aiQueueReady || m_aiQueuePreparationStale || m_aiStartPts == DVD_NOPTS_VALUE ||
        m_pRenderer->HDR10AILookahead() || aiReselection)
    {
      PrepareHDR10AILookahead(lock2);
      if (m_aiQueuePreparationStale) return;
    }
#endif

    if (m_queued.empty()
#ifdef HAVE_DVBRIDGE
        && !m_cb1PresentPending && !m_pRenderer->VideoRenderLayerPending()
#endif
#ifdef CB1_HAS_HDR10_AI
        && !(m_presentstep == PRESENT_FRAME &&
             (m_pRenderer->HDR10AIFramePending() || (m_aiSwitchPriming && !m_aiGuiReady)))
#endif
        )
    {
      m_presentstep = PRESENT_IDLE;
    }
    else
    {
      m_presentTimer.Set(1000ms);
    }

    if (m_presentstep == PRESENT_READY
#ifdef HAVE_DVBRIDGE
        && !m_cb1PresentPending && !m_pRenderer->VideoRenderLayerPending()
#endif
        )
      PrepareNextRender();

    if (m_presentstep == PRESENT_FLIP)
    {
#ifdef CB1_HAS_HDR10_AI
      // Prepare metadata for the native selection, not the queue head it skipped.
      if (m_pRenderer->HDR10AILookahead())
      {
        PrepareHDR10AILookahead(lock2);
        if (m_aiQueuePreparationStale) return;
      }
#endif
      m_presentstep = PRESENT_FRAME;
      m_presentevent.notifyAll();
    }

#ifdef HAVE_DVBRIDGE
    const bool playingForward = !m_dvdClock.IsPaused() && m_dvdClock.GetClockSpeed() == 1.0;
    m_pRenderer->SetDVBridgeFELSuccessor(
        m_queued.empty() || !playingForward ? -1 : m_queued.front());
    if (const auto depth = CB1::ToneCurves::PeakLookaheadDepth())
      m_pRenderer->SetNativePeakLookaheadSlot(
          playingForward ? CB1::ToneCurves::PeakLookaheadSlot(m_queued, depth) : -1);
#endif
    // release all previous
#ifdef CB1_HAS_HDR10_AI
    ReleaseDiscardedBuffers();
#else
    for (std::deque<int>::iterator it = m_discard.begin(); it != m_discard.end(); )
    {
      // renderer may want to keep the frame for postprocessing
      if (!m_pRenderer->NeedBuffer(*it) || !m_bRenderGUI)
      {
        m_pRenderer->ReleaseBuffer(*it);
        m_Queue[*it].sourceSideData.reset();
        m_overlays.Release(*it);
        m_free.push_back(*it);
        it = m_discard.erase(it);
      }
      else
        ++it;
    }
#endif

    m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());
    m_bRenderGUI = true;
    m_overlays.UpdateOverlays(
        m_overlayContainer,
        m_presentedOverlaysValid ? m_Queue[m_presentsource].pts : DVD_NOPTS_VALUE, m_presentsource);
  }

  m_playerPort->UpdateGuiRender(IsGuiLayer() || !m_pRenderer->VideoBypassesFramebuffer() ||
                                firstFrame);

  // Must be set before PrepareOverlays, which dirties on a change: the GUI walk-skip
  // decision is taken after FrameMove and before anything renders.
  m_overlays.SetSubtitlePlaneOffset(
      m_playerPort->GetSubtitlePlaneOffset(m_Queue[m_presentsource].pts));

  // Run libass for the current PTS and cache the output for ConvertLibass
  // to use during the render pass. PrepareOverlays MarkDirty's on libass
  // changes, on PGS/DVB/SPU arrival/disappearance and on a plane offset change.
  m_overlays.PrepareOverlays(m_presentsource);
}

void CRenderManager::PreInit()
{
  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_UNCONFIGURED)
      return;
  }

  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_PREINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to preinit", __FUNCTION__);
    }
  }

  std::unique_lock lock(m_statelock);

  if (!m_pRenderer)
  {
    CreateRenderer();
  }

  UpdateLatencyTweak();

  m_QueueSize   = 2;
  m_QueueSkip.store(0, std::memory_order_relaxed);
  m_presentstep = PRESENT_IDLE;
#ifdef HAVE_DVBRIDGE
  m_cb1PresentPending = m_cb1OutputPending = false;
#endif
  m_bRenderGUI = true;

  m_initEvent.Set();
}

void CRenderManager::UnInit()
{
  if (!CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
#ifdef CB1_HAS_HDR10_AI
    const bool guiOwnedAI = m_aiGUIOwnsRenderer.load();
#endif
    m_initEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_UNINIT);
    if (!m_initEvent.Wait(2000ms))
    {
      CLog::Log(LOGERROR, "{} - timed out waiting for renderer to uninit", __FUNCTION__);
    }
#ifdef CB1_HAS_HDR10_AI
    // Even on timeout, the posted GUI teardown owns AI GL resources. Keep the
    // inherited worker fall-through only for renderers without owned AI work.
    if (guiOwnedAI || m_aiGUIOwnsRenderer.load()) return;
#endif
  }

  std::unique_lock lock(m_statelock);
  CancelPendingConfigure();

  m_overlays.UnInit();
  m_discMenuBufferInvalidated = true;
  m_debugRenderer.Dispose();

  m_captureBlit.reset();
  DeleteRenderer();

  m_renderState = STATE_UNCONFIGURED;
  m_picture.Reset();
  m_nativeDVRate = false;
  m_p20MonoRate = false;
  m_bRenderGUI = false;

  m_initEvent.Set();
}

bool CRenderManager::Flush(bool wait, bool saveBuffers)
{
  if (!m_pRenderer)
    return true;

  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    CLog::Log(LOGDEBUG, "{} - flushing renderer", __FUNCTION__);

// fix deadlock on Windows only when is enabled 'Sync playback to display'
#ifndef TARGET_WINDOWS
    CSingleExit exitlock(CServiceBroker::GetWinSystem()->GetGfxContext());
#endif

    std::unique_lock lock(m_statelock);
    std::unique_lock lock2(m_presentlock);
    std::unique_lock lock3(m_datalock);

    if (m_pRenderer)
    {
#ifdef HAVE_DVBRIDGE
      CServiceBroker::GetDataCacheCore().ClearPresentedTestImage();
      m_upscalerCadence.Reset();
#endif
      m_overlays.Flush();
      m_discMenuBufferInvalidated = true;
      m_debugRenderer.Flush();
#ifdef CB1_HAS_HDR10_AI
      // Reset display timing even when its decoded pictures survive.
      if (m_clockSync.m_cb1Phase)
      {
        m_clockSync.Reset();
        m_dvdClock.SetVsyncAdjust(0);
      }
#endif

      if (!m_pRenderer->Flush(saveBuffers))
      {
#ifdef CB1_HAS_HDR10_AI
        ResetHDR10AIQueue();
#endif
        for (auto& slot : m_Queue) slot.sourceSideData.reset();
        m_queued.clear();
        m_discard.clear();
        m_free.clear();
        m_presentsource = 0;
        m_presentedOverlaysValid = false;
        m_presentsourcePast = -1;
        m_presentstep = PRESENT_IDLE;
#ifdef HAVE_DVBRIDGE
        m_cb1PresentPending = m_cb1OutputPending = false;
#endif
        for (int i = 1; i < m_QueueSize; i++)
          m_free.push_back(i);
      }

      m_flushEvent.Set();
    }
  }
  else
  {
    m_flushEvent.Reset();
    CServiceBroker::GetAppMessenger()->PostMsg(TMSG_RENDERER_FLUSH);
    if (wait)
    {
      if (!m_flushEvent.Wait(1000ms))
      {
        CLog::Log(LOGERROR, "{} - timed out waiting for renderer to flush", __FUNCTION__);
        return false;
      }
      else
        return true;
    }
  }
  return true;
}

void CRenderManager::CreateRenderer()
{
  if (!m_pRenderer)
  {
    CVideoBuffer *buffer = nullptr;
    if (m_pConfigPicture)
      buffer = m_pConfigPicture->videoBuffer;

    auto renderers = VIDEOPLAYER::CRendererFactory::GetRenderers();
    for (auto &id : renderers)
    {
      if (id == "default")
        continue;

      m_pRenderer = VIDEOPLAYER::CRendererFactory::CreateRenderer(id, buffer);
      if (m_pRenderer)
      {
        return;
      }
    }
    m_pRenderer = VIDEOPLAYER::CRendererFactory::CreateRenderer("default", buffer);
  }
}

void CRenderManager::DeleteRenderer()
{
  if (m_pRenderer)
  {
    CLog::Log(LOGDEBUG, "{} - deleting renderer", __FUNCTION__);

#ifdef HAVE_DVBRIDGE
    CServiceBroker::GetDataCacheCore().ClearPresentedTestImage();
#endif
    delete m_pRenderer;
    m_pRenderer = NULL;
  }
#ifdef CB1_HAS_HDR10_AI
  if (CServiceBroker::GetAppMessenger()->IsProcessThread())
  {
    m_aiGUIOwnsRenderer = false;
    m_aiQueuePreparationStale = false;
  }
#endif
}

bool CRenderManager::CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result)
{
  std::unique_lock lock(m_statelock);
  if (m_renderState != STATE_CONFIGURED || !m_pRenderer)
    return true;

  if (result.screenshotPeakNits <= 0 && result.color.transfer == AVCOL_TRC_SMPTE2084)
  {
    if (m_picture.hasLightMetadata && m_picture.lightMetadata.MaxCLL > 0 &&
        m_picture.lightMetadata.MaxCLL <= 10000)
      result.screenshotPeakNits = m_picture.lightMetadata.MaxCLL;
    else if (m_picture.hasDisplayMetadata && m_picture.displayMetadata.has_luminance)
      result.screenshotPeakNits = av_q2d(m_picture.displayMetadata.max_luminance);
  }
  return m_pRenderer->CompositeVideoCapture(result);
}

#ifdef HAVE_DVBRIDGE
std::shared_ptr<const VideoPicture> CRenderManager::ReferenceTestImage()
{
#if defined(HAVE_GBM) && defined(HAS_GLES)
  auto picture = CServiceBroker::GetDataCacheCore().GetPresentedTestImage();
  if (!picture)
    CLog::Log(LOGDEBUG, "CB1 test image unavailable: no eligible confirmed source");
  return picture;
#endif
  return {};
}
#endif

void CRenderManager::ServiceVideoCaptures()
{
  using namespace KODI::RENDERING::CAPTURE;

  const auto captureService = CServiceBroker::GetCaptureService();
  if (!captureService)
    return;

  const auto requests = captureService->TakeActive(CaptureContent::VIDEO);
  if (requests.empty())
    return;

  // the renderer does not draw video into the framebuffer, so the copy-back
  // below would capture the GUI (if any) instead of the video; fail the request
  if (m_pRenderer->VideoBypassesFramebuffer())
  {
    for (const auto& request : requests)
    {
      CaptureResult result;
      if (m_pRenderer->CaptureVideoFrame(request->spec, result))
        captureService->Complete(request, std::move(result));
      else
        captureService->Fail(request);
    }
    return;
  }

  CRect src;
  CRect dst;
  CRect view;
  m_pRenderer->GetVideoRect(src, dst, view);

  // zoom modes push destRect past the output; the copy is clamped to the
  // visible region, so native-size targets must be sized from it too
  const CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  CRect visible{dst};
  visible.Intersect(
      CRect(0.0f, 0.0f, static_cast<float>(gfx.GetWidth()), static_cast<float>(gfx.GetHeight())));

  if (!m_captureBlit)
    m_captureBlit = std::make_unique<CCaptureBlit>();

  for (const auto& request : requests)
  {
    CaptureResult result;
    // The ordinary video readback retains the mastering metadata of its source.
    result.hasDisplayMetadata = m_picture.hasDisplayMetadata;
    result.displayMetadata = m_picture.displayMetadata;
    result.hasLightMetadata = m_picture.hasLightMetadata;
    result.lightMetadata = m_picture.lightMetadata;
    if (m_captureBlit->Capture(visible, request->spec, result))
    {
      result.color = GetOutputColorMetadata(*CServiceBroker::GetWinSystem());
      result.content = CaptureContent::VIDEO; // this tap delivers video-only
      captureService->Complete(request, std::move(result));
    }
    else if (request->spec.content != CaptureContent::BOTH)
      captureService->Fail(request);
    // BOTH remains latched for the independent composite tap on this frame.
  }
}

void CRenderManager::SetViewMode(int iViewMode)
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    m_pRenderer->SetViewMode(iViewMode);
  m_playerPort->VideoParamsChange();
}

RESOLUTION CRenderManager::ChoosePlaybackResolution(double fps,
                                                    int width,
                                                    int height,
                                                    bool stereo,
                                                    bool nativeDV,
                                                    bool atStartup,
                                                    const VideoPicture* picture,
                                                    bool p20Mono)
{
#ifdef HAVE_DVBRIDGE
  const KODI::WINDOWING::GBM::CWinSystemGbmDVContext* window = nullptr;
  const auto advanced = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  if (nativeDV && !stereo && !CResolutionUtils::HasWhitelist() &&
      advanced->m_videoAdjustRefreshOverrides.empty())
    window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
        CServiceBroker::GetWinSystem());
  if (window)
    if (const auto resolution = window->PlayerLedResolution(fps, atStartup, picture))
      return *resolution;
#else
  (void)nativeDV;
  (void)atStartup;
  (void)picture;
  (void)p20Mono;
#endif
  const RESOLUTION chosen = CResolutionUtils::ChooseBestResolution(fps, width, height, stereo);
#ifdef HAVE_DVBRIDGE
  // The default whitelist's desktop size floor can hide a compatible UHD
  // mode. Keep Kodi's cadence for TV-led playback or its HDR10 fallback.
  if (window && (p20Mono || !picture || picture->doviSourceInfo.profile ||
                 picture->hdrType == StreamHdrType::HDR_TYPE_DOLBYVISION))
  {
    const auto preferences = DVBRIDGE::FrameOutputSettings();
    // A 48 fps eye can select a 120 Hz mode limited to 8 bits. Find the
    // matching 5:4 mode before committing to the high-rate HDR10 fallback.
    const double rate = p20Mono ? DVBRIDGE::P20CompatibleRate(fps) : 0.0;
    const bool hdr10 = preferences.hdr10TransportFallback ||
                       (rate > 0.0 && (preferences.output == DVBRIDGE::OutputMode::HDR10 ||
                                      (atStartup && preferences.output == DVBRIDGE::OutputMode::PlayerLed)));
    if (hdr10 || DVBRIDGE::TransportForMode(preferences.output) == DVBRIDGE::OutputTransport::TVLed)
    {
      if (hdr10 && rate == 0.0)
        return window->ChooseDVCompatibleResolution(chosen);
      const auto caps = window->GetDVOutputCapabilities(nullptr, true);
      if (hdr10 ? (!caps.hdr10 || caps.HDR10DepthLimited()) : !caps.nativeDV)
        return chosen;
      if (rate > 0.0)
      {
        const auto& display = CDisplaySettings::GetInstance();
        const auto original = display.GetResolutionInfoCopy(chosen);
        if (!window->SupportsDVOutputTiming(original) &&
            ((original.iScreenWidth == 3840 && original.iScreenHeight == 2160) ||
             (original.iScreenWidth == 1920 && original.iScreenHeight == 1080)))
        {
          std::vector<RESOLUTION> modes;
          window->GetGfxContext().GetAllowedResolutions(modes);
          for (const auto candidate : modes)
          {
            const auto mode = display.GetResolutionInfoCopy(candidate);
            if (mode.iScreenWidth == original.iScreenWidth &&
                mode.iScreenHeight == original.iScreenHeight &&
                std::abs(static_cast<double>(mode.fRefreshRate) - rate) < 0.01 &&
                window->SupportsDVOutputTiming(mode))
              return candidate;
          }
        }
      }
      return window->ChooseDVCompatibleResolution(chosen);
    }
  }
#endif
  return chosen;
}

RESOLUTION CRenderManager::GetResolution()
{
  RESOLUTION res = CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution();

  std::unique_lock lock(m_statelock);
  if (m_renderState == STATE_UNCONFIGURED)
    return res;

  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF)
  {
    res = ChoosePlaybackResolution(m_fps, m_picture.iWidth, m_picture.iHeight,
                                   !m_picture.stereoMode.empty(), m_nativeDVRate, false, &m_picture, m_p20MonoRate);
  }

  return res;
}

void CRenderManager::SetDiscMenuOnly(bool enabled)
{
  if (m_discMenuOnly.exchange(enabled) != enabled)
    OVERLAY::MarkDirty();
}

void CRenderManager::SetDiscMenuPage(std::shared_ptr<CDVDOverlayGroup> page)
{
  {
    std::unique_lock lock(m_discMenuLock);
    m_discMenuPage = std::move(page);
  }
  if (m_discMenuOnly)
    OVERLAY::MarkDirty();
}

void CRenderManager::Render(bool clear, DWORD flags, DWORD alpha, bool gui)
{
  auto& graphics = CServiceBroker::GetWinSystem()->GetGfxContext();
  CSingleExit exitLock(graphics);
  auto& windowedVideo = CServiceBroker::GetGUI()->GetWindowManager().GetWindowedVideoComposite();
  // The visible control will present once after the active-window RenderEx walk.
  if (!gui && windowedVideo.HasOwner())
    return;

  constexpr int menuBuffer = MAX_RENDER_BUFFERS;
  if (m_discMenuOnly)
  {
    if (!gui)
    {
      m_overlays.RenderHDROverlays(menuBuffer);
      return;
    }

    std::shared_ptr<CDVDOverlayGroup> page;
    {
      std::unique_lock lock(m_discMenuLock);
      page = m_discMenuPage;
    }
    if (m_discMenuBufferInvalidated.exchange(false) || page != m_renderedDiscMenuPage)
    {
      m_overlays.Release(menuBuffer);
      if (page)
      {
        for (const auto& overlay : page->m_overlays)
          m_overlays.AddOverlay(overlay, 0, menuBuffer);
      }
      m_renderedDiscMenuPage = page;
    }

    graphics.Clear(0xff000000);
    CRect view = graphics.GetViewWindow();
    CRect source = view;
    if (page && !page->m_overlays.empty() &&
        page->m_overlays.front()->IsOverlayType(DVDOVERLAY_TYPE_IMAGE))
    {
      const auto& image = static_cast<const CDVDOverlayImage&>(*page->m_overlays.front());
      if (image.source_width > 0 && image.source_height > 0)
        source.SetRect(0, 0, image.source_width, image.source_height);
    }
    m_overlays.SetVideoRect(source, view, view);
    m_overlays.PrepareOverlays(menuBuffer);
    m_overlays.Render(menuBuffer);
    return;
  }

  if (gui && m_renderedDiscMenuPage)
  {
    m_overlays.Release(menuBuffer);
    m_renderedDiscMenuPage.reset();
  }

  {
    std::unique_lock lock(m_statelock);
    if (m_renderState != STATE_CONFIGURED)
      return;
  }

  if (!gui && m_pRenderer->IsGuiLayer())
    return;

#ifdef CB1_HAS_HDR10_AI
  {
    std::unique_lock lock(m_presentlock);
    // Pending readiness is normal; rejected ownership cannot render old RGB.
    if (m_aiQueuePreparationStale || (m_pRenderer->HDR10AILookahead() && !m_aiGuiReady &&
        (m_aiStartPts == DVD_NOPTS_VALUE || m_presentstep != PRESENT_FRAME))) return;
#if defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
    // The primed page is already on screen until we select its successor.
    if (m_aiSwitchPriming && m_aiGuiReady && m_presentstep == PRESENT_READY && !m_forceNext &&
        m_pRenderer->HDR10AILookahead() &&
        CServiceBroker::GetDataCacheCore().GetSpeed() == 1.0f)
      return;
#endif
  }
#endif

  bool presented = false;
  if (!gui || m_pRenderer->IsGuiLayer())
  {
#ifdef HAVE_DVBRIDGE
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(CServiceBroker::GetWinSystem()))
    {
      bool discMenuVisible = false;
      const bool overlayVisible = m_overlays.HasVisibleOverlay(m_presentsource, &discMenuVisible);
      window->SetDVBridgeOverlays(m_renderDebug || overlayVisible, m_renderDebug || discMenuVisible);
      window->SetCB1RenderPts(m_Queue[m_presentsource].pts);
    }
#endif
    SPresent& m = m_Queue[m_presentsource];

    if( m.presentmethod == PRESENT_METHOD_BOB )
      PresentFields(clear, flags, alpha);
    else if( m.presentmethod == PRESENT_METHOD_BLEND )
      PresentBlend(clear, flags, alpha);
    else
      PresentSingle(clear, flags, alpha);

    presented = true;
  }

#ifdef HAVE_DVBRIDGE
  presented = presented && !m_pRenderer->VideoRenderLayerPending();
#endif

  // the just-presented region is video-only: OSD, GUI and subtitles come later
  if (presented)
  {
    ServiceVideoCaptures();
#if defined(HAVE_GBM)
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
            CServiceBroker::GetWinSystem()))
    {
#if defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
      const auto* renderer = dynamic_cast<const CLinuxRendererGLES*>(m_pRenderer);
      window->StageTestImage(renderer && renderer->HasRenderedFrame() ?
          renderer->ReferenceTestImage(m_presentsource) : nullptr);
#endif
      window->StageVideoSource(m_pRenderer->HasRenderedFrame(), m_Queue[m_presentsource].sourceSideData
#if defined(HAS_GLES)
          , m_Queue[m_presentsource].pts
#endif
          );
    }
#endif
  }

  if (presented && !gui)
  {
    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    m_overlays.SetVideoRect(src, dst, view);
    m_overlays.RenderHDROverlays(m_presentsource);
  }

  if (gui)
  {
    if (!m_pRenderer->IsGuiLayer())
      m_pRenderer->Update();

    CRect src, dst, view;
    m_pRenderer->GetVideoRect(src, dst, view);
    if (!m_pRenderer->IsGuiLayer() && windowedVideo.CurrentControl())
    {
      const auto aperture = windowedVideo.Queue(dst);
      if (!aperture)
        return; // The rejected control must not draw an orphan overlay either.
      const auto* control = windowedVideo.CurrentControl();
      CGUITexture::DrawVideoAperture(*aperture, control->opacity, control->depth);
    }
    m_overlays.SetVideoRect(src, dst, view);
    m_overlays.Render(m_presentsource);

    if (m_renderDebug)
    {
      if (m_renderDebugVideo)
      {
        DEBUG_INFO_VIDEO video = m_pRenderer->GetDebugInfo(m_presentsource);
        DEBUG_INFO_RENDER render = CServiceBroker::GetWinSystem()->GetDebugInfo();

        m_debugRenderer.SetInfo(video, render);
      }
      else
      {
        DEBUG_INFO_PLAYER info;

        m_playerPort->GetDebugInfo(info.audio, info.video, info.player);

        double refreshrate, clockspeed;
        int missedvblanks;
        info.vsync = StringUtils::Format("VSyncOff: {:.1f} latency: {:.3f}  ",
                                         m_clockSync.m_syncOffset / 1000,
                                         DVD_TIME_TO_MSEC(m_displayLatency) / 1000.0f);
        if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
        {
          info.vsync += StringUtils::Format("VSync: refresh:{:.3f} missed:{} speed:{:.3f}%",
                                            refreshrate, missedvblanks, clockspeed * 100);
        }

        m_debugRenderer.SetInfo(info);
      }

      m_debugRenderer.Render(src, dst, view);

      m_debugTimer.Set(1000ms);
      m_renderedDebugOverlay = true;
    }
  }

  const SPresent& m = m_Queue[m_presentsource];

  {
    std::unique_lock lock(m_presentlock);
#ifdef HAVE_DVBRIDGE
    if (m_pRenderer->VideoRenderLayerPending())
    {
      m_cb1OutputPending = true;
      return;
    }
    if (auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
            CServiceBroker::GetWinSystem()))
    {
      m_cb1OutputPending = window->HasPendingCB1VideoPresentation();
      if (window->CB1FramePending())
      {
        m_cb1PresentPending = true;
        return;
      }
    }
#endif
#ifdef CB1_HAS_HDR10_AI
    // A GUI-only pass cannot complete the selected AI video picture.
    if ((!presented && m_pRenderer->HDR10AILookahead()) ||
        m_pRenderer->HDR10AIFramePending()) return;
#endif

    if (m_presentstep == PRESENT_FRAME)
    {
      if (m.presentmethod == PRESENT_METHOD_BOB)
        m_presentstep = PRESENT_FRAME2;
      else
        m_presentstep = PRESENT_IDLE;
    }
    else if (m_presentstep == PRESENT_FRAME2)
      m_presentstep = PRESENT_IDLE;

    if (m_presentstep == PRESENT_IDLE)
    {
      if (!m_queued.empty())
        m_presentstep = PRESENT_READY;
    }

    m_presentevent.notifyAll();
  }
}

bool CRenderManager::IsGuiLayer()
{
  if (m_discMenuOnly)
    return true;
  {
    std::unique_lock lock(m_statelock);

    if (!m_pRenderer)
      return false;

    if ((m_pRenderer->IsGuiLayer() && IsPresenting()) || m_renderedDebugOverlay ||
        m_overlays.HasVisibleOverlay(m_presentsource))
      return true;

    if (m_renderDebug && m_debugTimer.IsTimePast())
      return true;
  }
  return false;
}

/* simple present method */
void CRenderManager::PresentSingle(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if (m.presentfield == FS_BOT)
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT, alpha);
  else if (m.presentfield == FS_TOP)
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP, alpha);
  else
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags, alpha);
}

/* new simpler method of handling interlaced material, *
 * we just render the two fields right after each other */
void CRenderManager::PresentFields(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if(m_presentstep == PRESENT_FRAME)
  {
    if( m.presentfield == FS_BOT)
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_FIELD0, alpha);
    else
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_FIELD0, alpha);
  }
  else
  {
    if( m.presentfield == FS_TOP)
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_FIELD1, alpha);
    else
      m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_FIELD1, alpha);
  }
}

void CRenderManager::PresentBlend(bool clear, DWORD flags, DWORD alpha)
{
  const SPresent& m = m_Queue[m_presentsource];

  if( m.presentfield == FS_BOT )
  {
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_BOT | RENDER_FLAG_NOOSD, alpha);
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, false, flags | RENDER_FLAG_TOP, alpha / 2);
  }
  else
  {
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, clear, flags | RENDER_FLAG_TOP | RENDER_FLAG_NOOSD, alpha);
    m_pRenderer->RenderUpdate(m_presentsource, m_presentsourcePast, false, flags | RENDER_FLAG_BOT, alpha / 2);
  }
}

void CRenderManager::UpdateDisplayLatency()
{
  double displayLatency =
      static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetDisplayLatency());
#ifdef HAVE_DVBRIDGE
  // Asynchronous CB1 scanout uses its measured selection-to-display delay.
  if (m_clockSync.m_cb1LatencyActive)
    if (const auto measured = m_clockSync.m_cb1Latency.EstimateUs())
      displayLatency = *measured / 1000.0;
#endif
  const double adjustment =
      static_cast<double>(CServiceBroker::GetWinSystem()->GetFrameLatencyAdjustment());
  m_frameLatencyAdjustment = DVD_MSEC_TO_TIME(adjustment);
  m_displayLatency = DVD_MSEC_TO_TIME(
      m_latencyTweak + displayLatency -
      m_videoDelay -
      adjustment);
}

void CRenderManager::UpdateLatencyTweak()
{
  float fps = CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS();
  const bool isHDREnabled = CServiceBroker::GetWinSystem()->GetOSHDRStatus() == HDR_STATUS::HDR_ON;

  float refresh = fps;
  if (CServiceBroker::GetWinSystem()->GetGfxContext().GetVideoResolution() == RES_WINDOW)
    refresh = 0; // No idea about refresh rate when windowed, just get the default latency
  m_latencyTweak = static_cast<double>(
      CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->GetLatencyTweak(refresh,
                                                                                     isHDREnabled));
}

void CRenderManager::ResetPictureInfo()
{
  std::unique_lock lock(m_statelock);
  m_picture.Reset();
  m_fps = 0.0f;
  m_nativeDVRate = false;
  m_p20MonoRate = false;
  m_resolutionUpdate = ResolutionUpdate::IDLE;
}

void CRenderManager::UpdateResolution()
{
  auto request = m_resolutionUpdate.load();
  if (request != ResolutionUpdate::REQUESTED && request != ResolutionUpdate::DEFERRED)
    return;

  auto& graphics = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (!graphics.IsFullScreenVideo() || !graphics.IsFullScreenRoot() ||
      !m_resolutionUpdate.compare_exchange_strong(request, ResolutionUpdate::RUNNING))
    return;

  auto next = ResolutionUpdate::IDLE;
  if (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_VIDEOPLAYER_ADJUSTREFRESHRATE) != ADJUST_REFRESHRATE_OFF &&
      m_fps > 0.0f)
  {
    const RESOLUTION res =
        ChoosePlaybackResolution(m_fps, m_picture.iWidth, m_picture.iHeight,
                                 !m_picture.stereoMode.empty(), m_nativeDVRate, false, &m_picture, m_p20MonoRate);
#ifdef HAVE_DVBRIDGE
    if (request == ResolutionUpdate::REQUESTED)
      m_dvModeSwitchDeadline.reset();
    auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(
        CServiceBroker::GetWinSystem());
    if (window)
      window->ConsumeDVModeSwitchDeferral();
    // Carry the stream's intent when this later request performs the modeset.
    const auto previous = DVBRIDGE::guiModeChangeResolution;
    DVBRIDGE::guiModeChangeResolution = m_nativeDVRate ? static_cast<int>(res) : -1;
#endif
    graphics.SetVideoResolution(res, false);
#ifdef HAVE_DVBRIDGE
    DVBRIDGE::guiModeChangeResolution = previous;
    // A new stream or a stop can arrive while the window system is processing the request.
    if (m_resolutionUpdate != ResolutionUpdate::RUNNING)
      return;
    if (window)
    {
      const bool deferred = window->ConsumeDVModeSwitchDeferral();
      if (graphics.GetVideoResolution() != res && deferred)
      {
        if (!m_dvModeSwitchDeadline)
          m_dvModeSwitchDeadline.emplace(2s);
        if (!m_dvModeSwitchDeadline->IsTimePast())
          next = ResolutionUpdate::DEFERRED;
        else
          CLog::Log(LOGWARNING, "CB1: mode switch timed out waiting for DV output retirement");
      }
      if (next == ResolutionUpdate::IDLE && m_nativeDVRate)
        m_nativeDVRate = window->CompleteDVModeSwitch(m_picture);
    }
#endif
    if (next == ResolutionUpdate::IDLE)
    {
      UpdateLatencyTweak();
      if (m_pRenderer)
        m_pRenderer->Update();
    }
  }

  auto running = ResolutionUpdate::RUNNING;
  if (m_resolutionUpdate.compare_exchange_strong(running, next) &&
      next == ResolutionUpdate::IDLE)
    m_playerPort->VideoParamsChange();
}

void CRenderManager::RequestResolutionUpdate()
{
  m_resolutionUpdate = ResolutionUpdate::REQUESTED;
}

void CRenderManager::TriggerUpdateResolution(float fps, int width, int height, std::string &stereomode,
                                             bool nativeDV, bool p20Mono)
{
  if (width)
  {
    // Carry the stream's intent until the first decoded picture replaces it.
    // Otherwise startup briefly reverts DV 25 Hz to vanilla 50 Hz, then back.
    m_nativeDVRate = nativeDV;
    m_p20MonoRate = p20Mono;
    m_fps = fps;
    m_picture.iWidth = width;
    m_picture.iHeight = height;
    m_picture.stereoMode = stereomode;
  }
  RequestResolutionUpdate();
}

void CRenderManager::ToggleDebug()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
    m_debugRenderer.Initialize();
  else
    m_debugRenderer.Dispose();

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_renderDebugVideo = false;
}

void CRenderManager::ToggleDebugVideo()
{
  bool isEnabled = !m_renderDebug;
  if (isEnabled)
    m_debugRenderer.Initialize();
  else
    m_debugRenderer.Dispose();

  m_renderDebug = isEnabled;
  m_debugTimer.SetExpired();
  m_renderDebugVideo = true;
}

void CRenderManager::SetSubtitleVerticalPosition(int value, bool save)
{
  m_overlays.SetSubtitleVerticalPosition(value, save);
}

#ifdef HAVE_DVBRIDGE
void CRenderManager::BindUpscalerPlayback(uint64_t token)
{
  std::unique_lock lock(m_presentlock);
  m_upscalerToken = token;
}

void CRenderManager::StartUpscalerCadence(int rate, int scale, bool doubleRate)
{
  std::unique_lock lock(m_presentlock);
  m_upscalerCadence = {};
  KODI::VIDEO::UPSCALER::SetSourceRate(m_upscalerToken, rate, scale, doubleRate);
}
#endif

bool CRenderManager::AddVideoPicture(const VideoPicture& picture,
                                    volatile std::atomic_bool& bStop,
                                    EINTERLACEMETHOD deintMethod,
                                    bool wait,
                                    [[maybe_unused]] bool observeCadence)
{
  std::unique_lock lock(m_presentlock);

  if (m_free.empty())
    return false;

  int index = m_free.front();

  {
    std::unique_lock lock(m_datalock);
    if (!m_pRenderer)
      return false;

    m_pRenderer->AddVideoPicture(picture, index);
  }


  // set fieldsync if picture is interlaced
  EFIELDSYNC displayField = FS_NONE;
  if (picture.iFlags & DVP_FLAG_INTERLACED)
  {
    if (deintMethod != EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE)
    {
      if (picture.iFlags & DVP_FLAG_TOP_FIELD_FIRST)
        displayField = FS_TOP;
      else
        displayField = FS_BOT;
    }
  }

  EPRESENTMETHOD presentmethod = PRESENT_METHOD_SINGLE;
  if (deintMethod == VS_INTERLACEMETHOD_NONE)
  {
    presentmethod = PRESENT_METHOD_SINGLE;
    displayField = FS_NONE;
  }
  else
  {
    if (displayField == FS_NONE)
      presentmethod = PRESENT_METHOD_SINGLE;
    else
    {
      if (deintMethod == VS_INTERLACEMETHOD_RENDER_BLEND)
        presentmethod = PRESENT_METHOD_BLEND;
      else if (deintMethod == VS_INTERLACEMETHOD_RENDER_BOB)
        presentmethod = PRESENT_METHOD_BOB;
      else
      {
        if (!m_pRenderer->WantsDoublePass())
          presentmethod = PRESENT_METHOD_SINGLE;
        else
          presentmethod = PRESENT_METHOD_BOB;
      }
    }
  }


#ifdef HAVE_DVBRIDGE
  if (observeCadence && m_upscalerToken)
  {
    // Hardware deinterlacing queues its separate fields as pictures with separate PTS.
    // Only renderer BOB presents two fields from one queued picture.
    const bool dropRequested =
        (picture.iFlags & (DVD_CODEC_CTRL_SKIPDEINT | DVD_CODEC_CTRL_DROP_ANY)) != 0;
    if (const auto above30 = m_upscalerCadence.Observe(
            picture.pts / DVD_TIME_BASE, presentmethod == PRESENT_METHOD_BOB, dropRequested))
      KODI::VIDEO::UPSCALER::SetOutputCadence(m_upscalerToken, *above30);
  }
  else
    m_upscalerCadence.Reset();
#endif

  SPresent& m = m_Queue[index];
  m.sourceSideData = picture.sourceSideData;
  m.presentfield = displayField;
  m.presentmethod = presentmethod;
  m.pts = picture.pts;
#ifdef CB1_HAS_HDR10_AI
  m.duration = picture.iDuration;
  if (m_pRenderer->HDR10AILookahead()) wait = false;
#endif
  m_queued.push_back(m_free.front());
  m_free.pop_front();
  m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());

  // signal to any waiters to check state
  if (m_presentstep == PRESENT_IDLE)
  {
    m_presentstep = PRESENT_READY;
    m_presentevent.notifyAll();
  }

  if (wait)
  {
    m_forceNext = true;
    XbmcThreads::EndTime<> endtime(200ms);
    while (m_presentstep == PRESENT_READY)
    {
      m_presentevent.wait(lock, 20ms);
      if(endtime.IsTimePast() || bStop)
      {
        if (!bStop)
        {
          CLog::Log(LOGWARNING, "CRenderManager::AddVideoPicture - timeout waiting for render");
        }
        break;
      }
    }
    m_forceNext = false;
  }

  return true;
}

bool CRenderManager::Supports(ERENDERFEATURE feature) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(feature);
  else
    return false;
}

bool CRenderManager::Supports(ESCALINGMETHOD method) const
{
  std::unique_lock lock(m_statelock);
  if (m_pRenderer)
    return m_pRenderer->Supports(method);
  else
    return false;
}

int CRenderManager::WaitForBuffer(volatile std::atomic_bool& bStop,
                                  std::chrono::milliseconds timeout)
{
  std::unique_lock lock(m_presentlock);

  // check if gui is active and discard buffer if not
  // this keeps videoplayer going
  if (!m_bRenderGUI || !g_application.GetRenderGUI())
  {
    m_bRenderGUI = false;
    double presenttime = 0;
    double clock = m_dvdClock.GetClock();
    if (!m_queued.empty())
    {
      int idx = m_queued.front();
      presenttime = m_Queue[idx].pts;
    }
    else
      presenttime = clock + 0.02;

    auto sleeptime = std::chrono::milliseconds(static_cast<int>((presenttime - clock) * 1000));
    if (sleeptime < 0ms)
      sleeptime = 0ms;
    sleeptime = std::min(sleeptime, 20ms);
    m_presentevent.wait(lock, sleeptime);
    DiscardBuffer();
    return 0;
  }

  XbmcThreads::EndTime<> endtime{timeout};
  while(m_free.empty())
  {
#ifdef CB1_HAS_HDR10_AI
    // Yield a full priming pool so the worker can process its startup synchronization.
    if (m_pRenderer && m_pRenderer->HDR10AILookahead() && m_aiGuiReady && !m_showVideo)
      return -1;
#endif
    m_presentevent.wait(lock, std::min(50ms, timeout));
    if (endtime.IsTimePast() || bStop)
    {
      return -1;
    }
  }

  // Release the overlays retained by the buffer before it is reused.
  m_overlays.Release(m_free.front());

  // return buffer level
  return m_queued.size() + m_discard.size();
}

void CRenderManager::PrepareNextRender()
{
#ifdef CB1_HAS_HDR10_AI
  if (!m_aiQueueReady && !m_aiGuiReady) return;
  const bool aiLookahead = m_pRenderer && m_pRenderer->HDR10AILookahead();
  const bool priming = aiLookahead && !m_aiGuiReady;
  if (!m_showVideo && m_aiGuiReady && aiLookahead) return;
#endif
  if (m_queued.empty())
  {
    CLog::Log(LOGERROR, "CRenderManager::PrepareNextRender - asked to prepare with nothing available");
    m_presentstep = PRESENT_IDLE;
    m_presentevent.notifyAll();
    return;
  }

  if (!m_showVideo && !m_forceNext
#ifdef CB1_HAS_HDR10_AI
      && !priming
#endif
      )
    return;

  const double frameOnScreen = m_dvdClock.GetClock();
  const double frametime =
      1.0 / static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()) *
      DVD_TIME_BASE;

  // While the clock is paused, frameOnScreen does not advance, so adding the display
  // latency would pick a frame ahead of the one actually shown. That only holds for
  // renderers that draw the video into our framebuffer and re-pick every refresh.
  // Renderers that hand frames to a hardware plane queue (VideoBypassesFramebuffer)
  // cannot take a released frame back: frames released without the latency during an
  // internal pause (caching, display reset) keep that lead and video stays ahead of audio.
  const bool clockPaused = m_dvdClock.IsPaused();
  const bool isPaused = clockPaused && !(m_pRenderer && m_pRenderer->VideoBypassesFramebuffer());

  bool cb1Async = false;
  bool generatedFirst = false;
  bool generatedClock = false;
  bool resetPhase = false;
  bool adaptive = false;
  std::optional<double> completionAge;
  std::optional<std::pair<double, uint64_t>> presented;
#ifdef HAVE_DVBRIDGE
#if defined(CB1_HAS_HDR10_AI) && defined(HAS_GLES)
  uint64_t selectionAnchor = 0;
#endif
  auto* window = dynamic_cast<KODI::WINDOWING::GBM::CWinSystemGbmDVContext*>(CServiceBroker::GetWinSystem());
  if (window)
  {
    cb1Async = window->CB1AsyncPlayback();
#if defined(CB1_HAS_HDR10_AI) && defined(HAS_GLES)
    if (aiLookahead)
    {
      generatedFirst = window->GeneratedFirstDraw();
      generatedClock = m_clockSync.m_enabled && window->GeneratedSegmentClock();
    }
#endif
    if (cb1Async && !isPaused && m_dvdClock.GetClockSpeed() == 1.0)
      completionAge = window->CB1PresentationAge();
    if (cb1Async)
    {
      presented = window->CB1PresentedPicture();
      if (presented && !generatedClock)
        m_clockSync.m_cb1Latency.Completed(presented->first, presented->second);
#if defined(CB1_HAS_HDR10_AI) && defined(HAS_GLES)
      // The phase below already removes the age of this scanout. Measure from
      // the same origin so a late GUI tick is not subtracted a second time.
      if (generatedClock)
      {
        const bool current = presented && completionAge && *completionAge >= 0 &&
                             *completionAge < frametime;
        // Without a fresh flip the scheduler can only use elapsed time.
        selectionAnchor = current ? presented->second : 0;
      }
#endif
    }
    adaptive = window->CB1AdaptiveScanout() && !isPaused && m_dvdClock.GetClockSpeed() == 1.0;
  }
  // At matched rates the generated page queue gives the current depth.
  // Mixing one- and two-refresh delays from different queues misses a flip.
  const bool leavingNative = m_clockSync.m_cb1Phase && m_clockSync.m_cb1LatencyActive &&
                             !cb1Async && !generatedClock;
  const bool wasGenerated = m_clockSync.m_cb1Phase && !m_clockSync.m_cb1LatencyActive;
  resetPhase = m_clockSync.m_cb1Phase && wasGenerated != generatedClock;
  if (generatedClock && !wasGenerated)
    m_clockSync.m_cb1Latency.Reset();
  m_clockSync.m_cb1LatencyActive = cb1Async && !generatedClock;
#endif

  UpdateDisplayLatency();
  const double frameLatencyAdj = m_frameLatencyAdjustment;

  double renderPts = frameOnScreen;
  if (!isPaused)
    renderPts += m_displayLatency;

  const double nextFramePts =
      m_dvdClock.GetClockSpeed() < 0 ? renderPts : m_Queue[m_queued.front()].pts;

#ifdef HAVE_DVBRIDGE
  // After a long opening still there is no pending picture to provide the second
  // refresh of the usual async DV lead. With one picture per refresh the first
  // moving picture can go straight to the next scanout. Keep the normal lead
  // for its successor so the queue can fill behind it. A generated page queue
  // already counts its own depth.
  if (cb1Async && !generatedClock && !clockPaused && !m_forceNext &&
      m_dvdClock.GetClockSpeed() == 1.0 &&
      !completionAge && presented && m_clockSync.m_enabled &&
      !m_clockSync.m_cb1Latency.EstimateUs() &&
      frametime > 16000.0 && frametime < 17500.0 &&
      std::abs(static_cast<double>(m_fps) * frametime - DVD_TIME_BASE) < 0.002 * DVD_TIME_BASE &&
      m_Queue[m_presentsource].pts != DVD_NOPTS_VALUE &&
      std::abs(presented->first - m_Queue[m_presentsource].pts) < 1000.0 &&
      nextFramePts > presented->first && presented->second != 0 &&
      std::abs(m_displayLatency + frameLatencyAdj - 2.0 * frametime) < 0.1 * frametime &&
      !window->HasPendingCB1VideoPresentation())
  {
    // Adjacent timestamps can follow a held preroll. A PTS jump alone
    // (for example after a seek) says nothing about time on screen.
    const auto now = DVBRIDGE::MonotonicNowNs();
    if (now > presented->second && (now - presented->second) / 1000.0 > 3.0 * frametime)
      renderPts -= frametime;
  }
#endif

  const bool physicalPhase = cb1Async && m_clockSync.m_enabled && !isPaused &&
      m_dvdClock.GetClockSpeed() == 1.0;
  // An audio rebase after a seek invalidates the phase samples taken before it.
#if defined(CB1_HAS_HDR10_AI) && defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
  if (generatedClock && physicalPhase && window->m_generatedCadence.ClockRegressed(frameOnScreen))
    resetPhase = true;
#endif
  if (m_clockSync.m_cb1Phase != physicalPhase || resetPhase)
  {
    m_clockSync.m_error = 0;
    m_clockSync.m_errCount = 0;
    m_clockSync.m_syncOffset = 0;
    m_clockSync.m_hasOffset = false;
    m_clockSync.m_cb1Phase = physicalPhase;
    m_dvdClock.SetVsyncAdjust(0);
  }

  constexpr double ptsRounding = DVD_TIME_BASE * 0.001;
  double ptsTolerance = 0;
  if (m_clockSync.m_enabled)
  {
    // Keep calibrating while playing; missing anchors never contribute CPU phase.
    if (!clockPaused && (!physicalPhase || completionAge))
    {
      // GetFrameLatencyAdjustment() already removed the vblank age from renderPts.
      const double phaseAge = frameLatencyAdj != 0.0 ? 0.0 : completionAge.value_or(0.0);
      double err;
      if (physicalPhase)
      {
        err = fmod(renderPts - nextFramePts - phaseAge, frametime);
        const double center = m_clockSync.m_errCount ?
            m_clockSync.m_error / m_clockSync.m_errCount : m_clockSync.m_syncOffset;
        err = center + std::remainder(err - center, frametime);
      }
      else
      {
        // The phase wraps at a refresh, so take each reading next to the last offset. The running
        // average only stands in for the first one, as it never settles if the readings are spread.
        const double phase{m_clockSync.m_hasOffset || m_clockSync.m_errCount == 0
                               ? m_clockSync.m_syncOffset
                               : m_clockSync.m_error / m_clockSync.m_errCount};
        err = phase + std::remainder(renderPts - nextFramePts - phaseAge - phase, frametime);
      }
      m_clockSync.m_error += err;
      m_clockSync.m_errCount ++;
      if (m_clockSync.m_errCount > 30)
      {
        const double mean = m_clockSync.m_error / m_clockSync.m_errCount;
        double average;
        if (physicalPhase)
        {
          // Wrap at the same boundary used to select adjacent rounded PTS below.
          const double bias = generatedClock ? ptsRounding : 0.0;
          average = std::remainder(mean + bias, frametime) - bias;
        }
        else
        {
          // Leave a margin, so jitter around half a refresh does not switch the refresh back and forth.
          average = std::abs(mean) > 0.6 * frametime ? std::remainder(mean, frametime) : mean;
        }
        m_clockSync.m_syncOffset = average;
        m_clockSync.m_hasOffset = true;
        m_clockSync.m_error = 0;
        m_clockSync.m_errCount = 0;

        m_dvdClock.SetVsyncAdjust(-average);
      }
    }
    if (!isPaused)
      renderPts += frametime / 2 - m_clockSync.m_syncOffset;

    if (physicalPhase && completionAge && *completionAge > 0 &&
        std::isfinite(frametime) && frametime > 0 &&
        nextFramePts != DVD_NOPTS_VALUE && m_Queue[m_presentsource].pts != DVD_NOPTS_VALUE)
    {
      const double picturePeriod = nextFramePts - m_Queue[m_presentsource].pts;
      const double repeats = std::round(picturePeriod / frametime);
      // Adjacent PTS in a millisecond time base can alternate between 41 and 42 ms.
      const double tolerance = repeats == 1 ? ptsRounding : 0.001 * frametime;
      const double expected = repeats == 1 ? frametime : picturePeriod;
      if (repeats >= 1 && std::abs(picturePeriod - repeats * frametime) < tolerance &&
          (m_queued.size() == 1 ||
           std::abs(m_Queue[m_queued[1]].pts - nextFramePts - expected) < tolerance))
      {
        // Use the same scanout phase as clock calibration. A late GUI tick
        // inside this refresh must not make the following picture due.
        if (frameLatencyAdj == 0.0)
          renderPts -= std::fmod(*completionAge, frametime);
        // A rounded timestamp must neither hold nor skip an adjacent picture.
        if (generatedClock && repeats == 1)
          ptsTolerance = tolerance;
      }
    }
  }
  else
  {
    m_dvdClock.SetVsyncAdjust(0);
  }

  bool held = false;
#ifdef CB1_HAS_HDR10_AI
  // The clock and output latency may still belong to the old picture.
  // The first selection must use the head whose lookahead is ready.
  if (priming) renderPts = m_Queue[m_queued.front()].pts;
#if defined(HAVE_DVBRIDGE) && defined(HAS_GLES)
  if (generatedClock && physicalPhase && !priming && !m_forceNext && nextFramePts != DVD_NOPTS_VALUE)
  {
    const bool queued = window->GeneratedPageQueued();
    // A queued page gives us one refresh of lead only while its anchor is current.
    held = window->m_generatedCadence.Schedule(frameOnScreen, nextFramePts,
                                               nextFramePts - renderPts - ptsTolerance,
                                               queued, selectionAnchor) ||
           (queued && !selectionAnchor);
  }
#endif
#endif

  CLog::LogFC(LOGDEBUG, LOGAVTIMING,
              "frameOnScreen: {:f} renderPts: {:f} nextFramePts: {:f} -> diff: {:f}  render: {} "
              "forceNext: {}",
              frameOnScreen, renderPts, nextFramePts, (renderPts - nextFramePts),
              renderPts >= nextFramePts, m_forceNext);

  // With clock sync, renderPts already selects the refresh nearest to the picture's pts. Taking
  // the picture one refresh earlier is only right if it is blended with the previous one.
  const bool allowEarly = !m_clockSync.m_enabled ||
                          (m_pRenderer && m_pRenderer->Supports(RENDERFEATURE_FRAME_BLENDING));

  bool combined = false;
  if (m_presentsourcePast >= 0)
  {
    m_discard.push_back(m_presentsourcePast);
    m_presentsourcePast = -1;
    combined = true;
  }

  if ((!held && renderPts + ptsTolerance >= nextFramePts) || m_forceNext)
  {
    // see if any future queued frames are already due
    auto iter = m_queued.begin();
    int idx = *iter;
    ++iter;
    // Catch up against the same deadline used to admit this presentation.
    double drainedLead = 0.0;
    double drainedSlot = 0.0;
#ifdef HAVE_DVBRIDGE
    // A synchronous page drains the one-ahead queue. Keep the preparation deadline,
    // but do not charge a newly empty slot to lateness or the reported playing PTS.
    if (leavingNative && window && m_clockSync.m_enabled && !clockPaused && !m_forceNext &&
        !generatedFirst && m_dvdClock.GetClockSpeed() == 1.0 && iter != m_queued.end() &&
        std::abs(m_fps * frametime - DVD_TIME_BASE) < 0.002 * DVD_TIME_BASE &&
        std::abs(m_displayLatency + frameLatencyAdj - 2.0 * frametime) < 0.1 * frametime &&
        std::abs(nextFramePts - m_Queue[m_presentsource].pts - frametime) < ptsRounding &&
        std::abs(m_Queue[*iter].pts - nextFramePts - frametime) < ptsRounding &&
        !window->HasPendingCB1VideoPresentation())
    {
      if (const auto measured = m_clockSync.m_cb1Latency.EstimateUs())
      {
        drainedLead = std::clamp(2.0 * frametime - *measured, 0.0, frametime);
        // The page itself took a refresh. Skipping a picture to win it back leaves
        // the next one early, and a GUI redrawn over the old picture repeats the cycle.
        if (window->HasHDR10ConversionGUI() && frameOnScreen < nextFramePts + frametime)
          drainedSlot = frametime;
      }
    }
#endif
    const double latePts = renderPts - drainedLead - drainedSlot;
    // A Kodi render tick can run partway through the current scanout.
    const double scanoutPts = frameOnScreen - std::max(0.0, completionAge.value_or(0.0));
    // The first generated draw must consume the head whose analysis was started.
    while (!generatedFirst && iter != m_queued.end())
    {
      // the slot for rendering in time is [pts .. (pts +  x * frametime)]
      // renderer/drivers have internal queues, being slightly late here does not mean that
      // we are really late. The likelihood that we recover decreases the greater m_lateframes
      // get. Skipping a frame is easier than having decoder dropping one (lateframes > 10)
      // CB1 one-ahead scanout is part of the measured display latency. With an anchored
      // refresh phase the pictures sit half a refresh from this boundary, so no
      // hysteresis is needed and a picture of lag is removed at once.
      double x = physicalPhase && completionAge ? 0 : (m_lateframes <= 6 ? 0.98 : 0);
      const auto& next = m_Queue[*iter];
      double duration = frametime;
#ifdef CB1_HAS_HDR10_AI
      if (next.duration > 0) duration = next.duration;
#endif
      // Preparation lead does not make the next picture late on screen.
      if ((adaptive && scanoutPts < next.pts + duration) ||
          latePts < next.pts + x * frametime + ptsTolerance)
        break;
      idx = *iter;
      ++iter;
    }

    // skip late frames
    const auto queuedBeforeSelection = m_queued.size();
    while (m_queued.front() != idx)
    {
      if (m_presentsourcePast >= 0)
      {
        m_discard.push_back(m_presentsourcePast);
        const int skipped = m_QueueSkip.fetch_add(1, std::memory_order_relaxed) + 1;
        CLog::LogFC(LOGDEBUG, LOGAVTIMING,
                    "Render skip: discarded_pts_us={:.0f} selected_pts_us={:.0f} "
                    "target_pts_us={:.0f} queued_before={} skip_total={}",
                    m_Queue[m_presentsourcePast].pts, m_Queue[idx].pts, latePts,
                    queuedBeforeSelection, skipped);
      }
      m_presentsourcePast = m_queued.front();
      m_queued.pop_front();
    }

    const double lateness = latePts - m_Queue[idx].pts;
    const int lateframes = static_cast<int>(lateness *
                                            static_cast<double>(m_fps / DVD_TIME_BASE));
    if (lateframes)
      m_lateframes += lateframes;
    else
      m_lateframes = 0;

    m_presentstep = PRESENT_FLIP;
#ifdef CB1_HAS_HDR10_AI
    if (!priming)
      m_aiSwitchPriming = false;
#endif
    m_discard.push_back(m_presentsource);
    m_presentsource = idx;
    m_presentedOverlaysValid = true;
    m_queued.pop_front();
    if (m_discMenuOnly)
    {
      SetDiscMenuOnly(false);
      m_playerPort->UpdateVideoRender(m_pRenderer->VideoBypassesFramebuffer());
    }
#ifdef HAVE_DVBRIDGE
    if (m_clockSync.m_cb1LatencyActive)
    {
      const int64_t nowNs = static_cast<int64_t>(DVBRIDGE::MonotonicNowNs());
      const int64_t adjNs = static_cast<int64_t>(frameLatencyAdj * 1000.0);
      m_clockSync.m_cb1Latency.Selected(
          m_Queue[idx].pts, static_cast<uint64_t>(nowNs > adjNs ? nowNs - adjNs : nowNs));
    }
#endif
    m_presentpts = m_Queue[idx].pts - (m_displayLatency - drainedLead);
    m_presentevent.notifyAll();

    m_playerPort->UpdateRenderBuffers(m_queued.size(), m_discard.size(), m_free.size());
  }
  // CB1 one-ahead scanout presents single pictures; it has no blend frame to prepare.
  else if (!combined && !cb1Async && !generatedClock && !generatedFirst && allowEarly &&
           renderPts > (nextFramePts - frametime))
  {
    m_lateframes = 0;
    m_presentstep = PRESENT_FLIP;
    m_presentsourcePast = m_presentsource;
    m_presentsource = m_queued.front();
    m_presentedOverlaysValid = true;
    m_queued.pop_front();
    if (m_discMenuOnly)
    {
      SetDiscMenuOnly(false);
      m_playerPort->UpdateVideoRender(m_pRenderer->VideoBypassesFramebuffer());
    }
#ifdef HAVE_DVBRIDGE
    if (cb1Async)
    {
      const int64_t nowNs = static_cast<int64_t>(DVBRIDGE::MonotonicNowNs());
      const int64_t adjNs = static_cast<int64_t>(frameLatencyAdj * 1000.0);
      m_clockSync.m_cb1Latency.Selected(
          m_Queue[m_presentsource].pts,
          static_cast<uint64_t>(nowNs > adjNs ? nowNs - adjNs : nowNs));
    }
#endif
    m_presentpts = m_Queue[m_presentsource].pts - m_displayLatency - frametime / 2;
    m_presentevent.notifyAll();
  }
}

void CRenderManager::DiscardBuffer(bool resetOverlays)
{
  std::unique_lock lock2(m_presentlock);
  // New cues after a seek must not expire against the pre-seek picture's timestamp.
  if (resetOverlays)
    m_presentedOverlaysValid = false;
#ifdef CB1_HAS_HDR10_AI
  ResetHDR10AIQueue();
#endif

  while(!m_queued.empty())
  {
    m_discard.push_back(m_queued.front());
    m_queued.pop_front();
  }

  if(m_presentstep == PRESENT_READY)
    m_presentstep = PRESENT_IDLE;
  m_presentevent.notifyAll();
}

bool CRenderManager::HasPendingVideoPresentation()
{
  std::unique_lock lock(m_presentlock);
#ifdef HAVE_DVBRIDGE
  if (m_cb1OutputPending)
    return true;
#endif
  return !m_queued.empty() || m_presentstep != PRESENT_IDLE;
}

bool CRenderManager::GetStats(int &lateframes, double &pts, int &queued, int &discard)
{
  std::unique_lock lock(m_presentlock);
  lateframes = m_lateframes / 10;
  pts = m_presentpts;
  queued = m_queued.size();
  discard  = m_discard.size();
  return true;
}

void CRenderManager::CheckEnableClockSync()
{
  // refresh rate can be a multiple of video fps
  double diff = 1.0;

  if (m_fps != 0)
  {
    double fps = static_cast<double>(m_fps);
    double refreshrate, clockspeed;
    int missedvblanks;
    if (m_dvdClock.GetClockInfo(missedvblanks, clockspeed, refreshrate))
    {
      fps *= clockspeed;
    }

    diff = static_cast<double>(CServiceBroker::GetWinSystem()->GetGfxContext().GetFPS()) / fps;
    if (diff < 1.0)
      diff = 1.0 / diff;

    // Calculate distance from nearest integer proportion
    diff = std::abs(std::round(diff) - diff);
  }

  if (diff < 0.0005)
  {
    m_clockSync.m_enabled = true;
  }
  else
  {
    m_clockSync.m_enabled = false;
    m_dvdClock.SetVsyncAdjust(0);
  }

  m_playerPort->UpdateClockSync(m_clockSync.m_enabled);
}
