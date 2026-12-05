/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <memory>
#include <string>
#include <vector>

struct VideoPicture;

namespace CB1::ToneCurves
{
inline constexpr char TEST_IMAGE_STILL[] = "cb1_test_image_still";

struct SavedImage
{
  std::string label;
  std::string path;
};

bool SaveTestImage(std::shared_ptr<const VideoPicture> picture);
std::vector<SavedImage> SavedTestImages(bool hdr);
void CaptureNotice(int message, bool success = false);
}
