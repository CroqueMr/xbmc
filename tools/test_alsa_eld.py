"""Replay HDMI ELD transitions through the real ALSA control monitor and Linux timer."""
from pathlib import Path
import subprocess
import tempfile
import unittest


class ELDTests(unittest.TestCase):
    def test_device_changes(self):
        alsa = Path(__file__).resolve().parents[1] / 'xbmc/cores/AudioEngine/Sinks/alsa'
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)

            def fixture(name, text):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text)

            fixture("platform/Platform.h", "struct IPlatformService {};\n")
            fixture("cores/AudioEngine/Engines/ActiveAE/ActiveAE.h", "")
            fixture("utils/log.h", """
#include <cassert>
enum { LOGDEBUG, LOGWARNING, LOGERROR };
struct CLog { template<class... T> static void Log(T&&...) {} };
""")
            fixture("ServiceBroker.h", """
enum AEStdChLayout { AE_CH_LAYOUT_2_0, AE_CH_LAYOUT_5_1, AE_CH_LAYOUT_7_1 };
using CAEChannelInfo = AEStdChLayout;
namespace AE {
enum class SinkMode { Unknown, PCM, Passthrough, Transcoded };
struct SinkInfo {
  struct { CAEChannelInfo m_channelLayout = AE_CH_LAYOUT_2_0; } format;
  SinkMode mode = SinkMode::PCM;
};
}
class IAE {
public:
  int changes = 0;
  AE::SinkInfo sink;
  bool GetCurrentSinkInfo(AE::SinkInfo& result) {
    result = sink;
    return result.mode != AE::SinkMode::Unknown;
  }
  void DeviceChange() { ++changes; }
};
struct CServiceBroker {
  inline static IAE ae;
  inline static IAE* active = &ae;
  static IAE* GetActiveAE() { return active; }
  static CServiceBroker& GetPlatform() { static CServiceBroker platform; return platform; }
  template<class T> T* GetService() { static T service; return &service; }
};
""")
            fixture("platform/linux/FDEventMonitor.h", """
struct CFDEventMonitor {
  struct MonitoredFD {
    int fd;
    short events;
    void (*callback)(int,int,short,void*);
    void* data;
  };
  std::vector<MonitoredFD> entries;
  void AddFDs(const std::vector<MonitoredFD>& fds, std::vector<int>& ids) {
    entries = fds;
    ids.resize(fds.size());
  }
  void RemoveFDs(const std::vector<int>&) { entries.clear(); }
  bool dispatch(int timeout) {
    for (auto& f : entries) {
      if (f.fd < 0) continue;
      pollfd p{f.fd, f.events, 0};
      if (poll(&p, 1, timeout) == 1) {
        f.callback(0, p.fd, p.revents, f.data);
        return true;
      }
    }
    return false;
  }
};
""")
            fixture("test.cpp", r'''
#include "ALSAHControlMonitor.cpp"
#include <thread>

// Six short audio descriptors from the two #600 EDIDs, without display identifiers.
constexpr unsigned char sad[][18] = {
  {0x0f,0x7f,0x07,0x15,0x07,0x50,0x3d,0x14,0xc0,0x57,0x04,0x01,0x67,0x54,0x07,0x5f,0x7c,0x07},
  {0x0f,0x7f,0x07,0x67,0x54,0x07,0x57,0x04,0x03,0x15,0x07,0x50,0x3d,0x04,0xc0,0x5f,0x54,0x03},
};
constexpr unsigned ELD_SIZE = 40;
struct _snd_hctl {} card;
struct _snd_hctl_elem {
  unsigned size = ELD_SIZE;
  unsigned char receiver = 0;
  bool unreadable = false;
  unsigned char connection = 0;
  bool badValue = false;
  snd_hctl_elem_callback_t notify{};
  void* data{};
  void event(unsigned bytes, unsigned mask = SND_CTL_EVENT_MASK_VALUE | SND_CTL_EVENT_MASK_INFO) {
    size = bytes;
    notify(this, mask);
  }
} ports[2];

int snd_hctl_open(snd_hctl_t** p, const char*, int) { *p = &card; return 0; }
int snd_hctl_load(snd_hctl_t*) { return 0; }
int snd_hctl_nonblock(snd_hctl_t*, int) { return 0; }
int snd_hctl_close(snd_hctl_t*) {
  for (auto& port : ports) port.data = nullptr;
  return 0;
}
int snd_hctl_poll_descriptors_count(snd_hctl_t*) { return 1; }
int snd_hctl_poll_descriptors(snd_hctl_t*, pollfd* p, unsigned) {
  *p = {-1, POLLIN, 0};
  return 1;
}
snd_hctl_elem_t* snd_hctl_find_elem(snd_hctl_t*, const snd_ctl_elem_id_t* id) {
  return ports + snd_ctl_elem_id_get_device(id);
}
void snd_hctl_elem_set_callback(snd_hctl_elem_t* e, snd_hctl_elem_callback_t cb) { e->notify = cb; }
void* snd_hctl_elem_get_callback_private(const snd_hctl_elem_t* e) { return e->data; }
void snd_hctl_elem_set_callback_private(snd_hctl_elem_t* e, void* p) { e->data = p; }
unsigned count;
int snd_hctl_elem_info(snd_hctl_elem_t* e, snd_ctl_elem_info_t*) {
  count = e->size;
  return e->unreadable ? -EIO : 0;
}
snd_ctl_elem_type_t snd_ctl_elem_info_get_type(const snd_ctl_elem_info_t*) {
  return SND_CTL_ELEM_TYPE_BYTES;
}
unsigned snd_ctl_elem_info_get_count(const snd_ctl_elem_info_t*) { return count; }
int snd_hctl_elem_read(snd_hctl_elem_t* e, snd_ctl_elem_value_t* v) {
  if (e->badValue) return -EIO;
  snd_ctl_elem_value_set_byte(v, 0, 0x10);
  snd_ctl_elem_value_set_byte(v, 2, (ELD_SIZE - 4) / 4);
  snd_ctl_elem_value_set_byte(v, 5, 0x60 | (e->connection << 2));
  for (unsigned i = 0; i < sizeof(sad[0]); ++i)
    snd_ctl_elem_value_set_byte(v, 20 + i, sad[e->receiver][i]);
  return 0;
}

int main() {
  CALSAHControlMonitor monitor;
  auto* poller = CServiceBroker::GetPlatform().GetService<CFDEventMonitor>();
  auto& changes = CServiceBroker::GetActiveAE()->changes;
  auto& a = ports[0];
  auto& b = ports[1];
  auto start = [&] {
    monitor.Clear();
    changes = 0;
    assert(monitor.Add("hw:0", SND_CTL_ELEM_IFACE_PCM, 0, "ELD"));
    assert(monitor.Add("hw:0", SND_CTL_ELEM_IFACE_PCM, 1, "ELD"));
    monitor.Start();
  };
  start();
  for (int gap : {117, 84, 100, 98}) {
    a.event(0);
    assert(changes == 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(gap));
    a.event(ELD_SIZE);
    assert(changes == 0);
  }
  assert(!poller->dispatch(350));
  auto& sink = CServiceBroker::GetActiveAE()->sink;
  for (auto layout : {AE_CH_LAYOUT_5_1, AE_CH_LAYOUT_7_1}) {
    start();
    sink.format.m_channelLayout = layout;
    a.event(0);
    assert(changes == 0);
    a.event(ELD_SIZE);
    assert(changes == 1); // The HDMI pin can lose its PCM channel map.
  }
  start();
  for (auto mode : {AE::SinkMode::Passthrough, AE::SinkMode::Transcoded}) {
    sink.mode = mode;
    a.event(0);
    a.event(ELD_SIZE);
    assert(changes == 0);
  }
  sink.mode = AE::SinkMode::Unknown;
  a.event(0);
  a.event(ELD_SIZE);
  assert(changes == 1);
  sink = {};
  start();
  a.event(0);
  a.event(0);
  assert(changes == 0);
  assert(poller->dispatch(1000) && changes == 1);
  a.event(ELD_SIZE);
  assert(changes == 2);
  start();
  a.event(0);
  ++a.receiver;
  a.event(ELD_SIZE);
  assert(changes == 1);
  start();
  a.event(0);
  b.event(0);
  b.event(ELD_SIZE);
  assert(changes == 0);
  assert(poller->dispatch(1000) && changes == 1);
  a.size = ELD_SIZE;
  start();
  a.event(0);
  b.event(ELD_SIZE, SND_CTL_EVENT_MASK_INFO);
  a.event(0, SND_CTL_EVENT_MASK_REMOVE);
  assert(changes == 0);
  poller->dispatch(300);
  assert(changes == 0);
  monitor.Clear();
  assert(poller->entries.empty());
  start();
  a.event(ELD_SIZE);
  assert(changes == 1);
  start();
  a.unreadable = true;
  a.event(0);
  assert(changes == 1);
  a.unreadable = false;
  start(); // A disconnected port gaining a display must still be enumerated.
  a.event(ELD_SIZE);
  assert(changes == 1);
  start();
  a.event(0);
  a.badValue = true;
  a.event(ELD_SIZE);
  assert(changes == 1);
  a.badValue = false;
  start();
  a.event(0);
  a.event(513);
  assert(changes == 1);
  a.size = ELD_SIZE;
  start();
  a.event(0);
  a.event(24); // Truncated baseline
  assert(changes == 1);
  a.size = ELD_SIZE;
  a.connection = 1; // DisplayPort
  start();
  a.event(0);
  assert(changes == 1);
  a.connection = 0;
  a.size = ELD_SIZE;
  start();
  for (unsigned i = 0; i < 1000; ++i) {
    a.event(0);
    a.event(ELD_SIZE);
  }
  a.event(0);
  monitor.Clear();
  assert(poller->entries.empty() && changes == 0);
  // Application unregisters AE before sink disposal clears the monitor.
  a.size = ELD_SIZE;
  start();
  a.event(0);
  b.event(0);
  CServiceBroker::active = nullptr;
  a.event(ELD_SIZE);
  assert(poller->dispatch(1000));
  monitor.Clear();
  assert(changes == 0);
}
''')
            binary = root / 'test'
            subprocess.run(['g++', '-std=c++20', '-Wall', '-Werror', '-I', str(root),
                            '-I', str(alsa), str(root / 'test.cpp'), '-lasound', '-o', str(binary)],
                           check=True)
            subprocess.run([binary], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
