"""Replay explicit OSD requests while a BD-J navigation event owns the reader."""
import unittest
from test_bluray_menu import PLAYER, run_cpp


class BluraySelection(unittest.TestCase):
    def test_switch_from_sidecar_during_hold(self):
        player = (PLAYER / "VideoPlayer.cpp").read_text()
        start = player.index("if (stream && bluray.DeferStreamSelection(false,")
        end = player.index("if (stream && bluray.SetActiveSubtitleStream(", start)
        run_cpp(r"""
#include <cassert>
#include <initializer_list>
struct Track {int source=0, dvdNavId=0x1200;} m_CurrentSubtitle;
bool IsExternalSubtitleSource(int source){return source==1;}
bool shown;
void CloseStream(Track& track, bool drain){assert(!drain); track.source=-1;}
void SetSubtitleVisibleInternal(bool value){shown=value;}
struct Disc {bool hold; bool DeferStreamSelection(bool,int,bool){return hold;}};
bool dispatch(Disc bluray, Track* stream, bool visible){
  do {
""" + player[start:end] + r"""
    return false;
  } while(false);
  return true;
}
int main(){
  Track track;
  for(bool visible:{false,true}){
    shown=!visible; m_CurrentSubtitle.source=1;
    assert(!dispatch({false},&track,visible) && m_CurrentSubtitle.source==1);
    assert(!dispatch({true},nullptr,visible) && m_CurrentSubtitle.source==1);
    assert(dispatch({true},&track,visible) && m_CurrentSubtitle.source==-1 && shown==visible);
    m_CurrentSubtitle.source=0;
    assert(dispatch({true},&track,visible) && m_CurrentSubtitle.source==0);
  }
}
""")

    def test_request_survives_only_its_handover(self):
        path = PLAYER / "DVDInputStreams/DVDInputStreamBluray"
        cpp = path.with_suffix(".cpp").read_text()
        header = path.with_suffix(".h").read_text()
        pending = header[header.index("  bool HasDeferredStreamSelection()"):
                         header.index("  void ProcessEvent();")]
        members = header[header.index("  struct PendingSelection"):
                         header.index("  bool FollowsDiscStream(")]
        selection = cpp[cpp.index("static unsigned int StreamNumber("):
                        cpp.index("bool CDVDInputStreamBluray::SetActiveAudioStream(")]
        visibility = cpp[cpp.index("void CDVDInputStreamBluray::SetSubtitleVisible("):
                         cpp.index("void CDVDInputStreamBluray::SetHdmvPresentedTime(")]
        next_stream = cpp[cpp.index("CDVDInputStream::ENextStream CDVDInputStreamBluray::NextStream()"):
                          cpp.index("void CDVDInputStreamBluray::UserInput(")]
        player = (PLAYER / "VideoPlayer.cpp").read_text()
        switch = player[player.index("  auto canSwitchAudio = "):
                        player.index("  if (KODI::AUDIO::OMNIPHONY::HasChange()")]
        self.assertIn(".HasDeferredStreamSelection()", switch)
        self.assertIn("pMsg == audioSeek && !canSwitchAudio()", player)
        for audio, setter, change in (("true", "SetActiveAudioStream", "CloseStream(m_CurrentAudio"),
                                      ("false", "SetActiveSubtitleStream", "ReopenSubtitleStream(st)")):
            begin = player.index(f"bluray.DeferStreamSelection({audio},")
            activation = player.index("bluray." + setter, begin)
            self.assertIn("continue;", player[begin:activation])
            self.assertLess(activation, player.index(change, begin))
        for event in ("TITLE", "ANGLE", "PLAYLIST", "PLAYLIST_STOP", "END_OF_TITLE"):
            start = cpp.index("case BD_EVENT_" + event + ":", cpp.index("::ProcessEvent()"))
            self.assertIn("ClearPendingSelections();", cpp[start:cpp.index("break;", start)])
        run_cpp(r"""
#include <cassert>
#include <cstdint>
#include <utility>
enum {HOLD_HELD,HOLD_ERROR,HOLD_STILL,HOLD_DATA,BD_EVENT_NONE,BD_EVENT_PLAYITEM,
      BD_EVENT_PLAYLIST,BLURAY_AUDIO_STREAM,BLURAY_PG_TEXTST_STREAM};
struct BLURAY_STREAM_INFO {uint16_t pid;};
struct Clip {
  BLURAY_STREAM_INFO audio_streams[3]{{0x1100},{0x1101},{0x1102}};
  BLURAY_STREAM_INFO pg_streams[2]{{0x1200},{0x1201}};
  int audio_stream_count=3,pg_stream_count=2;
};
struct Event {int event=BD_EVENT_NONE;};
struct Disc {bool bdj=true, reject=false; int attempts=0,audio=1,pg=1,visible=0;};
bool bd_get_event(Disc*,Event*){return false;}
int bd_read_ext(Disc*,void*,int,Event*){return 0;}
int bd_select_stream(Disc* d,int type,int number,int visible){
  ++d->attempts;
  if (d->reject) return 0;
  if(type==BLURAY_AUDIO_STREAM) d->audio=number;
  else { d->pg=number; d->visible=visible; }
  return 1;
}
struct CDVDInputStream {enum ENextStream {NEXTSTREAM_NONE,NEXTSTREAM_RETRY,NEXTSTREAM_OPEN};};
struct CDVDInputStreamBluray : CDVDInputStream {
  Disc disc; Disc *m_bd=&disc,*m_title=&disc,*m_titleInfo=&disc;
  Clip clip; Clip* m_clip=&clip; int m_hold=HOLD_HELD;
  bool m_navmode=true,m_aborted=false,m_hdmvEndPending=false;
  bool m_hdmvEndReleased=false,m_hdmvProgramEnded=false;
  unsigned m_pgStreamNumber=1;
  bool HasGivenUpReading(){return false;}
  bool WaitingForReadablePlaylist(){return false;}
  Event m_event{BD_EVENT_PLAYITEM};
  void ProcessEvent(){
    if(m_event.event==BD_EVENT_PLAYLIST) ClearPendingSelections();
    m_event={};
  }
  ENextStream NextStream();
  void SetSubtitleVisible(bool);
  bool DeferStreamSelection(bool,int,bool);
  void CancelStreamSelection(bool);
""" + pending + members + "};\n" + selection + visibility + next_stream + r"""
int main(){
  CDVDInputStreamBluray d;
  assert(!d.HasDeferredStreamSelection());
  assert(!d.DeferStreamSelection(true,0x1fff,true));
  assert(!d.DeferStreamSelection(false,0x12ff,true));
  assert(d.DeferStreamSelection(true,0x1101,true));
  assert(d.HasDeferredStreamSelection());
  assert(d.DeferStreamSelection(true,0x1102,true));
  assert(d.DeferStreamSelection(false,0x1201,false));
  d.SetSubtitleVisible(true);
  assert(!d.disc.attempts && d.disc.audio==1 && d.disc.pg==1);
  assert(d.NextStream()==CDVDInputStream::NEXTSTREAM_OPEN);
  assert(!d.HasDeferredStreamSelection());
  assert(d.disc.attempts==2 && d.disc.audio==3 && d.disc.pg==2 && d.disc.visible);
  d.NextStream(); assert(d.disc.attempts==2);
  assert(!d.DeferStreamSelection(true,0x1100,true));
  for(int mode=0;mode<7;++mode){
    CDVDInputStreamBluray s;
    assert(s.DeferStreamSelection(true,0x1101,true));
    if(mode==0) s.m_event.event=BD_EVENT_PLAYLIST;
    if(mode==1) s.CancelStreamSelection(true);
    if(mode==2) s.clip.audio_stream_count=1;
    if(mode==3) s.m_clip=nullptr;
    if(mode==4) s.disc.reject=true;
    if(mode==5) s.m_aborted=true;
    if(mode==6) std::swap(s.clip.audio_streams[0],s.clip.audio_streams[1]);
    s.NextStream(); s.NextStream();
    assert(s.disc.audio==1 && s.disc.attempts==(mode==4));
  }
  CDVDInputStreamBluray pair;
  assert(pair.DeferStreamSelection(true,0x1101,true));
  assert(pair.DeferStreamSelection(false,0x1201,false));
  pair.CancelStreamSelection(false);
  assert(pair.HasDeferredStreamSelection());
  pair.NextStream();
  assert(pair.disc.attempts==1 && pair.disc.audio==2 && pair.disc.pg==1);
  assert(!pair.HasDeferredStreamSelection());
  CDVDInputStreamBluray subs;
  assert(subs.DeferStreamSelection(false,0x1201,true));
  assert(subs.HasDeferredStreamSelection());
  subs.CancelStreamSelection(false);
  assert(!subs.HasDeferredStreamSelection());
  CDVDInputStreamBluray normal;
  normal.disc.bdj=false; assert(!normal.DeferStreamSelection(true,0x1101,true));
  normal.disc.bdj=true; normal.m_navmode=false;
  assert(!normal.DeferStreamSelection(false,0x1200,true));
}
""")
