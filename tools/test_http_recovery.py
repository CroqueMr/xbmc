"""Replay HTTP starvation inside Kodi's cache read without a network or wall clock."""

from pathlib import Path
import subprocess
import tempfile
import unittest


XBMC = Path(__file__).resolve().parents[1] / 'xbmc'


def function(path, signature):
    source = (XBMC / path).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


def run_driver(source):
    with tempfile.TemporaryDirectory() as work:
        binary = Path(work) / 'recovery'
        subprocess.run(['c++', '-std=c++20', '-x', 'c++', '-', '-o', binary],
                       check=True, input=source, text=True)
        subprocess.run([binary], check=True, cwd=work, timeout=5)


class HttpRecovery(unittest.TestCase):
    def test_async_sample_wait_is_short_once_then_backs_off(self):
        process = function('cores/VideoPlayer/VideoPlayer.cpp', 'void CVideoPlayer::Process()')
        start = process.index('    if (pPacket && !pStream)')
        stop = process.index('    if (!pPacket)', start)
        run_driver(r'''
#include <cassert>
#include <chrono>
using namespace std::chrono_literals;
enum { DVDSTREAM_TYPE_ADDON };
struct Input
{
  bool addon = true, demux = true;
  bool IsStreamType(int) const { return addon; }
  bool GetIDemux() const { return demux; }
} input;
struct Packet { int iStreamId = -1, iSize = 0; };
struct CDVDDemuxUtils { static void FreeDemuxPacket(Packet*) {} };
struct CThread
{
  static inline std::chrono::milliseconds delay{};
  static void Sleep(std::chrono::milliseconds value) { delay = value; }
};
int main()
{
  unsigned emptyPackets = 0;
  auto poll = [&](Packet packet = {}, bool valid = false)
  {
    auto* m_pInputStream = &input;
    auto* pPacket = &packet;
    const bool pStream = valid;
    CThread::delay = 0ms;
    do
    {
      EMPTY_PACKETS
    } while (false);
    return CThread::delay;
  };
  for (int sample = 0; sample < 120; ++sample)
  {
    for (int i = 0; i < 10; ++i) assert(poll() == 0ms);
    assert(poll() == 1ms);
    for (int i = 0; i < 30; ++i) assert(poll() == 10ms);
    assert(poll({1, 200}, true) == 0ms && emptyPackets == 0);
  }
  emptyPackets = 10;
  assert(poll({-11, 0}) == 10ms);
  emptyPackets = 10;
  assert(poll({-1, 50}) == 10ms);
  emptyPackets = 10;
  input.demux = false;
  assert(poll() == 10ms);
  emptyPackets = 10;
  input = {false, true};
  assert(poll() == 10ms);
}
'''.replace('EMPTY_PACKETS', process[start:stop]))

    def test_wait_preserves_read_and_real_eof(self):
        cache = function('filesystem/FileCache.cpp', 'ssize_t CFileCache::Read(')
        constants = (XBMC / 'filesystem/CacheStrategy.h').read_text().splitlines()
        driver = r'''
#include <cassert>
#include <chrono>
#include <climits>
#include <functional>
#include <mutex>
#include <sys/types.h>
using namespace std::chrono_literals;
enum { LOGERROR, LOGWARNING };
struct CLog { template<class... T> static void Log(T...) {} };
struct Cache {
  int misses = 0;
  bool end = false, disk = false;
  int ReadFromCache(char* data, size_t) {
    if (end) return 0;
    if (misses) return CACHE_RC_WOULD_BLOCK;
    *data = 'x';
    return 1;
  }
  bool IsEndOfInput() const { return end; }
  int WaitForData(int, std::chrono::milliseconds) {
    if (end) return 0;
    if (!misses) return 1;
    --misses;
    return disk ? CACHE_RC_TIMEOUT : 0;
  }
};
struct CFileCache {
  Cache* m_pCache;
  std::function<bool()> m_onReadWait;
  std::chrono::seconds MAX_READ_WAIT{60};
  std::mutex m_sync;
  int m_sourcePath = 0, m_seekError = 0, m_readPos = 0;
  bool m_sourcePositionValid = true, m_bStop = false;
  void SetLastError(int) {}
  ssize_t Read(void*, size_t);
};
@READ@
int main() {
  for (bool disk : {false, true}) {
    Cache source{5, false, disk};
    int waits = 0;
    CFileCache file{&source, [&] { ++waits; return true; }};
    char data = 0;
    assert(file.Read(&data, 1) == 1 && data == 'x');
    assert(waits == 5 && file.m_readPos == 1);
    source.end = true;
    assert(file.Read(&data, 1) == 0 && waits == 5);
    source.end = false;
    source.misses = 5;
    file.m_onReadWait = [] { return false; };
    assert(file.Read(&data, 1) == -1 && file.m_readPos == 1);
    file.m_sourcePositionValid = false;
    assert(file.Read(&data, 1) == -1 && source.misses == 4);
    file.m_sourcePositionValid = true;
    file.m_onReadWait = [&] { source.end = true; return true; };
    assert(file.Read(&data, 1) == 0 && file.m_readPos == 1);
    source.end = false;
    file.m_onReadWait = {};
    assert(file.Read(&data, 1) == (disk ? -1 : 0));
    assert(source.misses == 2);
    file.MAX_READ_WAIT = 0s;
    file.m_onReadWait = [] { return true; };
    assert(file.Read(&data, 1) == -1 && source.misses == 1);
    assert(file.m_readPos == 1);
  }
}
'''
        definitions = '\n'.join(line for line in constants if line.startswith('#define CACHE_RC_'))
        run_driver(definitions + driver.replace('@READ@', cache))

    def test_only_pauses_a_running_player_with_drained_queues(self):
        wait = function('cores/VideoPlayer/VideoPlayer.cpp', 'bool CVideoPlayer::OnReadWait(')
        wait += function('cores/VideoPlayer/VideoPlayer.cpp', 'void CVideoPlayer::UpdateReadWaitTime(')
        driver = r'''
#include <cassert>
#include <chrono>
#include <cmath>
#include <mutex>
#define DVD_TIME_TO_MSEC(t) ((t) / 1000.0)
enum { DVD_PLAYSPEED_NORMAL = 1000, CACHESTATE_DONE, CACHESTATE_FULL };
struct Stream {
  bool inited = true, stalled = false, live = false;
  int level = 0, updates = 0, position = -1;
  void SetPlayTimes(int, int current, int, int) { position = current; ++updates; }
  bool IsRealtime() const { return live; }
  bool IsStalled() const { return stalled; }
  int GetLevel() const { return level; }
  int GetLevelVQ() const { return level; }
};
struct CVideoPlayer {
  Stream m_CurrentAudio, m_CurrentVideo, input;
  Stream *m_VideoPlayerAudio = &m_CurrentAudio, *m_VideoPlayerVideo = &m_CurrentVideo;
  Stream *m_pInputStream = &input, *m_processInfo = &m_CurrentVideo;
  bool m_bAbortRequest = false, m_pDemuxer = true;
  struct {
    int startTime = 0, timeMin = 0, timeMax = 75000, time = 0;
    bool caching = false;
  } m_State;
  struct {
    std::chrono::milliseconds GetTimeWithoutCuts(std::chrono::milliseconds t) const {
      return t - std::chrono::milliseconds{1000};
    }
  } m_Edl;
  std::mutex m_StateSection;
  double m_stateClock = 0, clock = 4250000;
  double GetCaughtUpClock() const { return clock; }
  void UpdateReadWaitTime();
  int m_playSpeed = DVD_PLAYSPEED_NORMAL, m_caching = CACHESTATE_DONE, changes = 0;
  void SetCaching(int mode) { assert(mode == CACHESTATE_FULL); ++changes; m_caching = mode; }
  bool OnReadWait();
};
@WAIT@
int main() {
  CVideoPlayer p;
  assert(p.OnReadWait() && !p.changes);
  assert(p.m_CurrentVideo.updates == 1 && p.m_CurrentVideo.position == 3250);
  assert(!p.m_State.caching && p.m_State.time == 3250);
  p.clock += 250000;
  p.m_CurrentAudio.stalled = true;
  p.m_CurrentVideo.level = 75;
  assert(p.OnReadWait() && !p.changes);
  p.m_CurrentVideo.level = 0;
  p.input.live = true;
  assert(p.OnReadWait() && !p.changes);
  p.input.live = false;
  p.m_playSpeed = 0;
  assert(p.OnReadWait() && !p.changes);
  p.m_playSpeed = DVD_PLAYSPEED_NORMAL;
  assert(p.OnReadWait() && p.changes == 1);
  assert(p.OnReadWait() && p.changes == 1);
  assert(p.m_CurrentVideo.updates == 3 && p.m_CurrentVideo.position == 3500);
  assert(p.m_State.caching && p.m_State.time == 3500 && p.m_stateClock == p.clock);
  p.m_caching = CACHESTATE_DONE;
  p.m_CurrentAudio.stalled = false;
  p.m_CurrentVideo.stalled = true;
  p.m_CurrentVideo.inited = false;
  assert(p.OnReadWait() && p.changes == 1);
  p.m_CurrentVideo.inited = true;
  assert(p.OnReadWait() && p.changes == 2);
  p.m_bAbortRequest = true;
  assert(!p.OnReadWait() && p.changes == 2);
}
'''
        run_driver(driver.replace('@WAIT@', wait))


class StudioAccess(unittest.TestCase):
    def test_studio_follows_confirmed_http_preferences(self):
        path = 'network/NetworkServices.cpp'
        changed = function(path, 'void CNetworkServices::OnSettingChanged(')
        start = function(path, 'void CNetworkServices::Start()')
        self.assertIn('SyncStudioSettings(*m_settings)', start)
        self.assertIn('SyncStudioSettings(*m_settings)', changed)
        self.assertNotIn('SyncStudioSettings(', function(path, 'bool CNetworkServices::OnSettingChanging('))
        self.assertNotIn('SyncStudioSettings(', function(path, 'bool CNetworkServices::StopWebserver('))
        run_driver(r'''
#include <cassert>
#include <string>
struct CSettings {
  static constexpr auto SETTING_SERVICES_WEBSERVER="server";
  static constexpr auto SETTING_SERVICES_WEBSERVERAUTHENTICATION="auth";
  static constexpr auto SETTING_SERVICES_WEBSERVERPASSWORD="password";
  bool server=true, auth=true, studio=true, local=false;
  std::string password="saved";
  int writes=0;
  bool GetBool(std::string id) const {
    if (id=="server") return server;
    if (id=="auth") return auth;
    if (id=="dvbridge.studiolocal") return local;
    assert(id=="dvbridge.studio"); return studio;
  }
  std::string GetString(std::string id) const { assert(id=="password"); return password; }
  bool SetBool(std::string id, bool value) {
    assert(id=="dvbridge.studio" && !value); ++writes; studio=value; return true;
  }
};
struct CServiceBroker {
  static CServiceBroker GetResourcesComponent() { return {}; }
  CServiceBroker GetLocalizeStrings() const { return {}; }
  std::string Get(int id) const { return std::to_string(id); }
};
enum { LOGINFO };
struct CLog { static void Log(int, const char*, const std::string&) {} };
struct CGUIDialogKaiToast {
  enum { Info };
  static inline std::string last;
  static void QueueNotification(int, std::string, std::string reason) { last=reason; }
};
''' + function(path, 'bool LocalStudio(') + '\n' +
            function(path, 'int MissingStudioRequirement(') + '\n' +
            function(path, 'void SyncStudioSettings(') + r'''
int main() {
  CSettings s;
  SyncStudioSettings(s);
  assert(s.studio && !s.writes && CGUIDialogKaiToast::last.empty());
  s.local=true;
  assert(!LocalStudio(s));
  s.server=false;
  assert(!LocalStudio(s));
  s.password.clear();
  assert(LocalStudio(s));
  SyncStudioSettings(s);
  assert(s.studio && !s.writes && !s.server);
  s.server=true;
  s.auth=false;
  SyncStudioSettings(s);
  assert(LocalStudio(s) && s.studio && !s.writes);
  s.auth=true;
  SyncStudioSettings(s);
  assert(!LocalStudio(s) && !s.studio && s.writes==1);
  for (int missing : {1052, 263, 42708}) {
    s={};
    if (missing==1052) s.auth=false;
    if (missing==263) s.server=false;
    if (missing==42708) s.password.clear();
    const auto before=s;
    SyncStudioSettings(s);
    assert(!s.studio && s.writes==1);
    assert(s.auth==before.auth && s.server==before.server && s.password==before.password);
    assert(CGUIDialogKaiToast::last.starts_with(std::to_string(missing)));
    SyncStudioSettings(s);
    s.server=s.auth=true; s.password="new";
    SyncStudioSettings(s);
    assert(!s.studio && s.writes==1);
  }
}
''')
