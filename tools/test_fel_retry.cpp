// SPDX-License-Identifier: GPL-2.0-or-later
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"

#include <cassert>
#include <cstdint>

int main()
{
  struct Stream
  {
    struct { unsigned dv_profile{7}; } dovi;
    bool doviDeclaredEL{};
    bool preferHybridHDR10Plus{};
    bool compatible{true};
    bool HasHDR10PlusCompatibleDolbyVisionBase() const { return compatible; }
  } stream;

  using namespace DVBRIDGE;
  assert(CanRetryFELBase(stream));
  stream.compatible = false;
  assert(!CanRetryFELBase(stream));
  stream.compatible = true;
  stream.doviDeclaredEL = true;
  assert(!CanRetryFELBase(stream));
  stream.doviDeclaredEL = false;
  stream.preferHybridHDR10Plus = true;
  assert(!CanRetryFELBase(stream));
  stream.preferHybridHDR10Plus = false;
  for (auto profile : {0, 5, 8, 20})
  {
    stream.dovi.dv_profile = profile;
    assert(!CanRetryFELBase(stream));
  }
  assert(FELRetryCurrent(12, 12, false));
  assert(!FELRetryCurrent(0, 0, false));
  assert(!FELRetryCurrent(12, 13, false));
  assert(!FELRetryCurrent(12, 12, true));
}
