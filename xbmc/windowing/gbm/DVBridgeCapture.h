/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <array>

class CWinSystemBase;
namespace KODI::RENDERING::CAPTURE { struct ReadbackBuffer; struct StudioFrameIdentity; struct StudioReferenceCarrier; }

namespace KODI::WINDOWING::GBM
{
bool HasDVBridgeScreenshot(CWinSystemBase& window);
bool UsesPresentedScreenshot(CWinSystemBase& window);
bool IsDVBridgeScreenshotSDR(CWinSystemBase& window);
bool ReadScaledDVBridgeScreenshot(CWinSystemBase& window, KODI::RENDERING::CAPTURE::ReadbackBuffer& out,
                                  unsigned int width, unsigned int height);
KODI::RENDERING::CAPTURE::StudioFrameIdentity StudioScreenshotIdentity(CWinSystemBase& window);
bool StudioScreenshotConfirmed(CWinSystemBase& window);
float StudioInputPeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id);
float StudioSourcePeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id);
std::array<float, 3> StudioDynamicPeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id);
float StudioOutputPeak(CWinSystemBase& window, const KODI::RENDERING::CAPTURE::StudioFrameIdentity& id);
bool ReadDVBridgeScreenshot(CWinSystemBase& window, KODI::RENDERING::CAPTURE::ReadbackBuffer& out,
                            bool videoOnly = false,
                            KODI::RENDERING::CAPTURE::StudioReferenceCarrier* deferred = nullptr);
}
