/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <array>
#include <chrono>
#include <optional>
#include <string>

#include <dlfcn.h>
#include <unistd.h>

namespace DVBRIDGE
{
class NvidiaRenderUsage
{
public:
  NvidiaRenderUsage()
  {
    m_library = dlopen("libnvidia-ml.so.1", RTLD_LOCAL | RTLD_NOW);
    if (!m_library)
      return;
    const auto init = reinterpret_cast<int (*)()>(dlsym(m_library, "nvmlInit_v2"));
    m_shutdown = reinterpret_cast<int (*)()>(dlsym(m_library, "nvmlShutdown"));
    m_getHandle = reinterpret_cast<GetHandle>(dlsym(m_library, "nvmlDeviceGetHandleByPciBusId_v2"));
    m_getSamples =
        reinterpret_cast<GetSamples>(dlsym(m_library, "nvmlDeviceGetProcessUtilization"));
    m_initialized = init && m_shutdown && m_getHandle && m_getSamples && init() == 0;
  }

  NvidiaRenderUsage(const NvidiaRenderUsage&) = delete;
  NvidiaRenderUsage& operator=(const NvidiaRenderUsage&) = delete;

  ~NvidiaRenderUsage()
  {
    if (m_initialized)
      m_shutdown();
    if (m_library)
      dlclose(m_library);
  }

  std::optional<double> Read(const std::string& pci) const
  {
    Device device = nullptr;
    if (!m_initialized || m_getHandle(pci.c_str(), &device) != 0)
      return {};
    std::array<ProcessSample, 128> samples{};
    unsigned count = samples.size();
    constexpr auto maxAge = std::chrono::seconds(3);
    const auto oldest = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch() - maxAge);
    const auto since = static_cast<unsigned long long>(oldest.count() > 0 ? oldest.count() : 0);
    if (m_getSamples(device, samples.data(), &count, since) != 0 ||
        count > samples.size())
      return {};
    const auto pid = static_cast<unsigned>(getpid());
    const ProcessSample* latest = nullptr;
    for (unsigned i = 0; i < count; ++i)
    {
      const auto& current = samples[i];
      if (current.pid == pid && current.timeStamp > since && current.smUtil <= 100 &&
          (!latest || current.timeStamp > latest->timeStamp))
        latest = &current;
    }
    return latest ? std::optional<double>(latest->smUtil) : std::nullopt;
  }

private:
  // Stable nvmlDeviceGetProcessUtilization ABI. NVML is optional at runtime.
  struct ProcessSample
  {
    unsigned pid;
    unsigned long long timeStamp;
    unsigned smUtil;
    unsigned memoryUtil;
    unsigned encoderUtil;
    unsigned decoderUtil;
  };

  using Device = struct nvmlDevice_st*;
  using GetHandle = int (*)(const char*, Device*);
  using GetSamples = int (*)(Device, ProcessSample*, unsigned*, unsigned long long);

  void* m_library{nullptr};
  int (*m_shutdown)(){nullptr};
  GetHandle m_getHandle{nullptr};
  GetSamples m_getSamples{nullptr};
  bool m_initialized{false};
};
} // namespace DVBRIDGE
