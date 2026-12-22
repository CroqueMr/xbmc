/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "UpscalerSettings.h"
#include "NativeSpatialSource.h"
#include "filesystem/File.h"
#include "utils/log.h"

extern "C"
{
#include <libplacebo/renderer.h>
#include <libavutil/pixfmt.h>
#include <libplacebo/shaders/custom.h>
}

#include <array>
#include <atomic>
#include <iterator>
#include <optional>
#include <span>
#include <vector>

namespace KODI::VIDEO::UPSCALER
{
struct NativeSpatialSource
{
  pl_color_system system;
  pl_color_space color;
};

// Interpret the source as the existing renderer does, rather than restricting
// a spatial filter to one colour space or inventing a new output format.
inline std::optional<NativeSpatialSource> GetNativeSpatialSource(
    bool hdr, int bits, AVColorSpace matrix, AVColorPrimaries primaries,
    AVColorTransferCharacteristic transfer, unsigned int width = 0, unsigned int height = 0)
{
  if (!NativeSpatialTagsSupported(hdr, bits, primaries, transfer))
    return {};
  const bool hlg = transfer == AVCOL_TRC_ARIB_STD_B67;
  if (hdr)
  {
    if (matrix != AVCOL_SPC_BT2020_NCL)
      return {};
    NativeSpatialSource source{PL_COLOR_SYSTEM_BT_2020_NC, pl_color_space_hdr10};
    if (hlg)
      source.color.transfer = PL_COLOR_TRC_HLG;
    return source;
  }
  NativeSpatialSource source{PL_COLOR_SYSTEM_BT_709, pl_color_space_bt709};
  switch (ResolveSourceMatrix(matrix, width, height))
  {
    case AVCOL_SPC_BT709: break;
    case AVCOL_SPC_SMPTE170M:
    case AVCOL_SPC_BT470BG: source.system = PL_COLOR_SYSTEM_BT_601; break;
    case AVCOL_SPC_BT2020_NCL: source.system = PL_COLOR_SYSTEM_BT_2020_NC; break;
    default: return {};
  }
  switch (primaries)
  {
    case AVCOL_PRI_UNSPECIFIED:
    case AVCOL_PRI_BT709: break;
    case AVCOL_PRI_SMPTE170M: source.color.primaries = PL_COLOR_PRIM_BT_601_525; break;
    case AVCOL_PRI_BT470BG: source.color.primaries = PL_COLOR_PRIM_BT_601_625; break;
    case AVCOL_PRI_BT2020: source.color.primaries = PL_COLOR_PRIM_BT_2020; break;
    default: return {};
  }
  switch (transfer)
  {
    case AVCOL_TRC_UNSPECIFIED:
    case AVCOL_TRC_BT709:
    case AVCOL_TRC_SMPTE170M:
    case AVCOL_TRC_BT2020_10:
    case AVCOL_TRC_BT2020_12: break;
    case AVCOL_TRC_GAMMA22: source.color.transfer = PL_COLOR_TRC_GAMMA22; break;
    case AVCOL_TRC_GAMMA28: source.color.transfer = PL_COLOR_TRC_GAMMA28; break;
    case AVCOL_TRC_IEC61966_2_1: source.color.transfer = PL_COLOR_TRC_SRGB; break;
    default: return {};
  }
  return source;
}

inline pl_color_space NativeSpatialOutput(const NativeSpatialSource& source, bool hdr, bool sdrBT2020)
{
  auto color = source.color;
  if (!hdr)
    color.primaries = sdrBT2020 ? PL_COLOR_PRIM_BT_2020 : PL_COLOR_PRIM_BT_709;
  return color;
}

constexpr bool NativeSpatialTarget8(bool hdr, bool hlg, int sourceBits)
{
  // Preserve the established native HLG 8-bit path; never admit PQ into an
  // 8-bit target or lower the existing precision of 10-bit HLG.
  return !hdr || (hlg && sourceBits == 8);
}

inline void DestroyHooks(std::vector<const pl_hook*>& hooks)
{
  for (auto* hook : hooks)
    pl_mpv_user_shader_destroy(&hook);
  hooks.clear();
}

inline pl_log ExternalBackendLog(std::atomic<unsigned>& messages)
{
  pl_log_params logging{};
  logging.log_level = PL_LOG_WARN;
  logging.log_priv = &messages;
  logging.log_cb = [](void* priv, pl_log_level level, const char* message)
  {
    try
    {
      const std::string_view detail = message ? message : "";
      // libplacebo logs shader source line-by-line with a leading line number.
      if (detail.empty() || detail.starts_with('[') ||
          static_cast<std::atomic<unsigned>*>(priv)->fetch_add(1, std::memory_order_relaxed) >= 8)
        return;
      const auto length = std::min<size_t>(detail.find_first_of("\r\n"), 768);
      CLog::Log(LOGWARNING, "External upscaler backend level={}: {}",
                static_cast<int>(level), detail.substr(0, length));
    }
    catch (...)
    {
    }
  };
  return pl_log_create(PL_API_VER, &logging);
}

inline bool LoadExternalHooks(pl_gpu gpu,
                              const ExternalRequest& request,
                              std::vector<const pl_hook*>& hooks,
                              ExternalPasses& passes)
{
  const auto source = GenerateExternalShader(
      request, gpu->limits.max_tex_2d_dim,
      std::min(gpu->limits.max_ssbo_size, gpu->limits.max_buf_size));
  if (!passes.Load(source))
    return false;
  const pl_hook* hook = pl_mpv_user_shader_parse(gpu, source.data(), source.size());
  if (!hook || hook->stages != PL_HOOK_LUMA_INPUT)
  {
    if (hook)
      pl_mpv_user_shader_destroy(&hook);
    return false;
  }
  hooks.push_back(hook);
  return true;
}

// Present a model's nominal code range in floating storage. Keep the
// existing transfer function and primaries; this is not a tone map. Separate
// luma and chroma textures let libplacebo execute actual LUMA_INPUT hooks.
inline bool AdaptExternalInput(pl_gpu gpu, pl_renderer renderer, std::array<pl_tex, 2>& textures,
                               const pl_frame& source, int signal, pl_frame& adapted)
{
  if (source.num_planes < 1 || !source.planes[0].texture)
    return false;
  const int width = source.planes[0].texture->params.w;
  const int height = source.planes[0].texture->params.h;
  for (int i = 0; i < 2; ++i)
  {
    const auto format = pl_find_fmt(gpu, PL_FMT_FLOAT, i + 1, 32, 32,
        static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE));
    pl_tex_params storage{};
    storage.w = width;
    storage.h = height;
    storage.format = format;
    storage.sampleable = storage.renderable = true;
    if (!format || !pl_tex_recreate(gpu, &textures[i], &storage))
      return false;
  }

  auto full = source;
  full.crop = {0, 0, static_cast<float>(width), static_cast<float>(height)};
  pl_frame encoded{};
  encoded.num_planes = 2;
  for (int i = 0; i < 2; ++i)
  {
    encoded.planes[i].texture = textures[i];
    encoded.planes[i].components = i + 1;
    encoded.planes[i].component_mapping[0] = i;
    if (i)
      encoded.planes[i].component_mapping[1] = 2;
  }
  encoded.repr.sys = source.color.primaries == PL_COLOR_PRIM_BT_2020 ?
      PL_COLOR_SYSTEM_BT_2020_NC : PL_COLOR_SYSTEM_BT_709;
  encoded.repr.levels = PL_COLOR_LEVELS_LIMITED;
  encoded.repr.bits.sample_depth = signal ? 16 : 8;
  encoded.repr.bits.color_depth = signal ? 10 : 8;
  encoded.repr.bits.bit_shift = signal ? 6 : 0;
  encoded.color = source.color;
  encoded.crop = full.crop;

  auto params = pl_render_default_params;
  params.min_fbo_precision = 32;
  params.dither_params = nullptr;
  params.peak_detect_params = nullptr;
  params.sigmoid_params = nullptr;
  params.disable_linear_scaling = true;
  params.skip_caching_single_frame = true;
  params.cb1_nearest_identity = true;
  const bool drawn = pl_render_image(renderer, &full, &encoded, &params);
  const auto errors = pl_renderer_get_errors(renderer);
  if (!drawn || errors.errors || errors.num_disabled_hooks)
    return false;
  adapted = encoded;
  adapted.crop = source.crop;
  return true;
}

inline void ObserveExternalPasses(void* priv, const pl_render_info* info)
{
  if (!info || !info->pass || !info->pass->shader)
    return;
  auto& passes = *static_cast<ExternalPasses*>(priv);
  const auto shader = info->pass->shader;
  for (int i = 0; i < shader->num_steps; ++i)
    if (shader->steps[i])
      passes.Record(shader->steps[i]);
}

inline bool LoadHooks(pl_gpu gpu, int method, std::vector<const pl_hook*>& hooks,
                      bool master = false, ExternalPasses* requiredPasses = nullptr)
{
  constexpr std::array fsr{"FSRCNNX_x2_8-0-4-1.glsl"};
  constexpr std::array artcnn{"ArtCNN_C4F16.glsl"};
  const bool art = method == VS_SCALINGMETHOD_ARTCNN;
  if (art && (!gpu->glsl.compute || !requiredPasses))
    return false;
  constexpr auto clamp = "Anime4K_Clamp_Highlights.glsl";
  constexpr auto down2 = "Anime4K_AutoDownscalePre_x2.glsl";
  constexpr auto down4 = "Anime4K_AutoDownscalePre_x4.glsl";
  constexpr std::array animeFast{clamp, "Anime4K_Restore_CNN_M.glsl",
      "Anime4K_Upscale_CNN_x2_M.glsl", down2, down4, "Anime4K_Upscale_CNN_x2_S.glsl"};
  constexpr std::array animeHQ{clamp, "Anime4K_Restore_CNN_VL.glsl",
      "Anime4K_Upscale_CNN_x2_VL.glsl", down2, down4, "Anime4K_Upscale_CNN_x2_M.glsl"};
  const auto& anime = method == VS_SCALINGMETHOD_ANIME4K_HQ ? animeHQ : animeFast;
  std::span<const char* const> files = anime;
  if (method == VS_SCALINGMETHOD_FSRCNNX)
    files = fsr;
  else if (art)
    files = artcnn;
  for (const std::string_view name : files)
  {
    XFILE::CFileStream file;
    if (!file.Open("special://xbmc/system/shaders/cb1/" + std::string{name}))
      return false;
    std::string source{std::istreambuf_iterator<char>(file), {}};
    if (master && (method == VS_SCALINGMETHOD_FSRCNNX || name == anime[2]))
    {
      // The final fit already established that this is an enlargement. The model works at
      // 2x internally; libplacebo resamples its result to the requested rectangle.
      constexpr std::string_view when = "//!WHEN";
      for (auto pos = source.find(when); pos != std::string::npos;
           pos = source.find(when, pos + when.size()))
        source.replace(pos + when.size(), source.find('\n', pos) - pos - when.size(), " 1");
    }
    if (master && name == anime[0])
    {
      constexpr std::string_view bt601 = "0.299, 0.587, 0.114";
      constexpr std::string_view bt2020 = "0.2627, 0.6780, 0.0593";
      for (auto pos = source.find(bt601); pos != std::string::npos;
           pos = source.find(bt601, pos))
        source.replace(pos, bt601.size(), bt2020);
    }
    if (art && !requiredPasses->Load(source))
      return false;
    const pl_hook* hook = pl_mpv_user_shader_parse(gpu, source.data(), source.size());
    if (!hook)
      return false;
    hooks.push_back(hook);
  }
  return true;
}
} // namespace KODI::VIDEO::UPSCALER
