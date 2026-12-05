/* SPDX-License-Identifier: GPL-2.0-or-later */

#include "CB1ToneCurveCapture.h"

#include "DVDCodecs/Video/DVDVideoCodec.h"
#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "cores/VideoSourceSideData.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "filesystem/SpecialProtocol.h"
#include "jobs/JobManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#if defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GLES)
#include "DVDCodecs/Video/VAAPI.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
}

namespace CB1::ToneCurves
{
namespace
{
namespace fs = std::filesystem;
std::atomic_flag busy;

fs::path ImageDirectory()
{
  return CSpecialProtocol::TranslatePath("special://profile/cb1-test-images");
}

const char* Prefix(bool hdr)
{
  return hdr ? "hdr10-" : "sdr-";
}

using Frame = std::unique_ptr<AVFrame, void (*)(AVFrame*)>;

void FreeFrame(AVFrame* p)
{
  av_frame_free(&p);
}

void FreeCodec(AVCodecContext* p)
{
  avcodec_free_context(&p);
}

void FreeFile(AVFormatContext* ctx)
{
  if (ctx)
  {
    avio_closep(&ctx->pb);
    avformat_free_context(ctx);
  }
}

void FreePacket(AVPacket* packet)
{
  av_packet_free(&packet);
}

Frame CopyPlanes(const VideoPicture& picture, AVPixelFormat format,
                 const uint8_t* const source[4], const int stride[4])
{
  Frame frame(av_frame_alloc(), FreeFrame);
  const bool semi16 = format == AV_PIX_FMT_P010LE;
  const bool semi = semi16 || format == AV_PIX_FMT_NV12;
  const auto* description = av_pix_fmt_desc_get(format);
  if (!frame || !description || description->nb_components != 3)
    return {nullptr, FreeFrame};

  frame->width = picture.iWidth;
  frame->height = picture.iHeight;
  frame->format = format;
  if (semi)
    frame->format = semi16 ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
  else if (format == AV_PIX_FMT_YUVJ420P)
    frame->format = AV_PIX_FMT_YUV420P;
  // Saved images must be admissible to the software-FFV1 curve renderer on reload.
  if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUV420P10LE &&
      frame->format != AV_PIX_FMT_YUV444P10LE)
    return {nullptr, FreeFrame};
  if (static_cast<unsigned>(description->comp[0].depth) != picture.colorBits)
    return {nullptr, FreeFrame};

  const int planes = semi ? 2 : 3;
  for (int plane = 0; plane < planes; ++plane)
  {
    const int bytes = av_image_get_linesize(format, frame->width, plane);
    if (!source[plane] || bytes <= 0 || (stride[plane] < bytes && stride[plane] > -bytes))
      return {nullptr, FreeFrame};
  }

  if (picture.hdrType == StreamHdrType::HDR_TYPE_HDR10 &&
      (description->comp[0].depth < 10 || picture.color_transfer != AVCOL_TRC_SMPTE2084))
    return {nullptr, FreeFrame};
  if (av_frame_get_buffer(frame.get(), 0) < 0)
    return {nullptr, FreeFrame};

  if (!semi)
  {
    const uint8_t* src[4]{source[0],source[1],source[2],nullptr};
    av_image_copy(frame->data, frame->linesize, src, stride, format, frame->width, frame->height);
    return frame;
  }

  const int cw = (frame->width + 1) / 2, ch = (frame->height + 1) / 2;
  if (!semi16)
  {
    av_image_copy_plane(frame->data[0], frame->linesize[0], source[0], stride[0],
                        frame->width, frame->height);
    for (int y = 0; y < ch; ++y)
      for (int x = 0; x < cw; ++x)
      {
        const auto* uv = source[1] + y * stride[1] + 2 * x;
        frame->data[1][y * frame->linesize[1] + x] = uv[0];
        frame->data[2][y * frame->linesize[2] + x] = uv[1];
      }
    return frame;
  }

  const int shift = 16 - description->comp[0].depth;
  for (int y = 0; y < frame->height; ++y)
    for (int x = 0; x < frame->width; ++x)
      AV_WL16(frame->data[0] + y * frame->linesize[0] + 2 * x,
              AV_RL16(source[0] + y * stride[0] + 2 * x) >> shift);
  for (int y = 0; y < ch; ++y)
    for (int x = 0; x < cw; ++x)
    {
      const auto* uv = source[1] + y * stride[1] + 4 * x;
      AV_WL16(frame->data[1] + y * frame->linesize[1] + 2 * x, AV_RL16(uv) >> shift);
      AV_WL16(frame->data[2] + y * frame->linesize[2] + 2 * x, AV_RL16(uv + 2) >> shift);
    }
  return frame;
}

#if defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GLES)
Frame CopyVAAPI(const VideoPicture& picture, VAAPI::CVaapiRenderPicture& buffer)
{
  const auto surface = buffer.procPic.videoSurface;
  VAImage image{};
  Frame result(nullptr, FreeFrame);
  if (vaSyncSurface(buffer.vadsp, surface) != VA_STATUS_SUCCESS)
    return result;
  if (vaDeriveImage(buffer.vadsp, surface, &image) != VA_STATUS_SUCCESS)
  {
    // Some surfaces with GPU modifiers cannot be mapped directly. Require a
    // driver copy to the same format so the source samples remain exact.
    const auto fourcc = static_cast<uint32_t>(buffer.procPic.fourcc);
    const int count = vaMaxNumImageFormats(buffer.vadsp);
    if ((fourcc != VA_FOURCC_NV12 && fourcc != VA_FOURCC_P010) || count <= 0)
      return result;
    std::vector<VAImageFormat> formats(count);
    int available = 0;
    if (vaQueryImageFormats(buffer.vadsp, formats.data(), &available) != VA_STATUS_SUCCESS ||
        available < 0 || available > count)
      return result;
    const auto end = formats.begin() + available;
    const auto fmt = std::find_if(formats.begin(), end,
                                  [&](const auto& item) { return item.fourcc == fourcc; });
    if (fmt == end ||
        vaCreateImage(buffer.vadsp, &*fmt, picture.iWidth, picture.iHeight, &image) != VA_STATUS_SUCCESS)
      return result;
    if (vaGetImage(buffer.vadsp, surface, 0, 0, picture.iWidth, picture.iHeight,
                   image.image_id) != VA_STATUS_SUCCESS)
    {
      vaDestroyImage(buffer.vadsp, image.image_id);
      return result;
    }
  }
  AVPixelFormat format = AV_PIX_FMT_NONE;
  if (image.format.fourcc == VA_FOURCC_NV12)
    format = AV_PIX_FMT_NV12;
  else if (image.format.fourcc == VA_FOURCC_P010)
    format = AV_PIX_FMT_P010LE;
  void* data{};
  const auto fits = [&](int plane, unsigned rows)
  {
    const int rowBytes = av_image_get_linesize(format, picture.iWidth, plane);
    return rowBytes > 0 && image.pitches[plane] >= static_cast<unsigned>(rowBytes) &&
        uint64_t(image.offsets[plane]) + uint64_t(image.pitches[plane]) * (rows - 1) +
            rowBytes <= image.data_size;
  };
  if (format != AV_PIX_FMT_NONE && image.num_planes == 2 &&
      image.width >= picture.iWidth && image.height >= picture.iHeight &&
      fits(0, picture.iHeight) && fits(1, (picture.iHeight + 1) / 2) &&
      vaMapBuffer(buffer.vadsp, image.buf, &data) == VA_STATUS_SUCCESS)
  {
    if (data)
    {
      const auto* base = static_cast<const uint8_t*>(data);
      const uint8_t* planes[4]{base + image.offsets[0], base + image.offsets[1]};
      const int stride[4]{static_cast<int>(image.pitches[0]), static_cast<int>(image.pitches[1])};
      result = CopyPlanes(picture, format, planes, stride);
    }
    vaUnmapBuffer(buffer.vadsp, image.buf);
  }
  vaDestroyImage(buffer.vadsp, image.image_id);
  return result;
}
#endif

Frame CopyFrame(const VideoPicture& picture)
{
#if defined(HAVE_LIBVA) && defined(HAVE_GBM) && defined(HAS_GLES)
  if (auto* va = dynamic_cast<VAAPI::CVaapiRenderPicture*>(picture.videoBuffer))
  {
    if (va->procPic.videoSurface != VA_INVALID_ID)
      return CopyVAAPI(picture, *va);
    if (!va->avFrame)
      return {nullptr, FreeFrame};
    const auto* frame = va->avFrame;
    const uint8_t* planes[4]{frame->data[0], frame->data[1], frame->data[2]};
    return CopyPlanes(picture, static_cast<AVPixelFormat>(frame->format), planes, frame->linesize);
  }
#endif
  uint8_t* planes[YuvImage::MAX_PLANES]{};
  int strides[YuvImage::MAX_PLANES]{};
  auto* buffer = picture.videoBuffer;
  buffer->SyncStart();
  buffer->GetPlanes(planes);
  buffer->GetStrides(strides);
  const uint8_t* src[4]{planes[0],planes[1],planes[2]};
  const int stride[4]{strides[0],strides[1],strides[2]};
  auto result = CopyPlanes(picture, buffer->GetFormat(), src, stride);
  buffer->SyncEnd();
  return result;
}

template<class T>
bool AddMetadata(AVCodecParameters& parameters, AVPacketSideDataType type, const T& metadata)
{
  auto* entry = av_packet_side_data_new(&parameters.coded_side_data,
                                        &parameters.nb_coded_side_data, type, sizeof(T), 0);
  if (!entry)
    return false;
  std::memcpy(entry->data, &metadata, sizeof(T));
  return true;
}

bool Encode(Frame frame, const VideoPicture& picture, const fs::path& path)
{
  const auto* encoder = avcodec_find_encoder(AV_CODEC_ID_FFV1);
  if (!encoder)
    return false;
  std::unique_ptr<AVCodecContext, decltype(&FreeCodec)> ctx(avcodec_alloc_context3(encoder), FreeCodec);
  if (!ctx)
    return false;
  AVFormatContext* raw{};
  const auto destination = path.string();
  if (avformat_alloc_output_context2(&raw, nullptr, "matroska", destination.c_str()) < 0)
    return false;
  std::unique_ptr<AVFormatContext, decltype(&FreeFile)> file(raw, FreeFile);
  ctx->width = frame->width;
  ctx->height = frame->height;
  ctx->pix_fmt = static_cast<AVPixelFormat>(frame->format);
  ctx->time_base = {1, 24};
  ctx->framerate = {24, 1};
  ctx->gop_size = 1;
  ctx->thread_count = 2;
  ctx->color_range = frame->color_range =
      picture.color_range ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
  ctx->color_primaries = frame->color_primaries = picture.color_primaries;
  ctx->color_trc = frame->color_trc = picture.color_transfer;
  ctx->colorspace = frame->colorspace = picture.color_space;
  ctx->chroma_sample_location = frame->chroma_location = picture.chroma_position;
  ctx->sample_aspect_ratio = picture.sourceSideData->SampleAspectRatio();
  if (ctx->sample_aspect_ratio.num <= 0 && picture.iDisplayWidth && picture.iDisplayHeight)
    av_reduce(&ctx->sample_aspect_ratio.num, &ctx->sample_aspect_ratio.den,
              int64_t(picture.iDisplayWidth) * frame->height,
              int64_t(picture.iDisplayHeight) * frame->width, 65535);
  frame->sample_aspect_ratio = ctx->sample_aspect_ratio;
  if (file->oformat->flags & AVFMT_GLOBALHEADER)
    ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
  if (avcodec_open2(ctx.get(), encoder, nullptr) < 0)
    return false;
  auto* stream = avformat_new_stream(file.get(), nullptr);
  if (!stream || avcodec_parameters_from_context(stream->codecpar, ctx.get()) < 0)
    return false;
  stream->time_base = ctx->time_base;
  stream->avg_frame_rate = ctx->framerate;
  stream->sample_aspect_ratio = ctx->sample_aspect_ratio;
  const auto* mastering = picture.sourceSideData->StaticMastering();
  const auto* light = picture.sourceSideData->StaticLight();
  if ((mastering && !AddMetadata(*stream->codecpar, AV_PKT_DATA_MASTERING_DISPLAY_METADATA, *mastering)) ||
      (light && !AddMetadata(*stream->codecpar, AV_PKT_DATA_CONTENT_LIGHT_LEVEL, *light)))
    return false;
  frame->pts = 0;
  std::unique_ptr<AVPacket, decltype(&FreePacket)> packet(av_packet_alloc(), FreePacket);
  if (!packet || avcodec_send_frame(ctx.get(), frame.get()) < 0)
    return false;
  int result = avcodec_receive_packet(ctx.get(), packet.get());
  if (result == AVERROR(EAGAIN))
  {
    if (avcodec_send_frame(ctx.get(), nullptr) < 0)
      return false;
    result = avcodec_receive_packet(ctx.get(), packet.get());
  }
  if (result < 0 || !(packet->flags & AV_PKT_FLAG_KEY) ||
      avio_open(&file->pb, destination.c_str(), AVIO_FLAG_WRITE) < 0 ||
      avformat_write_header(file.get(), nullptr) < 0)
    return false;

  packet->pts = packet->dts = 0;
  packet->duration = 1;
  av_packet_rescale_ts(packet.get(), ctx->time_base, stream->time_base);
  packet->stream_index = stream->index;
  if (av_interleaved_write_frame(file.get(), packet.get()) < 0)
    return false;
  const int trailer = av_write_trailer(file.get());
  const int closed = avio_closep(&file->pb);
  return trailer >= 0 && closed >= 0;
}
}

void CaptureNotice(int message, bool success)
{
  const auto& text = CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
  CGUIDialogKaiToast::QueueNotification(success ? CGUIDialogKaiToast::Info : CGUIDialogKaiToast::Warning,
      text.Get(44720), text.Get(message), 3500, false);
}

bool SaveTestImage(std::shared_ptr<const VideoPicture> picture)
{
  if (!picture || !picture->videoBuffer || !picture->sourceSideData ||
      picture->doviSourceInfo.profile || picture->sourceSideData->HasDolbyVision() ||
      picture->sourceSideData->HDR10Plus() || (picture->iFlags & DVP_FLAG_INTERLACED) ||
      !picture->stereoMode.empty() || !picture->iWidth || !picture->iHeight ||
      picture->iWidth > 3840 || picture->iHeight > 2160 ||
      (picture->hdrType != StreamHdrType::HDR_TYPE_NONE &&
       picture->hdrType != StreamHdrType::HDR_TYPE_HDR10))
  {
    CaptureNotice(44722);
    return false;
  }

  const auto jobs = CServiceBroker::GetJobManager();
  if (!jobs || busy.test_and_set())
  {
    CaptureNotice(44724);
    return false;
  }

  const auto directory = ImageDirectory();
  jobs->Submit([picture = std::move(picture), directory]() mutable
  {
    struct Reset { ~Reset() { busy.clear(); } } reset;
    auto frame = CopyFrame(*picture);
    auto metadata = std::make_unique<VideoPicture>();
    metadata->SetParams(*picture);
    picture.reset(); // Return the decoder surface before writing the file.
    if (!frame)
    {
      CaptureNotice(44723);
      return;
    }
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec)
    {
      CaptureNotice(44725);
      return;
    }
    const auto stem = std::string(Prefix(metadata->hdrType == StreamHdrType::HDR_TYPE_HDR10)) +
        CDateTime::GetCurrentDateTime().GetAsSaveString();
    auto path = directory / (stem + ".mkv");
    for (unsigned suffix = 2; fs::exists(path, ec) && !ec; ++suffix)
      path = directory / (StringUtils::Format("{}-{}.mkv", stem, suffix));
    auto temporary = path;
    temporary += ".part";
    const bool written = !ec && Encode(std::move(frame), *metadata, temporary);
    if (written)
      fs::rename(temporary, path, ec);
    if (!written || ec)
    {
      fs::remove(temporary, ec);
      CaptureNotice(44725);
      return;
    }
    CLog::Log(LOGINFO, "CB1 test image saved: {}", path.filename().string());
    CaptureNotice(44721, true);
  });
  return true;
}

std::vector<SavedImage> SavedTestImages(bool hdr)
{
  std::error_code ec;
  std::vector<SavedImage> images;
  const std::string prefix = Prefix(hdr);
  for (auto it = fs::directory_iterator(ImageDirectory(), ec);
       !ec && it != fs::directory_iterator(); it.increment(ec))
  {
    if (!it->is_regular_file(ec) || ec || it->path().extension() != ".mkv")
      continue;
    const auto name = it->path().stem().string();
    if (name.starts_with(prefix))
      images.push_back({name.substr(prefix.size()), it->path().string()});
  }
  std::sort(images.begin(), images.end(),
            [](const auto& a, const auto& b) { return a.label > b.label; });
  return images;
}
}
