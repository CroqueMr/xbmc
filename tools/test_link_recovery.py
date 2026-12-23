"""Run the GBM link recovery transaction with a deterministic DRM device."""

from pathlib import Path
import subprocess
import tempfile
import unittest


def definition(path, signature):
    source = path.read_text()
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


class LinkRecovery(unittest.TestCase):
    def test_hotplug_matches_only_the_bound_device_and_connector(self):
        gbm = Path(__file__).resolve().parents[1] / "xbmc/windowing/gbm"
        match = definition(gbm / "WinSystemGbmEGLContext.cpp", "bool MatchesHotplug(")
        program = r"""#include <cassert>
#include <string_view>
MATCH
int main(){
  assert(MatchesHotplug(true, "1", nullptr, "55"));
  assert(MatchesHotplug(true, "1", "55", "55"));
  assert(!MatchesHotplug(false, "1", "55", "55"));
  assert(!MatchesHotplug(true, "1", "5", "55"));
  assert(!MatchesHotplug(true, "1", "550", "55"));
  assert(!MatchesHotplug(true, nullptr, "55", "55"));
  assert(!MatchesHotplug(true, "0", "55", "55"));
}
""".replace("MATCH", match)
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "event"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-x", "c++", "-", "-o", str(exe)], input=program, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_only_one_good_transition_on_the_same_live_mode(self):
        drm = Path(__file__).resolve().parents[1] / "xbmc/windowing/gbm/drm"
        check = definition(drm / "DRMAtomic.cpp", "void CDRMAtomic::CheckLinkStatus()")
        match = definition(drm / "DRMConnector.cpp", "bool CDRMConnector::HasMode(")
        program = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <cerrno>

constexpr int DRM_MODE_CONNECTED=1, DRM_MODE_LINK_STATUS_GOOD=0, DRM_MODE_LINK_STATUS_BAD=1;
constexpr int DRM_MODE_ATOMIC_TEST_ONLY=1, DRM_MODE_ATOMIC_ALLOW_MODESET=2, LOGINFO=0, LOGWARNING=1;
struct CLog { template<class... T> static void Log(T&&...) {} };
struct drmModeModeInfo {
  int clock=594000, hdisplay=3840, hsync_start=4016, hsync_end=4104, htotal=4400, hskew=0,
      vdisplay=2160, vsync_start=2168, vsync_end=2178, vtotal=2250, vscan=0, flags=0;
};
drmModeModeInfo selected;
struct drmModeConnector {
  int connection=DRM_MODE_CONNECTED, count_modes=1;
  drmModeModeInfo* modes=&selected;
} route;
static int probes, tests, commits, failTest, failCommit;
static uint64_t blob=32, crtc=5, state=0, changeDuringTest=0;
struct CDRMConnector {
  std::string_view type="HDMI-A";
  std::string_view GetType()const{return type;}
  uint32_t GetId()const{return 9;}
  uint64_t EdidBlob()const{return 32;}
  uint32_t GetPropertyId(std::string_view key)const {assert(key=="link-status");return 15;}
  std::optional<uint64_t> ReadPropertyValue(std::string_view key)const {
    if(key=="link-status")return state;
    if(key=="EDID")return blob;
    if(key=="CRTC_ID")return crtc;
    return {};
  }
  static bool HasMode(const drmModeConnector*,const drmModeModeInfo&);
};
struct Crtc { uint32_t GetCrtcId() const{return 5;} };
struct drmModeAtomicReq {bool set=false;};
static drmModeAtomicReq* drmModeAtomicAlloc(){return new drmModeAtomicReq;}
static void drmModeAtomicFree(drmModeAtomicReq* p){delete p;}
static drmModeConnector* drmModeGetConnector(int,int id){++probes;assert(id==9);return &route;}
static void drmModeFreeConnector(drmModeConnector*){}
static int drmModeAtomicAddProperty(drmModeAtomicReq* r,int id,int prop,int value){
  assert(id==9 && prop==15 && !r->set && value==DRM_MODE_LINK_STATUS_GOOD);r->set=true;return 0;
}
static int drmModeAtomicCommit(int,drmModeAtomicReq* r,int flags,void*){
  assert(r->set && (flags&DRM_MODE_ATOMIC_ALLOW_MODESET));
  if(flags&DRM_MODE_ATOMIC_TEST_ONLY){
    ++tests;
    if(changeDuringTest==1)blob++;
    if(changeDuringTest==2)crtc++;
    if(changeDuringTest==3)state=0;
    return failTest ? -1 : 0;
  }
  assert(tests>commits);++commits;return failCommit ? -1 : 0;
}
struct CDRMAtomic {
  int m_fd=4;
  CDRMConnector connector,*m_connector=&connector;
  Crtc controller,*m_crtc=&controller;
  drmModeModeInfo m_committedMode;
  bool m_linkRecoveryUsed=false,m_cb1Pending=false,m_cb1Uncertain=false,m_active=true,pending=false,owner=true;
  bool HasPendingRequest()const{return pending;}
  bool IsSelectedModeCommitted()const{return owner;}
  void CheckLinkStatus();
};
MATCH
CHECK
int main(){
 CDRMAtomic d;
 auto poll=[&]{d.CheckLinkStatus();};
 for(int i=0;i<20;i++)poll();
 state=2;poll();
 state=1;d.m_cb1Pending=true;poll();d.m_cb1Pending=false;
 d.pending=true;poll();d.pending=false;
 d.owner=false;poll();d.owner=true;
 d.m_cb1Uncertain=true;poll();d.m_cb1Uncertain=false;
 d.connector.type="eDP";poll();d.connector.type="HDMI-A";
 assert(!probes && !tests && !commits);
 auto reset=[&]{state=0;poll();state=1;blob=32;crtc=5;changeDuringTest=0;};
 for(int i=0;i<40;i++)poll();
 assert(probes==1 && tests==1 && commits==1);
 reset();failTest=1;poll();poll();failTest=0;
 assert(tests==2 && commits==1);
 reset();failCommit=1;poll();poll();failCommit=0;
 assert(tests==3 && commits==2);
 reset();selected.clock--;poll();poll();selected.clock++;
 reset();route.connection=2;poll();route.connection=DRM_MODE_CONNECTED;
 reset();crtc=6;poll();
 reset();blob=33;poll();
 assert(tests==3 && commits==2);
 for(int i=1;i<=3;i++){reset();changeDuringTest=i;poll();poll();}
 assert(tests==6 && commits==2);
 reset();d.connector.type="DP";poll();assert(tests==7 && commits==3);
}
""".replace("MATCH", match).replace("CHECK", check)
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "link"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-x", "c++", "-", "-o", str(exe)], input=program, text=True, check=True)
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
