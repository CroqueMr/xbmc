"""Check that Python releases the GIL before protecting Kodi control lookups."""

from pathlib import Path
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]


class SkinReload(unittest.TestCase):
    def test_python_lookups_hold_the_graphics_context(self):
        source = (ROOT / 'xbmc/interfaces/legacy/ModuleXbmc.cpp').read_text()
        bindings = ''
        for name in ('getInfoLabel', 'getInfoImage'):
            start = source.index('    String ' + name + '(')
            bindings += source[start:source.index('\n    }', start) + 6] + '\n'

        driver = r'''
#include <cassert>
#include <mutex>
#include <string>

#define XBMC_TRACE
using String = std::string;
constexpr int WINDOW_INVALID = -1;
namespace INFO { constexpr int DEFAULT_CONTEXT = 0; }

bool gil = true;
struct DelayedCallGuard
{
  DelayedCallGuard() { assert(gil); gil = false; }
  ~DelayedCallGuard() { assert(!gil); gil = true; }
};

struct GraphicsContext
{
  bool held = false;
  void lock() { assert(!gil && !held); held = true; }
  void unlock() { assert(!gil && held); held = false; }
} graphics;

struct CGUIInfoManager
{
  int TranslateString(const std::string& tag)
  {
    assert(!gil && graphics.held);
    return tag.starts_with("$INFO[") ? 0 : 1;
  }
  String GetLabel(int, int) { assert(!gil && graphics.held); return "label"; }
  String GetImage(int, int) { assert(!gil && graphics.held); return "image"; }
};
namespace GUILIB::GUIINFO::CGUIInfoLabel
{
  String GetLabel(const char*, int) { assert(!gil && graphics.held); return "expression"; }
}
struct CServiceBroker
{
  static CServiceBroker* GetGUI() { static CServiceBroker service; return &service; }
  static CServiceBroker* GetWinSystem() { return GetGUI(); }
  GraphicsContext& GetGfxContext() { return graphics; }
  CGUIInfoManager& GetInfoManager() { static CGUIInfoManager manager; return manager; }
};
''' + bindings + r'''
int main()
{
  assert(getInfoLabel("Control.GetLabel(5192)") == "label");
  assert(getInfoLabel("$INFO[Control.GetLabel(5192)]") == "expression");
  assert(getInfoImage("Control.GetLabel(5192)") == "image");
  assert(gil && !graphics.held);
}
'''
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / 'skin_reload'
            subprocess.run(['g++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-x', 'c++',
                            '-', '-o', exe], input=driver, text=True, check=True)
            subprocess.run([exe], cwd=work, check=True)
