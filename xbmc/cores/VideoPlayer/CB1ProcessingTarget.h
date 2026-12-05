/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ProcessingLut.h"
#include "cores/VideoProcessingInfo.h"
#include "utils/DVBridgeLldv.h"

namespace CB1::Processing
{
struct ProfileTarget
{
  float peak{}, black{};
  int gamut{};
  std::optional<LutPrimaries> primaries;
  LutXY xy{};
  DVBRIDGE::LldvTransport transport{};
  int unavailableLabel{};
  bool operator==(const ProfileTarget&) const = default;
};

// One readback owns all of the native target values, including the exact
// fitted primaries and the transport used to encode the accepted picture.
// An ordinary queued page can make timingCommitted false; matching the
// accepted frame and active readback still proves the previous picture.
inline ProfileTarget LldvProfileTarget(const DVBRIDGE::LldvConnectorStatus& status,
                                       int preference, bool allowModeSwitch)
{
  const auto transport = DVBRIDGE::SelectLldvTransport(status, preference, allowModeSwitch);
  if (!transport.connectorId || !transport.edidGeneration ||
      (!allowModeSwitch && (!status.modeCommitted || status.active != transport.format ||
        status.activeForced != transport.forced ||
        status.activeRgbScanoutBits != transport.rgbScanoutBits ||
        status.activeExperimentalPacked12 != transport.experimentalPacked12)))
  {
    ProfileTarget unavailable;
    unavailable.unavailableLabel = DVBRIDGE::LldvUnavailableLabel(status, preference, allowModeSwitch);
    return unavailable;
  }
  return {static_cast<float>(status.display.peak), static_cast<float>(status.display.black), 0,
          LutPrimaries::CustomD65, LutCoordinates(status.display.primaries), transport};
}

inline std::array<uint64_t,3> LldvTargetToken(const ProfileTarget& target)
{
  if (!target.transport.connectorId) return {};
  return {target.transport.connectorId,target.transport.edidGeneration,
      DVBRIDGE::LldvTransportBit(target.transport)};
}

inline bool LldvTargetPresented(const ProfileTarget& target, const VideoProcessingInfo::Output& output)
{
  return target.transport.connectorId && output.lldv &&
      output.lldv->connectorId == target.transport.connectorId &&
      output.lldv->edidGeneration == target.transport.edidGeneration &&
      output.lldv->transportBit == DVBRIDGE::LldvTransportBit(target.transport) &&
      output.target == target.peak && static_cast<float>(output.displayBlack) == target.black &&
      LutCoordinates(output.lldv->primaries) == target.xy;
}
inline bool CalibratedTargetPresented(const ProfileTarget& target,
                                      const VideoProcessingInfo::Output& output)
{
  return target.peak > 0 && output.bits >= 10 && output.target == target.peak &&
      static_cast<float>(output.displayBlack) == target.black && output.gamut == target.gamut;
}

}