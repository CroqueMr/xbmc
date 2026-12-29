/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "FileItem.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemuxFFmpeg.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDFactoryInputStream.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStream.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStreamFile.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/URIUtils.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

namespace
{
//! A test file by a path with a protocol, as a file on a share is
std::string PathWithProtocol(const std::string& name)
{
  return URIUtils::AddFileToFolder("special://xbmc/xbmc/cores/VideoPlayer/test/testdata", name);
}

//! The URL FFmpeg is given for a file opened, for its details (a probe) or to play it
std::string UrlGivenToFFmpeg(const std::shared_ptr<CDVDInputStream>& input, bool fileinfo)
{
  if (!input || !input->Open())
    return "(not opened)";

  CDVDDemuxFFmpeg demuxer;
  if (!demuxer.Open(input, fileinfo) || !demuxer.m_pFormatContext || !demuxer.m_pFormatContext->url)
    return "(not demuxed)";

  return demuxer.m_pFormatContext->url;
}

std::string UrlGivenToFFmpeg(const std::string& path, bool fileinfo)
{
  return UrlGivenToFFmpeg(
      CDVDFactoryInputStream::CreateInputStream(nullptr, CFileItem{path, false}), fileinfo);
}

//! The test MP4, read by the path a file on a share with user details has
class CMp4OnAShare : public CDVDInputStreamFile
{
public:
  CMp4OnAShare()
    : CDVDInputStreamFile(CFileItem{PathWithProtocol("letterbox_320x240_bars40.mp4"), false}, 0)
  {
  }

  std::string GetFileName() override { return "smb://user:password@server/share/file.mp4"; }
};
} // namespace

TEST(TestDVDDemuxFFmpeg, AnMp4ProbedByAPathWithAProtocolIsGivenToFFmpegAsALocalFile)
{
  const std::string url{UrlGivenToFFmpeg(PathWithProtocol("letterbox_320x240_bars40.mp4"), true)};

  EXPECT_EQ("//xbmc/xbmc/cores/VideoPlayer/test/testdata/letterbox_320x240_bars40.mp4", url);
  // so that FFmpeg doesn't walk the file's index to size its buffers for a network protocol
  EXPECT_STREQ("file", avio_find_protocol_name(url.c_str()));

  // and without user details
  EXPECT_EQ("//server/share/file.mp4", UrlGivenToFFmpeg(std::make_shared<CMp4OnAShare>(), true));
}

TEST(TestDVDDemuxFFmpeg, AnMp4OpenedToPlayOrAnotherFormatProbedKeepsItsPath)
{
  const std::string mp4{PathWithProtocol("letterbox_320x240_bars40.mp4")};
  EXPECT_EQ(mp4, UrlGivenToFFmpeg(mp4, false));

  const std::string mkv{PathWithProtocol("h264_8bit_320x240.mkv")};
  EXPECT_EQ(mkv, UrlGivenToFFmpeg(mkv, true));
}

TEST(TestDVDDemuxFFmpeg, MillisecondTicksMatchTheAccurateSeekBoundary)
{
  class TestDemuxer : public CDVDDemuxFFmpeg
  {
  public:
    using CDVDDemuxFFmpeg::ConvertTimestamp;
  };

  const CFileItem item{PathWithProtocol("h264_8bit_320x240.mkv"), false};
  auto input = CDVDFactoryInputStream::CreateInputStream(nullptr, item);
  ASSERT_TRUE(input && input->Open());
  TestDemuxer demuxer;
  ASSERT_TRUE(demuxer.Open(input, false));
  ASSERT_NE(nullptr, demuxer.m_pFormatContext);
  demuxer.m_pFormatContext->start_time = 0;

  EXPECT_EQ(DVD_MSEC_TO_TIME(8017), demuxer.ConvertTimestamp(8017, 1000, 1));
  EXPECT_LT(demuxer.ConvertTimestamp(8016, 1000, 1), DVD_MSEC_TO_TIME(8017));
  EXPECT_EQ(1.0 / 90000 * DVD_TIME_BASE, demuxer.ConvertTimestamp(1, 90000, 1));
}
