"""Exercise the actual Player Info decoder without a display server."""
import subprocess
import tempfile
import unittest
from pathlib import Path


class OutputSignal(unittest.TestCase):
    def test_requested_versus_observed(self):
        source = r'''
#include "windowing/gbm/OutputSignal.h"
#include <cassert>
#include <initializer_list>
using namespace KODI::WINDOWING::GBM;
int main()
{
  static_assert(HdrReferenceGuard(0,false)==1);
  static_assert(HdrReferenceGuard(10,false)==4);
  static_assert(HdrReferenceGuard(16,false)==2);
  static_assert(HdrReferenceGuard(8,false)==2);
  static_assert(HdrReferenceGuard(8,true)==5);
  static_assert(HdrRequest(HdrReferenceGuard(10,false),false).bits==10);
  static_assert(HdrRequest(HdrReferenceGuard(8,false),true).bits==10);
  static_assert(HdrRequest(HdrReferenceGuard(8,false),false).bits==12);
  constexpr unsigned actual = 0x01220000, programmed = 0x01120000;
  constexpr auto hdr = HdrRequest(0, false);
  static_assert(hdr.preferred && hdr.bits == 10);
  static_assert(HdrRequest(2, true).bits == 10 && HdrRequest(2, false).bits == 12);
  static_assert(HdrRequest(4, false).format == 3 && HdrRequest(3, false).format == 2);
  static_assert(HdrRequest(5, false).bits == 12);
  for (auto value : {0u, 0xffffffffu, 0x02220081u, 0x01320081u, actual | 0x80u,
                     actual | 0x85u, actual | 0x91u, actual | 0x80000u, actual | 0x10081u})
    assert(!DecodeOutput(value).format);
  for (unsigned fmt = 1; fmt <= 4; ++fmt)
    for (unsigned bits : {6, 8, 10, 12, 16})
    {
      const auto raw = fmt | bits << 4;
      auto hw = DecodeOutput(actual | raw);
      assert(hw.hdmi && hw.readBack && hw.format == fmt && hw.bits == bits);
      assert(hw.Mismatch(hdr) == (bits < 10));
      assert(!DecodeOutput(programmed | raw).Mismatch(hdr));
      assert(!hw.Mismatch({fmt, bits}) && !hw.Mismatch({}));
    }
  OutputSample sample;
  sample.link = DecodeOutput(actual | 0x81);
  sample.request = hdr;
  assert(sample.Fallback());
  sample.minimum = true;
  assert(!sample.Fallback() && sample.link.Mismatch(sample.request));
  // 4:2:2 words tunnelled over an RGB8 plane. The depth of the packed
  // payload cannot be measured from the AVI InfoFrame or the plane.
  const auto packed = DecodeOutput(actual | 0x100c3);
  assert(packed.packed && packed.format == 3 && !packed.readBack);
  assert(!packed.Mismatch({3, 10}));
  const auto y444 = DecodeOutput(actual | 0x96a2);
  assert(y444.space == 3 && y444.range == 1 && y444.eotf == 2);
  assert(y444.Mismatch({3, 10}));
  sample.minimum = false;
  sample.request = {OUTPUT_422, 10, true};
  sample.link = y444;
  assert(sample.link.Mismatch(sample.request) && !sample.Fallback());
  sample.link = DecodeOutput(programmed | 0x81);
  assert(!sample.Fallback());
  assert(!DecodeOutput(0).Mismatch(hdr)); // unplug / modeset
  assert(!DecodeOutput(actual | 0x81).Mismatch({1, 8})); // TV-led tunnel

  // Reuse a sample across route changes, just like the Output column.
  sample.request = {OUTPUT_RGB, 8};
  assert(!sample.ShowRequest(false) && !sample.Fallback() && !sample.UsefulBits(false));
  sample.link = DecodeOutput(actual | 0x81);
  assert(!sample.ShowRequest(false) && !sample.Fallback());
  sample.request = hdr;
  assert(sample.ShowRequest(false) && sample.Fallback());
  sample.link = DecodeOutput(programmed | 0x81);
  assert(sample.ShowRequest(false) && !sample.Fallback());
  for (auto signal : {actual, programmed})
  {
    sample.link = DecodeOutput(signal | 0xc3);
    assert(!sample.ShowRequest(false) && !sample.Fallback()); // Auto accepts 12 bits
    sample.request = {OUTPUT_422, 10};
    assert(sample.ShowRequest(false) && !sample.UsefulBits(false));
    assert(!sample.ShowRequest(true) && sample.UsefulBits(true) == 10);
    sample.request = {OUTPUT_422, 12};
    assert(!sample.ShowRequest(true) && !sample.UsefulBits(true));
    sample.link = DecodeOutput(signal | 0xa3);
    assert(sample.ShowRequest(true) && !sample.UsefulBits(true));
    sample.request = {OUTPUT_444, 10};
    assert(sample.ShowRequest(false) && !sample.Fallback());
    sample.link = y444;
    assert(!sample.ShowRequest(false));
    sample.request = hdr;
    assert(!sample.ShowRequest(false));
  }
  sample.link = packed;
  sample.request = {OUTPUT_422, 10};
  assert(sample.UsefulBits(true) == 10 && !sample.ShowRequest(true));
  sample.link = {};
  assert(sample.ShowRequest(true) && !sample.UsefulBits(true) && !sample.Fallback());
  sample.request = {};
  assert(!sample.ShowRequest(false));
}
'''
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "output"
            subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-I", str(Path(__file__).resolve().parents[1] / "xbmc"),
                            "-x", "c++", "-", "-o", str(exe)], input=source, text=True, check=True)
            subprocess.run([exe], check=True)

    def test_studio_link_sources_are_distinct_in_every_translation(self):
        labels = Path(__file__).resolve().parents[1] / "system/cb1-studio/studio-language.js"
        test = r'''
const assert = require('node:assert/strict');
for (const locale of studioLocales) {
  if (locale.startsWith('en_')) continue;
  const {Actual, Programmed} = studioTranslations[locale];
  assert.ok(Actual?.trim() && Programmed?.trim(), locale);
  assert.notEqual(Actual, Programmed, locale);
}
assert.equal(studioTranslations.fr_fr.Actual, 'Réel');
assert.equal(studioTranslations.fr_fr.Programmed, 'Programmé');
'''
        subprocess.run(["node", "-"], input=labels.read_text(encoding="utf-8") + test, text=True, check=True)

    def test_studio_switching_and_disconnect(self):
        js = (Path(__file__).resolve().parents[1] / "system/cb1-studio/studio.js").read_text()
        summary = js[js.index("function studioViewLabel("):js.index("const esc=v=>")]
        render = js[js.index("  function renderActiveSignal(){"):js.index("  const displayReasons=")]
        test = r'''
const assert = require('node:assert/strict');
const t = x => x, num = t, esc = t, root = {}, $ = () => root;
const output = {format:'HDR10',requestedFormat:'',preferred:true,requestedBits:10,
                linkSource:'readback',linkFormat:'RGB 4:4:4',linkBits:8,fallback:true};
const state = {player:{playing:true},videoInfo:{input:{},output}};
function draw(){
  renderActiveSignal();
  return root.innerHTML;
}
assert.match(draw(), /Requested.*Auto · 10-bit preferred.*Actual.*RGB 4:4:4 · 8-bit · Fallback/);
const input = state.videoInfo.input;
Object.assign(input,{format:'Dolby Vision',profile:20,profileDetail:'20.0',multiview:true,
  codec:'hevc',eye:'L',width:3840,height:2160,fps:24});
const source = () => studioSignalLabels(state.videoInfo,'en',s =>
  ({'Left eye':'Œil gauche','Right eye':'Œil droit'})[s] || s)[0];
assert.deepEqual(source(),['Dolby Vision P20.0','3840 × 2160 · 24 fps · 3D → 2D · Œil gauche','MV-HEVC']);
Object.assign(input,{profileDetail:'20.4',eye:'R'});
assert.equal(source()[0],'Dolby Vision P20.4');
assert.match(source()[1],/3D → 2D · Œil droit$/);
input.packedViews=true;
assert.match(source()[1],/fps · 3D$/);
Object.assign(input,{packedViews:false,multiview:false});
assert.match(source()[1],/fps · 2D$/);
assert.equal(source()[2],'HEVC');
Object.assign(input,{profile:8,profileDetail:'8.1'});
assert.equal(source()[0],'Dolby Vision P8.1');
assert.doesNotMatch(source()[1],/3D|2D|Œil/);
Object.assign(output,{scanout:'RGB 4:4:4 / 10-bit',linkGamut:'BT.2020'});
assert.match(draw(),/Scanout container.*RGB 4:4:4 \/ 10-bit.*Colour.*BT\.2020/);
delete output.scanout;
Object.assign(output,{format:'Dolby Vision LLDV',preferred:false,requestedFormat:'YCbCr 4:2:2',
  linkSource:'programmed',linkBits:12,linkFormat:'YCbCr 4:2:2',payloadBits:10,fallback:false});
assert.match(draw(),/Requested.*YCbCr 4:2:2 · 10-bit.*Programmed.*12-bit.*precision.*10-bit/);
assert.doesNotMatch(draw(), /Actual|Fallback|RGB/);
const details = () => studioSignalLabels(state.videoInfo,'en')[1];
assert.deepEqual(details(), ['Dolby Vision LLDV', '', 'YCbCr 4:2:2 · 12-bit · BT.2020 · Programmed']);
Object.assign(output,{format:'Dolby Vision TV-Led',linkSource:'readback',connector:'HDMI',
  tunnel:'IPT-PQc2',linkFormat:'RGB 4:4:4',linkBits:8});
assert.deepEqual(details(), ['Dolby Vision TV-Led', '', 'IPT-PQc2 · RGB 4:4:4 · 8-bit · BT.2020']);
assert.match(draw(), /Connection.*HDMI/);
delete output.tunnel;
Object.assign(output,{format:'HDR10',gamut:'BT.2020'});
assert.deepEqual(details(), ['HDR10', '', 'RGB 4:4:4 · 8-bit · BT.2020']);
delete output.linkSource;
assert.match(draw(), /Actual.*Unavailable/);
Object.assign(output,{format:'SDR',gamut:'BT.709'});
assert.deepEqual(details(), ['SDR', '', 'Unavailable · BT.709']);
Object.assign(output,{format:'Dolby Vision',gamut:''});
assert.deepEqual(details(), ['Dolby Vision', '', 'Unavailable']);
state.player.playing=false;
assert.match(draw(), /No video playing/);
assert.doesNotMatch(draw(), /Dolby Vision|Actual|Programmed|12-bit/);
'''
        subprocess.run(["node", "-"], input=summary + render + test, text=True, check=True)
