/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVStreamTelemetry.h"
#include "cores/VideoPlayer/VideoRenderers/DVBridgeGLES.h"
#include "rendering/capture/CaptureMetadata.h"
#include "rendering/capture/CaptureReadback.h"
#include "rendering/capture/CaptureService.h"
#include "utils/log.h"
#include "windowing/gbm/DVBridgeCapture.h"

namespace KODI::WINDOWING::GBM
{
class StudioManagedCapture
{
  using Service = KODI::RENDERING::CAPTURE::CCaptureService;
  using Request = KODI::RENDERING::CAPTURE::CaptureRequest;
  using Result = KODI::RENDERING::CAPTURE::CaptureResult;

public:
  void Poll()
  {
    using namespace KODI::RENDERING::CAPTURE;
    if (!m_request)
      return;
    // A timed-out HTTP request cannot release a pending readback off the GL thread.
    const auto service = CServiceBroker::GetCaptureService();
    if (!service || service->GetState(*m_request) != CaptureState::IN_FLIGHT ||
        m_request->PresentationExpired())
      Finish(false);
    else if (m_waitingTransfer)
      Finish(true);
  }

  // Called only with a prepared native picture, before its EGL swap.
  void Begin(CWinSystemBase& window, CDVBridgeGLES& bridge, uint64_t sequence)
  {
    using namespace KODI::RENDERING::CAPTURE;
    if (m_request || !sequence)
      return;
    const auto service = CServiceBroker::GetCaptureService();
    if (!service)
      return;
    const auto peakRequest = service->StudioPeakRequest();
    // Leave the request latched until a picture prepared for this request can
    // be submitted. Its existing bounded HTTP waiter owns cancellation.
    if (peakRequest && peakRequest != bridge.StudioPeakAttempt())
      return;
    m_request = service->ClaimPresentation();
    if (!m_request)
      return;
    const auto identity = bridge.StudioScreenshotIdentity();
    ReadbackBuffer pixels;
    const auto& spec = m_request->spec;
    const bool file = spec.IsCompositeScreenshot();
    const bool presented = UsesPresentedScreenshot(window);
    if (presented)
      pixels.transfer = &m_transfer;
    const bool read = identity.Valid() &&
        (file ? (presented && identity.generation == m_request->presentationGeneration &&
                 bridge.ReadScreenshot(pixels, false, 0, 0, &m_result.referenceCarrier))
              : bridge.ReadScaledScreenshot(pixels, spec.width, spec.height, &m_result.referenceCarrier));
    if (!read ||
        (!pixels.colorEncodingVerified && !m_result.referenceCarrier.pending) ||
        (!pixels.pixels && !m_transfer.Active()) || !pixels.width || !pixels.height ||
        (!file && (pixels.width > spec.width || pixels.height > spec.height)) ||
        bridge.StudioScreenshotIdentity() != identity)
    {
      CLog::Log(LOGDEBUG, "CB1: native capture readback unavailable");
      Finish(false);
      return;
    }
    if (pixels.pixels)
      m_result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels.pixels));
    m_result.width = pixels.width;
    m_result.height = pixels.height;
    m_result.stride = pixels.stride;
    m_result.format = pixels.format;
    m_result.colorEncodingVerified = pixels.colorEncodingVerified;
    m_result.studioSrgb = pixels.studioSrgb;
    m_result.color = pixels.studioSrgb
        ? ImageColorMetadata{AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1, AVCOL_RANGE_JPEG}
        : GetOutputColorMetadata(window);
    m_result.content = CaptureContent::COMPOSITE;
    m_result.identity = identity;
    if (file)
      m_result.screenshotPeakNits = bridge.ScreenshotPeakNits();
    if (m_request->spec.studioPeak)
    {
      m_result.frameInputPeakNits = bridge.StudioInputPeak();
      m_result.frameSourcePeakNits = bridge.StudioSourcePeak();
      m_result.frameOutputPeakNits = bridge.StudioOutputPeak();
      m_result.dynamicPeak = bridge.StudioDynamicPeak();
    }
    m_sequence = sequence;
  }

  // The renderer attests this exact submission before it can prepare another.
  // For a deferred atomic page, retain the sample until KMS retires it.
  void Presented(uint64_t sequence, bool accepted, bool pending = false)
  {
    using namespace KODI::RENDERING::CAPTURE;
    if (!m_request || sequence != m_sequence)
      return;
    const auto output = DVBRIDGE::StreamTelemetry::Read().output;
    const StudioFrameIdentity actual{
        CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration(),
        output.stream, output.picture, output.selectionRevision,
        output.toneCurveId, output.toneCurveRevision};
    if (!accepted || actual != m_result.identity)
    {
      CLog::Log(LOGDEBUG, "CB1 Studio: native presentation not confirmed");
      Finish(false);
    }
    else if (pending)
      m_waitingPage = true;
    else
      Finish(true);
  }

  void CompletePage()
  {
    if (m_waitingPage)
      Finish(true);
  }

  void Finish(bool accepted)
  {
    using namespace KODI::RENDERING::CAPTURE;
    if (m_request)
    {
      if (accepted && m_transfer.Active())
      {
        std::unique_ptr<uint8_t[]> pixels;
        const auto status = m_transfer.Poll(pixels);
        if (status == CReadbackTransfer::Status::PENDING)
        {
          m_waitingTransfer = true;
          m_waitingPage = false;
          return;
        }
        accepted = status == CReadbackTransfer::Status::COMPLETE;
        if (accepted)
          m_result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels));
      }
      m_transfer.Reset();
      if (const auto service = CServiceBroker::GetCaptureService())
      {
        if (accepted && !m_request->PresentationExpired() && m_result.identity.generation ==
                            CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
          service->Complete(m_request, std::move(m_result));
        else
          service->Fail(m_request);
      }
      m_request.reset();
      m_result = {};
    }
    m_waitingPage = false;
    m_waitingTransfer = false;
    m_sequence = 0;
  }

private:
  std::shared_ptr<Request> m_request;
  Result m_result;
  KODI::RENDERING::CAPTURE::CReadbackTransfer m_transfer;
  bool m_waitingTransfer{false};
  bool m_waitingPage{false};
  uint64_t m_sequence{};
};
} // namespace KODI::WINDOWING::GBM
