/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMAtomic.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "settings/Settings.h"
#include "utils/log.h"
#include "utils/DVBridgeDiagnosticLog.h"
#include "utils/DVBridgeOverlayTrace.h"
#include "DVBridgeKernelLogReader.h"
#include "utils/DVBridgeEdid.h"
#include "utils/DVBridgePresentation.h"
#ifdef HAVE_DVBRIDGE
#include "cores/VideoPlayer/DVDCodecs/Video/DVStreamTelemetry.h"
#endif

#include <chrono>
#include <algorithm>
#include <errno.h>
#include <string.h>
#include <thread>

#include <drm_fourcc.h>
#include <drm_mode.h>
#include <fcntl.h>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

using namespace KODI::WINDOWING::GBM;

namespace
{
uint64_t DVNowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint64_t DVNowNs()
{
  timespec now{};
  return clock_gettime(CLOCK_MONOTONIC, &now) == 0 ?
      uint64_t(now.tv_sec) * 1000000000 + now.tv_nsec : 0;
}

void CollectDVKernelLog()
{
  if (DVBRIDGE::DetailedDiagnosticsEnabled())
    DVBRIDGE::CollectKernelLog();
}
}

void CDRMAtomic::ReportDVFailure(const char* stage, int error) noexcept try
{
#ifdef HAVE_DVBRIDGE
  if (m_dvRestoring)
    DVBRIDGE::StreamTelemetry::NativeFailure(DVBRIDGE::OutputReason::RestoreFailed,
        error,m_dvRetry.Count(),false);
#endif
  if (!DVBRIDGE::DiagnosticsEnabled()) return;
  const bool changed = m_dvFailures.Record(DVNowMs(), stage, error);
  DVBRIDGE::DiagnosticFailureLog(stage, changed, LOGERROR,
      "DVBridge output: result=rejected stage={} error={} failures={} activation_failures={} connector={} crtc={} mode={}x{} clock_khz={} requested_dv={} property_id={} restoring={}",
      stage, error ? std::to_string(error) : "unavailable", m_dvFailures.Count(), m_dvRetry.Count(),
      m_connector ? m_connector->GetId() : 0, m_crtc ? m_crtc->GetId() : 0,
      m_mode ? m_mode->hdisplay : 0, m_mode ? m_mode->vdisplay : 0,
      m_mode ? m_mode->clock : 0,
      m_req && m_req->requestedDV ? std::to_string(*m_req->requestedDV) : "unavailable",
      m_connector ? m_connector->GetPropertyId("DVBRIDGE_DV_STANDARD_LAB") : 0,m_dvRestoring);
  if (!changed) return;
  // One bounded snapshot per connection identity. Never dump each frame's
  // framebuffer or synchronization objects; they obscure the actual rejection.
  const auto blobId = m_connector ? m_connector->EdidBlob() : 0;
  const auto connectorId = m_connector ? m_connector->GetId() : 0;
  if (!m_dvSnapshot || m_dvSnapshotBlob != blobId || m_dvSnapshotConnector != connectorId)
  {
    m_dvSnapshot = true;
    m_dvSnapshotBlob = blobId;
    m_dvSnapshotConnector = connectorId;
    std::vector<uint8_t> edid;
    if (auto* blob = drmModeGetPropertyBlob(m_fd, blobId))
    {
      if (blob->length <= 32768 && blob->data)
        edid.assign(static_cast<uint8_t*>(blob->data),
                    static_cast<uint8_t*>(blob->data) + blob->length);
      drmModeFreePropertyBlob(blob);
    }
    const auto caps = dvbridge_parse_edid(edid.data(), edid.size());
    DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge sink: edid_bytes={} status={} version={} legacy_vsif={} 2160p60={}",
        edid.size(), dvbridge_edid_reason(caps.status), caps.version,
        caps.legacy_vsif, caps.supports_2160p60);
    if (m_req)
      m_req->LogDVProperties();
  }
  CollectDVKernelLog();
}
catch (...) {}

void CDRMAtomic::ReportDVCommit(const char* stage) noexcept try
{
  if (std::string_view(stage) != "atomic-commit" && !DVBRIDGE::DetailedDiagnosticsEnabled())
    return;
  DVBRIDGE::DiagnosticEssentialLog(LOGINFO,
      "DVBridge activation: stage={} result=accepted requested_dv={} restoring={}", stage,
      m_req && m_req->requestedDV ? std::to_string(*m_req->requestedDV) : "unavailable",m_dvRestoring);
}
catch (...) {}

void CDRMAtomic::StageHDR10Plus(std::optional<std::array<uint8_t, 31>> packet, uint64_t generation, bool required)
{
  if (m_req) m_req->hdr10plusRequired = required;
  m_hdr10plusGeneration = generation;
  const uint64_t edid = m_connector ? m_connector->VideoEpoch() : 0;
  m_hdr10plusPacket = generation == m_hdr10plusRejectedGeneration &&
      edid == m_hdr10plusRejectedEdid ? std::nullopt : std::move(packet);
}

CDRMAtomic::HDR10PlusClear CDRMAtomic::GetHDR10PlusClear() const
{
  if (!StaticHDR10PlusIdle())
    return HDR10PlusClear::Unconfirmed;

  // A supported transport readback takes precedence over the requested connector state.
  if (m_connector->SupportsProperty("CB1_HDR10PLUS_STATUS"))
    return m_connector->ReadPropertyValue("CB1_HDR10PLUS_STATUS") == 0 ?
        HDR10PlusClear::Driver : HDR10PlusClear::Unconfirmed;

  // FinishRequest caches successful real commits. Recheck the current connector to
  // reject a stale cached or inherited blob. This is KMS state, not a wire readback.
  if (m_connector->GetPropertyValue("HDR10PLUS_METADATA") == 0 &&
      m_connector->ReadPropertyValue("HDR10PLUS_METADATA") == 0)
    return HDR10PlusClear::Atomic;
  return HDR10PlusClear::Unconfirmed;
}

void CDRMAtomic::AcceptHDR10Plus(bool enabled)
{
  m_hdr10plusActive = enabled;
  m_hdr10plusClearRequired = false;
  if (!m_connector || !m_connector->SupportsProperty("CB1_HDR10PLUS_STATUS")) return;
  const auto status = m_connector->ReadPropertyValue("CB1_HDR10PLUS_STATUS");
  const auto depth = m_connector->ReadPropertyValue("CB1_OUTPUT_BPC");
  if ((!enabled && status == 0) || (enabled && status == 1 && depth.value_or(0) >= 10)) return;
  m_hdr10plusActive = false;
  m_hdr10plusClearRequired = true;
  if (m_hdr10plusRejectedGeneration != m_hdr10plusGeneration)
    CLog::Log(LOGWARNING,
              "HDR10+ transport was not confirmed by the driver; clearing dynamic metadata "
              "(request={}, status={}, output_bpc={}, generation={})",
              enabled ? "enable" : "clear", status ? std::to_string(*status) : "unavailable",
              depth ? std::to_string(*depth) : "unavailable", m_hdr10plusGeneration);
  m_hdr10plusRejectedGeneration = m_hdr10plusGeneration;
  m_hdr10plusRejectedEdid = m_connector->VideoEpoch();
}

bool CDRMAtomic::PrepareHDR10Plus(int& flags, bool& frameMetadata)
{
  auto packet = std::exchange(m_hdr10plusPacket, std::nullopt);
  if (m_req->hdr10plusRequired && (!packet || !m_connector ||
      !m_connector->SupportsProperty("HDR10PLUS_METADATA") ||
      !m_connector->SupportsProperty("CB1_HDR10PLUS_STATUS") ||
      !m_connector->SupportsProperty("CB1_OUTPUT_BPC")))
    return false;
  frameMetadata = false;
  if (!m_connector || !m_connector->SupportsProperty("HDR10PLUS_METADATA"))
    return !m_hdr10plusActive && !m_hdr10plusClearRequired;
  const bool inherited = !m_hdr10plusActive &&
      m_connector->GetPropertyValue("HDR10PLUS_METADATA").value_or(0) != 0;
  if (!packet && !m_hdr10plusActive && !m_hdr10plusClearRequired && !inherited) return true;
  frameMetadata = true;
  // Commit-coupled packet output must wait for the primary's render fence.
  if (m_connector->SupportsProperty("CB1_HDR10PLUS_STATUS"))
    flags &= ~DRM_MODE_ATOMIC_NONBLOCK;
  if (packet)
  {
    m_req->hdr10plusBlob = CDRMPropertyBlob(m_fd, packet->data(), packet->size());
    if (!m_req->hdr10plusBlob.IsValid()) return false;
  }
  if (!AddProperty(m_connector, "HDR10PLUS_METADATA", packet ? m_req->hdr10plusBlob.Get() : 0))
    return false;
  m_req->hdr10plus = packet.has_value();
  if (packet.has_value() != m_hdr10plusActive || m_hdr10plusClearRequired || inherited)
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
  return true;
}

bool CDRMAtomic::RemoveRejectedHDR10Plus(int& flags)
{
  if (!m_req->hdr10plus.value_or(false) ||
      !AddProperty(m_connector, "HDR10PLUS_METADATA", 0)) return false;
  m_req->hdr10plus = false;
  m_req->hdr10plusBlob.Reset();
  m_hdr10plusRejectedGeneration = m_hdr10plusGeneration;
  m_hdr10plusRejectedEdid = m_connector->VideoEpoch();
  flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
  CLog::Log(LOGWARNING, "HDR10+ output rejected by driver; using HDR10 for this playback");
  return true;
}

int CDRMAtomic::TestAtomicFrame(int& flags, bool frameMetadata)
{
  int ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
  // Only test the original PQ page with driver-selected depth. Never repeat a real commit.
  if (m_req->allowNativeHDR10Fallback && !frameMetadata && !m_req->hdr10plusRequired &&
      !m_req->sdrRestore &&
      (ret == -EINVAL || (ret == -1 && errno == EINVAL)))
  {
    if (!AddProperty(m_connector, "DVBRIDGE_HDR10_DEEP_COLOR", 0))
      return -EINVAL;
    ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
    if (ret == 0)
      CLog::Log(LOGWARNING, "HDR10 Native: Auto deep color refused, HDMI test accepted "
                            "driver-selected depth (may be 8-bit)");
  }
  if (ret < 0 && frameMetadata && !m_req->hdr10plusRequired && RemoveRejectedHDR10Plus(flags))
    ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr);
  return ret;
}

bool CDRMAtomic::PrepareSDRRestore(int& flags)
{
  if (!m_connector) return !m_sdrRestorePending;
  // The connector can retain CB1 transport after its userspace owner exits.
  // Take it over in the first real SDR modeset, with the GUI framebuffer.
  bool inheritedTvLed = false;
  if (!m_committedMode.clock)
  {
    const auto vsif = m_connector->GetPropertyValue("NV_HDMI_VSIF_METADATA").value_or(0);
    if (vsif)
    {
      // Only retire the exact CB1 TV-led tunnel, never a foreign vendor packet.
      constexpr uint8_t tvLed[27] = {0x46, 0xd0, 0, 2};
      if (auto* blob = drmModeGetPropertyBlob(m_fd, vsif))
      {
        inheritedTvLed = blob->data && blob->length == sizeof(tvLed) &&
                         memcmp(blob->data, tvLed, sizeof(tvLed)) == 0;
        drmModeFreePropertyBlob(blob);
      }
    }
  }
  const auto inheritedStandard = !m_committedMode.clock &&
      m_connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB").value_or(0);
  const auto inheritedPlayerLed = !m_committedMode.clock &&
      m_connector->GetPropertyValue("CB1_LLDV_FORMAT").value_or(0);
  const auto inheritedWideSDR = !m_committedMode.clock &&
      m_connector->GetPropertyValue("CB1_SDR_BT2020_DEEP_COLOR").value_or(0);
  const auto inheritedSdrFormat = !m_committedMode.clock &&
      m_connector->GetPropertyValue("CB1_SDR_HDMI_FORMAT").value_or(0);
  const auto inheritedDPHDR10 = !m_committedMode.clock && m_connector->GetType() == "DP" &&
      m_connector->GetPropertyValue("DVBRIDGE_HDR10_DEEP_COLOR").value_or(0);
  const bool inherited422 = !m_committedMode.clock &&
      m_connector->GetPropertyValue("CB1_HDR10_422").value_or(0);
  const bool inheritedTransport = inheritedStandard || inheritedPlayerLed || inheritedWideSDR ||
                                  inheritedSdrFormat || inheritedDPHDR10 || inheritedTvLed || inherited422;
  if (!m_sdrRestorePending && !inheritedTransport) return true;
  const bool hasHDRMetadata = m_connector->SupportsProperty("HDR_OUTPUT_METADATA");
  if (!hasHDRMetadata && !inheritedTransport)
  {
    SetSDRRestorePending(false);
    return true;
  }
  if (inheritedTransport) SetSDRRestorePending(true);
  m_req->sdrRestore = true;
  flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
  if ((inheritedTvLed && !AddProperty(m_connector, "NV_HDMI_VSIF_METADATA", 0)) ||
      (inheritedStandard && !AddProperty(m_connector, "DVBRIDGE_DV_STANDARD_LAB", 0)) ||
      (inheritedPlayerLed && !AddProperty(m_connector, "CB1_LLDV_FORMAT", 0)) ||
      (inheritedWideSDR && !AddProperty(m_connector, "CB1_SDR_BT2020_DEEP_COLOR", 0)) ||
      (inheritedSdrFormat && !AddProperty(m_connector, "CB1_SDR_HDMI_FORMAT", 0)) ||
      (hasHDRMetadata && !AddProperty(m_connector, "HDR_OUTPUT_METADATA", 0))) return false;
  const auto* guard = m_connector->HDR10Property();
  if (m_connector->SupportsProperty(guard) && !AddProperty(m_connector, guard, 0)) return false;
  if (m_connector->SupportsProperty("Colorspace"))
  {
    const auto value = m_sdrRestoreColorspace ? m_sdrRestoreColorspace :
        m_connector->GetPropertyEnumValue("Colorspace", "Default");
    if (!value || !AddProperty(m_connector, "Colorspace", *value)) return false;
  }
  return true;
}

bool CDRMAtomic::TryCommitInitialVrr(int flags)
{
  if (!m_crtc || !m_crtc->HasPropertyInventory())
    return false;

  const auto property = m_crtc->GetPropertyId("VRR_ENABLED");
  if (!property)
    return false;

  const auto inherited = m_crtc->ReadPropertyValue("VRR_ENABLED");
  if (!inherited || *inherited > 1)
    return false;
  m_crtc->CachePropertyValue(property, *inherited);
  if (*inherited == 0)
    return false;

  // Kodi uses fixed refresh. Take over the CRTC in the existing GUI modeset,
  // but keep the original request available if the driver rejects the reset.
  std::unique_ptr<drmModeAtomicReq, decltype(&drmModeAtomicFree)> request(
      drmModeAtomicDuplicate(m_req->Get()), drmModeAtomicFree);
  if (!request || drmModeAtomicAddProperty(request.get(), m_crtc->GetId(), property, 0) < 0 ||
      drmModeAtomicCommit(m_fd, request.get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr) < 0 ||
      drmModeAtomicCommit(m_fd, request.get(), flags, nullptr) < 0)
  {
    CLog::Log(LOGWARNING, "Inherited VRR reset rejected on CRTC {}; continuing with the original modeset",
              m_crtc->GetId());
    return false;
  }

  m_crtc->CachePropertyValue(property, 0);
  CLog::Log(LOGINFO, "Disabled inherited VRR on CRTC {}", m_crtc->GetId());
  return true;
}

void CDRMAtomic::RecordDPHDR10Rejection(int error)
{
  if ((error != EINVAL && error != EOPNOTSUPP) || m_dvActivating || m_dvRestoring ||
      m_req->sdrRestore || !m_connector || m_connector->GetType() != "DP" ||
      m_connector->GetPropertyValue("DVBRIDGE_HDR10_DEEP_COLOR").value_or(0) != 1)
  {
    m_dpHDR10Failures = 0;
    return;
  }
  if (++m_dpHDR10Failures == 2)
    FailDVActivation(error);
}

bool CDRMAtomic::DrmAtomicCommit(int fb_id, int flags, bool rendered, bool videoLayer, bool strict,
                                bool* lldvTestRejected)
{
  CDRMCrtc* oldCrtc = m_old_crtc;
  const auto reject = [&](const char* stage, int error, bool modeTest = false) {
    if (m_sdrRestorePending && !m_sdrRestoreFailed)
    {
      CLog::Log(LOGWARNING, "SDR output restoration pending: stage={} error={}", stage, error);
      m_sdrRestoreFailed = true;
    }
    if (strict)
    {
      if (m_dvActivating && !m_dvRestoring) m_dvRetry.Failed(error, modeTest);
      ReportDVFailure(stage, error);
    }
    if (!strict && m_colorRangeTransition && !m_req->sdrRestore)
      m_lastPageBusy = error == EBUSY || error == EAGAIN;
    m_old_crtc = oldCrtc;
    FinishRequest(false);
    return false;
  };
  // Declared at function scope so the blob outlives drmModeAtomicCommit.
  // DRM requires the blob to remain alive for the duration of the commit;
  // destroying it before the commit returns leaves the atomic request
  // referencing an invalid id and the kernel rejects with EINVAL.
  CDRMPropertyBlob modeBlob;

  if (!PrepareSDRRestore(flags))
    return reject("sdr-properties", EINVAL);

  bool frameMetadata = false;
  if (!PrepareHDR10Plus(flags, frameMetadata))
    return reject("hdr10plus-property", EINVAL);

  m_commitFellBack = false;

  if (m_old_crtc != nullptr)
  {
    if (m_old_crtc->GetId() != m_crtc->GetId())
    {
      AddProperty(m_old_crtc, "ACTIVE", 0);
      AddProperty(m_old_crtc, "MODE_ID", 0);
      flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    }

    for (const auto& plane : m_planes)
    {
      if (m_gui_plane != nullptr && m_gui_plane->GetId() == plane->GetId())
        continue;
      if (m_video_plane != nullptr && m_video_plane->GetId() == plane->GetId())
        continue;

      uint64_t planeid = plane->GetPropertyValue("CRTC_ID").value_or(0);
      if (planeid == m_crtc->GetId() || planeid == m_old_crtc->GetId())
      {
        AddProperty(plane.get(), "CRTC_ID", 0);
        AddProperty(plane.get(), "FB_ID", 0);
      }

      // below disables the planes which are not in our crtcs, in other words
      // crts attached to other connectors (ie: 2nd monitor), amdgpu requires at least
      // one primary plane to enable crtcs, if we disable rest of the planes in amdgpu
      // atomic commit will fail
      if (!(HasQuirk(QUIRK_NEEDSPRIMARY)))
      {
        AddProperty(plane.get(), "CRTC_ID", 0);
        AddProperty(plane.get(), "FB_ID", 0);
      }
    }
    m_old_crtc = nullptr;
  }

  const bool dvTransport = (flags & DRM_MODE_ATOMIC_ALLOW_MODESET) && strict && !m_dvRestoring &&
      m_req->requestedDV.value_or(
          m_connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB").value_or(0));
  // A 4:2:2 HDMI guard can require a valid AVI VIC even when the desktop
  // has an otherwise identical timing with different sync polarities.
  const auto* mode = dvTransport || m_req->nativeHDR10CTA ? GetDVTransportMode() : m_mode;
  m_req->nativeHDR10CTA = m_req->nativeHDR10CTA && mode != m_mode;
  if (m_req->nativeHDR10CTA)
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;

  if (flags & DRM_MODE_ATOMIC_ALLOW_MODESET)
  {
    if (!AddProperty(m_connector, "CRTC_ID", m_crtc->GetCrtcId()))
      return reject("connector-crtc", EINVAL);

    modeBlob = CDRMPropertyBlob(m_fd, mode, sizeof(*mode));
    if (!modeBlob.IsValid())
      return reject("mode-blob", 0);

    if (!AddProperty(m_crtc, "MODE_ID", modeBlob.Get()))
      return reject("mode-property", EINVAL);
    // Follow the request actually accepted, including ordinary old-mode fallback.
    // Transport admission consumes this receipt even when diagnostics are disabled.
    m_req->signalMode = *mode;

    if (!AddProperty(m_crtc, "ACTIVE", m_active ? 1 : 0))
      return reject("active-property", EINVAL);
  }

  // In Direct-To-Plane (dual plane) mode m_gui_plane is the output
  // (gui overlay on top of m_video_plane). In single-plane flip-flop mode
  // FindVideoPlane has made m_video_plane the output and nulled m_gui_plane.
  // Pick whichever is live.
  CDRMPlane* outputPlane = m_gui_plane ? m_gui_plane : m_video_plane;

  if (rendered)
  {
    AddProperty(outputPlane, "FB_ID", fb_id);
    AddProperty(outputPlane, "CRTC_ID", m_crtc->GetCrtcId());
    AddProperty(outputPlane, "SRC_X", 0);
    AddProperty(outputPlane, "SRC_Y", 0);
    AddProperty(outputPlane, "SRC_W", m_width << 16);
    AddProperty(outputPlane, "SRC_H", m_height << 16);
    // Frame packing scans out (vdisplay + vtotal) lines - the kernel doubles the
    // CRTC timing - and the framebuffer is sized to match, so cover all of it.
    uint32_t crtcHeight = m_mode->vdisplay;
    if ((m_mode->flags & DRM_MODE_FLAG_3D_MASK) == DRM_MODE_FLAG_3D_FRAME_PACKING)
      crtcHeight += m_mode->vtotal;

    AddProperty(outputPlane, "CRTC_X", 0);
    AddProperty(outputPlane, "CRTC_Y", 0);
    AddProperty(outputPlane, "CRTC_W", m_mode->hdisplay);
    AddProperty(outputPlane, "CRTC_H", crtcHeight);

    if (m_inFenceFd != -1)
    {
      AddProperty(m_crtc, "OUT_FENCE_PTR", reinterpret_cast<uint64_t>(&m_outFenceFd));
      AddProperty(outputPlane, "IN_FENCE_FD", m_inFenceFd);
    }
  }
  //! @todo Reaching out to the window manager and application player
  //! singletons from inside the DRM layer is a layering violation. The
  //! "should the GUI plane be attached this frame" decision is GUI/player
  //! policy and should be computed at the WinSystem caller and passed in
  //! as a parameter on FlipPage. Until that refactor lands, do the lookups
  //! in place to match the surrounding master code pattern.
  else if (m_gui_plane && m_video_plane &&
           !CServiceBroker::GetGUI()->GetWindowManager().HasVisibleControls() &&
           !CServiceBroker::GetAppComponents()
                .GetComponent<CApplicationPlayer>()
                ->HasVisibleOverlay() &&
           !HasQuirk(QUIRK_NEEDSPRIMARY))
  {
    AddProperty(m_gui_plane, "FB_ID", 0);
    AddProperty(m_gui_plane, "CRTC_ID", 0);
  }

  if (CServiceBroker::GetLogging().CanLogComponent(LOGWINDOWING))
    m_req->LogAtomicRequest();

  if ((strict || m_req->sdrRestore || m_colorRangeTransition) && m_propertyFailure)
  {
    return reject("properties", EINVAL);
  }

  if (!m_committedMode.clock && m_active && rendered && !videoLayer && !strict &&
      (flags & DRM_MODE_ATOMIC_ALLOW_MODESET) &&
      TryCommitInitialVrr(flags))
  {
    m_lastFlipNonBlocking = false;
    FinishRequest(true);
    return true;
  }

  const bool auditCommit = strict && DVBRIDGE::DiagnosticsEnabled() &&
      (!m_dvCommitReported || m_dvLastCommitRestore != m_dvRestoring);
  const bool traceRestore = auditCommit && m_dvRestoring && DVBRIDGE::BetaExtensiveDiagnosticsEnabled();
  if (traceRestore)
    DVBRIDGE::DiagnosticLog(LOGINFO,
        "CB1 DRM restore: phase=atomic-test connector={} mode={}x{} clock_khz={} flags={:#x}",
        m_connector->GetId(), mode->hdisplay, mode->vdisplay, mode->clock, flags);
  const uint64_t testStart = traceRestore ? DVNowMs() : 0;
  auto ret = TestAtomicFrame(flags, frameMetadata);
  if (ret < 0)
  {
    // libdrm returns a negative errno from the ioctl and -1 for some local failures.
    const int testError = ret == -1 ? errno : -ret;
    if (strict || m_req->sdrRestore || frameMetadata || m_colorRangeTransition ||
        (m_mode->flags & DRM_MODE_FLAG_3D_MASK))
    {
      if (strict && rendered)
        RecordDPHDR10Rejection(testError);
      else
        m_dpHDR10Failures = 0;
      if (lldvTestRejected && !m_req->sdrRestore)
        *lldvTestRejected = testError == EINVAL || testError == EOPNOTSUPP;
      return reject("atomic-test", testError, (flags & DRM_MODE_ATOMIC_ALLOW_MODESET) != 0);
    }
    if (m_atomicRequestQueue.size() == 1)
    {
      CLog::LogF(LOGERROR, "initial test commit failed: {}", strerror(testError));
      return reject("atomic-test", testError);
    }
    CLog::LogF(LOGERROR,
               "test commit failed: ({}) - falling back to last successful atomic "
               "request",
               strerror(testError));
    if (DVBRIDGE::DiagnosticsEnabled() && m_dvFailures.Record(DVNowMs(), "native-atomic-test", testError))
      CollectDVKernelLog();

    m_commitFellBack = true;

    auto oldRequest = m_atomicRequestQueue.front().get();
    CDRMAtomicRequest::LogAtomicDiff(m_req, oldRequest);
    m_req = oldRequest;

    // update the old atomic request with the new fb id to avoid tearing
    if (rendered)
      AddProperty(outputPlane, "FB_ID", fb_id);
  }

  if (auditCommit)
    ReportDVCommit("atomic-test");
  if (traceRestore)
    DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 DRM restore: phase=atomic-submit test_ms={}",
                           DVNowMs() - testStart);
  if (strict && m_cb1TimingInput >= 0) m_cb1SubmittedNs = DVNowNs();
  {
    const uint64_t commitStart = traceRestore ? DVNowMs() : 0;
    DVBRIDGE::OverlayTimer timing(DVBRIDGE::OverlayStage::Commit);
    ret = drmModeAtomicCommit(m_fd, m_req->Get(), flags, nullptr);
    const int error = errno;
    timing.Finish();
    if (traceRestore)
      DVBRIDGE::DiagnosticLog(LOGINFO, "CB1 DRM restore: phase=atomic-return result={} errno={} commit_ms={}",
                             ret, ret < 0 ? error : 0, DVNowMs() - commitStart);
    errno = error;
  }
  if (ret < 0)
  {
    const int error = ret == -1 ? errno : -ret;
    if (strict && rendered)
      RecordDPHDR10Rejection(error);
    else
      m_dpHDR10Failures = 0;
    if (!strict && !m_req->sdrRestore)
      CLog::LogF(LOGERROR, "atomic commit failed: {}", strerror(errno));
    if (!strict && DVBRIDGE::DiagnosticsEnabled() &&
        m_dvFailures.Record(DVNowMs(), "native-atomic-commit", error))
      CollectDVKernelLog();
    return reject("atomic-commit", error);
  }
  m_dpHDR10Failures = 0;
  // HDR10+ and modesets can change the flags after FlipPage requested a queued flip.
  if (!strict && (rendered || videoLayer) && !m_commitFellBack)
    m_lastFlipNonBlocking = (flags & DRM_MODE_ATOMIC_NONBLOCK) != 0;
  if (strict)
  {
    if (auditCommit)
    {
      m_dvCommitReported = true;
      m_dvLastCommitRestore = m_dvRestoring;
      ReportDVCommit("atomic-commit");
    }
    if (DVBRIDGE::DiagnosticsEnabled() && m_dvFailures.Recovered(DVNowMs()))
      DVBRIDGE::DiagnosticEssentialLog(LOGINFO, "DVBridge output recovered: failures={} recoveries={}",
          m_dvFailures.Count(), m_dvFailures.Recoveries());
  }
  FinishRequest(true);
  return true;
}

void CDRMAtomic::FinishRequest(bool accepted)
{
  if (accepted)
  {
    // Sync the property cache with values the kernel accepted.
    // This must happen after a successful commit so that
    // GetPropertyValue() returns current state (e.g. CRTC_ID=0
    // after Disable()). Without this, stale cached values cause
    // incorrect plane cleanup on subsequent video playback.
    m_req->CacheProperties();
    if (m_guiHDRBlob && (!m_connector ||
        m_connector->GetPropertyValue("HDR_OUTPUT_METADATA") != m_guiHDRBlob))
      RecordGuiHDR(0, 0);
    if (m_req->sdrRestore)
    {
      if (m_sdrRestoreFailed)
        CLog::Log(LOGINFO, "SDR output restoration accepted after retry");
      SetSDRRestorePending(false);
    }
    if (m_req->hdr10plus) AcceptHDR10Plus(*m_req->hdr10plus);
    if (m_req->signalMode)
    {
      m_committedMode = *m_req->signalMode;
      m_committedNativeHDR10CTA = m_req->nativeHDR10CTA;
    }
    if (m_signalDirty && DVBRIDGE::DiagnosticsEnabled())
      ReportSignalState();

    if (m_atomicRequestQueue.size() > 1)
    {
      if (m_commitFellBack)
        m_atomicRequestQueue.pop_back();
      else
        m_atomicRequestQueue.pop_front();
    }
  }
  else if (!m_atomicRequestQueue.empty())
    m_atomicRequestQueue.pop_back();

  if (m_inFenceFd != -1)
  {
    close(m_inFenceFd);
    m_inFenceFd = -1;
  }

  m_atomicRequestQueue.emplace_back(std::make_unique<CDRMAtomicRequest>());
  m_req = m_atomicRequestQueue.back().get();
  m_propertyFailure = false;
  m_colorRangeTransition = false;
  m_signalDirty = false;
}

void CDRMAtomic::CheckLinkStatus()
{
  if (!m_connector || !m_crtc || !m_active ||
      (m_connector->GetType() != "HDMI-A" && m_connector->GetType() != "DP"))
    return;

  const auto status = m_connector->ReadPropertyValue("link-status");
  if (status == DRM_MODE_LINK_STATUS_GOOD || !m_connector->EdidBlob())
    m_linkRecoveryUsed = false;
  if (status != DRM_MODE_LINK_STATUS_BAD || m_linkRecoveryUsed || m_cb1Pending ||
      m_cb1Uncertain || HasPendingRequest() || !IsSelectedModeCommitted())
    return;

  const auto id = m_connector->GetId();
  const auto edid = m_connector->EdidBlob();
  const auto crtc = m_crtc->GetCrtcId();
  const auto property = m_connector->GetPropertyId("link-status");
  if (!property || !edid || !crtc)
    return;

  // A hotplug alone never authorizes a modeset. Only one physical probe and
  // one transaction are allowed until the driver reports GOOD again.
  m_linkRecoveryUsed = true;
  std::unique_ptr<drmModeConnector, decltype(&drmModeFreeConnector)> current(
      drmModeGetConnector(m_fd, id), drmModeFreeConnector);
  if (!CDRMConnector::HasMode(current.get(), m_committedMode))
  {
    CLog::Log(LOGWARNING, "HDMI connector {} lost the active mode, skipping link reset", id);
    return;
  }
  const auto stillBad = [&] {
    return m_connector->GetId() == id && m_connector->ReadPropertyValue("EDID") == edid &&
           m_connector->ReadPropertyValue("CRTC_ID") == crtc &&
           m_connector->ReadPropertyValue("link-status") == DRM_MODE_LINK_STATUS_BAD;
  };
  if (!stillBad())
    return;

  // The KMS link-status transition itself requests a modeset. Keep the
  // current CRTC, planes, depth and metadata out of the request.
  std::unique_ptr<drmModeAtomicReq, decltype(&drmModeAtomicFree)> request(
      drmModeAtomicAlloc(), drmModeAtomicFree);
  constexpr int flags = DRM_MODE_ATOMIC_ALLOW_MODESET;
  if (!request ||
      drmModeAtomicAddProperty(request.get(), id, property, DRM_MODE_LINK_STATUS_GOOD) < 0 ||
      drmModeAtomicCommit(m_fd, request.get(), flags | DRM_MODE_ATOMIC_TEST_ONLY, nullptr) < 0)
  {
    CLog::Log(LOGWARNING, "HDMI connector {} link test failed, errno={}", id, errno);
    return;
  }
  if (!stillBad())
    return;
  if (drmModeAtomicCommit(m_fd, request.get(), flags, nullptr) < 0)
    CLog::Log(LOGWARNING, "HDMI connector {} link reset failed, errno={}", id, errno);
  else
    CLog::Log(LOGINFO, "HDMI connector {} accepted link reset on CRTC {}", id, crtc);
}

bool CDRMAtomic::IsSelectedModeCommitted() const
{
  const auto* mode = m_connector && (m_committedNativeHDR10CTA ||
      m_connector->GetPropertyValue("DVBRIDGE_DV_STANDARD_LAB").value_or(0)) ?
      GetDVTransportMode() : m_mode;
  return mode && m_committedMode.clock == mode->clock &&
      m_committedMode.hdisplay == mode->hdisplay &&
      m_committedMode.hsync_start == mode->hsync_start &&
      m_committedMode.hsync_end == mode->hsync_end &&
      m_committedMode.htotal == mode->htotal && m_committedMode.hskew == mode->hskew &&
      m_committedMode.vdisplay == mode->vdisplay &&
      m_committedMode.vsync_start == mode->vsync_start &&
      m_committedMode.vsync_end == mode->vsync_end &&
      m_committedMode.vtotal == mode->vtotal && m_committedMode.vscan == mode->vscan &&
      m_committedMode.vrefresh == mode->vrefresh && m_committedMode.flags == mode->flags;
}

CDRMAtomic::~CDRMAtomic()
{
  ResetCB1Timing();
}

void CDRMAtomic::ResetCB1Timing(bool discardSample)
{
  if (m_cb1TimingInput >= 0) close(m_cb1TimingInput);
  m_cb1TimingInput = -1;
  m_cb1SubmittedNs = 0;
  if (discardSample) m_cb1Headroom.reset();
}

void CDRMAtomic::SetCB1TimingPeriod(uint64_t periodNs)
{
  if ((!periodNs || periodNs != m_cb1TimingPeriodNs) && !(m_cb1Pending && m_generatedTimingPending))
    ResetCB1Timing();
  m_cb1TimingPeriodNs = periodNs;
}

std::optional<int64_t> CDRMAtomic::TakeCB1Headroom()
{
  const auto value = m_cb1Headroom;
  m_cb1Headroom.reset();
  return value;
}

bool CDRMAtomic::CompleteCB1Page(int timeoutMs)
{
  if (!m_cb1Pending) return true;
  if (m_cb1Uncertain) return false;
  pollfd fence{m_cb1OutFence, POLLIN, 0};
  DVBRIDGE::OverlayTimer timing(DVBRIDGE::OverlayStage::FenceWait);
  const int ready = poll(&fence, 1, timeoutMs);
  const int pollError = errno;
  timing.Finish();
  errno = pollError;
  if (!ready || (ready < 0 && errno == EINTR)) return false;
  sync_file_info info{};
  if (ready < 0 || !(fence.revents & POLLIN) ||
      ioctl(m_cb1OutFence, SYNC_IOC_FILE_INFO, &info) < 0 || info.status <= 0)
  {
    m_cb1Uncertain = true;
    m_generatedTimingPending=false;
    m_generatedTiming={};
    ResetCB1Timing();
    ResetCB1PresentationTime();
    ReportDVFailure("display-fence", EIO);
    return false;
  }
  const uint64_t previous = m_cb1CompletedNs;
  ResetCB1PresentationTime();
  if (info.num_fences == 1)
  {
    sync_fence_info detail{};
    info.sync_fence_info = reinterpret_cast<uintptr_t>(&detail);
    if (ioctl(m_cb1OutFence, SYNC_IOC_FILE_INFO, &info) == 0 &&
        info.num_fences == 1 && detail.status > 0 && detail.timestamp_ns > previous)
    {
      m_cb1CompletedNs = detail.timestamp_ns;
      m_cb1PreviousCompletedNs = previous;
      m_cb1CompletedPts = m_cb1PendingPts;
    }
  }
  m_cb1Headroom.reset();
  if (m_cb1TimingInput >= 0 && (m_cb1TimingPeriodNs || m_generatedTimingPending) && m_cb1CompletedNs)
  {
    sync_file_info input{};
    std::array<sync_fence_info, 16> details{};
    uint64_t completed = 0;
    if (ioctl(m_cb1TimingInput, SYNC_IOC_FILE_INFO, &input) == 0 && input.status > 0 &&
        input.num_fences && input.num_fences <= details.size())
    {
      input.sync_fence_info = reinterpret_cast<uintptr_t>(details.data());
      if (ioctl(m_cb1TimingInput, SYNC_IOC_FILE_INFO, &input) == 0 &&
          input.num_fences && input.num_fences <= details.size())
        for (unsigned i = 0; i < input.num_fences; ++i)
        {
          if (details[i].status <= 0 || !details[i].timestamp_ns ||
              !strcmp(details[i].driver_name, "dma_fence")) { completed = 0; break; }
          completed = std::max(completed, uint64_t(details[i].timestamp_ns));
        }
    }
    if (m_generatedTimingPending)
      m_generatedTiming={previous,completed,m_cb1SubmittedNs,m_cb1CompletedNs};
    else if (m_cb1TimingPeriodNs)
      m_cb1Headroom = DVBRIDGE::PresentationHeadroom(previous, completed, m_cb1SubmittedNs,
          m_cb1CompletedNs, m_cb1TimingPeriodNs);
  }
  if (m_cb1TimingInput >= 0) close(m_cb1TimingInput);
  m_cb1TimingInput = -1;
  m_cb1SubmittedNs = 0;
  m_generatedTimingPending=false;
  close(m_cb1OutFence);
  m_cb1OutFence = -1;
  m_cb1Pending = false;
  return true;
}

bool CDRMAtomic::FlipPageTransactional(struct gbm_bo* bo, bool restore, bool async,
                                      bool* lldvTestRejected)
{
  if (lldvTestRejected)
    *lldvTestRejected = false;
  if (m_cb1Pending) return false;
  // The window owns the bounded retry decision after coherent restoration.
  m_dvRestoring = restore;
  if (!bo)
  {
    ResetCB1PresentationTime();
    if (m_dvActivating && !restore) m_dvRetry.Failed(EINVAL);
    ReportDVFailure("missing-buffer", EINVAL);
    FinishRequest(false);
    return false;
  }
  const uint32_t fb = DrmOpaqueFbGetFromBo(bo);
  if (!fb)
  {
    ResetCB1PresentationTime();
    if (m_dvActivating && !restore) m_dvRetry.Failed(EINVAL);
    ReportDVFailure("framebuffer-import", 0);
    FinishRequest(false);
    return false;
  }
  // Stable scanout keeps the accepted mode. Transitions still validate it fully.
  const bool asynchronous = async && !restore && CanAsyncDVBridge() && m_inFenceFd >= 0;
  // The next render still owns the completed picture's timing sample.
  ResetCB1Timing(false);
  m_generatedTimingPending=asynchronous && m_generatedTimingRequest;
  if (m_generatedTimingPending) m_generatedTiming={};
  if (asynchronous && (m_cb1TimingPeriodNs || m_generatedTimingPending))
    m_cb1TimingInput = fcntl(m_inFenceFd, F_DUPFD_CLOEXEC, 3);
  const int flags = (m_need_modeset || m_dvActivating || restore)
                        ? DRM_MODE_ATOMIC_ALLOW_MODESET :
                            asynchronous ? DRM_MODE_ATOMIC_NONBLOCK : 0;
  const bool accepted = DrmAtomicCommit(fb, flags, true, false, true, restore ? nullptr : lldvTestRejected);
  if (!accepted || !asynchronous)
  {
    ResetCB1PresentationTime();
    ResetCB1Timing();
  }
  if (accepted)
  {
    m_need_modeset = false;
    if (asynchronous)
    {
      m_cb1Pending = true;
      m_cb1PendingPts = m_cb1NextPts;
      m_cb1OutFence = TakeOutFenceFd();
      m_cb1Uncertain = m_cb1OutFence < 0;
      if (m_cb1Uncertain) ResetCB1PresentationTime();
      if (m_cb1Uncertain) ReportDVFailure("missing-display-fence", EIO);
    }
  }
  else if (asynchronous)
  {
    const int fd = TakeOutFenceFd();
    if (fd >= 0) close(fd);
  }
  return accepted;
}

bool CDRMAtomic::FlipPageWithHDR10Metadata(struct gbm_bo* bo, uint32_t blob)
{
  auto* fb = DrmFbGetFromBo(bo);
  if (!fb)
    return false;

  if (!StageFrameHDRMetadata(blob))
    return false;
  m_lastPageAccepted = DrmAtomicCommit(fb->fb_id, 0, true, false);
  return m_lastPageAccepted;
}

void CDRMAtomic::RecordGuiHDR(uint32_t blob, uint64_t ordinaryColorspace)
{
  m_guiHDRBlob = blob;
  m_guiHDROrdinaryColorspace = ordinaryColorspace;
}

std::optional<uint64_t> CDRMAtomic::GuiHDRBaseline(const CDRMObject* object,
                                                 std::string_view property) const
{
  if (!m_guiHDRBlob || object != m_connector ||
      m_connector->GetPropertyValue("HDR_OUTPUT_METADATA") != m_guiHDRBlob)
    return {};
  if (property == "HDR_OUTPUT_METADATA")
    return 0;
  if (property == "Colorspace")
    return m_guiHDROrdinaryColorspace;
  return {};
}

bool CDRMAtomic::StageFrameHDRMetadata(uint32_t blob)
{
  // Ordinary fallback would submit the new framebuffer with the old packet.
  if (!AddProperty(m_connector, "HDR_OUTPUT_METADATA", blob))
  {
    FinishRequest(false);
    return false;
  }
  m_colorRangeTransition = true;
  return true;
}

bool CDRMAtomic::TestFramebuffer(struct gbm_bo* bo, bool xv36)
{
  CDRMPlane* plane = m_gui_plane ? m_gui_plane : m_video_plane;
  struct drm_fb* fb = bo ? DrmFbGetFromBo(bo, xv36) : nullptr;
  if (!fb || !plane || !m_crtc || !m_mode) return false;

  // Probe a new surface independently without consuming the queued signal.
  CDRMAtomicRequest request;
  if (!request.AddProperty(plane, "FB_ID", fb->fb_id) ||
      !request.AddProperty(plane, "CRTC_ID", m_crtc->GetCrtcId()) ||
      !request.AddProperty(plane, "SRC_X", 0) || !request.AddProperty(plane, "SRC_Y", 0) ||
      !request.AddProperty(plane, "SRC_W", static_cast<uint64_t>(m_width) << 16) ||
      !request.AddProperty(plane, "SRC_H", static_cast<uint64_t>(m_height) << 16) ||
      !request.AddProperty(plane, "CRTC_X", 0) || !request.AddProperty(plane, "CRTC_Y", 0) ||
      !request.AddProperty(plane, "CRTC_W", m_mode->hdisplay) ||
      !request.AddProperty(plane, "CRTC_H", m_mode->vdisplay)) return false;

  return drmModeAtomicCommit(m_fd, request.Get(),
      DRM_MODE_ATOMIC_TEST_ONLY | DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr) == 0;
}

int CDRMAtomic::DuplicateOutFence() const
{
  return m_outFenceFd < 0 ? -1 : fcntl(m_outFenceFd, F_DUPFD_CLOEXEC, 3);
}

void CDRMAtomic::FlipPage(struct gbm_bo* bo, bool rendered, bool videoLayer, bool async)
{
  ResetCB1PresentationTime();
  m_commitFellBack = false;
  m_lastPageAccepted = false;
  m_lastPageBusy = false;
  struct drm_fb* drm_fb = nullptr;
  uint32_t flags = 0;

  if (rendered)
  {
    drm_fb = CDRMUtils::DrmFbGetFromBo(bo);
    if (!drm_fb)
    {
      m_hdr10plusPacket.reset();
      if (m_colorRangeTransition)
        FinishRequest(false);
      CLog::LogF(LOGERROR, "Failed to get a new FBO");
      return;
    }

    if (async && !m_need_modeset)
      flags |= DRM_MODE_ATOMIC_NONBLOCK;
  }

  if (m_need_modeset)
  {
    flags |= DRM_MODE_ATOMIC_ALLOW_MODESET;
    CLog::LogF(LOGDEBUG, "Execute modeset at next commit");
  }

  m_lastPageAccepted=DrmAtomicCommit(!drm_fb ? 0 : drm_fb->fb_id, flags, rendered, videoLayer);
  if (m_lastPageAccepted && IsSelectedModeCommitted())
    m_need_modeset = false;
}

bool CDRMAtomic::InitDrm()
{
  bool opened = CDRMUtils::OpenDrm(true);

  // At cold boot a connector's EDID/HPD probe may not have completed, so
  // OpenDrm(true) transiently fails with no connector even though an
  // atomic-capable display is attached. Retry a few times with a short delay,
  // but only when the hardware is atomic capable so a not-yet-ready display is
  // given time to appear. Genuinely non-atomic hardware skips the retry and
  // returns immediately, so a legacy fall-through is never delayed.
  if (!opened && SupportsAtomicModesetting())
  {
    constexpr int maxPasses = 3;
    constexpr auto retryDelay = std::chrono::milliseconds(500);

    for (int pass = 1; !opened && pass < maxPasses; ++pass)
    {
      CLog::LogF(LOGWARNING,
                 "atomic-capable device present but no connector ready, re-scanning ({}/{})", pass,
                 maxPasses);
      std::this_thread::sleep_for(retryDelay);
      opened = CDRMUtils::OpenDrm(true);
    }
  }

  if (!opened)
    return false;

  auto ret = drmSetClientCap(m_fd, DRM_CLIENT_CAP_ATOMIC, 1);
  if (ret)
  {
    CLog::LogF(LOGERROR, "no atomic modesetting support: {}", strerror(errno));
    return false;
  }

  m_atomicRequestQueue.emplace_back(std::make_unique<CDRMAtomicRequest>());
  m_req = m_atomicRequestQueue.back().get();

  if (!CDRMUtils::InitDrm())
    return false;

  CLog::LogF(LOGDEBUG, "initialized atomic DRM");

  return true;
}

void CDRMAtomic::DestroyDrm()
{
  m_dpHDR10Failures = 0;
  SetSDRRestorePending(false);
  ResetCB1PresentationTime();
  m_hdr10plusPacket.reset();
  m_hdr10plusActive = false;
  m_hdr10plusClearRequired = false;
  m_hdr10plusGeneration = 0;
  m_hdr10plusRejectedGeneration = 0;
  m_hdr10plusRejectedEdid = 0;
  CDRMUtils::DestroyDrm();
}

bool CDRMAtomic::SupportsAtomicModesetting()
{
  int numDevices = drmGetDevices2(0, nullptr, 0);
  if (numDevices <= 0)
    return false;

  std::vector<drmDevicePtr> devices(numDevices);
  if (drmGetDevices2(0, devices.data(), devices.size()) < 0)
    return false;

  bool atomic = false;
  for (const auto device : devices)
  {
    if (!(device->available_nodes & 1 << DRM_NODE_PRIMARY))
      continue;

    int fd = open(device->nodes[DRM_NODE_PRIMARY], O_RDWR | O_CLOEXEC);
    if (fd < 0)
      continue;

    // The atomic client cap is a device property gated on the driver's atomic
    // support, not on any connector, so testing it needs only the fd.
    if (drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0)
      atomic = true;

    close(fd);

    if (atomic)
      break;
  }

  drmFreeDevices(devices.data(), devices.size());
  return atomic;
}

bool CDRMAtomic::SetVideoMode(const RESOLUTION_INFO& res, struct gbm_bo* bo)
{
  ResetCB1PresentationTime();
  m_need_modeset = true;

  return true;
}

bool CDRMAtomic::SetActive(bool active)
{
  ResetCB1PresentationTime();
  m_need_modeset = true;
  m_active = active;

  return true;
}

bool CDRMAtomic::AddProperty(CDRMObject* object, const char* name, uint64_t value)
{
  // A successor SDR movie can use different primaries from the GUI.
  if (m_sdrRestorePending && object && object == m_connector && strcmp(name, "Colorspace") == 0)
    m_sdrRestoreColorspace = value;
  const bool added = object && m_req && m_req->AddProperty(object, name, value);
  if (added && DVBRIDGE::DiagnosticsEnabled() &&
      (strcmp(name, "MODE_ID") == 0 || strcmp(name, "ACTIVE") == 0 ||
       strcmp(name, "DVBRIDGE_DV_STANDARD_LAB") == 0 || strcmp(name, "HDR_OUTPUT_METADATA") == 0 ||
       strcmp(name, "Colorspace") == 0 || strcmp(name, "color format") == 0 ||
       strcmp(name, "max bpc") == 0 ||
       strcmp(name, "Broadcast RGB") == 0 || strcmp(name, "NV_HDMI_VSIF_METADATA") == 0 ||
       strcmp(name, "dithering mode") == 0))
    m_signalDirty = true;
  m_propertyFailure |= !added;
  return added;
}

void CDRMAtomic::ReportSignalState() noexcept try
{
  // Cached values are updated only after an accepted real commit. No DRM query
  // or per-frame log. Presence belongs in the key: absent != present at zero.
  const auto get = [](const auto* object, const char* name) {
    const bool known = object && object->HasPropertyInventory();
    return DVBRIDGE::DiagnosticProperty(known, known ? object->GetPropertyValue(name) : std::nullopt);
  };
  const auto dv = get(m_connector, "DVBRIDGE_DV_STANDARD_LAB");
  const auto hdr = get(m_connector, "HDR_OUTPUT_METADATA");
  const auto color = get(m_connector, "Colorspace");
  const auto bpc = get(m_connector, "max bpc");
  const auto rgb = get(m_connector, "Broadcast RGB");
  const auto format = get(m_connector, "color format");
  const auto active = get(m_crtc, "ACTIVE");
  const auto nv = get(m_connector, "NV_HDMI_VSIF_METADATA");
  const auto dither = get(m_connector, "dithering mode");
  const auto& mode = m_committedMode;
  const std::array<uint64_t, 27> state{m_connector ? m_connector->GetId() : 0,
      m_crtc ? m_crtc->GetId() : 0, dv.value.value_or(0), hdr.value.value_or(0),
      color.value.value_or(0), bpc.value.value_or(0), rgb.value.value_or(0),
      mode.hdisplay, mode.vdisplay, mode.clock, mode.htotal, mode.vtotal, mode.flags,
      mode.vscan, active.value.value_or(0), dv.Code(),hdr.Code(),color.Code(),bpc.Code(),rgb.Code(),active.Code(),
      nv.value.value_or(0),nv.Code(),dither.value.value_or(0),dither.Code(),
      format.value.value_or(0),format.Code()};
  if (m_signalKnown && state == m_signalState)
    return;
  const auto error = m_connector ? m_connector->PropertyInventoryError() : std::nullopt;
  if (DVBRIDGE::DiagnosticEssentialLog(LOGINFO,
      "DVBridge signal: origin=accepted-commit-cache connector={} crtc={} dv_property={} dv_value={} hdr_property={} hdr_value={} colorspace_property={} colorspace_value={} max_bpc_property={} max_bpc_ceiling={} rgb_property={} rgb_value={} active_property={} active_value={} mode={}x{} clock_khz={} inventory_error={} nv_vsif_property={} nv_vsif_value={} dither_property={} dither_value={} color_format_property={} color_format_value={}",
      state[0], state[1], dv.Presence(),dv.Value(),hdr.Presence(),hdr.Value(),
      color.Presence(),color.Value(),bpc.Presence(),bpc.Value(),rgb.Presence(),rgb.Value(),
      active.Presence(),active.Value(),mode.hdisplay,mode.vdisplay,mode.clock,
      error ? std::to_string(*error) : "unavailable",nv.Presence(),nv.Value(),dither.Presence(),dither.Value(),
      format.Presence(),format.Value()))
  {
    m_signalKnown = true;
    m_signalState = state;
  }
}

catch (...) {}

CDRMAtomic::CDRMAtomicRequest::CDRMAtomicRequest() : m_atomicRequest(drmModeAtomicAlloc())
{
}

bool CDRMAtomic::CDRMAtomicRequest::AddProperty(CDRMObject* object,
                                                const char* name,
                                                uint64_t value)
{
  uint32_t propertyId = object->GetPropertyId(name);
  if (propertyId == 0)
    return false;

  int ret = drmModeAtomicAddProperty(m_atomicRequest.get(), object->GetId(), propertyId, value);
  if (ret < 0)
    return false;

  m_atomicRequestItems[object][propertyId] = value;
  if (std::strcmp(name, "DVBRIDGE_HDR10_DEEP_COLOR") == 0 || std::strcmp(name, "CB1_HDR10_422") == 0)
  {
    allowNativeHDR10Fallback = false;
    nativeHDR10CTA = false;
  }
  if (std::strcmp(name,"DVBRIDGE_DV_STANDARD_LAB") == 0) requestedDV = value;
  return true;
}

void CDRMAtomic::CDRMAtomicRequest::CacheProperties()
{
  for (const auto& [object, properties] : m_atomicRequestItems)
  {
    for (const auto& [propertyId, value] : properties)
    {
      object->CachePropertyValue(propertyId, value);
    }
  }
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicDiff(CDRMAtomicRequest* current,
                                                  CDRMAtomicRequest* old)
{
  std::map<CDRMObject*, std::map<uint32_t, uint64_t>> atomicDiff;

  for (const auto& object : current->m_atomicRequestItems)
  {
    auto sameObject = old->m_atomicRequestItems.find(object.first);
    if (sameObject != old->m_atomicRequestItems.end())
    {
      std::map<uint32_t, uint64_t> propertyDiff;

      std::ranges::set_difference(current->m_atomicRequestItems[object.first],
                                  old->m_atomicRequestItems[object.first],
                                  std::inserter(propertyDiff, propertyDiff.begin()));

      atomicDiff[object.first] = propertyDiff;
    }
    else
    {
      atomicDiff[object.first] = current->m_atomicRequestItems[object.first];
    }
  }

  CLog::LogF(LOGDEBUG, "DRM Atomic Request Diff:");

  LogAtomicRequest(LOGERROR, atomicDiff);
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicRequest()
{
  CLog::LogF(LOGDEBUG, "DRM Atomic Request:");
  LogAtomicRequest(LOGDEBUG, m_atomicRequestItems);
}

void CDRMAtomic::CDRMAtomicRequest::LogDVProperties()
{
  std::string message;
  unsigned count = 0;
  for (const auto& object : m_atomicRequestItems)
    for (const auto& property : object.second)
    {
      const auto name = object.first->GetPropertyName(property.first);
      if (name != "DVBRIDGE_DV_STANDARD_LAB" && name != "HDR_OUTPUT_METADATA" &&
          name != "max bpc" && name != "Broadcast RGB" && name != "Colorspace" &&
          name != "color format" &&
          name != "CRTC_ID" && name != "ACTIVE" && name != "VRR_ENABLED" &&
          name != "CTM" && name != "GAMMA_LUT" && name != "DEGAMMA_LUT" &&
          name != "rotation" && name != "alpha" && name != "COLOR_PIPELINE" &&
          name != "NV_HDMI_VSIF_METADATA" && name != "dithering mode" &&
          !name.starts_with("NV_PLANE_") && !name.starts_with("NV_CRTC_") &&
          name != "NV_INPUT_COLORSPACE" && name != "NV_HDR_STATIC_METADATA")
        continue;
      if (count++ < 48)
        message += " " + std::to_string(object.first->GetId()) + ":" + name + "=" +
                   std::to_string(property.second);
    }
  DVBRIDGE::DiagnosticLog(LOGINFO, "DVBridge requested properties (48 max):{}", message);
}

void CDRMAtomic::CDRMAtomicRequest::LogAtomicRequest(
    uint8_t logLevel, std::map<CDRMObject*, std::map<uint32_t, uint64_t>>& atomicRequestItems)
{
  std::string message;
  for (const auto& object : atomicRequestItems)
  {
    message.append("\nObject: " + object.first->GetTypeName() +
                   "\tID: " + std::to_string(object.first->GetId()));
    for (const auto& property : object.second)
      message.append("\n  Property: " + object.first->GetPropertyName(property.first) +
                     "\tID: " + std::to_string(property.first) +
                     "\tValue: " + std::to_string(property.second));
  }

  CLog::LogF(logLevel, "{}", message);
}

void CDRMAtomic::CDRMAtomicRequest::DrmModeAtomicReqDeleter::operator()(drmModeAtomicReqPtr p) const
{
  drmModeAtomicFree(p);
};
