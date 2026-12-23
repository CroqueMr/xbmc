/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMObject.h"

#include <atomic>
#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CDRMConnector : public CDRMObject
{
public:
  explicit CDRMConnector(int fd, uint32_t connector);
  CDRMConnector(const CDRMConnector&) = delete;
  CDRMConnector& operator=(const CDRMConnector&) = delete;
  ~CDRMConnector() = default;

  std::string GetType();
  std::string GetStatus();
  std::string GetName();

  const char* HDR10Property(uint64_t guard = 0) const;

  struct OutputProperties
  {
    uint64_t signal{}, hdr{}, sdr{}, wideSDR{};
    unsigned requestedColour{};
  };
  std::optional<OutputProperties> ReadOutputProperties(uint32_t crtcId) const;

  uint32_t GetEncoderId() const { return m_connector->encoder_id; }
  uint32_t* GetConnectorId() const { return &m_connector->connector_id; }
  int GetModesCount() const { return m_connector->count_modes; }
  drmModeModeInfoPtr GetModeForIndex(int index) const { return &m_connector->modes[index]; }

  bool IsConnected() { return m_connector->connection == DRM_MODE_CONNECTED; }
  static bool HasMode(const drmModeConnector* connector, const drmModeModeInfo& mode);
  bool CheckConnector(const drmModeModeInfo& mode);
  bool ReprobeIfDisconnected() const;

  bool SupportsHDR10PlusOutput()
  {
    return SupportsProperty("HDR10PLUS_METADATA") &&
           (m_connector->connector_type != DRM_MODE_CONNECTOR_DisplayPort ||
            ReadPropertyValue("CB1_NATIVE_TMDS") == 1);
  }

  std::vector<uint8_t> GetEDID(uint64_t* publishedBlob = nullptr,
                               uint32_t* maxClock = nullptr) const;

  // Blob IDs guard DRM readback. Video decisions survive a republication of
  // the same sink, but must never cross a disconnect or a connector change.
  void PublishEdid(uint64_t blob, uint64_t generation)
  {
    m_videoEpoch = generation;
    m_edidBlob = blob;
  }
  uint64_t EdidBlob() const { return m_edidBlob; }
  uint64_t VideoEpoch() const { return m_videoEpoch; }

private:
  struct DrmModeConnectorDeleter
  {
    void operator()(drmModeConnector* p) { drmModeFreeConnector(p); }
  };

  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> m_connector;
  std::atomic<uint64_t> m_edidBlob{};
  std::atomic<uint64_t> m_videoEpoch{};
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
