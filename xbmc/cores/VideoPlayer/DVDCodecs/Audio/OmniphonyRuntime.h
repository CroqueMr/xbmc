/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <memory>
#include <string>
#include <string_view>

#if defined(HAVE_DVBRIDGE) && defined(TARGET_LINUX) && !defined(TARGET_ANDROID) && \
    __has_include(<omniphony/orender.h>)
#define CB1_HAS_OMNIPHONY 1
#include <dlfcn.h>
#include <cstdlib>
#include <sys/stat.h>
#include <unistd.h>
#include <omniphony/orender.h>
#if ORENDER_ABI_MINOR < 17
struct OrenderTracking;
#endif
#endif

namespace KODI::AUDIO::OMNIPHONY
{
#ifdef CB1_HAS_OMNIPHONY
// Keep the module resident. Renderer workers can still be terminating on
// playback close and the UI can query the version outside a playback session.
class Runtime
{
private:
  void* const m_handle{dlopen("liborender.so.0", RTLD_LOCAL | RTLD_NOW)};

  template<class T>
  T Symbol(const char* name) const
  {
    return m_handle ? reinterpret_cast<T>(dlsym(m_handle, name)) : nullptr;
  }

public:
#define ORENDER_ENTRY(name) decltype(&orender_##name) const name{Symbol<decltype(&orender_##name)>("orender_" #name)}
  ORENDER_ENTRY(version_major);
  ORENDER_ENTRY(version_minor);
  ORENDER_ENTRY(build_id);
  ORENDER_ENTRY(create);
  ORENDER_ENTRY(destroy);
  ORENDER_ENTRY(channel_count);
  ORENDER_ENTRY(channel_layout);
  ORENDER_ENTRY(set_channel_mode);
  ORENDER_ENTRY(set_channel_mapping);
  ORENDER_ENTRY(set_option);
  ORENDER_ENTRY(dialnorm_db);
#if ORENDER_ABI_MINOR >= 18
  ORENDER_ENTRY(read_gain);
  ORENDER_ENTRY(set_gain);
#endif
  ORENDER_ENTRY(process);
  ORENDER_ENTRY(drain);
  ORENDER_ENTRY(reset);
  ORENDER_ENTRY(output_latency_samples);
  ORENDER_ENTRY(object_count);
  ORENDER_ENTRY(source_label);
  ORENDER_ENTRY(render_pcm);
  ORENDER_ENTRY(render_rate);
  ORENDER_ENTRY(read_objects);
#if ORENDER_ABI_MINOR >= 14
  ORENDER_ENTRY(prepare_filters);
#endif
#if ORENDER_ABI_MINOR >= 15
  ORENDER_ENTRY(ear_status);
  ORENDER_ENTRY(read_log);
#endif
#if ORENDER_ABI_MINOR >= 16
  ORENDER_ENTRY(measure_open);
  ORENDER_ENTRY(measure_exchange);
  ORENDER_ENTRY(measure_close);
#endif
#if ORENDER_ABI_MINOR >= 17
  ORENDER_ENTRY(tracking_open);
  ORENDER_ENTRY(tracking_state);
  ORENDER_ENTRY(tracking_select);
  ORENDER_ENTRY(tracking_recenter);
  ORENDER_ENTRY(tracking_close);
#endif
#undef ORENDER_ENTRY

  bool Tracking() const
  {
#if ORENDER_ABI_MINOR >= 17
    return Compatible() && version_minor() >= 17 && tracking_open && tracking_select && tracking_state &&
           tracking_recenter && tracking_close;
#else
    return false;
#endif
  }

  bool TrackerAvailable() const
  {
    constexpr auto path = "/usr/bin/omniphony-tracker";
    const char* configured = std::getenv("ORENDER_TRACKER_HELPER");
    struct stat attr{};
    return Tracking() && configured && std::string_view(configured) == path &&
           lstat(path, &attr) == 0 && S_ISREG(attr.st_mode) && attr.st_uid == 0 &&
           !(attr.st_mode & (S_IWGRP | S_IWOTH)) && access(path, X_OK) == 0;
  }

  bool Compatible() const
  {
#if ORENDER_ABI_MINOR < 15
    return false;
#else
    return prepare_filters && ear_status && read_log && version_major && version_major() == 0 && version_minor && version_minor() >= 15 &&
           build_id && create && destroy && channel_count && channel_layout && set_channel_mode &&
           set_channel_mapping && set_option && process && drain && reset && output_latency_samples &&
           object_count && source_label && render_pcm && render_rate && read_objects;
#endif
  }
};

using Tracker = std::shared_ptr<OrenderTracking>;

inline const Runtime& Library()
{
  static const Runtime api;
  return api;
}
#endif

inline std::string Version()
{
#ifdef CB1_HAS_OMNIPHONY
  const auto& api = Library();
  if (api.Compatible())
  {
    if (const char* id = api.build_id(); id && *id)
    {
      std::string version(id);
      return version.substr(0, version.find_first_of(" \t\r\n"));
    }
  }
#endif
  return {};
}
} // namespace KODI::AUDIO::OMNIPHONY
