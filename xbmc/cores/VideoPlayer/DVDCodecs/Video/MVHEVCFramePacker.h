/*
 *  Copyright (C) 2026 Team Kodi
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <array>
#include <cstddef>

extern "C"
{
#include <libavutil/frame.h>
}

// Packs exactly one access unit. A base view with no matching eye is duplicated.
class CMVHEVCFramePacker
{
public:
  ~CMVHEVCFramePacker();

  CMVHEVCFramePacker() = default;
  CMVHEVCFramePacker(const CMVHEVCFramePacker&) = delete;
  CMVHEVCFramePacker& operator=(const CMVHEVCFramePacker&) = delete;

  // Returns 1 for a picture, 0 while waiting, or a negative FFmpeg error.
  // Takes the decoded reference in every case.
  int Push(AVFrame* decoded, AVFrame* output, int baseView, bool baseOnRight);
  int Drain(AVFrame* output, bool baseOnRight);
  void Reset();

  void SelectView(bool mono, bool right, bool sharedTransform = false)
  {
    m_sharedTransform = sharedTransform;
    m_mono = mono;
    m_preferRight = right;
  }
  bool Mono() const { return m_mono; }
  static bool BaseOnRight(const AVFrame* base, bool containerRight);
  bool RightEye() const { return m_rightEye; }
  unsigned BaseFallbacks() const { return m_baseFallbacks; }

private:
  int Pack(const AVFrame* base, const AVFrame* other, AVFrame* output, bool containerRight);
  int AllocatePackedBuffer(AVFrame* output);

  bool m_mono{};
  bool m_preferRight{};
  bool m_rightEye{};
  bool m_sharedTransform{};
  unsigned m_baseFallbacks{};
  AVFrame* m_base{};
  int m_firstView{-1};
  AVBufferPool* m_packedPool{};
  int m_packedWidth{};
  int m_packedHeight{};
  int m_packedFormat{-1};
  std::array<std::ptrdiff_t, AV_NUM_DATA_POINTERS> m_planeOffsets{};
  std::array<int, AV_NUM_DATA_POINTERS> m_planeStrides{};
};
