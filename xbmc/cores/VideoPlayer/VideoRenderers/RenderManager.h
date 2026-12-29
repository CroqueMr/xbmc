/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#ifdef HAVE_DVBRIDGE
#include "UpscalerPlaybackSelection.h"
#endif

#include "DVDClock.h"
#include "DebugRenderer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRenderer.h"
#include "cores/VideoSettings.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/SystemClock.h"
#include "utils/Geometry.h"
#include "windowing/Resolution.h"
#ifdef HAVE_DVBRIDGE
#include "utils/DVBridgePresentation.h"
#endif

#include <atomic>
#include <deque>
#include <list>
#include <memory>
#include <optional>
#include <mutex>

#include "PlatformDefs.h"

namespace KODI
{
namespace RENDERING
{
namespace CAPTURE
{
class CCaptureBlit;
}
} // namespace RENDERING
} // namespace KODI

struct VideoPicture;
class CDVDOverlayGroup;

class CWinRenderer;
class CLinuxRenderer;
class CLinuxRendererGL;
class CLinuxRendererGLES;
class CRenderManager;

class IRenderMsg
{
  friend CRenderManager;
public:
  virtual ~IRenderMsg() = default;
protected:
  virtual void VideoParamsChange() = 0;
  virtual void GetDebugInfo(std::string &audio, std::string &video, std::string &general) = 0;
  virtual void UpdateClockSync(bool enabled) = 0;
  virtual void UpdateRenderInfo(CRenderInfo &info) = 0;
  virtual void UpdateRenderBuffers(int queued, int discard, int free) = 0;
  virtual void UpdateGuiRender(bool gui) = 0;
  virtual void UpdateVideoRender(bool video) = 0;
  virtual CVideoSettings GetVideoSettings() const = 0;

  /*!
   * \brief The shift the disc asks the subtitle plane to carry for the frame at \p pts.
   *
   * A Blu-ray 3D title places its subtitles in depth by shifting the plane one way for the
   * left eye and the other for the right, by an amount it varies as the scene does. The
   * answer is in the video's own pixels, and 0 is a depth like any other - the subtitle
   * sitting at the screen for that frame. Anything with no depth of its own answers
   * nothing, which is what leaves the subtitles.stereoscopicdepth setting in charge.
   */
  virtual std::optional<int> GetSubtitlePlaneOffset(double pts) { return std::nullopt; }
};

class CRenderManager
{
public:
  CRenderManager(CDVDClock& clock, IRenderMsg* player, CDVDOverlayContainer& overlays);
  virtual ~CRenderManager();

  // Functions called from render thread
  void GetVideoRect(CRect& source, CRect& dest, CRect& view) const;
  float GetAspectRatio() const;
  unsigned int GetOrientation() const;
  void FrameMove();
  void FrameWait(std::chrono::milliseconds duration);
  void Render(bool clear, DWORD flags = 0, DWORD alpha = 255, bool gui = true);
  bool CompositeVideoCapture(KODI::RENDERING::CAPTURE::CaptureResult& result);

  RESOLUTION GetResolution();
  static RESOLUTION ChoosePlaybackResolution(double fps, int width, int height, bool stereo,
                                             bool nativeDV, bool atStartup = false,
                                             const VideoPicture* picture = nullptr,
                                             bool p20Mono = false);
  void UpdateResolution();
  void TriggerUpdateResolution(float fps, int width, int height, std::string &stereomode,
                               bool nativeDV = false, bool p20Mono = false);
  void ResetPictureInfo();
  void SetViewMode(int iViewMode);
  void PreInit();
  void UnInit();
  bool Flush(bool wait, bool saveBuffers);
  bool IsConfigured() const;
  void ToggleDebug();
  void ToggleDebugVideo();

  /*!
   * \brief Set the subtitle vertical position,
   * it depends on current screen resolution
   * \param value The subtitle position in pixels
   * \param save If true, the value will be saved to resolution info
   */
  void SetSubtitleVerticalPosition(const int value, bool save);

  // Functions called from GUI
  bool Supports(ERENDERFEATURE feature) const;
  bool Supports(ESCALINGMETHOD method) const;

  int GetSkippedFrames() { return m_QueueSkip.load(std::memory_order_relaxed); }

  bool Configure(const VideoPicture& picture, float fps, unsigned int orientation,
                 int buffers = 0, bool* retryAfterSync = nullptr);
  bool AddVideoPicture(const VideoPicture& picture,
                       volatile std::atomic_bool& bStop,
                       EINTERLACEMETHOD deintMethod,
                       bool wait,
                       bool observeCadence = false);
#ifdef HAVE_DVBRIDGE
  void BindUpscalerPlayback(uint64_t token);
  void StartUpscalerCadence(int rate, int scale, bool doubleRate = false);
#endif
  void SetSubtitlesEnabled(bool enabled) { m_overlays.SetSubtitlesEnabled(enabled); }
  bool IsSubtitlesEnabled() const { return m_overlays.IsSubtitlesEnabled(); }
  void SetSubtitleDelay(double delay) { m_overlays.SetSubtitleDelay(delay); }
  double GetSubtitleDelay() const { return m_overlays.GetSubtitleDelay(); }
  bool IsDiscMenuOnly() const { return m_discMenuOnly; }
  void SetDiscMenuOnly(bool enabled);
  void SetDiscMenuPage(std::shared_ptr<CDVDOverlayGroup> page);
  void ShowVideo(bool enable);
#ifdef CB1_HAS_HDR10_AI
  bool HDR10AILookahead();
  bool GetHDR10AIStartTime(double& pts);
  bool PrepareHDR10AIStartup(bool fullscreen);
  bool HDR10AIPriming();
  bool HDR10AIReprimingBuffered();
  bool HDR10AIStartupBuffered();
  void EndHDR10AIQueue();
  void ResetHDR10AIQueue();
#endif

  /*!
   * \brief True if any subtitle/overlay is visible on the current presented
   *  frame. Per-frame accurate. See OVERLAY::CRenderer::HasVisibleOverlay
   *  for the libass vs PGS/DVB/SPU details.
   *
   *  Must be called after CRenderManager::FrameMove has run this frame
   *  (which calls PrepareOverlays). Reads cached state; cheap.
   */
#ifdef HAVE_DVBRIDGE
  std::shared_ptr<const VideoPicture> ReferenceTestImage();
#endif
  bool HasVisibleOverlay() const { return m_overlays.HasVisibleOverlay(m_presentsource); }

  /**
   * If player uses buffering it has to wait for a buffer before it calls
   * AddVideoPicture and AddOverlay. It waits for max 50 ms before it returns -1
   * in case no buffer is available. Player may call this in a loop and decides
   * by itself when it wants to drop a frame.
   */
  int WaitForBuffer(volatile std::atomic_bool& bStop,
                    std::chrono::milliseconds timeout = std::chrono::milliseconds(100));

  /**
   * Can be called by player for lateness detection. This is done best by
   * looking at the end of the queue.
   */
  bool GetStats(int &lateframes, double &pts, int &queued, int &discard);
  bool HasPendingVideoPresentation();

  /**
   * Video player call this on flush in order to discard any queued frames
   */
  void DiscardBuffer(bool resetOverlays = false);

  void SetDelay(int delay) { m_videoDelay = delay; }
  int GetDelay() { return m_videoDelay; }

  /*!
   * \brief How far ahead of the clock the picture on screen is, in DVD clock units.
   */
  double GetDisplayLatency() const { return m_displayLatency; }

  void SetVideoSettings(const CVideoSettings& settings);

protected:

  void PresentSingle(bool clear, DWORD flags, DWORD alpha);
  void PresentFields(bool clear, DWORD flags, DWORD alpha);
  void PresentBlend(bool clear, DWORD flags, DWORD alpha);

  void PrepareNextRender();
  void UpdateDisplayLatency();
#ifdef CB1_HAS_HDR10_AI
  bool PrepareHDR10AILookahead(std::unique_lock<CCriticalSection>& lock);
  bool ExecuteHDR10AIQueuePreparation(const std::deque<int>& queue, bool paused,
      uint64_t deadline, std::unique_lock<CCriticalSection>& lock);
  void ReleaseDiscardedBuffers(bool onlySignaled = false);
  uint64_t m_aiQueueGeneration{};
  // Sticky until GUI destruction: worker UnInit must not destroy owned GL work.
  std::atomic_bool m_aiGUIOwnsRenderer{false};
  bool m_aiQueueReady{true},m_aiEnd{};
  bool m_aiDraining{};
  bool m_aiQueuePreparationStale{};
  bool m_aiSameInputReconfigure{};
  bool m_aiStartupBuffered{};
  bool m_aiSwitchPriming{};
  bool m_aiSwitchPreparing{};
  bool m_aiFullscreenRequested{},m_aiGuiReady{},m_aiFullscreenWanted{};
  double m_aiStartPts{DVD_NOPTS_VALUE};
#endif
  bool IsPresenting();
  bool IsGuiLayer();

  bool Configure();
  void CancelPendingConfigure();
  void CreateRenderer();
  void DeleteRenderer();

  //! Video-only tap: serve VIDEO capture requests from the just-presented frame.
  void ServiceVideoCaptures();

  void UpdateLatencyTweak();
  void CheckEnableClockSync();

  CBaseRenderer *m_pRenderer = nullptr;
  //! Owns the video tap's private FBO; render-thread only, reset in UnInit
  std::unique_ptr<KODI::RENDERING::CAPTURE::CCaptureBlit> m_captureBlit;
  OVERLAY::CRenderer m_overlays;
  CDVDOverlayContainer& m_overlayContainer;
  std::atomic_bool m_discMenuOnly{false};
  std::atomic_bool m_discMenuBufferInvalidated{false};
  CCriticalSection m_discMenuLock;
  std::shared_ptr<CDVDOverlayGroup> m_discMenuPage;
  std::shared_ptr<CDVDOverlayGroup> m_renderedDiscMenuPage;
  CDebugRenderer m_debugRenderer;
  mutable CCriticalSection m_statelock;
  CCriticalSection m_presentlock;
#ifdef HAVE_DVBRIDGE
  KODI::VIDEO::UPSCALER::OutputCadence m_upscalerCadence;
  uint64_t m_upscalerToken{};
#endif
  CCriticalSection m_datalock;
  void RequestResolutionUpdate();
  enum class ResolutionUpdate
  {
    IDLE,
    REQUESTED,
    RUNNING,
    DEFERRED
  };
  std::atomic<ResolutionUpdate> m_resolutionUpdate{ResolutionUpdate::IDLE};
#ifdef HAVE_DVBRIDGE
  std::optional<XbmcThreads::EndTime<>> m_dvModeSwitchDeadline;
#endif
  std::atomic_bool m_nativeDVRate{false};
  std::atomic_bool m_p20MonoRate{false};
  bool m_bRenderGUI = true;
  bool m_renderedDebugOverlay = false;
  bool m_renderDebug = false;
  bool m_renderDebugVideo = false;
  XbmcThreads::EndTime<> m_debugTimer;
  std::atomic_bool m_showVideo = {false};

  enum EPRESENTSTEP
  {
    PRESENT_IDLE     = 0
  , PRESENT_FLIP
  , PRESENT_FRAME
  , PRESENT_FRAME2
  , PRESENT_READY
  };

  enum EPRESENTMETHOD
  {
    PRESENT_METHOD_SINGLE = 0,
    PRESENT_METHOD_BLEND,
    PRESENT_METHOD_BOB,
  };

  enum ERENDERSTATE
  {
    STATE_UNCONFIGURED = 0,
    STATE_CONFIGURING,
    STATE_CONFIGURED,
  };
  ERENDERSTATE m_renderState = STATE_UNCONFIGURED;
  CEvent m_stateEvent;

  /// Display latency tweak value from AdvancedSettings for the current refresh rate
  /// in milliseconds
  double m_latencyTweak = 0.0;
  /// Native display latency in DVD clock units, includes m_latencyTweak.
  std::atomic<double> m_displayLatency = 0.0;
  double m_frameLatencyAdjustment = 0.0;
  std::atomic_int m_videoDelay = {};

  int m_QueueSize = 2;
  std::atomic<int> m_QueueSkip{0};

  struct SPresent
  {
    std::shared_ptr<const VideoSourceSideData> sourceSideData;
    double         pts;
#ifdef CB1_HAS_HDR10_AI
    double duration{};
#endif
    EFIELDSYNC     presentfield;
    EPRESENTMETHOD presentmethod;
  } m_Queue[MAX_RENDER_BUFFERS]{};

  std::deque<int> m_free;
  std::deque<int> m_queued;
  std::deque<int> m_discard;

  std::unique_ptr<VideoPicture> m_pConfigPicture;

  VideoPicture m_picture{};

  float m_fps = 0.0;
  unsigned int m_orientation = 0;
  int m_NumberBuffers = 0;
  int m_lateframes = -1;
  double m_presentpts = 0.0;
  EPRESENTSTEP m_presentstep = PRESENT_IDLE;
#ifdef HAVE_DVBRIDGE
  bool m_cb1PresentPending{};
  bool m_cb1OutputPending{};
#endif
  XbmcThreads::EndTime<> m_presentTimer;
  bool m_forceNext = false;
  int m_presentsource = 0;
  bool m_presentedOverlaysValid{false};
  int m_presentsourcePast = -1;
  XbmcThreads::ConditionVariable m_presentevent;
  CEvent m_flushEvent;
  CEvent m_initEvent;
  CDVDClock &m_dvdClock;
  IRenderMsg *m_playerPort;

  struct CClockSync
  {
    void Reset();
    double m_error;
    int m_errCount;
    double m_syncOffset;
    bool m_hasOffset{false};
    bool m_enabled;
    bool m_cb1Phase{false};
#ifdef HAVE_DVBRIDGE
    DVBRIDGE::PresentationLatency m_cb1Latency;
    bool m_cb1LatencyActive{false};
#endif
  };
  CClockSync m_clockSync;
};
