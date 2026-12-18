"""Exercise Kodi's SMB open errors, worker and video window with a fake NAS."""

from pathlib import Path
import subprocess
import tempfile
import unittest


XBMC = Path(__file__).resolve().parents[1] / 'xbmc'


def function(path, signature):
    source = (XBMC / path).read_text()
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 2]


class SMBRecovery(unittest.TestCase):
    def test_return_from_video(self):
        errors = function('platform/posix/filesystem/SMBDirectory.cpp',
                          'bool IsTransientNetworkError(')
        worker = function('filesystem/VirtualDirectory.cpp', 'void CGetDirectoryItems::Run(')
        cancel = function('filesystem/VirtualDirectory.cpp', 'void CGetDirectoryItems::Cancel(')
        allowed = function('windows/GUIMediaWindow.cpp', 'bool IsVideoSourceConfiguredAndUnlocked(')
        load = function('windows/GUIMediaWindow.cpp',
                        'CGUIMediaWindow::DirectoryResult CGUIMediaWindow::GetDirectoryItems(')
        source = r'''
#include <cassert>
#include <cerrno>
#include <chrono>
#include <initializer_list>
#include <string>
#include <vector>
using namespace std::chrono_literals;
''' + errors + r'''
enum { LOCK_STATE_NO_LOCK, LOCK_STATE_LOCKED };
struct Source {
  int state;
  const Source& GetLockInfo() const { return *this; }
  int GetState() const { return state; }
};
struct CMediaSourceSettings {
  std::vector<Source> sources;
  static CMediaSourceSettings& GetInstance() { static CMediaSourceSettings settings; return settings; }
  auto* GetSources(const char*) { return &sources; }
};
struct CUtil {
  static int GetMatchingSource(const std::string&, std::vector<Source>& sources, bool&) {
    return sources.empty() ? -1 : 0;
  }
};
''' + allowed + r'''
struct CURL {};
struct CFileItemList {
  int items = 0;
  void Clear() { items = 0; }
};
struct CEvent {
  bool cancelled = false;
  void Set() { cancelled = true; }
  bool Wait(std::chrono::milliseconds) { return cancelled; }
};
struct Directory {
  std::vector<int> errors;
  int reads = 0, prompts = 0, cancels = 0;
  bool open = false;
  bool GetDirectory(const CURL&, CFileItemList& list, bool, bool keep) {
    assert(list.items++ == 0);
    open = keep;
    return errors.at(reads++) == 0;
  }
  Directory* GetDirImpl() { return open ? this : nullptr; }
  void ReleaseDirImpl() { open = false; }
  void CancelDirectory() { ++cancels; }
  bool HasTransientError() { return IsTransientNetworkError(errors.at(reads - 1)); }
  bool ProcessRequirements() { ++prompts; return false; }
};
namespace XFILE {
struct CGetDirectoryItems {
  Directory& m_dir;
  const CURL& m_url;
  CFileItemList& m_items;
  bool m_useDir, m_keepImpl, m_retryTransient;
  bool m_result = false;
  CEvent m_cancelled{};
  bool GetResult() { return m_result; }
  void Run();
  void Cancel();
};
''' + worker + '\n' + cancel + r'''
}
struct CGUIDialogBusy {
  static inline bool cancel = false;
  static bool Wait(XFILE::CGetDirectoryItems* work, int, bool) {
    if (cancel) work->Cancel();
    work->Run();
    return !cancel;
  }
};
struct CServiceBroker {
  static CServiceBroker* GetAppMessenger() { static CServiceBroker broker; return &broker; }
  bool IsProcessThread() { return true; }
  static CServiceBroker GetResourcesComponent() { return {}; }
  CServiceBroker GetLocalizeStrings() { return {}; }
  int Get(int id) const { return id; }
};
struct CGUIDialogKaiToast {
  static inline int warnings = 0;
  enum { Warning };
  static void QueueNotification(int, int, int) { ++warnings; }
};
struct CGUIMediaWindow {
  enum class DirectoryResult { LOADED, FAILED, RESTORE_PREVIOUS };
  Directory m_rootDir;
  bool m_backgroundLoad;
  DirectoryResult GetDirectoryItems(CURL&, CFileItemList&, bool, bool);
};
''' + load + r'''
using Result = CGUIMediaWindow::DirectoryResult;
int main() {
  auto& sources = CMediaSourceSettings::GetInstance().sources;
  assert(!IsVideoSourceConfiguredAndUnlocked("smb://nas/share/"));
  sources.push_back({LOCK_STATE_NO_LOCK});
  assert(IsVideoSourceConfiguredAndUnlocked("smb://nas/share/"));
  sources.front().state = LOCK_STATE_LOCKED;
  assert(!IsVideoSourceConfiguredAndUnlocked("smb://nas/share/"));

  CURL url;
  auto check = [&](std::initializer_list<int> errors, Result expected, int prompts,
                   bool restore = true, bool background = false) {
    CGUIMediaWindow window{{errors}, background};
    CFileItemList list;
    CGUIDialogKaiToast::warnings = 0;
    assert(window.GetDirectoryItems(url, list, true, restore) == expected);
    assert(window.m_rootDir.reads == static_cast<int>(errors.size()));
    assert(window.m_rootDir.prompts == prompts && !window.m_rootDir.open);
    assert(CGUIDialogKaiToast::warnings == (expected == Result::RESTORE_PREVIOUS));
  };
  check({0}, Result::LOADED, 0);
  check({EHOSTUNREACH, 0}, Result::LOADED, 0);
  check({ECONNRESET, ECONNREFUSED, 0}, Result::LOADED, 0);
  check({EHOSTUNREACH, ENETDOWN, ETIMEDOUT}, Result::RESTORE_PREVIOUS, 0);
  check({EHOSTUNREACH, EACCES}, Result::FAILED, 1);
  for (int error : {EACCES, EPERM, EINVAL, ENOENT, ENODEV, EAGAIN})
    check({error}, Result::FAILED, 1);
  check({EHOSTUNREACH}, Result::FAILED, 0, false);
  check({EHOSTUNREACH}, Result::FAILED, 1, false, true);

  CGUIDialogBusy::cancel = true;
  CGUIMediaWindow window{{{EHOSTUNREACH}}, false};
  CFileItemList cancelled;
  assert(window.GetDirectoryItems(url, cancelled, true, true) == Result::RESTORE_PREVIOUS);
  assert(!window.m_rootDir.open && CGUIDialogKaiToast::warnings == 0);

  Directory dir{{EHOSTUNREACH}};
  CFileItemList list;
  XFILE::CGetDirectoryItems task{dir, url, list, true, true, true};
  task.Cancel();
  task.Run();
  assert(dir.reads == 1 && dir.cancels == 0);
  task.m_retryTransient = false;
  task.Cancel();
  assert(dir.cancels == 1);
}
'''
        with tempfile.TemporaryDirectory() as work:
            binary = Path(work) / 'smb-recovery'
            subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror',
                            '-x', 'c++', '-', '-o', binary], input=source, text=True, check=True)
            subprocess.run([binary], check=True, timeout=10)
