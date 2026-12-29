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
  void ClearPendingSelections() {}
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
  d.m_bd=nullptr; assert(!d.OnTopMenu());
}
""")
