/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1StudioProtocol.h"

namespace CB1::Studio
{
Json RemoteState(Json player);
Json RemoteAction(const Json& request);
Json RemoteService(const Json& request);
} // namespace CB1::Studio
