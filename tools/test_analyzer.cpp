// SPDX-License-Identifier: GPL-2.0-or-later

#include "rendering/capture/StudioVideoAnalyzer.h"

#include <cassert>
#include <numeric>

using namespace KODI::RENDERING::CAPTURE;

// Both signals must use the movie mask even when the profile lifts black
// or a bright overlay would look like clipping on the output alone.
static void CheckPicture(unsigned left, unsigned right, unsigned top, unsigned bottom)
{
  constexpr unsigned width = 64, height = 48;
  AnalyzerImage input{width, height, std::vector<float>(width * height, 0.0f)};
  input.pqRgb.assign(width * height, PackStudioRgb(1, 2, 3));
  AnalyzerImage output = input;
  std::fill(output.luminance.begin(), output.luminance.end(), 2000.0f);
  for (unsigned y = top; y < height - bottom; ++y)
    for (unsigned x = left; x < width - right; ++x)
    {
      input.luminance[y * width + x] = 100.0f;
      output.luminance[y * width + x] = 200.0f;
    }
  const unsigned center = (height / 2) * width + width / 2;
  input.luminance[center] = 0.0f;
  output.luminance[center] = 2.0f;
  ExcludeAnalyzerBars(input, &output);
  const unsigned pixels = (width - left - right) * (height - top - bottom);
  const auto in = AnalyzeStudioImage(input);
  const auto out = AnalyzeStudioImage(output);
  assert(in.histogram[0] == 1 && out.histogram[0] == 0);
  assert(in.peak == 100 && out.peak == 200);
  assert(std::abs(in.mean - 100.0f * (pixels - 1) / pixels) < .001f);
  assert(std::abs(out.mean - (200.0f * (pixels - 1) + 2.0f) / pixels) < .001f);
  for (const auto* scope : {&in, &out})
  {
    assert(std::accumulate(scope->histogram.begin(), scope->histogram.end(), 0u) == pixels);
    assert(std::accumulate(scope->waveform.begin(), scope->waveform.end(), 0u) == pixels);
    assert(std::count_if(scope->pqRgb.begin(), scope->pqRgb.end(), [](auto c) { return c != 0; }) == pixels);
  }
  const auto clip = CompareStudioImages(input, output, 1000);
  assert(clip && clip->valid == pixels && !clip->highlights);
}

int main()
{
  CheckPicture(0, 0, 6, 6);
  CheckPicture(8, 8, 0, 0);
  CheckPicture(3, 5, 6, 9);
  CheckPicture(0, 0, 0, 0);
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
