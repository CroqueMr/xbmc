"""Run Kodi's transition observer against read-only, simulated KMS connectors."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


class HDMITraceTests(unittest.TestCase):
    def test_playback_and_restore(self):
        xbmc = Path(__file__).resolve().parents[1] / "xbmc"
        gbm = xbmc / "windowing/gbm"
        with tempfile.TemporaryDirectory() as work:
            folder = Path(work)
            shutil.copy(gbm / "HDMITrace.cpp", folder)
            (folder / "drm").mkdir()
            (folder / "utils").mkdir()
            (folder / "utils/log.h").write_text(r'''
#pragma once
#include <fmt/format.h>
#include <vector>
constexpr int LOGINFO = 1, LOGWARNING = 2, LOGERROR = 3;
struct CLog {
  static inline std::vector<std::string> lines;
  static void Log(int, const char*, const std::string& line) { lines.push_back(line); }
};
''')
            (folder / "drm/DRMUtils.h").write_text(r'''
#include <optional>
#include <string_view>
#include <cstdint>
enum { DRM_MODE_CONNECTED = 1, DRM_MODE_DISCONNECTED };
struct drmModeConnector {
  int connection{1}, count_props{9};
  uint32_t props[9]{1,2,3,4,5,6,7,8,9};
  uint64_t prop_values[9]{31, 9, 0, 0x01220081};
} conn;
struct Mode { int hdisplay{3840}, vdisplay{2160}; };
struct drmModeCrtc { bool mode_valid{true}; Mode mode; } pipeState;
uint8_t payload[27]{0x46, 0xd0, 0, 2};
struct hdr_output_metadata {
  uint32_t metadata_type;
  struct { uint8_t eotf; uint16_t max_display_mastering_luminance,max_cll; } hdmi_metadata_type1;
} hdr{0,{2,4000,1000}};
struct drmModePropertyBlobRes { unsigned length; void* data; } blob{27,payload}, hdrBlob{sizeof(hdr),&hdr};
unsigned reads{};
bool gone{};
auto drmModeGetConnectorCurrent(int, uint32_t) { ++reads; return gone ? nullptr : &conn; }
auto drmModeGetCrtc(int, uint32_t) { return &pipeState; }
auto drmModeGetPropertyBlob(int, uint32_t n) { return n == 7 ? &blob : n == 4 ? &hdrBlob : nullptr; }
void drmModeFreeConnector(drmModeConnector*) {}
void drmModeFreeCrtc(drmModeCrtc*) {}
void drmModeFreePropertyBlob(drmModePropertyBlobRes*) {}
namespace KODI::WINDOWING::GBM {
struct CDRMUtils {
  const CDRMUtils* GetConnector() const { return this; }
  const CDRMUtils* GetCrtc() const { return this; }
  uint32_t GetId() const { return 12; }
  int GetFileDescriptor() const { return 3; }
  uint32_t GetCrtcId() const { return 9; }
  bool HasPropertyInventory() const { return true; }
  static float ModeRefreshRate(const Mode&) { return 59.94f; }
  std::optional<uint64_t> ReadPropertyValue(const char*) const { return 1; }
  std::optional<uint64_t> GetPropertyValue(const char*) const { return 31; }
  const char* HDR10Property() const { return "DVBRIDGE_HDR10_DEEP_COLOR"; }
  uint32_t GetPropertyId(std::string_view name) const {
    const char* keys[]{"EDID","CRTC_ID","NV_HDMI_VSIF_METADATA","CB1_OUTPUT_STATE",
                       "DVBRIDGE_DV_STANDARD_LAB","CB1_LLDV_FORMAT","HDR_OUTPUT_METADATA","link-status","CB1_NATIVE_LLDV_ACTIVE"};
    for (unsigned i=0;i<9;i++) if (keys[i]==name) return i+1;
    return 0;
  }
};
}
''')
            (folder / "test.cpp").write_text(r'''
#include "HDMITrace.cpp"
#include <cassert>
using namespace DVBRIDGE;
using Phase = CHDMITrace::Phase;
using Menu = GuiOutputFormat;
bool has(const char* field) { return CLog::lines.back().find(field) != std::string::npos; }
int main() {
  CDRMUtils drm;
  CHDMITrace t;
  auto poll = [&](unsigned now, bool home = false) {
    auto p = t.Poll(diagnosticPlayback.load(),now,home);
    if (p != Phase::None) t.Report(&drm,p,now,Menu::SDR,Menu::SDR);
    return p;
  };
  assert(!t.Pending(0));
  SetDetailedDiagnostics(2);
  DiagnosticOpen();
  DiagnosticCandidate();
  for (int i=0;i<60;++i) DiagnosticLog(LOGINFO,"noisy startup {}",i);
  assert(!DiagnosticLog(LOGINFO,"over budget"));
  CLog::lines.clear();
  assert(poll(1)==Phase::Before && has("mode=3840x2160@59.940"));
  assert(has("source=readback") && has("nv_format=absent"));
  assert(poll(2)==Phase::None);
  auto& v=conn.prop_values;
  v[2]=7; v[3]=0x011200a2;
  t.Presented();
  assert(poll(3)==Phase::Video && has("nv_vsif_kind=tv-led") && has("source=programmed"));
  for (unsigned i=4;i<1000;++i) {
    t.Presented();
    assert(!t.Pending(diagnosticPlayback.load()) && poll(i)==Phase::None);
  }
  DiagnosticFinal("stop");
  assert(has("DVBridge playback end:") && !DiagnosticLog(LOGINFO,"still over budget"));
  assert(poll(1000)==Phase::Stop);
  assert(poll(1200,true)==Phase::None && poll(2199,true)==Phase::None);
  assert(poll(2200,true)==Phase::Home1 && has("result=dv-on-sdr-menu"));
  v[2]=0;
  assert(poll(6200,true)==Phase::Home5 && has("result=observed"));
  assert(reads==5 && CLog::lines.size()==6 && !has("truncated"));

  auto check = [&](Menu menu, const char* field) {
    t.Report(&drm,Phase::Home5,6200,menu,menu);
    assert(has(field));
  };
  v[2]=7; payload[3]=3;
  check(Menu::PlayerLed,"result=observed");
  check(Menu::SDR,"nv_vsif_kind=lldv");
  payload[3]=0;
  check(Menu::SDR,"nv_vsif_kind=dv-off");
  blob.length=3;
  check(Menu::SDR,"nv_vsif_kind=other");
  blob.length=24; payload[0]=3; payload[1]=12;
  check(Menu::SDR,"nv_vsif_kind=tv-led-legacy");
  payload[4]=1;
  check(Menu::SDR,"result=observed");
  v[2]=8;
  check(Menu::SDR,"nv_vsif_kind=unreadable");
  v[2]=0; v[4]=1;
  check(Menu::SDR,"result=dv-on-sdr-menu");
  check(Menu::TVLed,"result=observed");
  // R620 synthesizes LLDV from the native format with no userspace VSIF blob.
  v[4]=0; v[5]=1; v[8]=1;
  check(Menu::PlayerLed,"result=observed");
  assert(has("nv_vsif_kind=none") && has("active_lldv=1"));
  v[5]=0;
  check(Menu::SDR,"result=dv-on-sdr-menu");
  v[5]=1; v[8]=0;
  check(Menu::SDR,"result=dv-on-sdr-menu");
  v[5]=0; v[6]=4;
  check(Menu::SDR,"result=hdr-on-sdr-menu");
  check(Menu::HDR10,"result=observed");
  v[6]=0; v[7]=1;
  check(Menu::SDR,"result=bad-link");
  gone=true;
  check(Menu::SDR,"state=unavailable");
  gone=false; v[7]=0;

  DiagnosticOpen();
  CLog::lines.clear();
  // HDMI audio can reopen on a static HDR menu with no active movie.
  CHDMITrace idle;
  v[6]=4;
  idle.Report(&drm,Phase::Audio,6300,Menu::HDR10,Menu::HDR10);
  assert(!CLog::lines.empty() && has("phase=alsa") && has("hdr_eotf=2") && has("maxcll=1000"));
  hdrBlob.length=2;
  idle.Report(&drm,Phase::Hotplug,6927,Menu::HDR10,Menu::HDR10);
  assert(has("phase=hotplug") && has("at_ms=6927") && has("hdr_eotf=unreadable"));
  v[6]=0;
  idle.Report(&drm,Phase::Settled,7927,Menu::HDR10,Menu::HDR10);
  assert(has("phase=settled") && has("hdr_eotf=none"));
  assert(!idle.Pending(0));
  CLog::lines.clear();
  t.Report(&drm,Phase::Home5,6200,Menu::SDR,Menu::SDR);
  assert(CLog::lines.empty());
  SetDetailedDiagnostics(0);
  assert(poll(7000)==Phase::Before);
  t.Presented();
  assert(poll(7010)==Phase::Video);
  DiagnosticFinal("stop");
  assert(poll(7020)==Phase::Stop && CLog::lines.empty());
  assert(poll(7100,true)==Phase::None && poll(8100,true)==Phase::Home1);
  assert(CLog::lines.empty());
  v[0]=0;
  assert(poll(12100,true)==Phase::Home5 && has("result=edid-lost"));
  v[0]=31;
  DiagnosticOpen();
  assert(poll(13000)==Phase::Before);
  DiagnosticOpen();
  assert(poll(13010)==Phase::Before && poll(13011)==Phase::None);
  DiagnosticFinal("stop");
  assert(poll(13012)==Phase::Stop && poll(13013,true)==Phase::None);
  assert(poll(15000)==Phase::None && poll(18012)==Phase::Timeout);
  assert(has("result=restore-pending"));
}
''')
            subprocess.run(["g++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
                            "-I.", "-I" + str(gbm), "-I" + str(xbmc),
                            "test.cpp", "-lfmt", "-o", "test"], cwd=folder, check=True)
            subprocess.run(["./test"], cwd=folder, check=True)


if __name__ == "__main__":
    unittest.main()
