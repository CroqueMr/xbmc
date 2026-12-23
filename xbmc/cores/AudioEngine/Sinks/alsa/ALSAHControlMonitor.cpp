/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ALSAHControlMonitor.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "utils/log.h"

#include "platform/linux/FDEventMonitor.h"

#include <optional>
#include <utility>

#include <sys/timerfd.h>
#include <unistd.h>

namespace
{
std::optional<std::vector<uint8_t>> ReadELD(snd_hctl_elem_t* elem)
{
  snd_ctl_elem_info_t* info;
  snd_ctl_elem_info_alloca(&info);
  if (snd_hctl_elem_info(elem, info) < 0 ||
      snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_BYTES)
    return std::nullopt;

  const unsigned size = snd_ctl_elem_info_get_count(info);
  if (size == 0)
    return std::vector<uint8_t>{};

  // ALSA byte controls carry at most 512 bytes. Require a complete ELD header.
  snd_ctl_elem_value_t* value;
  snd_ctl_elem_value_alloca(&value);
  if (size < 20 || size > 512 || snd_hctl_elem_read(elem, value) < 0)
    return std::nullopt;

  const auto* bytes = static_cast<const uint8_t*>(snd_ctl_elem_value_get_bytes(value));
  // Only fold a complete HDMI ELD. DisplayPort has its own hotplug sequence.
  const unsigned length = 4u + 4u * bytes[2];
  const unsigned sadCount = bytes[5] >> 4;
  const unsigned required = 20u + (bytes[4] & 0x1f) + 3u * sadCount;
  if ((bytes[0] >> 3) != 2 || (bytes[5] & 0x0c) || !sadCount || length < required || length > size)
    return std::nullopt;

  return std::vector<uint8_t>(bytes, bytes + size);
}
} // namespace

CALSAHControlMonitor::CALSAHControlMonitor() = default;

CALSAHControlMonitor::~CALSAHControlMonitor()
{
  Clear();
}

bool CALSAHControlMonitor::Add(const std::string& ctlHandleName,
                               snd_ctl_elem_iface_t interface,
                               unsigned int device,
                               const std::string& name)
{
  snd_hctl_t *hctl = GetHandle(ctlHandleName);

  if (!hctl)
  {
    return false;
  }

  snd_ctl_elem_id_t *id;

  snd_ctl_elem_id_alloca(&id);

  snd_ctl_elem_id_set_interface(id, interface);
  snd_ctl_elem_id_set_name     (id, name.c_str());
  snd_ctl_elem_id_set_device   (id, device);

  snd_hctl_elem_t *elem = snd_hctl_find_elem(hctl, id);

  if (!elem)
  {
    PutHandle(ctlHandleName);
    return false;
  }

  snd_hctl_elem_set_callback_private(elem, nullptr);
  if (interface == SND_CTL_ELEM_IFACE_PCM && name == "ELD")
  {
    if (auto bytes = ReadELD(elem); bytes && !bytes->empty())
    {
      auto& watch = m_eld[elem];
      watch.bytes = std::move(*bytes);
      snd_hctl_elem_set_callback_private(elem, &watch);
    }
  }
  snd_hctl_elem_set_callback(elem, HCTLCallback);

  return true;
}

void CALSAHControlMonitor::Clear()
{
  Stop();

  for (std::map<std::string, CTLHandle>::iterator it = m_ctlHandles.begin();
       it != m_ctlHandles.end(); ++it)
  {
    snd_hctl_close(it->second.handle);
  }
  m_ctlHandles.clear();
  m_eld.clear();
}

void CALSAHControlMonitor::Start()
{
  assert(m_fdMonitorIds.empty());

  std::vector<struct pollfd> pollfds;
  std::vector<CFDEventMonitor::MonitoredFD> monitoredFDs;

  for (std::map<std::string, CTLHandle>::iterator it = m_ctlHandles.begin();
       it != m_ctlHandles.end(); ++it)
  {
    pollfds.resize(snd_hctl_poll_descriptors_count(it->second.handle));
    int fdcount = snd_hctl_poll_descriptors(it->second.handle, &pollfds[0], pollfds.size());

    for (int j = 0; j < fdcount; ++j)
    {
      monitoredFDs.emplace_back(pollfds[j].fd, pollfds[j].events, FDEventCallback, it->second.handle);
    }
  }

  for (auto& [elem, watch] : m_eld)
  {
    watch.timer = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (watch.timer >= 0)
      monitoredFDs.emplace_back(watch.timer, POLLIN, ELDTimeout, &watch);
  }

  const auto eventMonitor = CServiceBroker::GetPlatform().GetService<CFDEventMonitor>();
  eventMonitor->AddFDs(monitoredFDs, m_fdMonitorIds);
}


void CALSAHControlMonitor::Stop()
{
  const auto eventMonitor = CServiceBroker::GetPlatform().GetService<CFDEventMonitor>();
  eventMonitor->RemoveFDs(m_fdMonitorIds);

  m_fdMonitorIds.clear();
  for (auto& [elem, watch] : m_eld)
  {
    if (watch.timer >= 0)
      close(watch.timer);
    watch.timer = -1;
    watch.pending = false;
  }
}

void CALSAHControlMonitor::ELDTimeout(int, int fd, short, void* data)
{
  auto& watch = *static_cast<ELDWatch*>(data);
  uint64_t expirations;
  if (read(fd, &expirations, sizeof(expirations)) == sizeof(expirations) && watch.pending)
  {
    watch.pending = false;
    CLog::Log(LOGDEBUG, "CALSAHControlMonitor - HDMI ELD remains unavailable");
    if (auto* engine = CServiceBroker::GetActiveAE())
      engine->DeviceChange();
  }
}

bool CALSAHControlMonitor::ELDWatch::IsTransient(snd_hctl_elem_t* elem, IAE& engine)
{
  if (timer < 0)
    return false;

  // A modeset can detach an HDA pin for several frames. Bound the wait
  // from the first empty notification, even if the driver repeats it.
  const auto current = ReadELD(elem);
  if (current && current->empty())
  {
    constexpr itimerspec timeout{{}, {0, 250'000'000}};
    if (!pending)
      pending = timerfd_settime(timer, 0, &timeout, nullptr) == 0;
    return pending;
  }

  if (!pending)
    return false;

  pending = false;
  const itimerspec stop{};
  itimerspec remaining{};
  if (timerfd_settime(timer, 0, &stop, &remaining) < 0 ||
      (remaining.it_value.tv_sec == 0 && remaining.it_value.tv_nsec == 0) || !current ||
      *current != bytes)
    return false;

  // HDA can clear a custom PCM channel map when the pin detaches. Reopen
  // once the sink is back so ALSA can restore the original channel order.
  AE::SinkInfo sink;
  if (!engine.GetCurrentSinkInfo(sink) ||
      (sink.mode == AE::SinkMode::PCM &&
       sink.format.m_channelLayout != CAEChannelInfo(AE_CH_LAYOUT_2_0)))
    return false;

  CLog::Log(LOGDEBUG, "CALSAHControlMonitor - HDMI ELD restored unchanged");
  return true;
}

int CALSAHControlMonitor::HCTLCallback(snd_hctl_elem_t *elem, unsigned int mask)
{
  auto* watch = static_cast<ELDWatch*>(snd_hctl_elem_get_callback_private(elem));

  /* _REMOVE is a special value instead of a bit and must be checked first */
  if (mask == SND_CTL_EVENT_MASK_REMOVE)
  {
    /* Either the device was removed (which is handled in ALSADeviceMonitor instead)
     * or snd_hctl_close() got called. */
    if (watch)
      watch->pending = false;
    return 0;
  }

  if (mask & SND_CTL_EVENT_MASK_VALUE)
  {
    CLog::Log(LOGDEBUG, "CALSAHControlMonitor - Monitored ALSA hctl value changed");

    // Kodi unregisters AudioEngine before the sink removes its monitors.
    if (auto* engine = CServiceBroker::GetActiveAE();
        engine && (!watch || !watch->IsTransient(elem, *engine)))
      engine->DeviceChange();
  }

  return 0;
}

void CALSAHControlMonitor::FDEventCallback(int id, int fd, short revents, void *data)
{
  /* Run ALSA event handling when the FD has events */
  snd_hctl_t *hctl = (snd_hctl_t *)data;
  snd_hctl_handle_events(hctl);
}

snd_hctl_t* CALSAHControlMonitor::GetHandle(const std::string& ctlHandleName)
{
  if (!m_ctlHandles.count(ctlHandleName))
  {
    snd_hctl_t *hctl;

    if (snd_hctl_open(&hctl, ctlHandleName.c_str(), 0) != 0)
    {
      CLog::Log(LOGWARNING, "CALSAHControlMonitor::GetHandle - snd_hctl_open() failed for \"{}\"",
                ctlHandleName);
      return NULL;
    }
    if (snd_hctl_load(hctl) != 0)
    {
      CLog::Log(LOGERROR, "CALSAHControlMonitor::GetHandle - snd_hctl_load() failed for \"{}\"",
                ctlHandleName);
      snd_hctl_close(hctl);
      return NULL;
    }

    snd_hctl_nonblock(hctl, 1);

    m_ctlHandles[ctlHandleName] = CTLHandle(hctl);
  }

  m_ctlHandles[ctlHandleName].useCount++;
  return m_ctlHandles[ctlHandleName].handle;
}

void CALSAHControlMonitor::PutHandle(const std::string& ctlHandleName)
{
  if (--m_ctlHandles[ctlHandleName].useCount == 0)
  {
    snd_hctl_close(m_ctlHandles[ctlHandleName].handle);
    m_ctlHandles.erase(ctlHandleName);
  }
}
