/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "CB1StudioLogs.h"

#include "filesystem/SpecialProtocol.h"
#include "utils/Base64.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace CB1::Studio
{
namespace
{
using Json = nlohmann::json;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr uint64_t WINDOW = 128 * 1024;
constexpr uint64_t MAX_SNAPSHOT = 8 * 1024 * 1024;
constexpr std::string_view PASTE_PREFIX = "https://paste.libreelec.tv/";

Json Error(const char* reason)
{
  return {{"version", 1}, {"ok", false}, {"reason", reason}};
}

bool StringField(const Json& request, const char* key, std::string& out)
{
  const auto item = request.find(key);
  if (item == request.end() || !item->is_string())
    return false;
  out = item->get<std::string>();
  return true;
}

bool Offset(const Json& cursor, uint64_t& offset)
{
  std::string value;
  if (!StringField(cursor, "offset", value) || value.empty() || value.size() > 20 ||
      (value.size() > 1 && value.front() == '0'))
    return false;
  const auto result = std::from_chars(value.data(), value.data() + value.size(), offset);
  return result.ec == std::errc{} && result.ptr == value.data() + value.size();
}

struct LogFile
{
  explicit LogFile(const fs::path& name) : path(name)
  {
    fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd >= 0 && (fstat(fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0))
    {
      close(fd);
      fd = -1;
    }
  }
  ~LogFile() { if (fd >= 0) close(fd); }
  LogFile(const LogFile&) = delete;
  LogFile& operator=(const LogFile&) = delete;

  uint64_t Size() const { return info.st_size; }
  std::string Identity() const
  {
    return std::to_string(info.st_dev) + ":" + std::to_string(info.st_ino);
  }
  bool Current(uint64_t end) const
  {
    struct stat now{};
    return !lstat(path.c_str(), &now) && S_ISREG(now.st_mode) &&
           now.st_ino == info.st_ino && now.st_dev == info.st_dev &&
           now.st_size >= 0 && static_cast<uint64_t>(now.st_size) >= end;
  }

  std::optional<std::string> Read(uint64_t start, uint64_t length) const
  {
    if (fd < 0 || start > Size() || length > Size() - start || length > MAX_SNAPSHOT)
      return std::nullopt;
    std::string bytes(static_cast<size_t>(length), '\0');
    size_t done = 0;
    while (done < bytes.size())
    {
      const auto n = pread(fd, bytes.data() + done, bytes.size() - done, start + done);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        return std::nullopt;
      done += n;
    }
    return bytes;
  }

  // The small anchor detects a same-inode truncate/regrow between tail polls.
  std::optional<std::string> Anchor(uint64_t offset) const
  {
    const auto count = std::min(offset, uint64_t{64});
    const auto bytes = Read(offset - count, count);
    return bytes ? std::optional{Base64::Encode(*bytes)} : std::nullopt;
  }

  const fs::path& path;
  int fd{-1};
  struct stat info{};
};

Json Cursor(const LogFile& file, uint64_t offset)
{
  const auto anchor = file.Anchor(offset);
  return anchor ? Json{{"file", file.Identity()}, {"offset", std::to_string(offset)},
                       {"anchor", *anchor}} : Json{};
}

Json LogRead(const fs::path& path, const Json& request)
{
  LogFile file(path);
  if (file.fd < 0)
    return Error("log-unavailable");

  std::string direction = "tail";
  if ((request.contains("direction") && !StringField(request, "direction", direction)) ||
      (direction != "tail" && direction != "before"))
    return Error("invalid-request");

  const auto size = file.Size();
  uint64_t start = 0, end = size, offset = 0;
  bool continuing = false, reset = false;
  if (const auto cursor = request.find("cursor"); cursor != request.end())
  {
    std::string identity, anchor;
    if (!cursor->is_object() || !Offset(*cursor, offset) ||
        !StringField(*cursor, "file", identity) || !StringField(*cursor, "anchor", anchor) ||
        anchor.size() > 88 || identity.size() > 64)
      return Error("invalid-cursor");
    continuing = identity == file.Identity() && offset <= size && file.Anchor(offset) == anchor;
    reset = !continuing;
  }
  else if (direction == "before")
    return Error("invalid-cursor");

  if (continuing && direction == "tail")
  {
    start = offset;
    end = offset + std::min(WINDOW, size - offset);
  }
  else
  {
    if (continuing)
      end = offset; // page backwards, with no overlapping bytes
    start = end - std::min(WINDOW, end);
  }

  auto bytes = file.Read(start, end - start);
  if (!bytes)
    return Error("log-changed");
  if (!continuing)
  {
    // Initial view: up to 200 lines, with a hard byte limit for giant lines.
    unsigned lines = 200 + bytes->ends_with('\n');
    for (size_t i = bytes->size(); i != 0; --i)
      if ((*bytes)[i - 1] == '\n' && --lines == 0)
      {
        start += i;
        bytes->erase(0, i);
        break;
      }
  }
  const auto cursor = Cursor(file, end);
  const auto before = Cursor(file, start);
  if (cursor.is_null() || before.is_null() || !file.Current(end))
    return Error("log-changed");

  return {{"version", 1}, {"ok", true}, {"name", path.filename().string()},
          {"encoding", "base64"}, {"data", Base64::Encode(*bytes)},
          {"start", std::to_string(start)}, {"end", std::to_string(end)},
          {"length", std::to_string(size)}, {"reset", reset},
          {"earlier", start != 0}, {"more", end < size},
          {"cursor", cursor}, {"beforeCursor", before}};
}

Json Download(const fs::path& path)
{
  LogFile file(path);
  if (file.fd < 0)
    return Error("log-unavailable");
  if (file.Size() > MAX_SNAPSHOT)
    return Error("log-too-large");
  const auto bytes = file.Read(0, file.Size());
  if (!bytes || !file.Current(file.Size()))
    return Error("log-changed");
  return {{"version", 1}, {"ok", true}, {"name", path.filename().string()},
          {"encoding", "base64"}, {"data", Base64::Encode(*bytes)},
          {"length", std::to_string(file.Size())}};
}

bool HasObviousSecret(std::string text)
{
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  constexpr std::string_view markers[] = {
      "authorization:", "authorization=", "\"authorization\"", "bearer ",
      "password=", "password:", "\"password\"", "passwd=", "passwd:",
      "api_key", "apikey", "api-key", "x-auth-token",
      "access_token", "refresh_token", "access-token", "refresh-token",
      "token=", "token:", "\"token\"", "cookie:", "set-cookie:",
      "client_secret", "secret=", "private key-----"};
  for (auto marker : markers)
    if (text.find(marker) != std::string::npos)
      return true;
  // URLs with embedded userinfo are not safe to share.
  for (size_t i = text.find("://"); i != std::string::npos; i = text.find("://", i + 3))
  {
    const auto end = text.find_first_of("/?# \t\r\n\"'", i + 3);
    const auto at = text.find('@', i + 3);
    if (at != std::string::npos && (end == std::string::npos || at < end))
      return true;
  }
  return false;
}

std::string RandomToken()
{
  std::array<unsigned char, 16> bytes{};
  size_t done = 0;
  while (done < bytes.size())
  {
    const auto n = getrandom(bytes.data() + done, bytes.size() - done, 0);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return {};
    done += n;
  }
  constexpr char hex[] = "0123456789abcdef";
  std::string token;
  for (auto b : bytes)
  {
    token.push_back(hex[b >> 4]);
    token.push_back(hex[b & 15]);
  }
  return token;
}

std::string ValidPasteUrl(std::string text)
{
  constexpr std::string_view whitespace = " \r\n\t";
  const auto first = text.find_first_not_of(whitespace);
  if (first == std::string::npos)
    return {};
  text = text.substr(first, text.find_last_not_of(whitespace) - first + 1);
  if (!text.starts_with(PASTE_PREFIX) || text.size() <= PASTE_PREFIX.size() || text.size() > 512)
    return {};
  const std::string_view id = std::string_view(text).substr(PASTE_PREFIX.size());
  if (!std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '-' || c == '_';
      }))
    return {};
  return text;
}

PasteResult StopChild(pid_t child, PasteStatus status)
{
  kill(-child, SIGKILL);
  int ignored = 0;
  while (waitpid(child, &ignored, 0) < 0 && errno == EINTR)
  {
  }
  return {status, {}};
}
} // namespace

PasteResult RunStudioPaste(std::string_view bytes, const char* program,
                           std::chrono::milliseconds timeout)
{
  if (bytes.empty() || bytes.size() > MAX_SNAPSHOT || !program)
    return {};
  // Anonymous input means no pipe writer can block or receive SIGPIPE if the
  // helper rejects early. The child receives only the frozen bytes on stdin.
  std::unique_ptr<FILE, decltype(&fclose)> input(tmpfile(), fclose);
  if (!input || fwrite(bytes.data(), 1, bytes.size(), input.get()) != bytes.size() ||
      fflush(input.get()) || fseek(input.get(), 0, SEEK_SET))
    return {};

  int output[2]{};
  if (pipe2(output, O_CLOEXEC))
    return {};
  posix_spawn_file_actions_t actions;
  posix_spawnattr_t attrs;
  const bool actionsReady = posix_spawn_file_actions_init(&actions) == 0;
  const bool attrsReady = posix_spawnattr_init(&attrs) == 0;
  pid_t child{};
  const int inputFd = fileno(input.get());
  const bool inputReady = inputFd >= 0 && fcntl(inputFd, F_SETFD, FD_CLOEXEC) == 0;
  const bool ready = inputReady && actionsReady && attrsReady &&
      posix_spawnattr_setflags(&attrs, POSIX_SPAWN_SETPGROUP) == 0 &&
      posix_spawnattr_setpgroup(&attrs, 0) == 0 &&
      posix_spawn_file_actions_adddup2(&actions, inputFd, STDIN_FILENO) == 0 &&
      posix_spawn_file_actions_adddup2(&actions, output[1], STDOUT_FILENO) == 0 &&
      posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0) == 0 &&
      posix_spawn_file_actions_addclose(&actions, output[0]) == 0 &&
      posix_spawn_file_actions_addclose(&actions, output[1]) == 0;
  char* argv[]{const_cast<char*>(program), nullptr};
  const bool started = ready && posix_spawn(&child, program, &actions, &attrs, argv, environ) == 0;
  if (actionsReady) posix_spawn_file_actions_destroy(&actions);
  if (attrsReady) posix_spawnattr_destroy(&attrs);
  close(output[1]);
  input.reset();
  if (!started)
  {
    close(output[0]);
    return {};
  }

  const auto deadline = Clock::now() + timeout;
  std::string response;
  std::array<char, 512> buffer{};
  bool eof = false;
  while (!eof && Clock::now() < deadline)
  {
    pollfd fd{output[0], POLLIN, 0};
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
    const int polled = poll(&fd, 1, static_cast<int>(std::clamp(left.count(), int64_t{0}, int64_t{100})));
    if (polled < 0 && errno == EINTR)
      continue;
    if (polled < 0 || fd.revents & (POLLERR | POLLNVAL))
      break;
    if (polled == 0)
      continue;
    const auto n = read(output[0], buffer.data(), buffer.size());
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 || (n > 0 && response.size() + n > 4096))
      break;
    eof = n == 0;
    if (n > 0)
      response.append(buffer.data(), n);
  }
  close(output[0]);
  if (!eof)
    return StopChild(child, Clock::now() >= deadline ? PasteStatus::TIMEOUT : PasteStatus::FAILED);
  while (Clock::now() < deadline)
  {
    int status = 0;
    const auto waited = waitpid(child, &status, WNOHANG);
    if (waited == child)
      return WIFEXITED(status) && WEXITSTATUS(status) == 0
                 ? PasteResult{PasteStatus::OK, std::move(response)} : PasteResult{};
    if (waited < 0 && errno != EINTR)
      return {};
    std::this_thread::sleep_for(10ms);
  }
  return StopChild(child, PasteStatus::TIMEOUT);
}

StudioLogStore::StudioLogStore(fs::path current, fs::path previous, PasteRunner paste)
  : m_current(std::move(current)), m_previous(std::move(previous)), m_paste(std::move(paste))
{
}

Json StudioLogStore::Handle(const Json& request)
{
  std::string op, source;
  if (!request.is_object() || !StringField(request, "op", op))
    return Error("invalid-request");
  if (op == "shareCreate")
    return Share(request);
  if (!StringField(request, "source", source) || (source != "current" && source != "previous"))
    return Error("invalid-log-source");
  const auto& path = source == "current" ? m_current : m_previous;
  if (op == "logRead") return LogRead(path, request);
  if (op == "logDownload") return Download(path);
  if (op == "sharePrepare") return Prepare(path);
  return Error("unsupported-operation");
}

Json StudioLogStore::Prepare(const fs::path& path)
{
  std::unique_lock lock(m_share, std::try_to_lock);
  if (!lock)
    return Error("share-busy");
  if (Clock::now() < m_shareNext)
    return Error("share-rate-limited");
  m_snapshot.reset();
  LogFile file(path);
  if (file.fd < 0)
    return Error("log-unavailable");
  if (!file.Size())
    return Error("log-empty");
  if (file.Size() > MAX_SNAPSHOT)
    return Error("log-too-large");
  auto bytes = file.Read(0, file.Size());
  if (!bytes || !file.Current(file.Size()))
    return Error("log-changed");
  if (HasObviousSecret(*bytes))
    return Error("secret-detected");
  const auto token = RandomToken();
  if (token.empty())
    return Error("share-unavailable");
  const auto name = path.filename().string();
  m_snapshot = Snapshot{path, file.Identity(), name, std::move(*bytes), token, Clock::now() + 120s};
  return {{"version", 1}, {"ok", true}, {"name", name}, {"file", m_snapshot->file},
          {"length", std::to_string(m_snapshot->bytes.size())}, {"token", token},
          {"destination", "https://paste.libreelec.tv"}, {"expiresIn", 120}};
}

Json StudioLogStore::Share(const Json& request)
{
  std::unique_lock lock(m_share, std::try_to_lock);
  if (!lock)
    return Error("share-busy");
  std::string token;
  if (!StringField(request, "token", token) || request.value("confirm", Json{}) != Json(true))
    return Error("confirmation-required");
  if (m_snapshot && Clock::now() >= m_snapshot->expires)
    m_snapshot.reset();
  if (!m_snapshot || m_snapshot->token != token)
    return Error("snapshot-expired");
  // Consume the token before any I/O or external operation, including failures.
  auto snapshot = std::move(*m_snapshot);
  m_snapshot.reset();
  LogFile file(snapshot.path);
  if (file.fd < 0 || file.Identity() != snapshot.file)
    return Error("snapshot-changed");
  const auto prefix = file.Read(0, snapshot.bytes.size());
  if (!prefix || *prefix != snapshot.bytes || !file.Current(snapshot.bytes.size()))
    return Error("snapshot-changed");

  m_shareNext = Clock::now() + 30s;
  const auto result = m_paste ? m_paste(snapshot.bytes) : PasteResult{};
  if (result.status == PasteStatus::TIMEOUT)
    return Error("paste-timeout");
  if (result.status != PasteStatus::OK)
    return Error("paste-failed");
  const auto url = ValidPasteUrl(result.response);
  if (url.empty())
    return Error("paste-invalid-url");
  return {{"version", 1}, {"ok", true}, {"url", url}, {"name", snapshot.name},
          {"length", std::to_string(snapshot.bytes.size())}};
}

Json HandleStudioLogRequest(const Json& request)
{
  static StudioLogStore logs(CSpecialProtocol::TranslatePath("special://logpath/kodi.log"),
                            CSpecialProtocol::TranslatePath("special://logpath/kodi.old.log"),
                            [](std::string_view bytes) {
                              return RunStudioPaste(bytes, "/usr/bin/pastebinit", 20s);
                            });
  return logs.Handle(request);
}
} // namespace CB1::Studio
