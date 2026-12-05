/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1StudioProtocol.h"

namespace CB1::Studio
{
bool SystemOperation(std::string_view op);
bool ValidSystemRequest(const Json& request);
Json SystemStatus();
Json StartSystemJob(const Json& request);
} // namespace CB1::Studio
