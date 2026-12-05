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

namespace KODI::WINDOWING::GBM
{
class StudioManagedCapture
{
  using Service = KODI::RENDERING::CAPTURE::CCaptureService;
  using Request = KODI::RENDERING::CAPTURE::CaptureRequest;
  using Result = KODI::RENDERING::CAPTURE::CaptureResult;

public:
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
    m_request = service->ClaimStudio();
    if (!m_request)
      return;
    const auto identity = bridge.StudioScreenshotIdentity();
    ReadbackBuffer pixels;
    if (!identity.Valid() ||
        !bridge.ReadScaledScreenshot(pixels, m_request->spec.width, m_request->spec.height,
                                     &m_result.referenceCarrier) ||
        (!pixels.colorEncodingVerified && !m_result.referenceCarrier.pending) || !pixels.pixels || !pixels.width || !pixels.height ||
        pixels.width > m_request->spec.width || pixels.height > m_request->spec.height ||
        bridge.StudioScreenshotIdentity() != identity)
    {
      CLog::Log(LOGDEBUG, "CB1 Studio: native capture readback unavailable");
      Finish(false);
      return;
    }
    m_result.pixels = std::make_shared<CHeapCapturePixels>(std::move(pixels.pixels));
    m_result.width = pixels.width;
    m_result.height = pixels.height;
    m_result.stride = pixels.stride;
    m_result.format = pixels.format;
    m_result.colorEncodingVerified = pixels.colorEncodingVerified;
    m_result.color = GetOutputColorMetadata(window);
    m_result.content = CaptureContent::COMPOSITE;
    m_result.identity = identity;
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
    if (m_request)
    {
      if (const auto service = CServiceBroker::GetCaptureService())
      {
        if (accepted && m_result.identity.generation ==
                            CServiceBroker::GetDataCacheCore().GetVideoProcessingGeneration())
          service->Complete(m_request, std::move(m_result));
        else
          service->Fail(m_request);
      }
      m_request.reset();
      m_result = {};
    }
    m_waitingPage = false;
    m_sequence = 0;
  }

private:
  std::shared_ptr<Request> m_request;
  Result m_result;
  bool m_waitingPage{false};
  uint64_t m_sequence{};
};
} // namespace KODI::WINDOWING::GBM
