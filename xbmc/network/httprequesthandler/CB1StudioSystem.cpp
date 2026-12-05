/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "CB1StudioSystem.h"

#include <mutex>
#include <thread>

#if defined(TARGET_LINUX)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace CB1::Studio
{
namespace
{
constexpr std::string_view MANAGER = "/usr/bin/cb1-update-manager";

Json Error(const char* reason)
{
  return {{"version", 1}, {"ok", false}, {"reason", reason}};
}

bool ReleaseName(std::string_view value)
{
  return !value.empty() && value.size() <= 80 && value.front() != '.' &&
         std::all_of(value.begin(), value.end(), [](unsigned char ch) {
           return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                  (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_';
         });
}

#if defined(TARGET_LINUX)
class UpdateJobs
{
public:
  Json Status()
  {
    std::lock_guard lock(m_mutex);
    return {{"version", 1}, {"ok", true}, {"available", Available()}, {"job", m_job}};
  }

  Json Start(const Json& request)
  {
    if (!Available())
      return Error("system-update-unavailable");
    std::lock_guard lock(m_mutex);
    if (m_job.value("running", false))
      return Error("system-job-busy");
    const auto command = request.at("command").get<std::string>();
    const auto release = request.value("release", std::string{});
    const auto action = request.value("action", std::string{});
    m_job = {{"command", command}, {"running", true}, {"jobId", std::to_string(++m_serial)}};
    try
    {
      m_worker = std::jthread([this, command, release, action](std::stop_token stop) {
        Run(stop, command, release, action);
      });
    }
    catch (const std::system_error&)
    {
      m_job["running"] = false;
      return Error("system-job-failed");
    }
    return {{"version", 1}, {"ok", true}, {"job", m_job}};
  }

private:
  static bool Available()
  {
    return access(MANAGER.data(), X_OK) == 0;
  }

  void Finish(Json result, const char* error = nullptr)
  {
    std::lock_guard lock(m_mutex);
    m_job["running"] = false;
    if (error)
      m_job["reason"] = error;
    else
      m_job["result"] = std::move(result);
  }

  void Run(std::stop_token stop, const std::string& command, const std::string& release,
           const std::string& action)
  {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) != 0)
    {
      Finish({}, "system-job-failed");
      return;
    }
    pid_t pid{};
    posix_spawn_file_actions_t files;
    const int initialized = posix_spawn_file_actions_init(&files);
    int status = initialized;
    if (!status)
      status = posix_spawn_file_actions_adddup2(&files, fd[1], STDOUT_FILENO);
    if (!status)
    {
      const auto arg = [](const char* value) { return const_cast<char*>(value); };
      char* argv[] = {arg(MANAGER.data()), arg(command.c_str()),
                      release.empty() ? nullptr : arg(release.c_str()),
                      action.empty() ? nullptr : arg(action.c_str()), nullptr};
      status = posix_spawn(&pid, argv[0], &files, nullptr, argv, environ);
    }
    if (!initialized)
      posix_spawn_file_actions_destroy(&files);
    close(fd[1]);
    if (status)
    {
      close(fd[0]);
      Finish({}, "system-job-failed");
      return;
    }

    Json result;
    std::string line;
    pollfd input{fd[0], POLLIN, 0};
    while (!stop.stop_requested())
    {
      const int ready = poll(&input, 1, 200);
      if (ready == 0 || (ready < 0 && errno == EINTR))
        continue;
      if (ready < 0)
        break;
      char buffer[8192];
      const auto count = read(fd[0], buffer, sizeof(buffer));
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0)
        break;
      line.append(buffer, static_cast<size_t>(count));
      if (line.size() > 2 * 1024 * 1024)
        break;
      for (size_t end = line.find('\n'); end != std::string::npos; end = line.find('\n'))
      {
        auto row = Json::parse(line.begin(), line.begin() + end, nullptr, false);
        line.erase(0, end + 1);
        if (!row.is_object())
          continue;
        if (row.contains("progress") || row.contains("stage"))
        {
          std::lock_guard lock(m_mutex);
          if (row.contains("progress"))
            m_job["progress"] = row["progress"];
          if (row.contains("stage"))
            m_job["stage"] = row["stage"];
        }
        else
          result = std::move(row);
      }
    }
    close(fd[0]);
    if (stop.stop_requested())
      kill(pid, SIGTERM);
    int exitStatus{};
    pid_t waited;
    do
      waited = waitpid(pid, &exitStatus, 0);
    while (waited < 0 && errno == EINTR);
    if (waited == pid && WIFEXITED(exitStatus) && WEXITSTATUS(exitStatus) == 0 && result.is_object())
      Finish(std::move(result));
    else
      Finish({}, "system-job-failed");
  }

  std::mutex m_mutex;
  uint64_t m_serial{};
  Json m_job = {{"running", false}};
  std::jthread m_worker;
};

UpdateJobs g_updateJobs;
#endif
} // namespace

bool SystemOperation(std::string_view op)
{
  return op == "systemStatus" || op == "systemJob";
}

bool ValidSystemRequest(const Json& request)
{
  if (request["op"] == "systemStatus")
    return request.size() == 2;
  const auto command = request.find("command");
  if (command == request.end() || !command->is_string())
    return false;
  if (*command == "status" || *command == "catalogue" || *command == "restart" ||
      *command == "discard")
    return request.size() == 3;
  const auto release = request.find("release"), action = request.find("action");
  return (*command == "download" || *command == "confirm") && request.size() == 5 &&
         release != request.end() && release->is_string() &&
         ReleaseName(release->get_ref<const std::string&>()) &&
         action != request.end() && (*action == "update" || *action == "rollback");
}

Json SystemStatus()
{
#if defined(TARGET_LINUX)
  return g_updateJobs.Status();
#else
  return {{"version", 1}, {"ok", true}, {"available", false}};
#endif
}

Json StartSystemJob(const Json& request)
{
#if defined(TARGET_LINUX)
  if (request["op"] == "systemJob" && ValidSystemRequest(request))
    return g_updateJobs.Start(request);
#endif
  return Error("system-update-unavailable");
}
} // namespace CB1::Studio
