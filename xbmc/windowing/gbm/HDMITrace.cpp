// SPDX-License-Identifier: GPL-2.0-or-later
#include "HDMITrace.h"

#include "GuiOutputState.h"
#include "OutputSignal.h"
#include "drm/DRMUtils.h"
#include "utils/DVBridgeDiagnosticLog.h"

#include <cstring>
#include <memory>

using namespace KODI::WINDOWING::GBM;

namespace
{
const char* MenuName(GuiOutputFormat format)
{
  if (IsGuiPlayerLed(format))
    return "lldv";
  if (format == GuiOutputFormat::TVLed)
    return "tv-led";
  return format == GuiOutputFormat::HDR10 ? "hdr10" : "sdr";
}

// These are the KMS metadata requested by userspace, not a wire capture.
std::string HdrMetadata(int fd, const DVBRIDGE::DiagnosticProperty& property)
{
  if (!property.value)
    return std::string(property.Presence());
  if (!*property.value)
    return "none";

  std::unique_ptr<drmModePropertyBlobRes, decltype(&drmModeFreePropertyBlob)> blob(
      drmModeGetPropertyBlob(fd, *property.value), drmModeFreePropertyBlob);
  if (!blob || !blob->data || blob->length != sizeof(hdr_output_metadata))
    return "unreadable";
  hdr_output_metadata metadata{};
  std::memcpy(&metadata, blob->data, sizeof(metadata));
  if (metadata.metadata_type != 0)
    return "other";
  const auto& hdr = metadata.hdmi_metadata_type1;
  return fmt::format("{} mastering_max={} maxcll={}", hdr.eotf, hdr.max_display_mastering_luminance,
                     hdr.max_cll);
}

const char* VendorPacket(int fd, const DVBRIDGE::DiagnosticProperty& property)
{
  if (!property.value)
    return property.Presence();
  if (!*property.value)
    return "none";

  std::unique_ptr<drmModePropertyBlobRes, decltype(&drmModeFreePropertyBlob)> blob(
      drmModeGetPropertyBlob(fd, *property.value), drmModeFreePropertyBlob);
  if (!blob || !blob->data)
    return "unreadable";
  const auto* data = static_cast<const uint8_t*>(blob->data);
  // Only identify the exact legacy CB1 payload. Other HDMI VSIFs share its OUI.
  constexpr uint8_t legacy[24] = {3, 12, 0};
  if (blob->length == sizeof(legacy) && !std::memcmp(data, legacy, sizeof(legacy)))
    return "tv-led-legacy";
  if (blob->length != 27 || data[0] != 0x46 || data[1] != 0xd0 || data[2])
    return "other";
  if (!(data[3] & 2))
    return "dv-off";
  return (data[3] & 1) ? "lldv" : "tv-led";
}
} // namespace

void CHDMITrace::Report(CDRMUtils* drm,
                        Phase phase,
                        uint64_t now,
                        GuiOutputFormat menu,
                        GuiOutputFormat requested) noexcept try
{
  const bool home = phase == Phase::Home1 || phase == Phase::Home5;
  const bool timeout = phase == Phase::Timeout;
  const bool detailed = DVBRIDGE::DetailedDiagnosticsEnabled();
  if (!home && !timeout && !detailed && phase != Phase::Before)
    return;

  const auto* connector = drm ? drm->GetConnector() : nullptr;
  const auto id = connector ? connector->GetId() : 0;

  const bool event = phase == Phase::Audio || phase == Phase::Hotplug || phase == Phase::Settled;
  const auto generation = event ? DVBRIDGE::DiagnosticGeneration() : m_generation;
  const char* stage = phase == Phase::Audio ? "alsa" : phase == Phase::Settled ? "settled" :
                      phase == Phase::Hotplug ? "hotplug" :
                      phase == Phase::Before ? "before" : phase == Phase::Video ? "video" :
                      phase == Phase::Stop ? "stop" : timeout ? "restore-timeout" :
                      phase == Phase::Home1 ? "menu-1s" : "menu-5s";
  const int fd = drm ? drm->GetFileDescriptor() : -1;
  // GetConnectorCurrent returns properties with the cached connection status.
  // Never force an EDID probe or mutate the connector to collect a trace.
  std::unique_ptr<drmModeConnector, decltype(&drmModeFreeConnector)> current(
      id ? drmModeGetConnectorCurrent(fd, id) : nullptr, drmModeFreeConnector);
  if (!current || !connector->HasPropertyInventory())
  {
    DVBRIDGE::DiagnosticConnectionLog(generation, LOGWARNING,
        "CB1 HDMI transition: session={} phase={} connector={} state=unavailable",
        generation, stage, id);
    return;
  }
  const auto get = [&](const char* name) {
    const auto key = connector->GetPropertyId(name);
    for (int i = 0; key && i < current->count_props; ++i)
      if (current->props[i] == key)
        return DVBRIDGE::DiagnosticProperty(true, current->prop_values[i]);
    return DVBRIDGE::DiagnosticProperty(!key, {});
  };
  const auto value = [&](const char* name) {
    const auto prop = get(name);
    return prop.value ? prop.Value() : std::string(prop.Presence());
  };
  const auto edid = get("EDID");
  if (!event && !m_connector)
  {
    m_connector = id;
    m_edid = edid.value.value_or(0);
  }
  if (!detailed && phase == Phase::Before)
    return;

  const auto crtcId = get("CRTC_ID");
  const auto* crtc = drm->GetCrtc();
  const bool bound = crtc && crtcId.value == crtc->GetCrtcId();
  const auto active = bound && crtc->HasPropertyInventory() ? crtc->ReadPropertyValue("ACTIVE")
                                                            : std::nullopt;
  std::unique_ptr<drmModeCrtc, decltype(&drmModeFreeCrtc)> scanout(
      bound ? drmModeGetCrtc(fd, crtc->GetCrtcId()) : nullptr, drmModeFreeCrtc);
  const auto timing = scanout && scanout->mode_valid
      ? fmt::format("{}x{}@{:.3f}", scanout->mode.hdisplay, scanout->mode.vdisplay,
                    CDRMUtils::ModeRefreshRate(scanout->mode)) : "unknown";
  const auto vsif = get("NV_HDMI_VSIF_METADATA");
  const std::string_view packet = VendorPacket(fd, vsif);
  const auto dv = get("DVBRIDGE_DV_STANDARD_LAB");
  const auto lldv = get("CB1_LLDV_FORMAT");
  const auto activeLldv = get("CB1_NATIVE_LLDV_ACTIVE");
  const auto hdr = get("HDR_OUTPUT_METADATA");
  const auto output = DecodeOutput(get("CB1_OUTPUT_STATE").value.value_or(0));
  const auto status = current->connection;
  const char* result = "observed";
  if (timeout)
    result = "restore-pending";
  else if (status == DRM_MODE_DISCONNECTED)
    result = "disconnected";
  else if (id != m_connector)
    result = "connector-changed";
  else if (m_edid && edid.value == 0)
    result = "edid-lost";
  else if (get("link-status").value == 1)
    result = "bad-link";
  else if (crtcId.value == 0 || active == 0)
    result = "inactive";
  else if (home && menu == GuiOutputFormat::SDR)
  {
    if (dv.value.value_or(0) || lldv.value.value_or(0) || activeLldv.value.value_or(0) ||
        packet == "tv-led" ||
        packet == "tv-led-legacy" || packet == "lldv")
      result = "dv-on-sdr-menu";
    else if (hdr.value.value_or(0))
      result = "hdr-on-sdr-menu";
  }
  const bool warn = std::string_view(result) != "observed";
  if (!warn && phase == Phase::Home1 && !detailed)
    return;
  if (!event && !warn && m_edid && edid.value && *edid.value != m_edid)
    result = "edid-blob-changed";

  DVBRIDGE::DiagnosticConnectionLog(generation, warn ? LOGWARNING : LOGINFO,
      "CB1 HDMI transition: session={} phase={} elapsed_ms={} at_ms={} result={} gui={} requested_gui={} connector={} edid_blob={} "
      "status={} link={} crtc={} active={} mode={} dv={} lldv={} active_lldv={} hdr_blob={} hdr_eotf={} "
      "nv_vsif={} nv_vsif_kind={} max_bpc={} dither={} nv_format={} nv_bpc={} output_bpc={} "
      "source={} format={} bpc={} range={} colorspace={} hdr_guard={} sdr_guard={}",
      generation, stage, home || timeout ? Elapsed(now) : 0, now, result, MenuName(menu), MenuName(requested),
      id, value("EDID"),
      status == DRM_MODE_CONNECTED ? "connected" : status == DRM_MODE_DISCONNECTED ? "disconnected" : "unknown",
      value("link-status"), value("CRTC_ID"), active ? std::to_string(*active) : "unknown", timing,
      value("DVBRIDGE_DV_STANDARD_LAB"), value("CB1_LLDV_FORMAT"), value("CB1_NATIVE_LLDV_ACTIVE"),
      value("HDR_OUTPUT_METADATA"), HdrMetadata(fd, hdr),
      value("NV_HDMI_VSIF_METADATA"), packet, value("max bpc"), value("dithering mode"),
      value("NV_CONNECTOR_COLOR_FORMAT"), value("NV_CONNECTOR_OUTPUT_BPC"), value("CB1_OUTPUT_BPC"),
      output.readBack ? "readback" : output.format ? "programmed" : "unavailable",
      output.format ? OutputFormatName(output.format) : "unknown",
      output.bits ? std::to_string(output.bits) : "unknown",
      output.range ? std::to_string(output.range) : "unknown", value("Colorspace"),
      value("DVBRIDGE_HDR10_DEEP_COLOR"), value("CB1_SDR_HDMI_FORMAT"));
}
catch (...)
{
}
