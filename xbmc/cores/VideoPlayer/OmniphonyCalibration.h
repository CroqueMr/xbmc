/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "DVDCodecs/Audio/OmniphonyRuntime.h"
#if defined(CB1_HAS_OMNIPHONY) && ORENDER_ABI_MINOR >= 16
#define CB1_HAS_COMPANION 1
#include <nlohmann/json_fwd.hpp>

namespace KODI::AUDIO::OMNIPHONY::Calibration
{
nlohmann::json Request(const nlohmann::json& request, const std::string& owner);
bool Cancel();
void Shutdown();
}
#endif
