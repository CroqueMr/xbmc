/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMConnector.h"

#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <map>

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

namespace
{

std::map<int, std::string> connectorTypeNames = {
    {DRM_MODE_CONNECTOR_Unknown, "unknown"},
    {DRM_MODE_CONNECTOR_VGA, "VGA"},
    {DRM_MODE_CONNECTOR_DVII, "DVI-I"},
    {DRM_MODE_CONNECTOR_DVID, "DVI-D"},
    {DRM_MODE_CONNECTOR_DVIA, "DVI-A"},
    {DRM_MODE_CONNECTOR_Composite, "composite"},
    {DRM_MODE_CONNECTOR_SVIDEO, "s-video"},
    {DRM_MODE_CONNECTOR_LVDS, "LVDS"},
    {DRM_MODE_CONNECTOR_Component, "component"},
    {DRM_MODE_CONNECTOR_9PinDIN, "9-pin DIN"},
    {DRM_MODE_CONNECTOR_DisplayPort, "DP"},
    {DRM_MODE_CONNECTOR_HDMIA, "HDMI-A"},
    {DRM_MODE_CONNECTOR_HDMIB, "HDMI-B"},
    {DRM_MODE_CONNECTOR_TV, "TV"},
    {DRM_MODE_CONNECTOR_eDP, "eDP"},
    {DRM_MODE_CONNECTOR_VIRTUAL, "Virtual"},
    {DRM_MODE_CONNECTOR_DSI, "DSI"},
    {DRM_MODE_CONNECTOR_DPI, "DPI"},
};

std::map<drmModeConnection, std::string> connectorStatusNames = {
    {DRM_MODE_CONNECTED, "connected"},
    {DRM_MODE_DISCONNECTED, "disconnected"},
    {DRM_MODE_UNKNOWNCONNECTION, "unknown"},
};

} // namespace

const char* CDRMConnector::HDR10Property(uint64_t guard) const
{
  // A 4:2:2-only connector can set and clear explicit modes without opting into Auto.
  if ((guard == 0 || guard == 2 || guard == 4) && GetPropertyId("CB1_HDR10_422"))
    return "CB1_HDR10_422";
  return "DVBRIDGE_HDR10_DEEP_COLOR";
}

std::optional<CDRMConnector::OutputProperties> CDRMConnector::ReadOutputProperties(
    uint32_t crtcId) const
{
  // Read the guards and the encoder on the same connection under one
  // modeset lock. The cached EDID can outlive a physical disconnection.
  std::unique_ptr<drmModeObjectProperties, DrmModeObjectPropertiesDeleter> values(
      drmModeObjectGetProperties(m_fd, GetId(), DRM_MODE_OBJECT_CONNECTOR));
  if (!values || !crtcId)
    return {};
  const auto find = [&](std::string_view name) -> std::optional<uint64_t> {
    const auto id = GetPropertyId(name);
    if (id)
      for (uint32_t i = 0; i < values->count_props; ++i)
        if (values->props[i] == id)
          return values->prop_values[i];
    return {};
  };
  const auto blob = EdidBlob();
  if (!blob || find("CRTC_ID") != crtcId || find("EDID") != blob)
    return {};

  OutputProperties props;
  props.signal = find("CB1_OUTPUT_STATE").value_or(0);
  props.hdr = find(HDR10Property()).value_or(0);
  props.sdr = find("CB1_SDR_HDMI_FORMAT").value_or(0);
  props.wideSDR = find("CB1_SDR_BT2020_DEEP_COLOR").value_or(0);
  if (const auto preference = find("color format"))
  {
    constexpr const char* names[] = {"RGB", "YUV 4:4:4", "YUV 4:2:2", "YUV 4:2:0"};
    for (unsigned i = 0; i < std::size(names); ++i)
      if (preference == GetPropertyEnumValue("color format", names[i]))
        props.requestedColour = i + 1;
  }
  return props;
}

CDRMConnector::CDRMConnector(int fd, uint32_t connector)
  : CDRMObject(fd), m_connector(drmModeGetConnector(m_fd, connector))
{
  if (!m_connector)
    throw std::runtime_error("drmModeGetConnector failed: " + std::string{strerror(errno)});

  if (!GetProperties(m_connector->connector_id, DRM_MODE_OBJECT_CONNECTOR))
    throw std::runtime_error("failed to get properties for connector: " +
                             std::to_string(m_connector->connector_id));
}

bool CDRMConnector::HasMode(const drmModeConnector* connector, const drmModeModeInfo& mode)
{
  if (!connector || connector->connection != DRM_MODE_CONNECTED || connector->count_modes <= 0 ||
      !connector->modes)
    return false;

  return std::any_of(connector->modes, connector->modes + connector->count_modes,
                     [&mode](const drmModeModeInfo& candidate) {
                       return candidate.clock == mode.clock && candidate.hdisplay == mode.hdisplay &&
                              candidate.hsync_start == mode.hsync_start &&
                              candidate.hsync_end == mode.hsync_end && candidate.htotal == mode.htotal &&
                              candidate.hskew == mode.hskew && candidate.vdisplay == mode.vdisplay &&
                              candidate.vsync_start == mode.vsync_start &&
                              candidate.vsync_end == mode.vsync_end && candidate.vtotal == mode.vtotal &&
                              candidate.vscan == mode.vscan && candidate.flags == mode.flags;
                     });
}

bool CDRMConnector::CheckConnector(const drmModeModeInfo& mode)
{
  const uint32_t id = m_connector->connector_id;
  // The original connector owns the mode IDs and selected-mode pointers.
  // Read current status without forcing DDC on a healthy link.
  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> current(
      drmModeGetConnectorCurrent(m_fd, id));
  bool probed = false;
  unsigned retryCnt = 7;
  while (current && current->connection != DRM_MODE_CONNECTED && retryCnt > 0)
  {
    CLog::LogF(LOGDEBUG, "connector is disconnected");
    --retryCnt;
    KODI::TIME::Sleep(1s);

    current.reset(drmModeGetConnectorCurrent(m_fd, id));
    probed = current && current->connection != DRM_MODE_CONNECTED;
    if (probed)
      current.reset(drmModeGetConnector(m_fd, id));
  }

  if (HasMode(current.get(), mode))
    return true;

  // HPD may restore connected status before a prior failed probe's mode list.
  if (!probed && current && current->connection == DRM_MODE_CONNECTED)
    current.reset(drmModeGetConnector(m_fd, id));
  return HasMode(current.get(), mode);
}

std::string CDRMConnector::GetType()
{
  auto typeName = connectorTypeNames.find(m_connector->connector_type);
  if (typeName == connectorTypeNames.end())
    return connectorTypeNames[DRM_MODE_CONNECTOR_Unknown];

  return typeName->second;
}

std::string CDRMConnector::GetStatus()
{
  auto statusName = connectorStatusNames.find(m_connector->connection);
  if (statusName == connectorStatusNames.end())
    return connectorStatusNames[DRM_MODE_UNKNOWNCONNECTION];

  return statusName->second;
}

std::string CDRMConnector::GetName()
{
  return GetType() + "-" + std::to_string(m_connector->connector_type_id);
}

std::vector<uint8_t> CDRMConnector::GetEDID(uint64_t* publishedBlob,
                                             uint32_t* maxClock) const
{
  if (publishedBlob)
    *publishedBlob = UINT64_MAX;
  if (maxClock)
    *maxClock = 0;

  // Refresh the published properties, not the physical link. Video startup
  // must not force a new DDC probe while HDMI is changing modes.
  auto* current = drmModeGetConnectorCurrent(m_fd, m_connector->connector_id);
  if (!current)
    return {};
  const auto property = GetPropertyId("EDID");
  uint64_t blob_id = current->connection == DRM_MODE_DISCONNECTED ? 0 : UINT64_MAX;
  if (property && current->connection == DRM_MODE_CONNECTED && current->props && current->prop_values)
  {
    if (maxClock && current->modes)
      for (int i = 0; i < current->count_modes; ++i)
        *maxClock = std::max(*maxClock, current->modes[i].clock);
    for (int i = 0; i < current->count_props; ++i)
    {
      if (current->props[i] == property)
      {
        blob_id = current->prop_values[i];
        break;
      }
    }
  }
  drmModeFreeConnector(current);

  if (!blob_id || blob_id > UINT32_MAX)
  {
    if (!blob_id && publishedBlob)
      *publishedBlob = 0;
    CLog::LogF(LOGDEBUG, "failed to find EDID property for connector: {}",
               m_connector->connector_id);
    return {};
  }

  drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(m_fd, blob_id);
  if (!blob)
    return {};
  if (!blob->data || !blob->length || blob->length > 32768)
  {
    drmModeFreePropertyBlob(blob);
    return {};
  }

  auto data = static_cast<uint8_t*>(blob->data);
  auto edid = std::vector<uint8_t>(data, data + blob->length);

  drmModeFreePropertyBlob(blob);
  // A hotplug can replace the property while we resolve the blob.
  if (ReadPropertyValue("EDID") != blob_id)
    return {};
  if (publishedBlob)
    *publishedBlob = blob_id;
  return edid;
}

bool CDRMConnector::ReprobeIfDisconnected() const
{
  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> current(
      drmModeGetConnectorCurrent(m_fd, GetId()));
  if (!current || current->connection != DRM_MODE_DISCONNECTED)
    return false;

  current.reset(drmModeGetConnector(m_fd, GetId()));
  const bool connected = current && current->connection == DRM_MODE_CONNECTED;
  CLog::Log(LOGINFO, "CB1 TV-led recovery: post-stop probe connector={} connected={}",
            GetId(), connected);
  return connected;
}
