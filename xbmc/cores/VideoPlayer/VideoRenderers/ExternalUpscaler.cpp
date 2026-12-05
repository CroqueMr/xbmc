/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "ExternalUpscaler.h"

#include "utils/JSONVariantParser.h"
#include "utils/Variant.h"

#include <cerrno>
#include <chrono>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace KODI::VIDEO::UPSCALER
{
namespace
{
constexpr auto ROOT = "/usr/share/cb1/external-upscalers";
constexpr auto MANIFEST = "/usr/share/cb1/external-upscalers/manifest.json";
constexpr auto MODELS_MANIFEST = "/usr/share/cb1/external-upscalers/models/manifest.json";
constexpr auto SPECIALIZER = "/usr/share/cb1/external-upscalers/specialize.py";
constexpr auto PYTHON = "/usr/bin/python3";
constexpr size_t MAX_SHADER_BYTES = 1024 * 1024;
constexpr size_t MAX_MANIFEST_BYTES = 16 * 1024;

bool Trusted(const char* path, bool directory)
{
  struct stat st{};
  return lstat(path, &st) == 0 && (directory ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)) &&
         st.st_uid == 0 && !(st.st_mode & (S_IWGRP | S_IWOTH));
}

struct Slot
{
  std::string label;
  unsigned signals{};
};
using Slots = std::array<Slot, EXTERNAL_LAST - EXTERNAL_FIRST + 1>;

CVariant ReadManifest(const char* path)
{
  const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0)
    return {};
  struct stat st{};
  std::string text;
  if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
      !(st.st_mode & (S_IWGRP | S_IWOTH)) && st.st_size > 0 &&
      static_cast<uint64_t>(st.st_size) <= MAX_MANIFEST_BYTES)
  {
    std::array<char, 4096> buffer;
    ssize_t count;
    while ((count = read(fd, buffer.data(), buffer.size())) > 0)
    {
      text.append(buffer.data(), static_cast<size_t>(count));
      if (text.size() > MAX_MANIFEST_BYTES)
        break;
    }
    if (count < 0 || text.size() > MAX_MANIFEST_BYTES)
      text.clear();
  }
  close(fd);

  CVariant json;
  if (text.empty() || !CJSONVariantParser::Parse(text, json))
    return {};
  return json;
}

Slots LoadManifest()
{
  if (!Trusted("/usr/share/cb1", true) || !Trusted(ROOT, true) ||
      !Trusted(SPECIALIZER, false) || access(PYTHON, X_OK) != 0)
    return {};
  const auto json = ReadManifest(MANIFEST);
  if (!json.isObject() || json.size() != 2 || !json["api"].isInteger() || json["api"].asInteger() != 1 ||
      !json["slots"].isArray() || json["slots"].size() > std::tuple_size_v<Slots>)
    return {};
  Slots slots{};
  const auto& entries = json["slots"];
  for (auto it = entries.begin_array(); it != entries.end_array(); ++it)
  {
    const auto& entry = *it;
    if (!entry.isObject() || entry.size() != 3 || !entry["id"].isInteger() ||
        !entry["label"].isString() || !entry["signals"].isArray())
      return {};
    const auto id = entry["id"].asInteger();
    if (id < EXTERNAL_FIRST || id > EXTERNAL_LAST)
      return {};
    auto& slot = slots[id - EXTERNAL_FIRST];
    const auto label = entry["label"].asString();
    if (!slot.label.empty() || label.empty() || label.size() > 64 ||
        !std::all_of(label.begin(), label.end(), [](unsigned char c) { return c >= 32 && c < 127; }) ||
        std::any_of(slots.begin(), slots.end(), [&](const Slot& item) { return item.label == label; }))
      return {};
    const auto& signals = entry["signals"];
    if (signals.empty() || signals.size() > 2)
      return {};
    for (auto signal = signals.begin_array(); signal != signals.end_array(); ++signal)
    {
      if (!signal->isInteger() || signal->asInteger() < 0 || signal->asInteger() > 1)
        return {};
      const unsigned bit = 1u << signal->asInteger();
      if (slot.signals & bit)
        return {};
      slot.signals |= bit;
    }
    slot.label = label;
  }
  return slots;
}

const Slots& Manifest()
{
  static const Slots slots = LoadManifest();
  return slots;
}

std::string CaptureShader(std::vector<std::string> args)
{
  using namespace std::chrono;
  int pipefd[2];
  if (pipe2(pipefd, O_CLOEXEC) < 0)
    return {};
  // Never accidentally remap an already closed standard descriptor.
  if (pipefd[0] < 3 || pipefd[1] < 3 || fcntl(pipefd[0], F_SETFL, O_NONBLOCK) < 0)
  {
    close(pipefd[0]);
    close(pipefd[1]);
    return {};
  }
  std::vector<char*> argv;
  for (auto& arg : args)
    argv.push_back(arg.data());
  argv.push_back(nullptr);
  char locale[] = "LANG=C";
  char* env[] = {locale, nullptr};

  posix_spawn_file_actions_t actions;
  int error = posix_spawn_file_actions_init(&actions);
  pid_t child{};
  if (!error)
  {
    error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) ||
            posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0) ||
            posix_spawn_file_actions_adddup2(&actions, pipefd[1], STDOUT_FILENO) ||
            posix_spawn_file_actions_addclose(&actions, pipefd[0]) ||
            posix_spawn_file_actions_addclose(&actions, pipefd[1]);
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#if __GLIBC_PREREQ(2, 34)
    if (!error)
      error = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
#endif
#endif
    if (!error)
      error = posix_spawn(&child, PYTHON, &actions, nullptr, argv.data(), env);
    posix_spawn_file_actions_destroy(&actions);
  }
  close(pipefd[1]);
  if (error)
  {
    close(pipefd[0]);
    return {};
  }

  const auto deadline = steady_clock::now() + seconds(2);
  std::string result;
  bool complete = false;
  while (steady_clock::now() < deadline)
  {
    pollfd descriptor{pipefd[0], POLLIN, 0};
    const auto remaining = duration_cast<milliseconds>(deadline - steady_clock::now()).count();
    const int ready = poll(&descriptor, 1, static_cast<int>(std::max<int64_t>(remaining, 0)));
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready <= 0 || (descriptor.revents & (POLLERR | POLLNVAL)))
      break;
    std::array<char, 8192> buffer;
    const ssize_t count = read(pipefd[0], buffer.data(), buffer.size());
    if (count == 0)
    {
      complete = true;
      break;
    }
    if (count < 0 && (errno == EAGAIN || errno == EINTR))
      continue;
    if (count < 0 || result.size() + static_cast<size_t>(count) > MAX_SHADER_BYTES)
      break;
    result.append(buffer.data(), static_cast<size_t>(count));
  }
  close(pipefd[0]);
  int status{};
  while (complete && steady_clock::now() < deadline)
  {
    const pid_t waited = waitpid(child, &status, WNOHANG);
    if (waited == child)
      return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? result : std::string{};
    if (waited < 0 && errno != EINTR)
    {
      if (errno == ECHILD)
        return {};
      break;
    }
    std::this_thread::sleep_for(milliseconds(5));
  }
  kill(child, SIGKILL);
  while (waitpid(child, &status, 0) < 0 && errno == EINTR)
  {
  }
  return {};
}
} // namespace

std::string ExternalLabel(int method)
{
  return UsesExternalHooks(method) ? Manifest()[method - EXTERNAL_FIRST].label : std::string{};
}

bool ExternalSkipsMinorUpscaling(int method)
{
  if (!UsesExternalHooks(method))
    return false;

  const auto& label = Manifest()[method - EXTERNAL_FIRST].label;
  return label == "CB1 NScale" || label == "CB1 NScale Fast";
}

std::string ExternalNScaleVersion(int method)
{
  const auto label = ExternalLabel(method);
  const char* profile = label == "CB1 NScale" ? "nscale" :
      label == "CB1 NScale Fast" ? "nscale-fast" : nullptr;
  if (!profile || !Trusted("/usr/share/cb1/external-upscalers/models", true))
    return {};

  static const CVariant manifest = ReadManifest(MODELS_MANIFEST);
  const auto& models = manifest["models"];
  const auto& version = manifest["version"];
  if (!models.isArray() || !version.isString())
    return {};
  for (auto model = models.begin_array(); model != models.end_array(); ++model)
    if ((*model)["profile"].asString() == profile)
      return version.asString();
  return {};
}

bool ExternalSupportsSignal(int method, int signal)
{
  return UsesExternalHooks(method) && signal >= 0 && signal <= 1 &&
         (Manifest()[method - EXTERNAL_FIRST].signals & (1u << signal));
}

std::string GenerateExternalShader(const ExternalRequest& request,
                                   unsigned maxTexture,
                                   uint64_t maxSSBO)
{
  const auto& k = request.key;
  if (!ExternalSupportsSignal(k.method, k.signal) || maxTexture == 0 ||
      !Trusted(ROOT, true) || !Trusted(SPECIALIZER, false))
    return {};
  std::vector<std::string> args{PYTHON, "-I", "-B", SPECIALIZER};
  for (int value : {k.method, k.signal, k.sourceWidth, k.sourceHeight, k.targetWidth,
                    k.targetHeight, request.crop[0], request.crop[1], request.crop[2], request.crop[3]})
    args.push_back(std::to_string(value));
  args.push_back(std::to_string(maxTexture));
  args.push_back(std::to_string(maxSSBO));
  auto source = CaptureShader(std::move(args));
  if (source.find('\0') != std::string::npos)
    return {};
  return source;
}
} // namespace KODI::VIDEO::UPSCALER
