/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "ExternalUpscaler.h"
#include "cores/VideoSettings.h"
#include "settings/lib/SettingDefinitions.h"
#include "utils/Geometry.h"

#include <initializer_list>
#include <optional>
#include <string>

namespace KODI::VIDEO::UPSCALER
{
inline constexpr auto AT_LEAST_1080P = "videoplayer.upscaler1080pandabove";
inline constexpr auto BELOW_1080P = "videoplayer.upscalerbelow1080p";
inline constexpr auto RULE = "videoplayer.upscalingrule";
inline constexpr auto DEFAULT_FILTER = "videoplayer.upscalerdefault";
inline constexpr auto AT_MOST_30_FPS = "videoplayer.upscalerupto30fps";
inline constexpr auto ABOVE_30_FPS = "videoplayer.upscalerabove30fps";
inline constexpr auto FOLDER_PATH = "videoplayer.upscalerfolderpath";
inline constexpr auto FOLDER_FILTER = "videoplayer.upscalerfoldermethod";
inline constexpr auto FILTER_SETTINGS = {DEFAULT_FILTER, AT_LEAST_1080P, BELOW_1080P,
                                         AT_MOST_30_FPS, ABOVE_30_FPS, FOLDER_FILTER};
inline constexpr int KODI_DEFAULT = -1;
static_assert(VS_SCALINGMETHOD_EXTERNAL_1 == EXTERNAL_FIRST &&
              VS_SCALINGMETHOD_EXTERNAL_2 == EXTERNAL_LAST);

constexpr int Select(int method, int kodi)
{
  return method == -1 ? kodi : method;
}

constexpr bool Enlarges(float width, float height, float targetWidth, float targetHeight)
{
  return width > 0 && height > 0 && targetWidth > 0 && targetHeight > 0 &&
         (targetWidth - width >= 0.5f || targetHeight - height >= 0.5f);
}

constexpr bool IsAtLeast1080p(unsigned int width, unsigned int height)
{
  return width >= 1920 || height >= 1080;
}

int Get(int kodi);
bool HasPlaybackOverride();
bool UseKodiZoom(float width, float height, float targetWidth, float targetHeight);
bool UseKodiZoom(const CRect& source, const CRect& destination);
int Requested(unsigned int sourceWidth, unsigned int sourceHeight);
uint64_t BeginPlayback(const std::string& path);
std::optional<int> RuleMethod(unsigned int sourceWidth, unsigned int sourceHeight);
std::optional<std::string> FolderPathForSettings(const std::string& path);
constexpr bool DoubleRateDeinterlace(EINTERLACEMETHOD method)
{
  switch (method)
  {
    case VS_INTERLACEMETHOD_NONE:
    case VS_INTERLACEMETHOD_RENDER_BLEND:
    case VS_INTERLACEMETHOD_RENDER_WEAVE:
    case VS_INTERLACEMETHOD_VDPAU_INVERSE_TELECINE:
    case VS_INTERLACEMETHOD_VDPAU_TEMPORAL_HALF:
    case VS_INTERLACEMETHOD_VDPAU_TEMPORAL_SPATIAL_HALF:
    case VS_INTERLACEMETHOD_DEINTERLACE_HALF:
      return false;
    default:
      return true;
  }
}
void SetSourceRate(uint64_t token, int rate, int scale, bool doubleRate = false);
void SetOutputCadence(uint64_t token, bool above30);
void EndPlayback(uint64_t token);
uint64_t PlaybackToken();
bool SetPlaybackMethod(uint64_t token, int method);
std::string Name(int method);
void FillOptions(const std::shared_ptr<const CSetting>& setting,
                 IntegerSettingOptions& options,
                 int& current);
constexpr bool UsesFSR1(int method)
{
  return method == VS_SCALINGMETHOD_FSR1 || method == VS_SCALINGMETHOD_FSR1_RCAS;
}

constexpr bool UsesComputeHooks(int method)
{
  return method == VS_SCALINGMETHOD_ARTCNN || UsesExternalHooks(method);
}

constexpr bool UsesShaderHooks(int method)
{
  return method == VS_SCALINGMETHOD_FSRCNNX || method == VS_SCALINGMETHOD_ANIME4K ||
         method == VS_SCALINGMETHOD_ANIME4K_HQ || UsesComputeHooks(method);
}

constexpr bool CnnEnlargement(float width, float height, float targetWidth, float targetHeight)
{
  return targetWidth > width * 1.3f && targetHeight > height * 1.3f;
}

// A rule shader can fall back to the common filter. Native filters are
// selected separately by the renderer's existing filter setup.
template<typename Supports, typename Draw>
int DrawPreferredShader(int fallback, std::optional<int> rule, int kodi, Supports supports, Draw draw)
{
  if (rule)
  {
    if (UsesShaderHooks(*rule))
    {
      if (draw(*rule, true))
        return *rule;
      if (*rule == fallback)
        return KODI_DEFAULT;
    }
    else if (supports(Select(*rule, kodi)))
      return KODI_DEFAULT;
  }
  return UsesShaderHooks(fallback) && draw(fallback, false) ? fallback : KODI_DEFAULT;
}

struct ShaderSourceLayout
{
  unsigned planes;
  unsigned sampleDepth;
  unsigned bitShift;
};

constexpr ShaderSourceLayout ShaderSource(bool hdr, int bits, bool planar, bool semiplanar,
                                          bool planar10, bool p010)
{
  if (bits == 8)
    return {planar ? 3u : semiplanar ? 2u : 0u, 8, 0};
  if (bits != 10)
    return {};
  // The existing HDR path uses the legacy shader formats. SDR 10-bit needs
  // explicit knowledge of how the source samples are stored.
  if (planar10)
    return {3, 16, 0};
  if (hdr)
    return {planar ? 3u : semiplanar ? 2u : 0u, 16, planar ? 0u : 6u};
  if (semiplanar && p010)
    return {2, 16, 6};
  return {};
}

constexpr int Label(int method)
{
  switch (method)
  {
    case -1: return 41301; // Kodi default
    case VS_SCALINGMETHOD_NEAREST: return 16301;  // Nearest neighbour
    case VS_SCALINGMETHOD_LINEAR: return 16302;  // Bilinear
    case VS_SCALINGMETHOD_CUBIC_B_SPLINE: return 16303;  // Bicubic B-Spline
    case VS_SCALINGMETHOD_CUBIC_MITCHELL: return 16314;  // Bicubic Mitchell
    case VS_SCALINGMETHOD_CUBIC_CATMULL: return 16321;  // Bicubic Catmull-Rom
    case VS_SCALINGMETHOD_CUBIC_0_075: return 16326;  // Bicubic (0, 0.75)
    case VS_SCALINGMETHOD_CUBIC_0_1: return 16330;  // Bicubic (0, 1)
    case VS_SCALINGMETHOD_LANCZOS2: return 16304;  // Lanczos2
    case VS_SCALINGMETHOD_LANCZOS3_FAST: return 16315;  // Lanczos3 Fast
    case VS_SCALINGMETHOD_LANCZOS3: return 16305;  // Lanczos3
    case VS_SCALINGMETHOD_AUTO: return 16316; // Auto
    case VS_SCALINGMETHOD_SPLINE36_FAST: return 16323; // Spline36 Fast
    case VS_SCALINGMETHOD_SPLINE36: return 16322; // Spline36
    case VS_SCALINGMETHOD_FSR1: return 41306;
    case VS_SCALINGMETHOD_FSR1_RCAS: return 41309;
    case VS_SCALINGMETHOD_FSRCNNX: return 41307;
    case VS_SCALINGMETHOD_ANIME4K: return 41308;
    case VS_SCALINGMETHOD_ANIME4K_HQ: return 41314;
    case VS_SCALINGMETHOD_ARTCNN: return 41370;
    default: return 0;
  }
}
} // namespace KODI::VIDEO::UPSCALER
