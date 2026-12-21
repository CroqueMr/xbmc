/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::VIDEO::UPSCALER
{
inline constexpr int EXTERNAL_FIRST = 23;
inline constexpr int EXTERNAL_LAST = 24;

constexpr bool UsesExternalHooks(int method)
{
  return method >= EXTERNAL_FIRST && method <= EXTERNAL_LAST;
}

constexpr int ExternalSignal(bool hdr, bool pq, bool hlg, bool, int bits)
{
  if (hdr && ((pq && bits == 10) || (hlg && (bits == 8 || bits == 10))))
    return 1;
  if (!hdr && !pq && !hlg && (bits == 8 || bits == 10))
    return 0;
  return -1;
}

constexpr bool ExternalNeedsAdapter(bool hdr, bool hlg, bool fullRange, int bits)
{
  return hlg || fullRange || (!hdr && bits != 8);
}

// CB1's fitting rectangle can extend into transport padding. Only the
// visible source and its matching destination belong to the model.
inline bool ClipExternalSource(std::array<float, 4>& source, std::array<float, 4>& dest,
                               int width, int height)
{
  const int limits[] = {width, height};
  for (int axis = 0; axis < 2; ++axis)
  {
    const int end = axis + 2;
    if (source[end] <= source[axis] || dest[end] <= dest[axis])
      return false;
    const float ratio = (dest[end] - dest[axis]) / (source[end] - source[axis]);
    const float first = std::clamp(source[axis], 0.0f, static_cast<float>(limits[axis]));
    const float last = std::clamp(source[end], 0.0f, static_cast<float>(limits[axis]));
    dest[axis] += (first - source[axis]) * ratio;
    dest[end] += (last - source[end]) * ratio;
    source[axis] = first;
    source[end] = last;
    if (last <= first)
      return false;
  }
  return true;
}

constexpr bool IsMinorExternalEnlargement(float width, float height, float targetWidth,
                                          float targetHeight)
{
  return targetWidth - width < width * 0.01f && targetHeight - height < height * 0.01f;
}

// Clipping changes the two rectangles proportionally. Remove only Kodi's zoom
// before deciding whether the source itself needs an automatic scaler.
inline bool ZoomOnly(float sourceWidth, float sourceHeight, float outputWidth, float outputHeight,
                     float zoom)
{
  return std::isfinite(zoom) && zoom > 1.0f && sourceWidth > 0 && sourceHeight > 0 &&
         outputWidth > 0 && outputHeight > 0 &&
         (outputWidth > sourceWidth || outputHeight > sourceHeight) &&
         IsMinorExternalEnlargement(sourceWidth, sourceHeight, outputWidth / zoom, outputHeight / zoom);
}

struct ExternalKey
{
  int method, signal, sourceWidth, sourceHeight, targetWidth, targetHeight;
  bool operator==(const ExternalKey&) const = default;
};

// Keep the last two NScale sizes when two video controls share a renderer.
template<typename Scaler>
bool ReuseShaderUpscaler(std::array<std::unique_ptr<Scaler>, 2>& slots,
                        int preset,
                        const std::optional<ExternalKey>& key)
{
  auto& [current, previous] = slots;
  if (current && current->preset == preset && current->externalKey == key)
    return true;

  if (key && previous && previous->externalKey == key)
  {
    current.swap(previous);
    return true;
  }

  if (key && current && current->preset == preset)
    previous = std::move(current);
  else
    previous.reset();

  return false;
}

struct ExternalRequest
{
  ExternalKey key;
  std::array<int, 4> crop; // x, y, width, height in luma texture pixels

  static std::optional<ExternalRequest> Create(int method,
                                               int signal,
                                               int sw,
                                               int sh,
                                               std::array<float, 4> src,
                                               std::array<float, 4> dst,
                                               int tw,
                                               int th,
                                               bool skipMinorEnlargement = false)
  {
    if (!UsesExternalHooks(method) || (signal != 0 && signal != 1) || sw <= 0 || sh <= 0 ||
        tw <= 0 || th <= 0)
      return {};
    // Use the display rectangle before pixel rounding, as in Quick Switch.
    // Proportional clipping preserves its enlargement ratio.
    if (skipMinorEnlargement &&
        IsMinorExternalEnlargement(src[2] - src[0], src[3] - src[1],
                                  dst[2] - dst[0], dst[3] - dst[1]))
      return {};
    for (int axis = 0; axis < 2; ++axis)
    {
      const int end = axis + 2;
      if (!std::isfinite(src[axis]) || !std::isfinite(src[end]) ||
          !std::isfinite(dst[axis]) || !std::isfinite(dst[end]) || src[end] <= src[axis] ||
          dst[end] <= dst[axis])
        return {};
      // Match libplacebo's rounded, clipped destination and its adjusted source crop.
      const float limit = axis ? th : tw;
      const float start = std::round(std::clamp(dst[axis], 0.0f, limit));
      const float finish = std::round(std::clamp(dst[end], 0.0f, limit));
      if (finish <= start)
        return {};
      const float origin = src[axis];
      const float scale = (src[end] - origin) / (dst[end] - dst[axis]);
      src[axis] = origin + (start - dst[axis]) * scale;
      src[end] = origin + (finish - dst[axis]) * scale;
      const float sourceLimit = axis ? sh : sw;
      if (src[axis] < -0.5f || src[end] > sourceLimit + 0.5f)
        return {};
      src[axis] = std::clamp(src[axis], 0.0f, sourceLimit);
      src[end] = std::clamp(src[end], 0.0f, sourceLimit);
      dst[axis] = start;
      dst[end] = finish;
    }
    const float width = src[2] - src[0], height = src[3] - src[1];
    if (width < 1.0f || height < 1.0f ||
        (dst[2] - dst[0] - width < 0.5f && dst[3] - dst[1] - height < 0.5f))
      return {};
    // Integer crop is only a generator admission hint. Rendering retains the real rect.
    return ExternalRequest{{method, signal, sw, sh, static_cast<int>(dst[2] - dst[0]),
                            static_cast<int>(dst[3] - dst[1])},
                           {static_cast<int>(src[0]), static_cast<int>(src[1]),
                            static_cast<int>(width), static_cast<int>(height)}};
  }
};

// A successful render does not prove that a conditional custom shader ran.
// Verify the declared pass descriptions against libplacebo dispatch information.
class ExternalPasses
{
public:
  bool Load(std::string_view source)
  {
    m_names.clear();
    Reset();
    while (!source.empty())
    {
      const auto end = source.find('\n');
      auto line = source.substr(0, end);
      source.remove_prefix(end == std::string_view::npos ? source.size() : end + 1);
      constexpr std::string_view prefix = "//!DESC";
      if (!line.starts_with(prefix))
        continue;
      line.remove_prefix(prefix.size());
      const auto start = line.find_first_not_of(" \t");
      const auto finish = line.find_last_not_of(" \t\r");
      if (start == std::string_view::npos || finish < start || m_names.size() == m_seen.size())
        return false;
      line = line.substr(start, finish - start + 1);
      if (line.size() > 128 || std::find(m_names.begin(), m_names.end(), line) != m_names.end())
        return false;
      m_names.emplace_back(line);
    }
    return !m_names.empty();
  }

  void Reset() { m_seen.reset(); }
  void Record(std::string_view name)
  {
    const auto it = std::find(m_names.begin(), m_names.end(), name);
    if (it != m_names.end())
      m_seen.set(static_cast<size_t>(it - m_names.begin()));
  }
  size_t Seen() const { return m_seen.count(); }
  size_t Expected() const { return m_names.size(); }
  bool AllExecuted() const { return Expected() != 0 && Seen() == Expected(); }

private:
  std::vector<std::string> m_names;
  std::bitset<32> m_seen;
};

// The bundle is optional and immutable for the lifetime of this process.
std::string ExternalLabel(int method);
bool ExternalSkipsMinorUpscaling(int method);
std::string ExternalNScaleVersion(int method);
bool ExternalSupportsSignal(int method, int signal);
std::string GenerateExternalShader(const ExternalRequest& request,
                                   unsigned maxTexture,
                                   uint64_t maxSSBO);
} // namespace KODI::VIDEO::UPSCALER
