/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "settings/CB1SettingsReset.h"

#include <gtest/gtest.h>

TEST(TestCB1SettingsReset, ResetsAllOwnedValuesExceptTvCalibration)
{
  for (const auto* id : {"dvbridge.outputmode", "dvbridge.hdr10source", "dvbridge.hdr10plussource",
                         "dvbridge.hybridsource", "dvbridge.hlgsource", "dvbridge.sdrsource",
                         "dvbridge.masteroutput", "dvbridge.hdr10method", "dvbridge.sdrgamutvalue",
                         "dvbridge.sdrpreset", "dvbridge.sdrpeak", "dvbridge.sdrgamma",
                         "dvbridge.sdrblack", "dvbridge.lldvformatvalue", "dvbridge.enhancedinfo",
                         "dvbridge.startupmode", "dvbridge.disablel2", "dvbridge.disablel5",
                         "dvbridge.cmv40",
                         "dvbridge.cmv40trigger", "dvbridge.cmv40headroom", "dvbridge.felupscaling",
                         "dvbridge.futurepreference"})
    EXPECT_TRUE(CB1::IsResettableSetting(id, SettingType::Integer)) << id;

  for (const auto* id : {"dvbridge.tvpeak", "dvbridge.tvpanel", "dvbridge.tvgamut",
                         "dvbridge.expertpeak", "dvbridge.expertgamut", "dvbridge.expertblack",
                         "dvbridge.expertblackcustom", "dvbridge.expertblackcustomset", "dvbridge.displaytargetpeak",
                         "dvbridge.displaytargetblack", "dvbridge.displaytargetgamut",
                         "dvbridge.displaytargetlldv", "dvbridge.tvprofilemigrated"})
    EXPECT_FALSE(CB1::IsResettableSetting(id, SettingType::Integer)) << id;
}

TEST(TestCB1SettingsReset, IncludesOnlyExplicitlyOwnedSettingsOutsideDvbridge)
{
  for (const auto* id : {"videoplayer.upscaler1080pandabove", "videoplayer.upscalerbelow1080p",
                         "subtitles.bitmapauthoring", "subtitles.bitmapplacement",
                         "subtitles.bitmapoffset", "subtitles.bitmapzoom",
                         "subtitles.bitmapsdrbrightness", "subtitles.bitmapsdrsaturation",
                         "subtitles.bitmaphdrbrightness", "subtitles.bitmaphdrsaturation",
                         "audiooutput.dolbydialnorm", "audiooutput.atmosdialnorm",
                         "audiooutput.truehddialnorm",
                         "audiooutput.dtsdialnorm", "videoscreen.colorrange",
                         "videoscreen.colorformat", "videoscreen.maxbpc", "debug.cb1logdetail"})
    EXPECT_TRUE(CB1::IsResettableSetting(id, SettingType::Integer)) << id;

  for (const auto* id : {"videoscreen.displayprofile", "videoscreen.screenmode", "videoscreen.monitor",
                         "videoscreen.limitedrange", "audiooutput.audiodevice",
                         "audiooutput.passthrough", "locale.language", "debug.showloginfo",
                         "filelists.confirmfiledeletion", "subtitles.font", "videoplayer.usevaapi",
                         "dvbridgefake.outputmode"})
    EXPECT_FALSE(CB1::IsResettableSetting(id, SettingType::Integer)) << id;
}

TEST(TestCB1SettingsReset, NeverResetsActions)
{
  for (const auto* id : {"dvbridge.resetsettings", "dvbridge.playback", "dvbridge.configureprofile",
                         "dvbridge.lldvformat", "dvbridge.sdrgamut"})
    EXPECT_FALSE(CB1::IsResettableSetting(id, SettingType::Action)) << id;
}

TEST(TestCB1SettingsReset, PreservesStudioActivation)
{
  EXPECT_FALSE(CB1::IsResettableSetting("dvbridge.studio", SettingType::Boolean));
  EXPECT_TRUE(CB1::IsResettableSetting("dvbridge.processingtweaks", SettingType::Boolean));
  EXPECT_FALSE(CB1::IsResettableSetting("services.webserverpassword", SettingType::String));
}
