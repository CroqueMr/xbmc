/*
 *  Copyright (C) 2026 Team Kodi
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "MVHEVCFramePacker.h"

#include "cores/FFmpeg.h"

#include <climits>
#include <cstring>

extern "C"
{
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/rational.h>
#include <libavutil/stereo3d.h>
}

namespace
{
int ViewId(const AVFrame* frame)
{
#if FFMPEG_HAVE_MULTIVIEW
  const auto* side = av_frame_get_side_data(frame, AV_FRAME_DATA_VIEW_ID);
  if (side && side->size >= sizeof(int))
  {
    int id;
    std::memcpy(&id, side->data, sizeof(id));
    return id;
  }
#else
  (void)frame;
#endif
  return -1;
}

// Only borrow one complete metadata set from a healthy, timestamp-matched
// base. FFmpeg zero-initializes the offset-based Dolby side data for each eye.
bool SharesDolbyMetadata(const AVFrame* base, const AVFrame* other)
{
  if (base->pts == AV_NOPTS_VALUE || base->pts != other->pts || base->decode_error_flags ||
      (base->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD)))
    return false;
  for (auto type : {AV_FRAME_DATA_DOVI_METADATA, AV_FRAME_DATA_DOVI_RPU_BUFFER})
  {
    const auto* dependent = av_frame_get_side_data(other, type);
    if (!dependent)
      continue;
    const auto* primary = av_frame_get_side_data(base, type);
    if (!primary || primary->size != dependent->size || !primary->size ||
        std::memcmp(primary->data, dependent->data, primary->size) != 0)
      return false;
  }
  return true;
}

bool WholeView(const AVFrame* frame)
{
  return !frame->crop_left && !frame->crop_right && !frame->crop_top && !frame->crop_bottom;
}

} // namespace

bool CMVHEVCFramePacker::BaseOnRight(const AVFrame* base, bool containerRight)
{
  const auto* side = av_frame_get_side_data(base, AV_FRAME_DATA_STEREO3D);
  if (side && side->size >= sizeof(AVStereo3D))
  {
    const auto* stereo = reinterpret_cast<const AVStereo3D*>(side->data);
    if (stereo->type == AV_STEREO3D_FRAMESEQUENCE)
    {
      if (stereo->view == AV_STEREO3D_VIEW_LEFT)
        return false;
      if (stereo->view == AV_STEREO3D_VIEW_RIGHT)
        return true;
    }
  }
  return containerRight;
}

int CMVHEVCFramePacker::AllocatePackedBuffer(AVFrame* output)
{
  if (!m_packedPool || m_packedWidth != output->width || m_packedHeight != output->height ||
      m_packedFormat != output->format)
  {
    // Let FFmpeg define the packed layout, including plane padding, once per format.
    const int result = av_frame_get_buffer(output, 0);
    if (result < 0)
      return result;

    auto* pool = av_buffer_pool_init(output->buf[0]->size, nullptr);
    if (!pool)
      return AVERROR(ENOMEM);

    av_buffer_pool_uninit(&m_packedPool);
    m_packedPool = pool;
    m_packedWidth = output->width;
    m_packedHeight = output->height;
    m_packedFormat = output->format;
    for (size_t plane = 0; plane < m_planeOffsets.size(); ++plane)
    {
      m_planeOffsets[plane] = output->data[plane] ? output->data[plane] - output->buf[0]->data : -1;
      m_planeStrides[plane] = output->linesize[plane];
    }
    return 0;
  }

  // The renderer can retain a frame; its buffer returns to the pool on the last unref.
  output->buf[0] = av_buffer_pool_get(m_packedPool);
  if (!output->buf[0])
    return AVERROR(ENOMEM);

  for (size_t plane = 0; plane < m_planeOffsets.size(); ++plane)
  {
    if (m_planeOffsets[plane] >= 0)
      output->data[plane] = output->buf[0]->data + m_planeOffsets[plane];
    output->linesize[plane] = m_planeStrides[plane];
  }
  return 0;
}

// Based on Hades' CMultiviewPacker::Pack (patches 9112 and 9208).
int CMVHEVCFramePacker::Pack(const AVFrame* base,
                            const AVFrame* other,
                            AVFrame* output,
                            bool containerRight)
{
  auto format = static_cast<AVPixelFormat>(base->format);
  const auto* layout = av_pix_fmt_desc_get(format);
  if (!layout || (layout->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_PAL |
                                   AV_PIX_FMT_FLAG_BITSTREAM)) ||
      !WholeView(base) || base->width <= 0 || base->width > INT_MAX / 2 || base->height <= 0 ||
      base->width % (1 << layout->log2_chroma_w))
    return AVERROR(EINVAL);

  av_frame_unref(output);
  const bool right = BaseOnRight(base, containerRight);
  // P20.0 reconstructs both eyes with one RPU. An HLG base shown in
  // stereo uses neither RPU, so a metadata difference must not discard an eye.
  if (other && (m_mono || m_sharedTransform) && !SharesDolbyMetadata(base, other))
    other = nullptr;
  if (!other && (!m_mono || m_preferRight != right))
    ++m_baseFallbacks;
  if (m_mono)
  {
    m_rightEye = other ? m_preferRight : right;
    const auto* selected = m_rightEye == right ? base : other;
    int result = av_frame_ref(output, selected);
    if (result < 0)
      return result;
    // MV-HEVC commonly carries the shared RPU only on the base view.
    if (selected != base)
    {
      for (auto type : {AV_FRAME_DATA_DOVI_METADATA, AV_FRAME_DATA_DOVI_RPU_BUFFER})
      {
        const auto* data = av_frame_get_side_data(base, type);
        av_frame_remove_side_data(output, type);
        if (!data)
          continue;
        auto* ref = av_buffer_ref(data->buf);
        if (!ref || !av_frame_new_side_data_from_buf(output, type, ref))
        {
          av_buffer_unref(&ref);
          av_frame_unref(output);
          return AVERROR(ENOMEM);
        }
      }
    }
    // As with SBS, use the access unit's actual PTS for either eye.
    if (output->pts != AV_NOPTS_VALUE)
      output->best_effort_timestamp = output->pts;
#if FFMPEG_HAVE_MULTIVIEW
    av_frame_remove_side_data(output, AV_FRAME_DATA_VIEW_ID);
#endif
    av_frame_remove_side_data(output, AV_FRAME_DATA_STEREO3D);
    result = av_dict_set(&output->metadata, "stereo_mode", "mono", 0);
    if (result < 0)
      av_frame_unref(output);
    return result < 0 ? result : 1;
  }
  output->format = base->format;
  output->width = 2 * base->width;
  output->height = base->height;
  int result = AllocatePackedBuffer(output);
  if (result >= 0)
    result = av_frame_copy_props(output, base);
  if (result < 0)
  {
    av_frame_unref(output);
    return result;
  }

  if (!other)
    other = base;
  const AVFrame* views[] = {right ? other : base, right ? base : other};
  for (int eye = 0; eye < 2; ++eye)
  {
    uint8_t* dest[4]{};
    const uint8_t* src[4]{};
    for (int plane = 0; plane < 4; ++plane)
    {
      if (!output->data[plane])
        continue;
      const int bytes = av_image_get_linesize(format, base->width, plane);
      if (bytes <= 0 || !views[eye]->data[plane] || views[eye]->linesize[plane] < bytes ||
          output->linesize[plane] / 2 < bytes)
      {
        av_frame_unref(output);
        return AVERROR(EINVAL);
      }
      dest[plane] = output->data[plane] + eye * bytes;
      src[plane] = views[eye]->data[plane];
    }
    av_image_copy(dest, output->linesize, src, views[eye]->linesize,
                  format, base->width, base->height);
  }

  const auto sar = base->sample_aspect_ratio;
  output->sample_aspect_ratio =
      av_mul_q(sar.num > 0 && sar.den > 0 ? sar : AVRational{1, 1}, AVRational{1, 2});
  if (output->pts != AV_NOPTS_VALUE)
    output->best_effort_timestamp = output->pts;
#if FFMPEG_HAVE_MULTIVIEW
  av_frame_remove_side_data(output, AV_FRAME_DATA_VIEW_ID);
#endif
  av_frame_remove_side_data(output, AV_FRAME_DATA_STEREO3D);
  result = av_dict_set(&output->metadata, "stereo_mode", "left_right", 0);
  if (result < 0)
  {
    av_frame_unref(output);
    return result;
  }
  return 1;
}

CMVHEVCFramePacker::~CMVHEVCFramePacker()
{
  av_buffer_pool_uninit(&m_packedPool);
  av_frame_free(&m_base);
}

int CMVHEVCFramePacker::Push(AVFrame* decoded, AVFrame* output, int baseView, bool baseOnRight)
{
  const int view = ViewId(decoded);
  if (view >= 0 && m_firstView < 0)
    m_firstView = view;

  if (view >= 0 && view != (baseView >= 0 ? baseView : m_firstView))
  {
    int result = 0;
    if (m_base && m_base->buf[0] && m_base->pts == decoded->pts)
    {
      const bool usable = m_base->width == decoded->width && m_base->height == decoded->height &&
                          m_base->format == decoded->format && WholeView(decoded) &&
                          !decoded->decode_error_flags &&
                          !(decoded->flags & (AV_FRAME_FLAG_CORRUPT | AV_FRAME_FLAG_DISCARD));
      result = Pack(m_base, usable ? decoded : nullptr, output, baseOnRight);
      av_frame_unref(m_base);
    }
    av_frame_unref(decoded);
    return result;
  }

  const int result = Drain(output, baseOnRight);
  if (!m_base)
    m_base = av_frame_alloc();
  if (result < 0 || !m_base)
  {
    av_frame_unref(decoded);
    return result < 0 ? result : AVERROR(ENOMEM);
  }
  av_frame_move_ref(m_base, decoded);
  return result;
}

int CMVHEVCFramePacker::Drain(AVFrame* output, bool baseOnRight)
{
  if (!m_base || !m_base->buf[0])
    return 0;
  const int result = Pack(m_base, nullptr, output, baseOnRight);
  av_frame_unref(m_base);
  return result;
}

void CMVHEVCFramePacker::Reset()
{
  av_buffer_pool_uninit(&m_packedPool);
  if (m_base)
    av_frame_unref(m_base);
  m_firstView = -1;
  m_mono = m_preferRight = m_rightEye = m_sharedTransform = false;
  m_baseFallbacks = 0;
}
