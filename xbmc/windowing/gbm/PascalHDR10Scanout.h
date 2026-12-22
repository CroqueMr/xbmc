/*
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <array>
#include <cstdint>
#include <memory>

struct gbm_bo;
struct gbm_device;

namespace KODI::WINDOWING::GBM
{
class CDRMAtomic;
class CDRMPlane;

enum class HDR10Packing { Y422, Y444, Expand422, Y444AB48, Expand422AB48 };

// Keep the render target stable while alternating two scanout buffers.
class CPascalHDR10Scanout
{
public:
  static std::unique_ptr<CPascalHDR10Scanout> Create(
      gbm_device* device, CDRMAtomic& drm, int width, int height, bool selectedPascal);
  static std::unique_ptr<CPascalHDR10Scanout> CreatePacked422(
      gbm_device* device, CDRMAtomic& drm, int width, int height, unsigned bits,
      HDR10Packing packing = HDR10Packing::Y422);
  ~CPascalHDR10Scanout();

  bool Matches(int width, int height) const { return m_width == width && m_height == height; }
  bool Matches(int width, int height, unsigned bits,
               HDR10Packing packing = HDR10Packing::Y422) const
  {
    return Matches(width, height) && m_packedBits == bits && m_packing == packing;
  }
  unsigned int Framebuffer() const { return m_source; }
  std::shared_ptr<gbm_bo> Blit(bool prepared = false);
  bool DrawDirect(int width, int height, const float* matrix, float center);
  void Presented() { m_next = 1 - m_next; }

private:
  struct Buffer
  {
    std::shared_ptr<gbm_bo> bo;
    unsigned int texture{};
    unsigned int framebuffer{};
    unsigned int pairTexture{}, pairFbo{};
  };

  bool Init(gbm_device* device, CDRMAtomic& drm, CDRMPlane& plane, uint32_t format,
            bool checkUpload);
  bool Probe(bool copyForReadback) const;
  std::array<Buffer, 2> m_buffers;
  void PrepareDirect();
  bool ProbeDirect() const;
  bool Pack422(unsigned int target, const float* matrix = nullptr, float center = 0.0f,
               unsigned int probe = 0) const;
  unsigned int m_directProgram{};
  bool Probe422() const;
  unsigned m_packedBits{};
  HDR10Packing m_packing{HDR10Packing::Y422};
  unsigned int m_packProgram{};
  unsigned int m_packVao{};
  unsigned int m_source{};
  unsigned int m_texture{};
  unsigned int m_next{};
  int m_width{};
  int m_height{};
};
}
