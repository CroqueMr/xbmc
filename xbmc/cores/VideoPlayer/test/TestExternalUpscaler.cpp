/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/ExternalUpscaler.h"
#include "cores/VideoPlayer/VideoRenderers/NativeSpatialSource.h"
#include "cores/VideoPlayer/VideoRenderers/UpscalerPlaybackSelection.h"

#include <gtest/gtest.h>

using namespace KODI::VIDEO::UPSCALER;

TEST(TestExternalUpscaler, UsesTextureAndVideoRectNotRaster)
{
  const auto request = ExternalRequest::Create(23, 0, 2048, 1088, {0, 0, 1920, 1080},
                                               {0, 10.6f, 3840, 2150.2f}, 3840, 2160);
  ASSERT_TRUE(request);
  EXPECT_EQ(request->key.sourceWidth, 2048);
  EXPECT_EQ(request->key.sourceHeight, 1088);
  EXPECT_EQ(request->key.targetWidth, 3840);
  EXPECT_EQ(request->key.targetHeight, 2139); // libplacebo rounds endpoints independently
}

TEST(TestExternalUpscaler, PlaybackOverrideIsDistinctFromAnAutomaticRule)
{
  PlaybackSelection selection;
  Policy policy;
  policy.rule = Rule::Resolution;
  policy.upper = EXTERNAL_LAST;
  const auto token = selection.BeginPolicy(policy);
  EXPECT_FALSE(selection.HasOverride());
  EXPECT_EQ(selection.Preferred(true), EXTERNAL_LAST);

  // The same filter selected by hand must remain available during a native zoom.
  ASSERT_TRUE(selection.Set(token, EXTERNAL_LAST));
  EXPECT_TRUE(selection.HasOverride());
  EXPECT_FALSE(selection.Preferred(true));
  EXPECT_EQ(selection.Fallback(), EXTERNAL_LAST);

  ASSERT_TRUE(selection.Set(token, -1));
  EXPECT_TRUE(selection.HasOverride());
  EXPECT_EQ(selection.Fallback(), -1);
  selection.End(token);
  EXPECT_FALSE(selection.HasOverride());
  EXPECT_FALSE(selection.Set(token, EXTERNAL_LAST));
  EXPECT_FALSE(selection.HasOverride());
}

TEST(TestExternalUpscaler, ZoomDoesNotPromoteNativeContentToAnUpscale)
{
  for (const float zoom : {1.01f, 1.10f, 1.15f, 1.35f, 2.0f})
  {
    // Both uncut destinations and clipped source rectangles occur in Kodi.
    EXPECT_TRUE(ZoomOnly(3840, 2160, 3840 * zoom, 2160 * zoom, zoom));
    EXPECT_TRUE(ZoomOnly(3840 / zoom, 2160 / zoom, 3840, 2160, zoom));
    EXPECT_TRUE(ZoomOnly(1920 / zoom, 1080 / zoom, 1920, 1080, zoom));
    EXPECT_FALSE(ZoomOnly(1920 / zoom, 1080 / zoom, 3840, 2160, zoom));
    EXPECT_FALSE(ZoomOnly(1280, 720, 1920 * zoom, 1080 * zoom, zoom));
  }

  EXPECT_TRUE(ZoomOnly(3840, 1600, 5184, 2160, 1.35f));
  EXPECT_TRUE(ZoomOnly(3832, 1600, 5184, 2164, 1.35f));
  EXPECT_FALSE(ZoomOnly(3840, 1600, 3840, 2160, 1.0f));
  EXPECT_FALSE(ZoomOnly(3840, 2160, 1920, 1080, 1.35f));
  EXPECT_FALSE(ZoomOnly(0, 2160, 3840, 2160, 1.35f));
  EXPECT_FALSE(ZoomOnly(3840, 2160, 5184, 2916, INFINITY));
}

TEST(TestExternalUpscaler, NativeAndDownscaleNeverRequestModel)
{
  EXPECT_FALSE(ExternalRequest::Create(23, 0, 1920, 1080, {0, 0, 1920, 1080},
                                       {0, 0, 1920, 1080}, 1920, 1080));
  EXPECT_FALSE(ExternalRequest::Create(24, 1, 3840, 2160, {0, 0, 3840, 2160},
                                       {0, 0, 1920, 1080}, 1920, 1080));
  EXPECT_TRUE(ExternalRequest::Create(23, 0, 1920, 1080, {0, 0, 1920, 1080},
                                      {0, 0, 2048, 1080}, 2048, 1080));
}

TEST(TestExternalUpscaler, NScaleSkipsMinorEnlargement)
{
  for (const int method : {EXTERNAL_FIRST, EXTERNAL_LAST})
  {
    EXPECT_FALSE(ExternalRequest::Create(method, 1, 3832, 1600, {0, 0, 3832, 1600},
                                         {0, 0, 3840, 1603}, 3840, 2160, true));
    EXPECT_FALSE(ExternalRequest::Create(method, 0, 3840, 2160, {0, 0, 3840, 2160},
                                         {0, 0, 3840, 2160}, 3840, 2160, true));
    EXPECT_TRUE(ExternalRequest::Create(method, 0, 720, 480, {0, 0, 720, 480},
                                        {0, 0, 3840, 2160}, 3840, 2160, true));
    EXPECT_TRUE(ExternalRequest::Create(method, 1, 1920, 1080, {0, 0, 1920, 1080},
                                        {0, 0, 2560, 1440}, 2560, 1440, true));
    EXPECT_TRUE(ExternalRequest::Create(method, 1, 1920, 1080, {0, 0, 1920, 1080},
                                        {0, 0, 1920, 1100}, 1920, 1100, true));
    EXPECT_TRUE(ExternalRequest::Create(method, 1, 2000, 1000, {0, 0, 2000, 1000},
                                        {0, 0, 2020, 1010}, 2020, 1010, true));
  }

  EXPECT_TRUE(IsMinorExternalEnlargement(2000, 1000, 2019.8f, 1000));
  EXPECT_FALSE(ExternalRequest::Create(EXTERNAL_FIRST, 1, 2000, 1000, {0, 0, 2000, 1000},
                                       {0.1f, 0, 2019.9f, 1000}, 2020, 1000, true));
  EXPECT_TRUE(ExternalRequest::Create(EXTERNAL_FIRST, 1, 3832, 1600, {0, 0, 3832, 1600},
                                      {0, 0, 3840, 1603}, 3840, 2160));
  EXPECT_FALSE(ExternalRequest::Create(EXTERNAL_FIRST, 1, 3840, 1600, {4, 0, 3836, 1600},
                                       {0, 0, 3840, 1603}, 3840, 2160, true));
}

TEST(TestExternalUpscaler, ViewportCropDoesNotRekeySameGeometry)
{
  const auto first = ExternalRequest::Create(23, 1, 1920, 1080, {0, 0, 1800, 1000},
                                             {0, 0, 3840, 2160}, 3840, 2160);
  const auto second = ExternalRequest::Create(23, 1, 1920, 1080, {120, 80, 1920, 1080},
                                              {0, 0, 3840, 2160}, 3840, 2160);
  ASSERT_TRUE(first && second);
  EXPECT_EQ(first->key, second->key);
  EXPECT_NE(first->crop, second->crop);
  const auto visible = ExternalRequest::Create(23, 0, 1920, 1080, {0, 0, 1920, 1080},
                                               {-1920, 0, 1920, 2160}, 3840, 2160);
  ASSERT_TRUE(visible);
  EXPECT_EQ(visible->key.targetWidth, 1920);
  EXPECT_EQ(visible->crop, (std::array<int, 4>{960, 0, 960, 1080}));
}

TEST(TestExternalUpscaler, UnknownProfileSignalAndInvalidGeometryRejected)
{
  EXPECT_FALSE(ExternalRequest::Create(22, 0, 1920, 1080, {0, 0, 1920, 1080},
                                       {0, 0, 3840, 2160}, 3840, 2160));
  EXPECT_FALSE(ExternalRequest::Create(23, 2, 1920, 1080, {0, 0, 1920, 1080},
                                       {0, 0, 3840, 2160}, 3840, 2160));
  EXPECT_FALSE(ExternalRequest::Create(23, 1, 1920, 1080, {0, 0, 1920, 1200},
                                       {0, 0, 3840, 2160}, 3840, 2160));
}

TEST(TestExternalUpscaler, SignalDomainAndAdapterAdmission)
{
  EXPECT_EQ(ExternalSignal(false, false, false, false, 8), 0);
  EXPECT_EQ(ExternalSignal(true, true, false, false, 10), 1);
  EXPECT_EQ(ExternalSignal(true, false, true, false, 10), 1);
  EXPECT_EQ(ExternalSignal(true, true, false, true, 10), 1);
  EXPECT_EQ(ExternalSignal(false, false, false, true, 8), 0);
  EXPECT_EQ(ExternalSignal(false, false, false, false, 10), 0);
  EXPECT_EQ(ExternalSignal(true, false, true, false, 8), 1);
  EXPECT_EQ(ExternalSignal(true, true, false, false, 8), -1);
  EXPECT_FALSE(ExternalNeedsAdapter(false, false, false, 8));
  EXPECT_FALSE(ExternalNeedsAdapter(true, false, false, 10));
  EXPECT_TRUE(ExternalNeedsAdapter(false, false, false, 10));
  EXPECT_TRUE(ExternalNeedsAdapter(true, true, false, 10));
  EXPECT_TRUE(ExternalNeedsAdapter(true, false, true, 10));
}

TEST(TestExternalUpscaler, RequiresEveryDeclaredPassInCurrentRender)
{
  ExternalPasses passes;
  ASSERT_TRUE(passes.Load("//!DESC first\r\n//!DESC second\n"));
  passes.Record("ordinary scaling");
  passes.Record("first");
  EXPECT_EQ(passes.Seen(), 1u);
  EXPECT_EQ(passes.Expected(), 2u);
  EXPECT_FALSE(passes.AllExecuted());
  passes.Record("second");
  EXPECT_EQ(passes.Seen(), 2u);
  EXPECT_TRUE(passes.AllExecuted());
  passes.Reset();
  EXPECT_FALSE(passes.AllExecuted());
  EXPECT_FALSE(passes.Load("//!DESC duplicate\n//!DESC duplicate\n"));
  EXPECT_FALSE(passes.Load("//!DESC  \n"));
  EXPECT_FALSE(passes.Load("no pass declarations"));
}

TEST(TestExternalUpscaler, NativeLegacyColourAdmission)
{
  EXPECT_TRUE(NativeSpatialTagsSupported(false, 8, AVCOL_PRI_SMPTE170M, AVCOL_TRC_SMPTE170M));
  EXPECT_TRUE(NativeSpatialTagsSupported(false, 8, AVCOL_PRI_BT470BG, AVCOL_TRC_GAMMA28));
  EXPECT_TRUE(NativeSpatialTagsSupported(false, 8, AVCOL_PRI_BT709, AVCOL_TRC_IEC61966_2_1));
  EXPECT_TRUE(NativeSpatialTagsSupported(false, 10, AVCOL_PRI_BT2020, AVCOL_TRC_BT2020_10));
  EXPECT_FALSE(NativeSpatialTagsSupported(false, 8, AVCOL_PRI_BT709, AVCOL_TRC_LOG));
  EXPECT_FALSE(NativeSpatialTagsSupported(false, 12, AVCOL_PRI_BT709, AVCOL_TRC_BT709));
  EXPECT_TRUE(NativeSpatialTagsSupported(true, 8, AVCOL_PRI_BT2020, AVCOL_TRC_ARIB_STD_B67));
  EXPECT_FALSE(NativeSpatialTagsSupported(true, 8, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084));
  EXPECT_TRUE(NativeSpatialTagsSupported(true, 10, AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084));
}
