"""Exercise the menu guards with stubbed navigation calls."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1] / "xbmc"
PLAYER = ROOT / "cores/VideoPlayer"


def run_cpp(source):
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "probe"
        subprocess.run(["c++", "-std=c++20", "-I", ROOT, "-x", "c++", "-", "-o", exe],
                       input=source, text=True, check=True)
        subprocess.run([exe], check=True)


class BlurayMenu(unittest.TestCase):
    def test_graphics_and_first_play(self):
        demux = (PLAYER / "DVDDemuxers/DVDDemuxFFmpeg.cpp").read_text()
        start = demux.index("if (m_pInput->IsStreamType", demux.index("CDemuxStream* CDVDDemuxFFmpeg::AddStream("))
        guard = demux[start:demux.index("#endif", start)]
        bluray = PLAYER / "DVDInputStreams/DVDInputStreamBluray"
        constants = "\n".join(line for line in bluray.with_suffix(".h").read_text().splitlines()
                              if line.startswith("#define HDMV_PID_IG_"))
        stream = bluray.with_suffix(".cpp").read_text()
        menu = stream[stream.index("bool CDVDInputStreamBluray::OnMenu()"):
                      stream.index("bool CDVDInputStreamBluray::IsInMenu()")]
        run_cpp(r"""
#include <cassert>
#include <initializer_list>
enum { DVDSTREAM_TYPE_BLURAY, AVDISCARD_ALL, BD_VK_POPUP };
struct Stream {int id, discard=0;};
struct Input {bool bd; bool IsStreamType(int) const {return bd;}};
""" + constants + """
Stream* add(Input* m_pInput, Stream* pStream){
""" + guard + """
  return pStream;
}
struct BLURAY_DISC_INFO {int num_titles;};
int calls=0, popup=-1;
auto bd_get_disc_info(BLURAY_DISC_INFO* disc){return disc;}
int bd_menu_call(void*,int){++calls;return 1;}
int bd_user_input(void*,int,int){return popup;}
struct CDVDInputStreamBluray {
  BLURAY_DISC_INFO* m_bd;
  bool m_navmode=true;
  struct Title {bool bdj=false;} title, *m_title=&title;
  struct Clip {unsigned ig_stream_count=0;} clip, *m_clip=&clip;
  bool shown=false;
  bool IsInMenu(){return shown;}
  int cleared=0;
  void ClearPendingSelections() {++cleared;}
  bool OnMenu(); bool OnTopMenu(); bool OnPopupMenu();
};
""" + menu + """
int main(){
  for(bool bd:{false,true}) for(int pid:{0x1100,0x1200,0x13ff,0x1400,0x141f,0x1420,0x1015}){
    Input input{bd}; Stream s{pid};
    bool ig=bd && pid>=0x1400 && pid<=0x141f;
    assert((add(&input,&s)==nullptr)==ig);
    assert((s.discard==AVDISCARD_ALL)==ig);
  }
  BLURAY_DISC_INFO disc{0};
  CDVDInputStreamBluray d{&disc};
  assert(!d.OnMenu() && !d.OnTopMenu() && calls==0);
  popup=0; assert(d.OnMenu() && calls==0);
  popup=-1; disc.num_titles=1; assert(d.OnMenu() && calls==1);
  d.m_navmode=false; assert(!d.OnMenu() && calls==1);
  d.m_navmode=true; d.clip.ig_stream_count=1;
  int before=d.cleared;
  assert(!d.OnMenu() && calls==1 && d.cleared==before);
  assert(d.OnTopMenu() && calls==2);
  d.shown=true; assert(d.OnMenu() && calls==3);
  d.shown=false; d.title.bdj=true; assert(d.OnMenu() && calls==4);
  popup=0; assert(d.OnMenu() && calls==4);
  d.m_bd=nullptr; assert(!d.OnTopMenu());
}
""")

    def test_java_still_requires_a_picture_and_both_drains(self):
        src = (PLAYER / "VideoPlayer.cpp").read_text()
        start = src.index("{", src.index("void CVideoPlayer::ProcessBdjPresentation()"))
        pump = src[start:src.index("\n}", start) + 2]
        program = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <deque>
#define HAVE_LIBBLURAY
#define BD_BDJ_PLAYBACK_CLOCK
#define BD_BDJ_PRESENTATION_TIMING
#define DVD_NOPTS_VALUE (-1e99)
#define DVD_MSEC_TO_TIME(n) (1000. * (n))
#define DVD_TIME_BASE 1000000.
#define DVD_PLAYSPEED_PAUSE 0
#define DVD_PLAYSPEED_NORMAL 1000
#define DVDSTATE_STILL 1
#define LOGDEBUG 0
struct CLog { static void Log(...) {} };
struct IDVDStreamPlayer { enum { SYNC_INSYNC=2 }; };
struct CDVDInputStreamBluray {
  unsigned end=0, released=0;
  bool still=false, waiting=false;
  bool WaitingForBdjStill(){return still;}
  bool WaitingForBdjPlaylist(){return waiting;}
  unsigned BdjEndSequence(){return end;}
  void ReleaseBdjEvents(unsigned n){ released=n; }
  void ReleaseBdjEnd(){released=end;end=0;}
  void PollBdjEvents(){}
  bool HdmvEndPending(){return false;}
  void ReleaseHdmvEnd(){}
  void SetBdjPlaybackTime(uint64_t){}
  void SetHdmvPresentedTime(uint64_t){}
} disc, *m_pInputStream=&disc;
struct Stream {
  double pts=DVD_NOPTS_VALUE;
  bool pending=false;
  bool HasData(){return pending;}
  double GetCurrentPts(){return pts;}
} video,audio,*m_VideoPlayerVideo=&video,*m_VideoPlayerAudio=&audio;
struct Renderer {
  bool pending=false;
  bool HasPendingVideoPresentation(){return pending;}
  void GetStats(int&,double& p,int& q,int&){p=video.pts;q=pending;}
} m_renderManager;
struct {bool inited=true; int id=0,syncState=2,dispTime=10;double dts=1000;} m_CurrentVideo;
struct {int state=DVDSTATE_STILL;} m_dvd;
struct Event {double pts; unsigned seq;};
std::deque<Event> m_bdjPresentationEvents;
bool m_bdjDraining=false,m_bdjStillDraining=false,m_bdjPresented=false;
int m_playSpeed=DVD_PLAYSPEED_NORMAL;
bool IsBlurayInput(){return true;}
void pump() @PUMP@
int main(){
  m_bdjPresentationEvents={{1100,1},{1200,2}};
  disc.still=true;m_bdjStillDraining=true;
  pump();assert(!disc.released);
  video.pts=1100;video.pending=true;
  pump();assert(disc.released==1);
  video.pts=DVD_NOPTS_VALUE;
  pump();assert(disc.released==1);
  m_renderManager.pending=true;video.pending=false;
  pump();assert(disc.released==1);
  m_renderManager.pending=false;m_playSpeed=0;
  pump();assert(disc.released==1);
  m_playSpeed=1000;disc.still=false;
  pump();assert(disc.released==1);
  disc.still=true;m_bdjStillDraining=false;
  pump();assert(disc.released==1);
  m_bdjStillDraining=true;
  pump();assert(disc.released==2);
  m_bdjPresentationEvents={{1500,3}};
  disc.end=3;
  pump();assert(disc.released==2);
  disc.still=false;disc.waiting=true;m_bdjDraining=true;audio.pending=true;
  pump();assert(disc.released==2);
  audio.pending=false;
  pump();assert(disc.released==3);
  disc.waiting=false;m_bdjDraining=false;m_bdjPresented=false;
  m_bdjPresentationEvents={{DVD_NOPTS_VALUE,4}};
  pump();assert(disc.released==3);
  video.pts=1200;
  pump();assert(disc.released==4);
}
'''
        run_cpp(program.replace('@PUMP@', pump))

    def test_java_to_hdmv_runs_the_program_before_reading_media(self):
        src = (PLAYER / "DVDInputStreams/DVDInputStreamBluray.cpp").read_text()
        title = src[src.index("case BD_EVENT_TITLE:", src.index("void CDVDInputStreamBluray::ProcessEvent()")):]
        start = src.index("{", src.index("CDVDInputStream::ENextStream CDVDInputStreamBluray::NextStream()"))
        run_cpp(r"""
#include <cassert>
#include <cstdint>
#define BD_BDJ_PRESENTATION_TIMING
#define LOGDEBUG 0
struct CLog {static void Log(...){}};
enum {BD_EVENT_NONE, BD_EVENT_TITLE, BD_EVENT_PLAYLIST, HOLD_ERROR, HOLD_STILL, HOLD_DATA};
enum {BLURAY_TITLE_FIRST_PLAY=65535, BLURAY_TITLE_TOP_MENU=0};
struct Event {unsigned event,param;} m_event;
struct Title {bool bdj;} javaTitle{true},hdmvTitle{false};
struct BLURAY_DISC_INFO {
  unsigned num_titles=2;
  Title *top_menu=&javaTitle,*first_play=&javaTitle;
  Title *titles[3]={nullptr,&javaTitle,&hdmvTitle};
} info;
const Title* m_title=&javaTitle;
int m_bd=1,m_hold=HOLD_DATA,steps=0;
bool m_navmode=true,m_aborted=false,m_menu=false,m_isInMainMenu=false;
bool m_hdmvProgramEnded=false,m_hdmvEndPending=false,m_hdmvEndReleased=false;
bool m_bdjWaitingForPlaylist=true;
unsigned m_playlistGeneration=0,m_bdjEndSequence=0;
uint64_t m_hdmvPresentedTime=0;
bool HasGivenUpReading(){return false;}
bool WaitingForReadablePlaylist(){return false;}
void ApplyPendingSelections(){}
void ClearPendingSelections(){}
const BLURAY_DISC_INFO* bd_get_disc_info(int){return &info;}
int bd_get_event(int,Event*){return 0;}
int bd_read_ext(int,void* data,int n,Event* e){
 assert(!data && !n && !m_title->bdj);
 if (++steps==2) e->event=BD_EVENT_PLAYLIST;
 return 0;
}
void ProcessEvent(){
 switch(m_event.event){
 """ + title[:title.index('case BD_EVENT_PLAYLIST:')] + """
 case BD_EVENT_PLAYLIST:m_hdmvEndReleased=false;break;
 }
 m_event={};
}
enum Result {NEXTSTREAM_NONE,NEXTSTREAM_RETRY,NEXTSTREAM_OPEN};
Result next() """ + src[start:src.index("\n}",start)+2] + """
int main(){
 m_event={BD_EVENT_TITLE,1};
 assert(next()==NEXTSTREAM_RETRY && !steps && m_bdjWaitingForPlaylist);
 m_event={BD_EVENT_TITLE,2};
 assert(next()==NEXTSTREAM_RETRY && steps==1 && !m_bdjWaitingForPlaylist);
 assert(next()==NEXTSTREAM_OPEN && steps==2);
}
""")

    def test_file_replacement_does_not_release_the_outgoing_disc(self):
        src = (PLAYER / "VideoPlayer.cpp").read_text()
        header = (PLAYER / "VideoPlayer.h").read_text()
        reopen = src[src.index("if (pMsg->IsType(CDVDMsg::PLAYER_OPENFILE)"):]
        flush = src[src.index("void CVideoPlayer::FlushBuffers("):]
        call = reopen[reopen.index("FlushBuffers("):].split(";", 1)[0]
        signature = header[header.index("void FlushBuffers("):].split(";", 1)[0]
        policy = header[header.index("enum class FlushInput"):].split(";", 1)[0] + ";"
        run_cpp(r"""
#include <cassert>
constexpr double DVD_NOPTS_VALUE=-1;
int released=0;
bool m_bdjAudioHandoff=false;
int m_CurrentAudio;
void CloseStream(int,bool) {}
void ResetBdjPresentation() { ++released; }
@POLICY@
@SIGNATURE@
@BEGIN@
}
int main() {
  @REOPEN@;
  assert(released == 0);
  FlushBuffers(2000,true,true);
  assert(released == 1);
}
""".replace("@REOPEN@", call).replace("@SIGNATURE@", signature)
            .replace("@BEGIN@", flush[flush.index("{"):flush.index("m_syncStartPtsWait.reset()")])
            .replace("@POLICY@", policy))
