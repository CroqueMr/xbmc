/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDInputStreamBluray.h"

#include "BlurayClipClock.h"

#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDCodecs/Overlay/DVDOverlayImage.h"
#include "DVDInputStreamBlurayFile.h"
#include "FileItem.h"
#include "IVideoPlayer.h"
#include "LangInfo.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "filesystem/BlurayCallback.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/bluray/MPLSParser.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/Geometry.h"
#include "utils/LanguageTag.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"
#include "video/VideoFileItemClassify.h"
#include "video/VideoInfoTag.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <ranges>
#include <string>
#include <vector>

#include <libbluray/bluray-version.h>
#include <libbluray/bluray.h>
#include <libbluray/clpi_data.h>
#include <libbluray/log_control.h>

#define LIBBLURAY_BYTESEEK 0

using namespace KODI;
using namespace std::chrono_literals;

// PSR24 bit 5 promises BD-J while outputting stereo. The bundled BD-J runtime
// supplies no DirectDrawS3D stereo planes; retain MVC and all other capabilities.
// Revisit this bit only when that runtime implements the corresponding service.
constexpr uint32_t BLURAY_3D_CAPABILITIES = 0xffffffffu & ~0x20u;


namespace
{
/*! libbluray skips an aligned unit (6144 bytes) it cannot read and reports each one. This many in
    a row, about 6 MB, is a disc that has gone rather than a damaged patch to play past */
constexpr unsigned int MAX_CONSECUTIVE_READ_ERRORS{1000};
} // namespace

static int read_blocks(void* handle, void* buf, int lba, int num_blocks)
{
  CDVDInputStreamBluray* blurayStream = reinterpret_cast<CDVDInputStreamBluray*>(handle);
  if (!blurayStream)
    return -1;
  return blurayStream->ReadBlocks(reinterpret_cast<uint8_t*>(buf), lba, num_blocks);
}

static void bluray_overlay_cb(void *this_gen, const BD_OVERLAY * ov)
{
  static_cast<CDVDInputStreamBluray*>(this_gen)->OverlayCallback(ov);
}

#ifdef HAVE_LIBBLURAY_BDJ
void  bluray_overlay_argb_cb(void *this_gen, const struct bd_argb_overlay_s * const ov)
{
  static_cast<CDVDInputStreamBluray*>(this_gen)->OverlayCallbackARGB(ov);
}
#endif

CDVDInputStreamBluray::CDVDInputStreamBluray(IVideoPlayer* player, const CFileItem& fileitem) :
  CDVDInputStream(DVDSTREAM_TYPE_BLURAY, fileitem), m_player(player)
{
  m_content = "video/x-mpegts";
  memset(&m_event, 0, sizeof(m_event));
#ifdef HAVE_LIBBLURAY_BDJ
  memset(&m_argb,  0, sizeof(m_argb));
#endif
}

CDVDInputStreamBluray::~CDVDInputStreamBluray()
{
  Close();
}

void CDVDInputStreamBluray::Abort()
{
  m_aborted = true;
}

bool CDVDInputStreamBluray::IsEOF()
{
  return false;
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleFromState(const std::string& xmlstate)
{
  BlurayState blurayState;
  if (!m_blurayStateSerializer.XMLToBlurayState(blurayState, xmlstate))
  {
    CLog::LogF(LOGWARNING, "Failed to deserialize Bluray state");
    return nullptr;
  }
  return bd_get_playlist_info(m_bd, blurayState.playlistId, 0);
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleLongest()
{
  int titles = bd_get_titles(m_bd, TITLES_RELEVANT, 0);

  BLURAY_TITLE_INFO *s = nullptr;
  for(int i=0; i < titles; i++)
  {
    BLURAY_TITLE_INFO *t = bd_get_title_info(m_bd, i, 0);
    if(!t)
    {
      CLog::Log(LOGDEBUG, "get_main_title - unable to get title {}", i);
      continue;
    }
    if(!s || s->duration < t->duration)
      std::swap(s, t);

    if(t)
      bd_free_title_info(t);
  }
  return s;
}

BLURAY_TITLE_INFO* CDVDInputStreamBluray::GetTitleFile(const std::string& filename)
{
  unsigned int playlist;
  if(sscanf(filename.c_str(), "%05u.mpls", &playlist) != 1)
  {
    CLog::Log(LOGERROR, "get_playlist_title - unsupported playlist file selected {}",
              CURL::GetRedacted(filename));
    return nullptr;
  }

  return bd_get_playlist_info(m_bd, playlist, 0);
}


bool CDVDInputStreamBluray::Open()
{
  if(m_player == nullptr)
    return false;

  std::string strPath(m_item.GetDynPath());
  std::string filename;
  std::string root;

  bool openStream = false;
  bool openDisc = false;
  bool resumable = true;

  // The item was selected via the simple menu
  if (URIUtils::IsProtocol(strPath, "bluray"))
  {
    CURL url(strPath);
    root = url.GetHostName();
    filename = URIUtils::GetFileName(url.GetFileName());

    // Check whether disc is AACS protected
    CURL url2(root);
    CFileItem item(url2, false);
    openDisc = VIDEO::IsProtectedBlurayDisc(item);

    // check for a menu call for an image file
    if (StringUtils::EqualsNoCase(filename, "menu") &&
        !(m_item.GetStartOffset() == STARTOFFSET_RESUME && m_item.IsResumable()))
    {
      resumable = false;

      // Remove udf:// if present
      if (url2.IsProtocol("udf"))
      {
        item.SetPath(url2.GetHostName());
        openDisc = VIDEO::IsProtectedBlurayDisc(item);
      }

      if (item.IsDiscImage())
      {
        if (!OpenStream(item))
          return false;

        openStream = true;
        root = item.GetDynPath();
      }
    }
  }
  else if (m_item.IsDiscImage())
  {
    if (!OpenStream(m_item))
      return false;

    openStream = true;

    root = m_item.GetDynPath();
  }
  else if (VIDEO::IsProtectedBlurayDisc(m_item))
  {
    openDisc = true;
  }
  else
  {
    strPath = URIUtils::GetDirectory(strPath);
    URIUtils::RemoveSlashAtEnd(strPath);

    if(URIUtils::GetFileName(strPath) == "PLAYLIST")
    {
      strPath = URIUtils::GetDirectory(strPath);
      URIUtils::RemoveSlashAtEnd(strPath);
    }

    if(URIUtils::GetFileName(strPath) == "BDMV")
    {
      strPath = URIUtils::GetDirectory(strPath);
      URIUtils::RemoveSlashAtEnd(strPath);
    }
    root = strPath;
    // Use the resolved (dynamic) path so playlist selectors survive plugin
    // resolution and library .strm playback. m_item.GetPath() returns the
    // original library reference (e.g. .strm file) which has no .mpls
    // extension, causing the MPLS title selector to be lost and playback
    // to fall through to navigation/main-feature mode.
    filename = URIUtils::GetFileName(m_item.GetDynPath());
  }

  // Stream mode gives libbluray blocks, but Kodi's MPLS reader still needs a
  // filesystem root. Both direct images and menu entries use the image's UDF view.
  if (openStream)
  {
    CURL udfUrl("udf://");
    udfUrl.SetHostName(root);
    root = udfUrl.Get();
  }

  // Keep the VFS form, including any trailing slash, before it is trimmed below - a
  // udf:// root needs it to parse back into protocol and host name.
  m_vfsRoot = root;

  // root should not have trailing slash
  URIUtils::RemoveSlashAtEnd(root);

  bd_set_debug_handler(CBlurayCallback::bluray_logger);
  bd_set_debug_mask(DBG_CRIT | DBG_BLURAY | DBG_NAV);

  m_bd = bd_init();

  if (!m_bd)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to initialize libbluray");
    return false;
  }

  SetupPlayerSettings();

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - opening {}", CURL::GetRedacted(root));

  if (openStream)
  {
    if (!bd_open_stream(m_bd, this, read_blocks))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in stream mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  else if (openDisc)
  {
    // This special case is required for opening original AACS protected Blu-ray discs. Otherwise
    // things like Bus Encryption might not be handled properly and playback will fail.
    m_rootPath = root;
    if (!bd_open_disc(m_bd, root.c_str(), nullptr))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in disc mode",
                CURL::GetRedacted(root));
      return false;
    }
  }
  else
  {
    m_rootPath = root;

#if defined(HAS_UDFREAD)
    // Only in files mode does libbluray reach the disc through Kodi's filesystem, opening a dozen
    // or so files and directories on it, and then the clips as they play. On a disc image each of
    // those opens would otherwise re-mount the image's UDF volume, so keep it mounted for as long
    // as the disc is open. (Stream mode reads the image itself, disc mode is a physical disc.)
    m_udfMount.emplace(root);
#endif

    if (!bd_open_files(m_bd, &m_rootPath, CBlurayCallback::dir_open, CBlurayCallback::file_open))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to open {} in files mode",
                CURL::GetRedacted(root));
      return false;
    }
  }

  bd_get_event(m_bd, nullptr);

  const BLURAY_DISC_INFO *disc_info = bd_get_disc_info(m_bd);

  if (!disc_info)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - bd_get_disc_info() failed");
    return false;
  }

  // Automatic profile initialization overwrites PSR24 as well. Reapply the actual
  // bundled runtime capability before disc code chooses its Java/HDMV menu path.
  if (!bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_3D_CAP, BLURAY_3D_CAPABILITIES))
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to set 3D player capabilities");
    return false;
  }

  // libbluray's automatic profile initialization also supplies optimistic display
  // capabilities. Replace only PSR23, after opening and before starting disc code,
  // when the window backend can report the formats its connected output can drive.
  if (const auto* windowSystem = CServiceBroker::GetWinSystem())
  {
    if (const auto capabilities = windowSystem->GetBluray3DDisplayCapabilities();
        capabilities && !bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_DISPLAY_CAP,
                                               *capabilities))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to set display capabilities");
      return false;
    }
  }

  m_stereoscopicDisc = disc_info->content_exist_3D != 0;

  if (disc_info->bluray_detected)
  {
#if (BLURAY_VERSION > BLURAY_VERSION_CODE(1,0,0))
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - Disc name           : {}",
              disc_info->disc_name ? disc_info->disc_name : "");
#endif
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - First Play supported: {}",
              disc_info->first_play_supported);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - Top menu supported  : {}",
              disc_info->top_menu_supported);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - HDMV titles         : {}",
              disc_info->num_hdmv_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD-J titles         : {}",
              disc_info->num_bdj_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD-J handled        : {}",
              disc_info->bdj_handled);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - UNSUPPORTED titles  : {}",
              disc_info->num_unsupported_titles);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - AACS detected       : {}",
              disc_info->aacs_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - libaacs detected    : {}",
              disc_info->libaacs_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - AACS handled        : {}",
              disc_info->aacs_handled);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD+ detected        : {}",
              disc_info->bdplus_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - libbdplus detected  : {}",
              disc_info->libbdplus_detected);
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - BD+ handled         : {}",
              disc_info->bdplus_handled);
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1,0,0))
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::Open - no menus (libmmbd, or profile 6 bdj)  : {}",
              disc_info->no_menu_support);
#endif
  }
  else
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - BluRay not detected");

  if (disc_info->aacs_detected && !disc_info->aacs_handled)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Media stream scrambled/encrypted with AACS");
    m_player->OnDiscNavResult(nullptr, BD_EVENT_ENC_ERROR);
    return false;
  }

  if (disc_info->bdplus_detected && !disc_info->bdplus_handled)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Media stream scrambled/encrypted with BD+");
    m_player->OnDiscNavResult(nullptr, BD_EVENT_ENC_ERROR);
    return false;
  }

  if (URIUtils::HasExtension(filename, ".mpls"))
  {
    m_navmode = false;
    m_titleInfo = GetTitleFile(filename);
  }
  else if (resumable && m_item.GetStartOffset() == STARTOFFSET_RESUME && m_item.IsResumable())
  {
    m_navmode = false;
    m_titleInfo = GetTitleFromState(m_item.GetVideoInfoTag()->GetResumePoint().playerState);
  }
  else
  {
    m_navmode = true;
    if (!disc_info->first_play_supported)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Can't play disc in HDMV navigation mode - First Play title not supported");
      m_navmode = false;
    }

    if (m_navmode && disc_info->num_unsupported_titles > 0) {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - Unsupported titles found - Some titles can't be played in navigation mode");
    }

    if(!m_navmode)
      m_titleInfo = GetTitleLongest();
  }

  if (m_navmode)
  {
#ifdef HAVE_DVBRIDGE
    // The demuxer carries the authored PTS window to both video consumers.
    if (!bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_DV_VIDEO_PREROLL, 1))
      return false;
#endif

    bd_register_overlay_proc (m_bd, this, bluray_overlay_cb);
#ifdef HAVE_LIBBLURAY_BDJ
    bd_register_argb_overlay_proc (m_bd, this, bluray_overlay_argb_cb, nullptr);
#endif

#if defined(BD_BDJ_PRESENTATION_TIMING)
    bd_bdj_set_presentation_timing(m_bd, 1);
#endif
#if defined(BD_HDMV_END_HOLD)
    bd_hdmv_set_end_hold(m_bd, 1);
#endif
#if defined(BD_HDMV_GRAPHICS_HOLD)
    bd_hdmv_set_graphics_hold(m_bd, 1);
#endif
    if(bd_play(m_bd) <= 0)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed play disk {}",
                CURL::GetRedacted(strPath));
      return false;
    }
    m_hold = HOLD_DATA;
  }
  else
  {
    if(!m_titleInfo)
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to get title info");
      return false;
    }

    if(!bd_select_playlist(m_bd, m_titleInfo->playlist))
    {
      CLog::Log(LOGERROR, "CDVDInputStreamBluray::Open - failed to select playlist {}",
                m_titleInfo->idx);
      return false;
    }
    m_clip = nullptr;
  }

  // For playlist/chapter watch time
  m_startWatchTime = std::chrono::steady_clock::now();

  // Process any events that occurred during opening
  while (bd_get_event(m_bd, &m_event))
    ProcessEvent();

  // Selecting a playlist normally raises BD_EVENT_PLAYLIST, which is where the 3D
  // information is picked up. Cover the case where it did not.
  if (!m_playlistInfoValid && m_titleInfo)
  {
    m_playlist = m_titleInfo->playlist;
    UpdatePlaylistInformation();
  }

  return true;
}

// close file and reset everything
void CDVDInputStreamBluray::Close()
{
  FreeTitleInfo();

  if(m_bd)
  {
    bd_register_overlay_proc(m_bd, nullptr, nullptr);
    bd_close(m_bd);
  }

  m_bd = nullptr;
  m_audioStreamNumber = 0;
  m_pgStreamNumber = 0;
  m_preferredAudio = 0;
  m_preferredPg = 0;
  ClearPendingSelections();
  m_pstream.reset();
  m_rootPath.clear();

#if defined(HAS_UDFREAD)
  // Released last, as the files opened from the volume are closed above
  m_udfMount.reset();
#endif
}

void CDVDInputStreamBluray::FreeTitleInfo()
{
  if (m_titleInfo)
    bd_free_title_info(m_titleInfo);

  m_titleInfo = nullptr;
  m_clip = nullptr;
  m_lastReadEnd = 0;
  FreeClipInfo();
}

void CDVDInputStreamBluray::FreeClipInfo()
{
  if (m_clipInfo)
    bd_free_clpi(m_clipInfo);

  m_clipInfo = nullptr;
}

void CDVDInputStreamBluray::UpdateClipInfo(unsigned int playItem)
{
  FreeClipInfo();

  // A copy of the .clpi libbluray read when it opened the title, so this costs no disc access.
  // The play items of the playlist being played and the clips of the open title are both in the
  // order the .mpls lists them, so the index of one is the index of the other.
  m_clipInfo = bd_get_clpi(m_bd, playItem);
  if (!m_clipInfo)
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::UpdateClipInfo - no clip information for play item {} - the "
              "streams the playlist does not present will have no language",
              playItem);
}

void CDVDInputStreamBluray::ProcessEvent() {

  // The last data/still transition owns the state, even without DISCONTINUITY.
  if (m_hold == HOLD_STILL &&
      (m_event.event == BD_EVENT_SEEK || m_event.event == BD_EVENT_TITLE ||
       m_event.event == BD_EVENT_ANGLE || m_event.event == BD_EVENT_PLAYLIST ||
       m_event.event == BD_EVENT_PLAYITEM))
    m_hold = HOLD_HELD;

  int pid = -1;
  switch (m_event.event) {

   /* errors */

  case BD_EVENT_ERROR:
    switch (m_event.param)
    {
    case BD_ERROR_HDMV:
    case BD_ERROR_BDJ:
      m_player->OnDiscNavResult(nullptr, BD_EVENT_MENU_ERROR);
      break;
    default:
      break;
    }
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_ERROR: Fatal error. Playback can't be continued.");
    m_hold = HOLD_ERROR;
    break;

  case BD_EVENT_READ_ERROR:
    ++m_readErrors;
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_READ_ERROR ({} in a row)", m_readErrors);
    if (m_readErrors == MAX_CONSECUTIVE_READ_ERRORS)
      CLog::Log(LOGERROR,
                "CDVDInputStreamBluray - Giving up after {} read errors in a row, the disc may "
                "have been removed. Playback can't be continued.",
                m_readErrors);
    break;

  case BD_EVENT_ENCRYPTED:
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_EVENT_ENCRYPTED");
    switch (m_event.param)
    {
    case BD_ERROR_AACS:
      CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_ERROR_AACS");
      break;
    case BD_ERROR_BDPLUS:
      CLog::Log(LOGERROR, "CDVDInputStreamBluray - BD_ERROR_BDPLUS");
      break;
    default:
      break;
    }
    m_hold = HOLD_ERROR;
    m_player->OnDiscNavResult(nullptr, BD_EVENT_ENC_ERROR);
    break;

  /* playback control */

  case BD_EVENT_SEEK:
    m_hdmvPresentedTime = UINT64_MAX;
    m_hdmvEndPending = false;
    m_hdmvEndReleased = false;
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SEEK");
    //m_player->OnDVDNavResult(nullptr, 1);
    //bd_read_skip_still(m_bd);
    //m_hold = HOLD_HELD;
    break;

  case BD_EVENT_STILL_TIME:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_STILL_TIME {}", m_event.param);
    pid = m_event.param;
    m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_STILL_TIME);
    m_hold = HOLD_STILL;
    break;

  case BD_EVENT_STILL:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_STILL {}", m_event.param);

    pid = m_event.param;

    if (pid == 0)
      m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_STILL);
    break;

  case BD_EVENT_DISCONTINUITY:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_DISCONTINUITY");
    m_player->OnDiscNavResult(&m_event.param, BD_EVENT_DISCONTINUITY);
    m_hold = HOLD_NONE;
    break;

    /* playback position */

  case BD_EVENT_ANGLE:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_ANGLE {}", m_event.param);
    ClearPendingSelections();
    m_angle = m_event.param;

    if (m_playlist <= MAX_PLAYLIST_ID)
    {
      FreeTitleInfo();
      m_titleInfo = bd_get_playlist_info(m_bd, m_playlist, m_angle);
    }
    break;

  case BD_EVENT_END_OF_TITLE:
    ClearPendingSelections();
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_END_OF_TITLE {}", m_event.param);
#if defined(BD_BDJ_PRESENTATION_TIMING)
    m_bdjWaitingForPlaylist = IsBdjTitle();
    m_bdjEndSequence = m_bdjWaitingForPlaylist ? bd_bdj_pending_seq(m_bd) : 0;
#endif
#if defined(BD_HDMV_END_HOLD)
    if (m_event.param == 1)
    {
      m_hdmvEndPending = true;
      break;
    }
#endif
    /* when a title ends, playlist WILL eventually change */
    FreeTitleInfo();
    break;

#if defined(BD_HDMV_END_HOLD)
  case BD_EVENT_HDMV_PROGRAM_END:
    m_hdmvEndReleased = false;
    m_hdmvProgramEnded = true;
    break;
#endif

  case BD_EVENT_TITLE:
  {
    ++m_playlistGeneration;
    ClearPendingSelections();
    m_hdmvPresentedTime = UINT64_MAX;
    m_hdmvProgramEnded = false;
    m_hdmvEndPending = false;
    m_hdmvEndReleased = false;
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_TITLE {}", m_event.param);
    const BLURAY_DISC_INFO* disc_info = bd_get_disc_info(m_bd);

    m_menu = false;
    m_isInMainMenu = false;

    if (m_event.param == BLURAY_TITLE_TOP_MENU)
    {
      m_title = disc_info->top_menu;
      m_menu = true;
      m_isInMainMenu = true;
    }
    else if (m_event.param == BLURAY_TITLE_FIRST_PLAY)
      m_title = disc_info->first_play;
    else if (m_event.param <= disc_info->num_titles)
      m_title = disc_info->titles[m_event.param];
    else
      m_title = nullptr;

#if defined(BD_BDJ_PRESENTATION_TIMING)
    // An HDMV title runs only when bd_read_ext pumps its VM. Waiting for
    // Java to select a playlist here would prevent the new title running.
    if (m_bdjWaitingForPlaylist && m_title && !m_title->bdj)
    {
      m_bdjWaitingForPlaylist = false;
      m_bdjEndSequence = 0;
      m_hdmvEndReleased = true;
    }
#endif
    break;
  }
  case BD_EVENT_PLAYLIST:
    ++m_playlistGeneration;
    ClearPendingSelections();
    m_hdmvPresentedTime = UINT64_MAX;
    m_hdmvProgramEnded = false;
    m_hdmvEndPending = false;
    m_hdmvEndReleased = false;
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYLIST {}", m_event.param);
#if defined(BD_BDJ_PRESENTATION_TIMING)
    m_bdjWaitingForPlaylist = false;
    m_bdjEndSequence = 0;
#endif
    m_playlist = m_event.param;
    FreeTitleInfo();
    m_titleInfo = bd_get_playlist_info(m_bd, m_playlist, m_angle);
    m_playItem = 0;
    UpdatePlaylistInformation();
    break;

  case BD_EVENT_PLAYITEM:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYITEM {}", m_event.param);
    m_playItem = m_event.param;
    if (m_titleInfo && m_event.param < m_titleInfo->clip_count)
    {
      m_clip = &m_titleInfo->clips[m_event.param];
      UpdateClipInfo(m_event.param);
      UpdateGraphicsDynamicRange();
      // A shorter clip may have selected a fallback for just that play item.
      if (!m_navmode && m_preferredAudio && m_preferredAudio <= m_clip->audio_stream_count)
        m_audioStreamNumber = m_preferredAudio;
      if (!m_navmode && m_preferredPg && m_preferredPg <= m_clip->pg_stream_count)
        m_pgStreamNumber = m_preferredPg;
      if (m_audioStreamNumber)
        UpdateSelectedStream(true);
      if (m_pgStreamNumber)
        UpdateSelectedStream(false);
    }
    else
    {
      m_clip = nullptr;
      FreeClipInfo();
    }
    break;

  case BD_EVENT_CHAPTER:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_CHAPTER {}", m_event.param);
    break;

    /* stream selection */

  case BD_EVENT_AUDIO_STREAM:
    if (!FollowsDiscStream(true))
      break;
    m_audioStreamNumber = m_event.param;
    UpdateSelectedStream(true);
    break;

  case BD_EVENT_PG_TEXTST:
    // A playlist seek can replay the disc default after Kodi enabled a track.
    if (!m_navmode && m_preferredPg)
      break;
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PG_TEXTST {}", m_event.param);
    pid = m_event.param;
    m_player->OnDiscNavResult(static_cast<void*>(&pid), BD_EVENT_PG_TEXTST);
    break;

  case BD_EVENT_PG_TEXTST_STREAM:
    if (!FollowsDiscStream(false))
      break;
    m_pgStreamNumber = m_event.param;
    UpdateSelectedStream(false);
    break;

  case BD_EVENT_MENU:
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_MENU {}", m_event.param);
    const BLURAY_DISC_INFO* discInfo = bd_get_disc_info(m_bd);
    const bool topMenu = m_title && discInfo && m_title == discInfo->top_menu;
    // BD-J plane INIT also emits MENU=1 without visible pixels. The top title,
    // unlike an ordinary BD-J title, remains an explicit navigation owner.
    m_menu = m_event.param != 0 && (topMenu || !m_title || !m_title->bdj);
    m_isInMainMenu = m_menu && (topMenu || m_isInMainMenu);
    uint32_t visible = m_menu || m_menuShows;
    m_player->OnDiscNavResult(&visible, BD_EVENT_MENU);
    break;
  }

#if defined(BD_BDJ_WAITING_FOR_PLAYLIST)
  case BD_EVENT_BDJ_GRAPHICS:
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - current BD-J title has visible graphics");
    break;
#endif

  case BD_EVENT_IDLE:
    KODI::TIME::Sleep(100ms);
    break;

  case BD_EVENT_SOUND_EFFECT:
  {
    BLURAY_SOUND_EFFECT effect;
    if (bd_get_sound_effect(m_bd, m_event.param, &effect) <= 0)
    {
      CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SOUND_EFFECT {} not valid",
                m_event.param);
    }
    else
    {
      CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_SOUND_EFFECT {}", m_event.param);
    }
  }

  case BD_EVENT_IG_STREAM:
  case BD_EVENT_SECONDARY_AUDIO:
  case BD_EVENT_SECONDARY_AUDIO_STREAM:
  case BD_EVENT_SECONDARY_VIDEO:
  case BD_EVENT_SECONDARY_VIDEO_SIZE:
  case BD_EVENT_SECONDARY_VIDEO_STREAM:
  case BD_EVENT_PLAYMARK:
  case BD_EVENT_KEY_INTEREST_TABLE:
  case BD_EVENT_UO_MASK_CHANGED:
    break;

  case BD_EVENT_PLAYLIST_STOP:
    ClearPendingSelections();
#if defined(BD_BDJ_PRESENTATION_TIMING)
    if (IsBdjTitle())
    {
      m_bdjPlaylistJump = !m_bdjWaitingForPlaylist;
      m_hold = HOLD_HELD;
      break;
    }
#endif
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - BD_EVENT_PLAYLIST_STOP: flush buffers");
    m_player->OnDiscNavResult(nullptr, BD_EVENT_PLAYLIST_STOP);
    break;
  case BD_EVENT_NONE:
    break;

  default:
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - unhandled libbluray event {} [param {}]",
              m_event.event, m_event.param);
    break;
  }

  /* event has been consumed */
  m_event.event = BD_EVENT_NONE;
}

bool CDVDInputStreamBluray::CanContinuePlayItem(uint32_t next) const
{
  if (!m_playlistInfoValid || !m_titleInfo || next == 0 || next - 1 != m_playItem ||
      next >= m_titleInfo->clip_count || next >= m_playlistInfo.playItems.size() ||
      IsStereoscopic())
    return false;

  // libbluray treats MPLS connection conditions 5 and 6 as seamless.
  const auto connection = static_cast<unsigned>(m_playlistInfo.playItems[next].connectionCondition);
  if (connection != 5 && connection != 6)
    return false;

  const auto& current = m_titleInfo->clips[m_playItem];
  const auto& incoming = m_titleInfo->clips[next];
  // Dual-layer preroll and pairing keep a presentation window per play item.
  if (current.still_mode != BLURAY_STILL_NONE || current.dv_stream_count ||
      incoming.dv_stream_count || !current.video_stream_count)
    return false;

  const auto sameStreams = [](const BLURAY_STREAM_INFO* left, unsigned leftCount,
                              const BLURAY_STREAM_INFO* right, unsigned rightCount) {
    if (leftCount != rightCount)
      return false;
    if (!leftCount)
      return true;
    return left && right &&
           std::equal(left, left + leftCount, right,
                      [](const BLURAY_STREAM_INFO& a, const BLURAY_STREAM_INFO& b) {
                        return a.pid == b.pid && a.coding_type == b.coding_type &&
                               a.format == b.format && a.rate == b.rate && a.aspect == b.aspect &&
                               a.subpath_id == b.subpath_id && a.char_code == b.char_code &&
                               a.dynamic_range_type == b.dynamic_range_type &&
                               a.color_space == b.color_space && a.cr_flag == b.cr_flag &&
                               a.hdr_plus_flag == b.hdr_plus_flag;
                      });
  };
  return sameStreams(current.video_streams, current.video_stream_count,
                     incoming.video_streams, incoming.video_stream_count) &&
         sameStreams(current.audio_streams, current.audio_stream_count,
                     incoming.audio_streams, incoming.audio_stream_count) &&
         sameStreams(current.pg_streams, current.pg_stream_count,
                     incoming.pg_streams, incoming.pg_stream_count);
}

bool CDVDInputStreamBluray::IsSequentialClipRead(uint64_t position) const
{
  if (!m_titleInfo || m_event.param >= m_titleInfo->clip_count)
    return false;

  uint64_t itemStart = 0;
  for (unsigned int i = 0; i < m_event.param; ++i)
    itemStart += uint64_t{m_titleInfo->clips[i].pkt_count} * 192;
  return KODI::BLURAY::IsSequentialClipRead(m_lastReadEnd, position, itemStart);
}

bool CDVDInputStreamBluray::HoldEvent(bool sequentialRead)
{
  if (m_aborted || m_hold == HOLD_ERROR)
    return true;

  switch (m_event.event)
  {
    case BD_EVENT_PLAYITEM:
      // Navigation reads already deliver the event before the next clip's bytes.
      // Keep the demuxer running across an authored, compatible continuation.
      if (m_hold == HOLD_NONE && sequentialRead && CanContinuePlayItem(m_event.param))
      {
        CLog::Log(LOGDEBUG, "Blu-ray: keep streams at playlist {} play item {}", m_playlist,
                  m_event.param);
        return false;
      }
      [[fallthrough]];
    case BD_EVENT_SEEK:
    case BD_EVENT_TITLE:
    case BD_EVENT_ANGLE:
    case BD_EVENT_PLAYLIST:
      m_lastReadEnd = 0;
      if (m_hold != HOLD_DATA)
      {
        m_hold = HOLD_HELD;
        return true;
      }
      break;
    case BD_EVENT_STILL_TIME:
      m_lastReadEnd = 0;
      if (m_hold == HOLD_STILL)
        m_event.event = BD_EVENT_NONE;
      else
        m_hold = HOLD_HELD;
      return true;
    default:
      break;
  }
  return false;
}

#if defined(BD_BDJ_PRESENTATION_TIMING)
bool CDVDInputStreamBluray::IsBdjTitle() const
{
  return m_navmode && m_title && m_title->bdj;
}

bool CDVDInputStreamBluray::WaitingForBdjStill() const
{
  return IsBdjTitle() && m_hold == HOLD_STILL && !m_bdjWaitingForPlaylist;
}

void CDVDInputStreamBluray::StampBdjPending()
{
  if (!IsBdjTitle())
    return;
  uint32_t seq = bd_bdj_pending_seq(m_bd);
  if (seq && seq != m_bdjStampedSeq)
  {
    m_bdjStampedSeq = seq;
    m_player->OnDiscNavResult(&seq, BD_EVENT_BDJ_PRESENTATION_STAMP);
  }
}

void CDVDInputStreamBluray::PollBdjEvents()
{
  if (!IsBdjTitle() || (m_hold != HOLD_NONE && m_hold != HOLD_DATA))
    return;

  for (unsigned i = 0; i < 64 && bd_get_event(m_bd, &m_event); ++i)
  {
    if (HoldEvent())
      return;
    ProcessEvent();
    if (m_hold != HOLD_NONE && m_hold != HOLD_DATA)
      return;
  }
}

void CDVDInputStreamBluray::ReleaseBdjEvents(uint32_t seq)
{
  bd_bdj_release(m_bd, seq);
}

void CDVDInputStreamBluray::ReleaseBdjEnd()
{
  if (m_bdjEndSequence)
  {
    bd_bdj_release(m_bd, m_bdjEndSequence);
    m_bdjEndSequence = 0;
  }
}

void CDVDInputStreamBluray::ResetBdjPresentation()
{
  if (IsBdjTitle())
    bd_bdj_release_all(m_bd);
  m_bdjStampedSeq = 0;
  m_bdjEndSequence = 0;
}

bool CDVDInputStreamBluray::HasPendingBdjSelection() const
{
  // A held play item can be a natural boundary; its probed packets still need to play.
  return IsBdjTitle() && m_hold == HOLD_HELD &&
         (m_event.event == BD_EVENT_TITLE || m_event.event == BD_EVENT_PLAYLIST ||
          m_event.event == BD_EVENT_SEEK);
}

bool CDVDInputStreamBluray::TakeBdjPlaylistJump()
{
  const bool jump = m_bdjPlaylistJump;
  m_bdjPlaylistJump = false;
  return jump;
}
#endif

int CDVDInputStreamBluray::Read(uint8_t* buf, int buf_size)
{
  int result = 0;
  m_dispTimeBeforeRead = static_cast<int>((bd_tell_time(m_bd) / 90));
  if(m_navmode)
  {
    do {

      if (m_hold == HOLD_ERROR || m_aborted || HasGivenUpReading())
        return -1;

      if (m_hold == HOLD_HELD || WaitingForHdmvProgram() || m_hdmvProgramEnded)
        return 0;

#if defined(BD_BDJ_PRESENTATION_TIMING)
      if (m_bdjWaitingForPlaylist)
        return 0;
#endif
      result = bd_read_ext (m_bd, buf, buf_size, &m_event);

      if(result < 0)
      {
        m_hold = HOLD_ERROR;
        return result;
      }

      const bool playItem = m_event.event == BD_EVENT_PLAYITEM;
      const bool sequential = playItem && result == 0 && IsSequentialClipRead(bd_tell(m_bd));
      if (result > 0)
      {
        m_readErrors = 0;
        m_lastReadEnd = bd_tell(m_bd);
      }

#if defined(BD_BDJ_PRESENTATION_TIMING)
      StampBdjPending();
#endif
      if (HoldEvent(sequential))
        return result;

      if(result > 0)
        m_hold = HOLD_NONE;

      const bool idle = m_event.event == BD_EVENT_IDLE;
      ProcessEvent();
      if (m_hold == HOLD_ERROR || m_aborted || HasGivenUpReading())
        return -1;
      if (WaitingForHdmvProgram() || m_hdmvProgramEnded || (idle && WaitingForReadablePlaylist()))
        return result;
#if defined(BD_BDJ_PRESENTATION_TIMING)
      if (m_bdjWaitingForPlaylist || m_hold == HOLD_HELD)
        return result;
#endif
    } while(result == 0);

  }
  else
  {
    unsigned int readErrors{0};
    do
    {
      if (m_aborted || HasGivenUpReading())
        return -1;
      readErrors = m_readErrors;
      result = bd_read(m_bd, buf, buf_size);
      if (result > 0)
        m_readErrors = 0;
      while (bd_get_event(m_bd, &m_event))
        ProcessEvent();
      // A unit libbluray skips as broken is reported and read as nothing, which the demuxer would
      // take for the end of the title
    } while (result == 0 && m_readErrors > readErrors);
  }
  return result;
}

bool CDVDInputStreamBluray::HasGivenUpReading() const
{
  return m_readErrors >= MAX_CONSECUTIVE_READ_ERRORS;
}

int CDVDInputStreamBluray::ReadBlocks(uint8_t* buf, int lba, int num_blocks)
{
  CDVDInputStreamFile* lpstream = m_pstream.get();
  if (!lpstream)
    return -1;
  int result = -1;
  int64_t offset = static_cast<int64_t>(lba) * 2048;
  std::unique_lock lock(m_readBlocksLock);
  if (lpstream->Seek(offset, SEEK_SET) >= 0)
  {
    int64_t size = static_cast<int64_t>(num_blocks) * 2048;
    if (size <= std::numeric_limits<int>::max())
      result = lpstream->Read(buf, static_cast<int>(size)) / 2048;
  }
  return result;
}

static uint8_t  clamp(double v)
{
  return (v) > 255.0 ? 255 : ((v) < 0.0 ? 0 : static_cast<uint32_t>((v + 0.5)));
}

static uint32_t build_rgba(const BD_PG_PALETTE_ENTRY &e, bool bt2020)
{
  double r, g, b;
  if (bt2020)
  {
    // BT.2020 non-constant luminance, limited range: the PQ code values of an HDR palette.
    constexpr double y = 255.0 / 219.0;
    constexpr double c = 255.0 / 224.0;
    r = y * (e.Y - 16)                                   + 1.4746  * c * (e.Cr - 128);
    g = y * (e.Y - 16) - 0.16455 * c * (e.Cb - 128) - 0.57135 * c * (e.Cr - 128);
    b = y * (e.Y - 16) + 1.8814  * c * (e.Cb - 128);
  }
  else
  {
    r = 1.164 * (e.Y - 16)                        + 1.596 * (e.Cr - 128);
    g = 1.164 * (e.Y - 16) - 0.391 * (e.Cb - 128) - 0.813 * (e.Cr - 128);
    b = 1.164 * (e.Y - 16) + 2.018 * (e.Cb - 128);
  }
  return static_cast<uint32_t>(e.T)      << PIXEL_ASHIFT
       | static_cast<uint32_t>(clamp(r)) << PIXEL_RSHIFT
       | static_cast<uint32_t>(clamp(g)) << PIXEL_GSHIFT
       | static_cast<uint32_t>(clamp(b)) << PIXEL_BSHIFT;
}

static std::vector<uint32_t> DecodeMenuPalette(const BD_PG_PALETTE_ENTRY* entries, bool hdr)
{
  std::vector<uint32_t> palette(256);
  for (size_t i = 0; i < palette.size(); ++i)
    palette[i] = build_rgba(entries[i], hdr);
  return palette;
}

void CDVDInputStreamBluray::OverlayClose()
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  for(SPlane& plane : m_planes)
  {
    plane.o.clear();
    plane.committed.clear();
  }
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->bForced = true;
  group->SetSource(DVDOverlaySource::MENU);
  group->SetOverlayContainerFlushable(false);
  m_player->OnDiscNavResult(static_cast<void*>(&group), BD_EVENT_MENU_OVERLAY);
  m_menuShows = false;
#endif
}

void CDVDInputStreamBluray::OverlayInit(SPlane& plane, int w, int h)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  plane.o.clear();
  plane.committed.clear();
  plane.w = w;
  plane.h = h;
#endif
}

void CDVDInputStreamBluray::OverlayClear(SPlane& plane, int x, int y, int w, int h)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  CRectInt ovr(x
          , y
          , x + w
          , y + h);

  /* fixup existing overlays */
  for(SOverlays::iterator it = plane.o.begin(); it != plane.o.end();)
  {
    CRectInt old((*it)->x
            , (*it)->y
            , (*it)->x + (*it)->width
            , (*it)->y + (*it)->height);

    std::vector<CRectInt> rem = old.SubtractRect(ovr);

    /* if no overlap we are done */
    if(rem.size() == 1 && !(rem[0] != old))
    {
      ++it;
      continue;
    }

    SOverlays add;
    for(std::vector<CRectInt>::iterator itr = rem.begin(); itr != rem.end(); ++itr)
    {
      SOverlay overlay =
          std::make_shared<CDVDOverlayImage>(*(*it), itr->x1, itr->y1, itr->Width(), itr->Height());
      add.push_back(overlay);
    }

    it = plane.o.erase(it);
    plane.o.insert(it, add.begin(), add.end());
  }
#endif
}

bool CDVDInputStreamBluray::PlaneShows(const SPlane& plane)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  for (const SOverlay& overlay : plane.committed)
  {
    const size_t pixelBytes = overlay->palette.empty() ? 4 : 1;
    if (overlay->width <= 0 || overlay->height <= 0 || overlay->linesize <= 0 ||
        static_cast<size_t>(overlay->width) > overlay->linesize / pixelBytes ||
        static_cast<size_t>(overlay->height) > overlay->pixels.size() / overlay->linesize)
      continue;
    for (int y = 0; y < overlay->height; ++y)
    {
      const uint8_t* row = overlay->pixels.data() + static_cast<size_t>(y) * overlay->linesize;
      for (int x = 0; x < overlay->width; ++x)
      {
        uint32_t pixel = 0;
        if (pixelBytes == 1)
        {
          if (row[x] < overlay->palette.size())
            pixel = overlay->palette[row[x]];
        }
        else
          memcpy(&pixel, row + static_cast<size_t>(x) * 4, sizeof(pixel));
        const unsigned alphaShift = pixelBytes == 1 ? PIXEL_ASHIFT : 24;
        if ((pixel >> alphaShift) & 0xff)
          return true;
      }
    }
  }
#endif
  return false;
}

void CDVDInputStreamBluray::OverlayFlush(SPlane& updated, int64_t pts)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  MatchGraphicsDynamicRange(updated.o);
  updated.committed = updated.o;
  SendMenuOverlays(pts);
  // PG does not change committed IG; avoid rescanning it for subtitle-only updates.
  if (&updated == &m_planes[1] || m_planes[1].committed.empty())
    m_menuShows = PlaneShows(m_planes[1]);
#endif
}

//! A UHD disc authors its graphics in the dynamic range of the video they accompany: over HDR10
//! or Dolby Vision video its BD-J images and HDMV palettes hold BT.2020 PQ code values.
static bool IsHdrGraphicsClip(const BLURAY_CLIP_INFO& clip)
{
  if (!clip.video_stream_count || !clip.video_streams)
    return false;
  const auto range = clip.video_streams[0].dynamic_range_type;
  return range == BLURAY_DYNAMIC_RANGE_HDR10 || range == BLURAY_DYNAMIC_RANGE_DOLBY_VISION;
}

void CDVDInputStreamBluray::MatchGraphicsDynamicRange(SOverlays& overlays) const
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  // A play-item change can arrive without a new DRAW. Keep pages already queued by the player
  // immutable when selecting the other HDMV palette or relabelling a BD-J bitmap.
  for (SOverlay& overlay : overlays)
  {
    if (overlay->m_isHDROverlay == m_hdrGraphics)
      continue;
    auto copy = std::make_shared<CDVDOverlayImage>(*overlay, overlay->x, overlay->y,
                                                   overlay->width, overlay->height);
    if (!copy->palette.empty())
      copy->palette.swap(copy->alternatePalette);
    copy->m_isHDROverlay = m_hdrGraphics;
    overlay = copy;
  }
#endif
}

void CDVDInputStreamBluray::UpdateGraphicsDynamicRange()
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  std::lock_guard lock(m_overlayMutex);
  if (!m_clip || IsHdrGraphicsClip(*m_clip) == m_hdrGraphics)
    return;
  m_hdrGraphics = !m_hdrGraphics;
  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - disc graphics are {}",
            m_hdrGraphics ? "BT.2020 PQ" : "SDR");

  bool shown = false;
  for (SPlane& plane : m_planes)
  {
    const bool samePage = plane.o == plane.committed;
    MatchGraphicsDynamicRange(plane.committed);
    if (samePage)
      plane.o = plane.committed;
    else
      MatchGraphicsDynamicRange(plane.o);
    shown = shown || !plane.committed.empty();
  }
  // libbluray will not draw a still BD-J page again, so send it as what it now is.
  if (shown)
    SendMenuOverlays(0);
#endif
}

void CDVDInputStreamBluray::SendMenuOverlays(int64_t pts)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  auto group = std::make_shared<CDVDOverlayGroup>();
  group->bForced       = true;
  group->iPTSStartTime = static_cast<double>(pts);
  group->iPTSStopTime  = 0;

  // A menu, so that only the next page ends or replaces it and never a subtitle, and not
  // flushable: a seek flushes the container, and libbluray will not draw the page again on
  // its own.
  group->SetSource(DVDOverlaySource::MENU);
  group->SetOverlayContainerFlushable(false);

  for(SPlane& plane : m_planes)
  {
    for(SOverlays::iterator it = plane.committed.begin(); it != plane.committed.end(); ++it)
      group->m_overlays.push_back(*it);
  }

  m_player->OnDiscNavResult(static_cast<void*>(&group), BD_EVENT_MENU_OVERLAY);
#endif
}

void CDVDInputStreamBluray::OverlayCallback(const BD_OVERLAY * const ov)
{
#if(BD_OVERLAY_INTERFACE_VERSION >= 2)
  std::lock_guard lock(m_overlayMutex);
  if (ov == nullptr)
  {
    OverlayClose();
    return;
  }

  if (ov->plane > 1)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - Ignoring overlay with multiple planes");
    return;
  }

  SPlane& plane(m_planes[ov->plane]);

  if (ov->cmd == BD_OVERLAY_CLOSE)
  {
    plane.o.clear();
    OverlayFlush(plane, 0);
    return;
  }

  if (ov->cmd == BD_OVERLAY_CLEAR || ov->cmd == BD_OVERLAY_HIDE)
  {
    plane.o.clear();
    return;
  }

  if (ov->cmd == BD_OVERLAY_INIT)
  {
    OverlayInit(plane, ov->w, ov->h);
    return;
  }

  if (ov->cmd == BD_OVERLAY_DRAW && ov->palette_update_flag && !ov->img)
  {
    if (ov->palette)
    {
      const auto palette = DecodeMenuPalette(ov->palette, m_hdrGraphics);
      const auto alternatePalette = DecodeMenuPalette(ov->palette, !m_hdrGraphics);
      for (SOverlay& overlay : plane.o)
      {
        if (overlay->palette.empty())
          continue;
        // Keep previously committed pages immutable and invalidate the cached texture.
        auto copy = std::make_shared<CDVDOverlayImage>(
            *overlay, overlay->x, overlay->y, overlay->width, overlay->height);
        copy->palette = palette;
        copy->alternatePalette = alternatePalette;
        copy->m_isHDROverlay = m_hdrGraphics;
        overlay = copy;
      }
    }
    return;
  }

  if (ov->cmd == BD_OVERLAY_DRAW || ov->cmd == BD_OVERLAY_WIPE)
    OverlayClear(plane, ov->x, ov->y, ov->w, ov->h);

  /* uncompress and draw bitmap */
  if (ov->img && ov->cmd == BD_OVERLAY_DRAW)
  {
    SOverlay overlay = std::make_shared<CDVDOverlayImage>();
    overlay->SetSource(DVDOverlaySource::MENU);
    overlay->m_isHDROverlay = m_hdrGraphics;

    if (ov->palette)
    {
      overlay->palette = DecodeMenuPalette(ov->palette, m_hdrGraphics);
      overlay->alternatePalette = DecodeMenuPalette(ov->palette, !m_hdrGraphics);
    }

    const BD_PG_RLE_ELEM *rlep = ov->img;
    size_t bytes = ov->w * ov->h;
    overlay->pixels.resize(bytes);

    for (size_t i = 0; i < bytes; i += rlep->len, rlep++)
      memset(overlay->pixels.data() + i, rlep->color, rlep->len);

    overlay->linesize = ov->w;
    overlay->x = ov->x;
    overlay->y = ov->y;
    overlay->height = ov->h;
    overlay->width = ov->w;
    overlay->source_height = plane.h;
    overlay->source_width = plane.w;
    plane.o.push_back(overlay);
  }

  if (ov->cmd == BD_OVERLAY_FLUSH)
    OverlayFlush(plane, ov->pts);
#endif
}

#ifdef HAVE_LIBBLURAY_BDJ
void CDVDInputStreamBluray::OverlayCallbackARGB(const struct bd_argb_overlay_s * const ov)
{
  std::lock_guard lock(m_overlayMutex);
  if (ov == nullptr)
  {
    OverlayClose();
    return;
  }

  if (ov->plane > 1)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray - Ignoring overlay with multiple planes");
    return;
  }

  SPlane& plane(m_planes[ov->plane]);

  if (ov->cmd == BD_ARGB_OVERLAY_CLOSE)
  {
    plane.o.clear();
    OverlayFlush(plane, 0);
    return;
  }

  if (ov->cmd == BD_ARGB_OVERLAY_INIT)
  {
    OverlayInit(plane, ov->w, ov->h);
    return;
  }

  if (ov->cmd == BD_ARGB_OVERLAY_DRAW)
    OverlayClear(plane, ov->x, ov->y, ov->w, ov->h);

  /* uncompress and draw bitmap */
  if (ov->argb && ov->cmd == BD_ARGB_OVERLAY_DRAW)
  {
    SOverlay overlay = std::make_shared<CDVDOverlayImage>();
    overlay->SetSource(DVDOverlaySource::MENU);
    overlay->m_isHDROverlay = m_hdrGraphics;

    overlay->palette.clear();
    overlay->linesize = ov->w * 4;
    overlay->pixels.resize(static_cast<size_t>(overlay->linesize) * ov->h);

    // argb points into libbluray's full width image, so the last line's stride runs past its end
    for (int row = 0; row < ov->h; ++row)
      memcpy(overlay->pixels.data() + static_cast<size_t>(row) * overlay->linesize,
             ov->argb + static_cast<size_t>(row) * ov->stride, overlay->linesize);

    overlay->x = ov->x;
    overlay->y = ov->y;
    overlay->height = ov->h;
    overlay->width = ov->w;
    overlay->source_height = plane.h;
    overlay->source_width = plane.w;
    plane.o.push_back(overlay);
  }

  if(ov->cmd == BD_ARGB_OVERLAY_FLUSH)
    OverlayFlush(plane, ov->pts);
}
#endif


std::optional<CDVDInputStreamBluray::ClipTime> CDVDInputStreamBluray::GetClipTime() const
{
  if (!m_titleInfo || m_playItem >= m_titleInfo->clip_count || IsStereoscopic())
    return std::nullopt;

  const auto& clip = m_titleInfo->clips[m_playItem];
  if (clip.in_time > INT64_MAX || clip.start_time > INT64_MAX)
    return std::nullopt;

  return ClipTime{m_playlist, m_playItem, static_cast<int64_t>(clip.in_time),
                  static_cast<int64_t>(clip.start_time)};
}

bool CDVDInputStreamBluray::GetVideoPresentationWindow(
    bool& required, int64_t& first, int64_t& last) const
{
  required = false;
  if (!m_navmode)
    return true;
  if (!m_titleInfo || m_playItem >= m_titleInfo->clip_count)
    return false;
  // Angle events can replace title information without repeating PLAYITEM.
  const auto& clip = m_titleInfo->clips[m_playItem];
  if (clip.video_stream_count == 1 && clip.video_streams &&
      clip.video_streams[0].coding_type == 0x24 &&
      clip.dv_stream_count == 1 && clip.dv_streams && clip.dv_streams[0].coding_type == 0x24)
  {
    required = true;
    if (clip.in_time > clip.out_time || clip.out_time > INT64_MAX)
      return false;
    first = static_cast<int64_t>(clip.in_time);
    last = static_cast<int64_t>(clip.out_time);
  }
  return true;
}

int CDVDInputStreamBluray::GetTotalTime()
{
  if(m_titleInfo)
    return static_cast<int>(m_titleInfo->duration / 90);
  else
    return 0;
}

int CDVDInputStreamBluray::GetTime()
{
  return m_dispTimeBeforeRead;
}

bool CDVDInputStreamBluray::PosTime(int ms)
{
  if (m_aborted || m_hold == HOLD_ERROR)
    return false;

  if(bd_seek_time(m_bd, ms * 90) < 0)
    return false;
  ClearPendingSelections();

  if (m_navmode)
    m_hold = HOLD_HELD;
  else
    while (bd_get_event(m_bd, &m_event))
      ProcessEvent();

  return true;
}

int CDVDInputStreamBluray::GetChapterCount()
{
  if(m_titleInfo)
    return static_cast<int>(m_titleInfo->chapter_count);
  else
    return 0;
}

int CDVDInputStreamBluray::GetChapter()
{
  if(m_titleInfo)
    return static_cast<int>(bd_get_current_chapter(m_bd) + 1);
  else
    return 0;
}

void CDVDInputStreamBluray::GetChapterName(std::string& name, int ch)
{
  name.clear();

#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 5, 0))
  if (ch == -1 || ch > GetChapterCount())
    ch = GetChapter();
  if (ch < 1 || ch > GetChapterCount())
    return;

  if (m_titleInfo && m_titleInfo->chapters && m_titleInfo->chapters[ch - 1].chapter_name)
    name = m_titleInfo->chapters[ch - 1].chapter_name;
#endif
}

bool CDVDInputStreamBluray::SeekChapter(int ch)
{
  if (m_aborted || m_hold == HOLD_ERROR)
    return false;

  if(m_titleInfo && bd_seek_chapter(m_bd, ch-1) < 0)
    return false;
  ClearPendingSelections();

  if (m_navmode)
    m_hold = HOLD_HELD;
  else
    while (bd_get_event(m_bd, &m_event))
      ProcessEvent();

  return true;
}

std::chrono::milliseconds CDVDInputStreamBluray::GetChapterPos(int ch)
{
  if (ch == -1 || ch > GetChapterCount())
    ch = GetChapter();

  if (m_titleInfo && m_titleInfo->chapters)
    return std::chrono::milliseconds{m_titleInfo->chapters[ch - 1].start / 90};
  else
    return std::chrono::milliseconds{0};
}

int64_t CDVDInputStreamBluray::Seek(int64_t offset, int whence)
{
#if LIBBLURAY_BYTESEEK
  if(whence == SEEK_POSSIBLE)
    return 1;
  else if(whence == SEEK_CUR)
  {
    if(offset == 0)
      return bd_tell(m_bd);
    else
      offset += bd_tell(m_bd);
  }
  else if(whence == SEEK_END)
    offset += bd_get_title_size(m_bd);
  else if(whence != SEEK_SET)
    return -1;

  int64_t pos = bd_seek(m_bd, offset);
  if(pos < 0)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray::Seek - seek to {}, failed with {}", offset, pos);
    return -1;
  }

  if(pos != offset)
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray::Seek - seek to {}, ended at {}", offset, pos);

  return offset;
#else
  if (whence == DVDSTREAM_SEEK_POSSIBLE)
    return 0;
  return -1;
#endif
}

int64_t CDVDInputStreamBluray::GetLength()
{
  return static_cast<int64_t>(bd_get_title_size(m_bd));
}

static bool find_stream(int pid, BLURAY_STREAM_INFO *info, int count, std::string &language)
{
  int i=0;
  for(;i<count;i++,info++)
  {
    if(info->pid == static_cast<uint16_t>(pid))
      break;
  }
  if(i==count)
    return false;
  language = reinterpret_cast<char*>(info->lang);
  return true;
}

static bool is_first_stream(int pid, const BLURAY_STREAM_INFO* info, int count)
{
  return count > 0 && info[0].pid == static_cast<uint16_t>(pid);
}

bool CDVDInputStreamBluray::GetPlaylistStreamLanguage(int pid, std::string& language) const
{
  // The dependent view of a 3D title shares the video stream table with the base view
  if (pid == HDMV_PID_VIDEO || pid == HDMV_PID_VIDEO_SS)
    return find_stream(pid, m_clip->video_streams, m_clip->video_stream_count, language);
  if (HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST)
    return find_stream(pid, m_clip->audio_streams, m_clip->audio_stream_count, language);
  if ((HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
      (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST))
    return find_stream(pid, m_clip->pg_streams, m_clip->pg_stream_count, language);
  if (HDMV_PID_IG_FIRST <= pid && pid <= HDMV_PID_IG_LAST)
    return find_stream(pid, m_clip->ig_streams, m_clip->ig_stream_count, language);

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::GetStreamInfo - unhandled pid {}", pid);
  return false;
}

bool CDVDInputStreamBluray::GetClipStreamLanguage(int pid, std::string& language) const
{
  if (!m_clipInfo)
    return false;

  const CLPI_PROG_INFO& programs{m_clipInfo->program};
  for (unsigned int i = 0; i < programs.num_prog; ++i)
  {
    const CLPI_PROG& program{programs.progs[i]};
    for (unsigned int j = 0; j < program.num_streams; ++j)
    {
      const CLPI_PROG_STREAM& stream{program.streams[j]};
      if (stream.pid != static_cast<uint16_t>(pid))
        continue;

      // The language is three characters, and absent for a stream that has none (video)
      if (stream.lang[0] == 0)
        return false;

      language = std::string(stream.lang, strnlen(stream.lang, sizeof(stream.lang)));
      return true;
    }
  }

  return false;
}

void CDVDInputStreamBluray::GetStreamInfo(int pid, std::string &language)
{
  if(!m_titleInfo || !m_clip)
    return;

  if (GetPlaylistStreamLanguage(pid, language))
    return;

  // The playlist's stream number table lists only the streams it presents, whereas the m2ts of its
  // clip commonly carries more - two playlists sharing a clip each present their own selection of
  // them. The demuxer exposes every stream of the transport stream, so the language of one the
  // playlist does not present comes from the clip information, leaving it named rather than
  // unknown. Which stream the playlist starts on is unaffected (see IsDefaultStream).
  if (!GetClipStreamLanguage(pid, language))
    CLog::Log(LOGDEBUG,
              "CDVDInputStreamBluray::GetStreamInfo - no language for pid {} in the playlist or "
              "its clip",
              pid);
}

bool CDVDInputStreamBluray::IsDefaultStream(int pid) const
{
  if (!m_titleInfo || !m_clip)
    return false;

  // The clip's stream number table lists the primary streams in stream number order, and a player
  // starts with audio stream number 1 (PSR1) and presentation graphic stream number 1 (PSR2), so
  // the first entry of each is the disc's default.
  if (HDMV_PID_AUDIO_FIRST <= pid && pid <= HDMV_PID_AUDIO_LAST)
    return is_first_stream(pid, m_clip->audio_streams, m_clip->audio_stream_count);
  if ((HDMV_PID_PG_FIRST <= pid && pid <= HDMV_PID_PG_LAST) ||
      (HDMV_PID_PG_HDR_FIRST <= pid && pid <= HDMV_PID_PG_HDR_LAST))
    return is_first_stream(pid, m_clip->pg_streams, m_clip->pg_stream_count);

  return false;
}

void CDVDInputStreamBluray::UpdatePlaylistInformation()
{
  m_playlistInfoValid = false;
  m_playlistInfo = {};

  if (m_vfsRoot.empty() || m_playlist > MAX_PLAYLIST_ID)
    return;

  // The stereoscopic sub-path lives in the playlist extension data. libbluray parses it
  // but keeps it private, so read the playlist ourselves. Playlists are never scrambled,
  // even on an AACS disc, so the plain VFS is enough.
  CURL url;
  url.SetProtocol("bluray");
  url.SetHostName(m_vfsRoot);

  // Only the extension sub-paths are needed, so there is no reason to read the clips' .clpi.
  if (!XFILE::CMPLSParser::ReadMPLS(url, m_playlist, m_playlistInfo, m_clipCache,
                                    XFILE::StreamDetails::DEFER))
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - could not read playlist {} for 3D information",
              m_playlist);
    return;
  }

  m_playlistInfoValid = true;

  if (!m_playlistInfo.extensionSubPlayItems.empty())
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - playlist {} has {} stereoscopic sub play item(s)",
              m_playlist, m_playlistInfo.extensionSubPlayItems.size());
}

bool CDVDInputStreamBluray::IsStereoscopic() const
{
  return m_playlistInfoValid && !m_playlistInfo.extensionSubPlayItems.empty();
}

bool CDVDInputStreamBluray::IsStereoscopicDisc() const
{
  return m_stereoscopicDisc;
}

bool CDVDInputStreamBluray::GetStereoscopicClip(unsigned int& clip,
                                                std::string& codec,
                                                std::chrono::milliseconds& inTime) const
{
  if (!IsStereoscopic())
    return false;

  // There is one stereoscopic sub play item in sync with each play item of the main path.
  const auto& items{m_playlistInfo.extensionSubPlayItems};
  auto it{std::ranges::find_if(items, [this](const XFILE::SubPlayItemInformation& item)
                               { return item.syncPlayItemId == m_playItem; })};
  if (it == items.end())
  {
    // Not all discs fill in the sync id, so fall back to matching by position.
    if (m_playItem >= items.size() ||
        std::ranges::any_of(items, [](const auto& item) { return item.syncPlayItemId != 0; }))
      return false;
    it = items.begin() + m_playItem;
  }

  if (it->clips.empty())
    return false;

  clip = it->clips.front().clip;
  codec = it->clips.front().codec;
  inTime = it->inTime;

  return true;
}

bool CDVDInputStreamBluray::IsBaseViewRightEye() const
{
  return m_titleInfo && m_titleInfo->mvc_base_view_r_flag != 0;
}

int CDVDInputStreamBluray::GetSubtitleOffsetSequence(unsigned int pid) const
{
  if (!m_playlistInfoValid || m_playlistInfo.playItems.empty())
    return -1;

  const auto& playItems{m_playlistInfo.playItems};
  const auto& playItem{m_playItem < playItems.size() ? playItems[m_playItem] : playItems.front()};

  for (const auto& stream : playItem.presentationGraphicStreams)
  {
    if (stream.packetIdentifier != pid)
      continue;

    if (stream.offsetSequenceId == XFILE::NO_OFFSET_SEQUENCE)
      return -1;

    return static_cast<int>(stream.offsetSequenceId);
  }

  return -1;
}

std::shared_ptr<CDVDInputStreamBlurayFile> CDVDInputStreamBluray::OpenClipStream(
    unsigned int clip, const std::string& codec)
{
  if (!m_bd)
    return nullptr;

  // libbluray matches this prefix to decide that the file needs descrambling, so it has to
  // use the same separator libbluray builds its own stream paths with.
#ifdef TARGET_WINDOWS
  static constexpr const char* STREAM_DIR = "BDMV\\STREAM\\";
#else
  static constexpr const char* STREAM_DIR = "BDMV/STREAM/";
#endif

  std::string extension{StringUtils::ToLower(codec)};
  if (extension.empty())
    extension = "m2ts";

  const std::string path{StringUtils::Format("{}{:05}.{}", STREAM_DIR, clip, extension)};

  BD_FILE_H* file{bd_open_file_dec(m_bd, path.c_str())};
  if (!file)
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - failed to open clip {}", path);
    return nullptr;
  }

  // The dependent view cannot be framed by the H.264 parser, so the demuxer has to use the
  // transport stream framing instead.
  CFileItem item{m_item};
  item.SetProperty("noparse", true);

  auto stream{std::make_shared<CDVDInputStreamBlurayFile>(item, file)};
  if (!stream->Open())
  {
    CLog::Log(LOGERROR, "CDVDInputStreamBluray - failed to read clip {}", path);
    return nullptr;
  }

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray - opened dependent view clip {}", path);

  return stream;
}

bool CDVDInputStreamBluray::FollowsDiscStream(bool audio) const
{
  if (m_navmode)
    return true;

  // Without the disc's menu the player makes the choice. libbluray reports its own again on each
  // clip and seek. It only counts until there is a choice, or when the clip has no such stream.
  const auto number = audio ? m_preferredAudio : m_preferredPg;
  if (!number)
    return true;
  return m_clip && number > (audio ? m_clip->audio_stream_count : m_clip->pg_stream_count);
}

void CDVDInputStreamBluray::UpdateSelectedStream(bool audio)
{
  if (!m_clip)
    return;

  const auto number = audio ? m_audioStreamNumber : m_pgStreamNumber;
  const auto count = audio ? m_clip->audio_stream_count : m_clip->pg_stream_count;
  const auto* streams = audio ? m_clip->audio_streams : m_clip->pg_streams;
  int pid = number && number <= count ? streams[number - 1].pid : -1;
  m_player->OnDiscNavResult(&pid, audio ? BD_EVENT_AUDIO_STREAM : BD_EVENT_PG_TEXTST_STREAM);
}

static unsigned int StreamNumber(int pid, const BLURAY_STREAM_INFO* streams, int count)
{
  for (int i = 0; i < count; ++i)
  {
    if (streams[i].pid == static_cast<uint16_t>(pid))
      return i + 1;
  }
  return 0;
}

bool CDVDInputStreamBluray::CanSelectStream() const
{
  // A held event can already refer to the next play item inside libbluray.
  return m_bd && m_titleInfo && m_clip && m_hold != HOLD_HELD && m_event.event == BD_EVENT_NONE;
}

void CDVDInputStreamBluray::CancelStreamSelection(bool audio)
{
  (audio ? m_pendingAudio : m_pendingPg) = {};
}

void CDVDInputStreamBluray::ClearPendingSelections()
{
  m_pendingAudio = {};
  m_pendingPg = {};
}

bool CDVDInputStreamBluray::DeferStreamSelection(bool audio, int pid, bool visible)
{
  if (!m_navmode || !m_title || !m_title->bdj || m_hold != HOLD_HELD ||
      !m_clip || !m_titleInfo || !m_bd || m_aborted || pid <= 0 || pid >= 0x1fff)
    return false;

  const auto number = audio ? StreamNumber(pid, m_clip->audio_streams, m_clip->audio_stream_count)
                            : StreamNumber(pid, m_clip->pg_streams, m_clip->pg_stream_count);
  if (!number)
    return false;

  (audio ? m_pendingAudio : m_pendingPg) = {number, pid, visible};
  return true;
}

void CDVDInputStreamBluray::ApplyPendingSelections()
{
  const auto audio = m_pendingAudio;
  const auto pg = m_pendingPg;
  ClearPendingSelections();
  if ((!audio.number && !pg.number) || !CanSelectStream() || m_aborted ||
      !m_navmode || !m_title || !m_title->bdj)
    return;

  // A play item can reuse a PID for a different track. Only the resulting
  // navigation events may publish the disc's actual selection to VideoPlayer.
  if (audio.number && audio.number == StreamNumber(audio.pid, m_clip->audio_streams,
                                                  m_clip->audio_stream_count))
    bd_select_stream(m_bd, BLURAY_AUDIO_STREAM, audio.number, 1);
  if (pg.number && pg.number == StreamNumber(pg.pid, m_clip->pg_streams, m_clip->pg_stream_count))
    bd_select_stream(m_bd, BLURAY_PG_TEXTST_STREAM, pg.number, pg.visible);
}

bool CDVDInputStreamBluray::SetActiveAudioStream(int pid, bool automatic)
{
  if (!CanSelectStream() || (automatic && m_preferredAudio))
    return false;
  const auto number = StreamNumber(pid, m_clip->audio_streams, m_clip->audio_stream_count);
  if (!number)
    return false;
  bd_select_stream(m_bd, BLURAY_AUDIO_STREAM, number, 1);
  m_audioStreamNumber = number;
  if (!m_navmode)
    m_preferredAudio = number;
  return true;
}

bool CDVDInputStreamBluray::SetActiveSubtitleStream(int pid, bool visible, bool automatic)
{
  if (!CanSelectStream() || (automatic && m_preferredPg))
    return false;
  const auto number = StreamNumber(pid, m_clip->pg_streams, m_clip->pg_stream_count);
  if (!number)
    return false;
  bd_select_stream(m_bd, BLURAY_PG_TEXTST_STREAM, number, visible);
  m_pgStreamNumber = number;
  if (!m_navmode)
    m_preferredPg = number;
  return true;
}

void CDVDInputStreamBluray::SetSubtitleVisible(bool visible)
{
  if (m_pendingPg.number)
    m_pendingPg.visible = visible;
  if (m_navmode && CanSelectStream() && m_pgStreamNumber &&
      m_pgStreamNumber <= m_clip->pg_stream_count)
    bd_select_stream(m_bd, BLURAY_PG_TEXTST_STREAM, m_pgStreamNumber, visible);
}

void CDVDInputStreamBluray::SetHdmvPresentedTime(uint64_t time)
{
#if defined(BD_HDMV_GRAPHICS_HOLD)
  if (m_bd && m_navmode && m_title && !m_title->bdj && m_hdmvPresentedTime != time)
  {
    m_hdmvPresentedTime = time;
    bd_hdmv_presented(m_bd, m_bdjClockEpoch, static_cast<int64_t>(time));
  }
#endif
}

void CDVDInputStreamBluray::ReleaseHdmvEnd()
{
#if defined(BD_HDMV_END_HOLD)
  if (m_hdmvEndPending)
  {
    bd_hdmv_release_end(m_bd);
    m_hdmvEndPending = false;
    m_hdmvEndReleased = true;
  }
#endif
}

CDVDInputStream::ENextStream CDVDInputStreamBluray::NextStream()
{
  if (!m_navmode || m_aborted || m_hold == HOLD_ERROR || HasGivenUpReading())
    return NEXTSTREAM_NONE;

  /* process any current event */
  ProcessEvent();
  if (m_hold == HOLD_ERROR || m_aborted || HasGivenUpReading())
    return NEXTSTREAM_NONE;

  /* process all queued up events */
  while(bd_get_event(m_bd, &m_event))
  {
    ProcessEvent();
    if (m_hold == HOLD_ERROR || m_aborted || HasGivenUpReading())
      return NEXTSTREAM_NONE;
  }

#if defined(BD_BDJ_PRESENTATION_TIMING)
  if (m_bdjWaitingForPlaylist)
    return NEXTSTREAM_RETRY;
#endif

  if (m_hdmvEndPending)
    return NEXTSTREAM_RETRY;

  if (m_hdmvEndReleased)
  {
    // Give the resumed VM a chance to select its next playlist without consuming its TS.
    for (unsigned i = 0; i < 64 && m_hdmvEndReleased; ++i)
    {
      if (bd_read_ext(m_bd, nullptr, 0, &m_event) < 0)
        return NEXTSTREAM_NONE;
      if (m_event.event == BD_EVENT_NONE)
        return NEXTSTREAM_RETRY;
      ProcessEvent();
      if (m_hold == HOLD_ERROR || m_aborted)
        return NEXTSTREAM_NONE;
    }
    if (m_hdmvEndReleased)
      return NEXTSTREAM_RETRY;
  }

  if (m_hdmvProgramEnded)
    return NEXTSTREAM_NONE;
  if (m_hold == HOLD_STILL || WaitingForReadablePlaylist())
    return NEXTSTREAM_RETRY;

  m_hold = HOLD_DATA;
  ApplyPendingSelections();
  return NEXTSTREAM_OPEN;
}

void CDVDInputStreamBluray::UserInput(bd_vk_key_e vk)
{
  if (m_bd == nullptr || !m_navmode || m_aborted || m_hold == HOLD_ERROR)
    return;

  ClearPendingSelections();
  int ret = bd_user_input(m_bd, -1, vk);
  if (ret < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::UserInput - user input failed");
  }
  else
  {
    // Preserve a reader's pending boundary; ordinary paused-menu events stay immediate.
    if (m_hold == HOLD_HELD)
      return;
    while (bd_get_event(m_bd, &m_event))
    {
      if (HoldEvent())
        break;
      ProcessEvent();
      if (m_hold == HOLD_ERROR || m_aborted)
        return;
    }
  }
}

bool CDVDInputStreamBluray::MouseMove(const CPoint &point)
{
  if (m_bd == nullptr || !m_navmode)
    return false;

  // Disable mouse selection for BD-J menus, since it's not implemented in libbluray as of version 1.0.2
  if (m_title && m_title->bdj == 1)
    return false;

  if (bd_mouse_select(m_bd, -1, static_cast<uint16_t>(point.x), static_cast<uint16_t>(point.y)) < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseMove - mouse select failed");
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::MouseClick(const CPoint &point)
{
  if (m_bd == nullptr || !m_navmode)
    return false;

  // Disable mouse selection for BD-J menus, since it's not implemented in libbluray as of version 1.0.2
  if (m_title && m_title->bdj == 1)
    return false;

  if (bd_mouse_select(m_bd, -1, static_cast<uint16_t>(point.x), static_cast<uint16_t>(point.y)) < 0)
  {
    CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseClick - mouse select failed");
    return false;
  }

  if (bd_user_input(m_bd, -1, BD_VK_MOUSE_ACTIVATE) >= 0)
    return true;

  CLog::Log(LOGDEBUG, "CDVDInputStreamBluray::MouseClick - mouse click (user input) failed");
  return false;
}

bool CDVDInputStreamBluray::IsSecondaryStream(int pid, bool video) const
{
  if (!m_clip)
    return false;

  const auto* streams = video ? m_clip->sec_video_streams : m_clip->sec_audio_streams;
  const auto count = video ? m_clip->sec_video_stream_count : m_clip->sec_audio_stream_count;
  for (unsigned int i = 0; i < count; ++i)
  {
    if (streams[i].pid == pid)
      return true;
  }
  return false;
}

bool CDVDInputStreamBluray::WaitingForReadablePlaylist() const
{
#if defined(BD_BDJ_WAITING_FOR_PLAYLIST)
  return m_bd && m_navmode && !m_aborted && m_hold != HOLD_ERROR &&
         bd_bdj_waiting_for_playlist(m_bd);
#else
  return false;
#endif
}

bool CDVDInputStreamBluray::OnMenu()
{
  if (OnPopupMenu())
    return true;

  // A masked pop-up on an interactive HDMV clip is not a request to
  // leave the feature. Explicit top-menu actions still call OnTopMenu.
  if (m_bd && m_navmode && m_title && !m_title->bdj && !IsInMenu() && m_clip &&
      m_clip->ig_stream_count > 0)
    return false;

  return OnTopMenu();
}

bool CDVDInputStreamBluray::OnTopMenu()
{
  if (!m_bd || !m_navmode)
    return false;

  ClearPendingSelections();
  // Calling a non-existent top menu can terminate first-play playback.
  const BLURAY_DISC_INFO* info = bd_get_disc_info(m_bd);
  return (!info || info->num_titles != 0) && bd_menu_call(m_bd, -1) > 0;
}

bool CDVDInputStreamBluray::OnPopupMenu()
{
  if (!m_bd || !m_navmode || bd_user_input(m_bd, -1, BD_VK_POPUP) < 0)
    return false;

  ClearPendingSelections();
  return true;
}

bool CDVDInputStreamBluray::IsInMenu()
{
  if(m_bd == nullptr || !m_navmode)
    return false;

  // Disc navigation is authoritative; transparent BD-J graphics and PG alone are not menus.
  if(m_menu || m_menuShows)
    return true;
  return false;
}

void CDVDInputStreamBluray::SkipStill()
{
  if(m_bd == nullptr || !m_navmode)
    return;

  if ( m_hold == HOLD_STILL)
  {
    m_hold = HOLD_HELD;
    bd_read_skip_still(m_bd);

    // NextStream consumes the pending events after the old demuxer reaches EOF.
  }
}

bool CDVDInputStreamBluray::CanSeek()
{
  return !IsInMenu() || !m_isInMainMenu;
}

MenuType CDVDInputStreamBluray::GetSupportedMenuType()
{
  if (m_navmode)
  {
    return MenuType::NATIVE;
  }
  return MenuType::NONE;
}

void CDVDInputStreamBluray::SetupPlayerSettings()
{
  int region = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_BLURAY_PLAYERREGION);
  if ( region != BLURAY_REGION_A
    && region != BLURAY_REGION_B
    && region != BLURAY_REGION_C)
  {
    CLog::Log(LOGWARNING, "CDVDInputStreamBluray::Open - Blu-ray region must be set in setting, assuming region A");
    region = BLURAY_REGION_A;
  }
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_REGION_CODE, static_cast<uint32_t>(region));
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PARENTAL, 99);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_3D_CAP, BLURAY_3D_CAPABILITIES);
#if (BLURAY_VERSION >= BLURAY_VERSION_CODE(1, 0, 2))
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_UHD_CAP, 0xffffffff);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_UHD_DISPLAY_CAP, 0xffffffff);
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_HDR_PREFERENCE, 0xffffffff);
#endif

  // Since 1.1.0 libbluray raises the player profile itself once it has read the disc index -
  // profile 6 for UHD, profile 5 for Blu-ray 3D. Claiming a profile up front defeats that:
  // the 3D initialisation is skipped whenever the application already asked for profile
  // version 0x0300 or newer, so a 3D disc is left believing the player cannot do 3D.
#if (BLURAY_VERSION < BLURAY_VERSION_CODE(1, 0, 2))
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_5_v2_4);
#elif (BLURAY_VERSION < BLURAY_VERSION_CODE(1, 1, 0))
  bd_set_player_setting(m_bd, BLURAY_PLAYER_SETTING_PLAYER_PROFILE, BLURAY_PLAYER_PROFILE_6_v3_1);
#endif

  const std::string audioLang{g_langInfo.GetDVDAudioLanguage().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_AUDIO_LANG, audioLang.c_str());

  const std::string subtitleLang{g_langInfo.GetDVDSubtitleLanguage().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_PG_LANG, subtitleLang.c_str());

  const std::string menuLang{g_langInfo.GetDVDMenuLanguage().AsIso6392T()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_MENU_LANG, menuLang.c_str());

  const std::string countryCode{g_langInfo.GetRegionCodeAlpha2()};
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_SETTING_COUNTRY_CODE, countryCode.c_str());

#ifdef HAVE_LIBBLURAY_BDJ
  std::string cacheDir = CSpecialProtocol::TranslatePath("special://userdata/cache/bluray/cache");
  std::string persistentDir = CSpecialProtocol::TranslatePath("special://userdata/cache/bluray/persistent");
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_PERSISTENT_ROOT, persistentDir.c_str());
  bd_set_player_setting_str(m_bd, BLURAY_PLAYER_CACHE_ROOT, cacheDir.c_str());
#endif
}

bool CDVDInputStreamBluray::OpenStream(CFileItem &item)
{
  // libbluray requests complete sectors; native CFile::Read joins network fragments.
  m_pstream = std::make_unique<CDVDInputStreamFile>(
      item, XFILE::READ_BITRATE | XFILE::READ_NO_CACHE);

  if (!m_pstream->Open())
  {
    CLog::Log(LOGERROR, "Error opening image file {}", CURL::GetRedacted(item.GetPath()));
    Close();
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::GetState(std::string& xmlstate)
{
  if (!m_bd || !m_titleInfo)
  {
    return false;
  }

  BlurayState blurayState;
  blurayState.playlistId = m_titleInfo->playlist;

  if (!m_blurayStateSerializer.BlurayStateToXML(xmlstate, blurayState))
  {
    CLog::LogF(LOGWARNING, "Failed to serialize Bluray state");
    return false;
  }

  return true;
}

bool CDVDInputStreamBluray::SetState(const std::string& xmlstate)
{
  if (!m_bd)
    return false;

  BlurayState blurayState;
  if (!m_blurayStateSerializer.XMLToBlurayState(blurayState, xmlstate))
  {
    CLog::LogF(LOGWARNING, "Failed to deserialize Bluray state");
    return false;
  }

  m_titleInfo = bd_get_playlist_info(m_bd, blurayState.playlistId, 0);
  if (!m_titleInfo)
  {
    CLog::LogF(LOGERROR, "Open - failed to get title info");
    return false;
  }

  if (!bd_select_playlist(m_bd, m_titleInfo->playlist))
  {
    CLog::LogF(LOGERROR, "Open - failed to select playlist {}", m_titleInfo->idx);
    return false;
  }

  return true;
}

void CDVDInputStreamBluray::SaveCurrentState(const CStreamDetails& details)
{
  std::unique_lock lock(m_statesLock);

  if (!m_titleInfo)
    return;

  // Details for this playlist
  SavePlaylistDetails(m_playedPlaylists, m_startWatchTime,
                      {.playlist = static_cast<int>(m_titleInfo->playlist),
                       .inMenu = m_isInMainMenu,
                       .duration = std::chrono::milliseconds(GetTotalTime()),
                       .details = details});

  // Reset watch timer for next playlist
  m_startWatchTime = std::chrono::steady_clock::now();
}

CDVDInputStream::UpdateState CDVDInputStreamBluray::UpdateItemFromSavedStates(CFileItem& item,
                                                                              double time,
                                                                              bool& closed)
{
  std::unique_lock lock(m_statesLock);

  // First add current state to the list of playlist states
  if (item.HasVideoInfoTag())
    SaveCurrentState(item.GetVideoInfoTag()->m_streamDetails);

  return UpdateItemFromPlaylistDetails(DVDSTREAM_TYPE_BLURAY, m_playedPlaylists, item, time,
                                       closed);
}

void CDVDInputStreamBluray::UpdateStack(CFileItem& item)
{
  return UpdateStackItem(item,
                         m_titleInfo ? std::chrono::milliseconds(m_titleInfo->duration / 90) : 0ms);
}
