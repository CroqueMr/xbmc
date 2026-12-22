// SPDX-License-Identifier: GPL-2.0-or-later

#include "rendering/capture/StudioVideoAnalyzer.h"

#include <cassert>
#include <numeric>

using namespace KODI::RENDERING::CAPTURE;

int main()
{
  // Discarded matte samples must not affect the mean or populate the first bin.
  AnalyzerImage image;
  image.width = 3;
  image.height = 2;
  image.luminance = {-1, 0, 100, 399, 401, -1};
  const auto scope = AnalyzeStudioImage(image, 1000);
  assert(scope.lowerNits == 100 && scope.upperNits == 400);
  assert(scope.peak == 401 && scope.mean == 225);
  assert(scope.histogram[0] == 1);
  assert(std::accumulate(scope.histogram.begin(), scope.histogram.end(), 0u) == 4);
  const auto bright = AnalyzeStudioImage(image, 4000);
  assert(bright.lowerNits == 400 && bright.upperNits == 1600);
  assert(bright.histogram == scope.histogram && bright.waveform == scope.waveform);
}
