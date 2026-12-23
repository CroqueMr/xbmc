/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <memory>
#include <optional>
#include <stdint.h>
#include <string>
#include <vector>
#include "DVBridgeEdid.h"

struct di_info;
struct di_cta_colorimetry_block;
struct di_cta_hdr_static_metadata_block;

namespace KODI
{
namespace UTILS
{

enum class Eotf
{
  TRADITIONAL_SDR,
  TRADITIONAL_HDR,
  PQ,
  HLG,
};

enum class Colorimetry
{
  // DRM order (DRM_MODE_COLORIMETRY_*)
  DEFAULT,
  SMPTE_170M_YCC,
  BT709_YCC,
  XVYCC_601,
  XVYCC_709,
  SYCC_601,
  OPYCC_601,
  OPRGB,
  BT2020_CYCC,
  BT2020_RGB,
  BT2020_YCC,
  DCI_P3_RGB_D65,
  DCI_P3_RGB_THEATER,
  RGB_WIDE_FIXED,
  RGB_WIDE_FLOAT,
  BT601_YCC,
  // CTA-861 only (not in DRM)
  ST2113_RGB,
  ICTCP,
};

class CDisplayInfo
{
public:
  static std::unique_ptr<CDisplayInfo> Create(const std::vector<uint8_t>& edid);

  ~CDisplayInfo();

  bool SupportsHDRStaticMetadataType1() const;

  bool SupportsEOTF(Eotf eotf) const;
  std::optional<std::array<float, 8>> Chromaticity() const;

  bool SupportsDolbyVision() const { return m_dolbyVision; }
  int HDR10PlusVersion() const { return m_hdr10plusVersion; }
  bool SupportsStandardDolbyVision() const { return m_dvCaps.status == DV_EDID_STANDARD; }
  bool SupportsRGBQuantizationSelection() const { return m_rgbQuantizationSelectable; }
  bool SupportsYCbCr444() const { return m_ycbcr444; }
  bool SupportsHDMI44412Bit() const { return m_ycbcr44412Bit; }
  bool SupportsHDMI10Bit(bool ycbcr) const { return ycbcr ? m_ycbcr44410Bit : m_rgb10Bit; }
  bool SupportsYCbCr422() const { return m_ycbcr422; }
  bool HDMIWithoutRGBDeepColor() const { return m_hdmiVendorBlock && !m_rgbDeepColor; }
  const dvbridge_sink_caps& GetDolbyVisionCaps() const { return m_dvCaps; }
  int MaxFrlRate() const { return m_maxFrlRate.value_or(0); }
  const std::string& Model() const { return m_model; }

  bool SupportsColorimetry(Colorimetry colorimetry) const;

private:
  std::optional<int> m_maxFrlRate;
  explicit CDisplayInfo(const std::vector<uint8_t>& edid);

  bool IsValid() const;
  void Parse();
  void LogInfo() const;

  struct DiInfoDeleter
  {
    void operator()(di_info* p);
  };

  std::unique_ptr<di_info, DiInfoDeleter> m_info;

  std::string m_make;
  std::string m_model;

  const di_cta_colorimetry_block* m_colorimetry = nullptr;
  const di_cta_hdr_static_metadata_block* m_hdr_static_metadata = nullptr;
  bool m_dolbyVision = false;
  int m_hdr10plusVersion = -1;
  bool m_rgbQuantizationSelectable = false;
  bool m_ycbcr444 = false;
  bool m_ycbcr422 = false;
  bool m_hdmiVendorBlock = false;
  bool m_rgbDeepColor = false;
  bool m_rgb10Bit = false;
  bool m_ycbcr44410Bit = false;
  bool m_ycbcr44412Bit = false;
  dvbridge_sink_caps m_dvCaps{};
};

} // namespace UTILS
} // namespace KODI
