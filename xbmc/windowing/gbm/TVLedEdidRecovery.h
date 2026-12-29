/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace KODI::WINDOWING::GBM
{
// Only ignore payloads of equally sized CTA audio and speaker blocks.
// A new route, timing, unknown extension or ambiguous layout is a video change.
inline bool SameVideoSink(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b)
{
  if (a == b)
    return true;
  if (a.size() != b.size() || a.size() < 256 || a.size() != 128u * (1u + a[126]) ||
      !std::equal(a.begin(), a.begin() + 128, b.begin()))
    return false;

  const auto valid = [](const uint8_t* block) {
    uint8_t sum = 0;
    for (size_t i = 0; i < 128; ++i)
      sum += block[i];
    return sum == 0;
  };
  if (!valid(a.data()))
    return false;
  for (size_t i = 128; i < a.size(); i += 128)
  {
    const auto* left = a.data() + i;
    const auto* right = b.data() + i;
    if (std::equal(left, left + 128, right))
      continue;
    const size_t end = left[2];
    if (left[0] != 2 || left[1] != 3 || end < 4 || end > 127 ||
        !std::equal(left, left + 4, right) || !valid(left) || !valid(right) ||
        !std::equal(left + end, left + 127, right + end))
      return false;
    for (size_t pos = 4; pos < end;)
    {
      if (left[pos] != right[pos])
        return false;
      const uint8_t tag = left[pos] >> 5;
      const size_t length = left[pos] & 31;
      ++pos;
      if (pos + length > end)
        return false;
      const bool audio = (tag == 1 && length && length % 3 == 0) || (tag == 4 && length == 3);
      if (!audio && !std::equal(left + pos, left + pos + length, right + pos))
        return false;
      pos += length;
    }
  }
  return true;
}

class CTVLedEdidRecovery
{
public:
  struct Owner
  {
    uint64_t stream{};
    uint64_t policy{};
    uint64_t generation{};
    bool operator==(const Owner&) const = default;
  };

  enum class Cause { RejectedTest, Committed, Handoff, Paused, Resuming };
  enum class Result { Waiting, Ready, Failed };

  void Track(Owner owner, uint32_t connector, uint64_t blob,
             const std::vector<uint8_t>& edid, uint64_t now)
  {
    if (Matches(owner) || !owner.stream || !connector || !blob || edid.empty())
      return;

    if (m_connector != connector || !SameVideoSink(m_edid, edid))
    {
      m_handoffUntil = 0;
      m_lastPresentedGeneration = 0;
      m_presentedOnLink = false;
    }
    CancelStopCheck();
    m_owner = owner;
    m_connector = connector;
    m_blob = blob;
    m_edid = edid;
    m_recentUntil = now + WINDOW_MS;
    m_deadline = 0;
    m_testUsed = m_commitUsed = false;
    m_committedUntil = 0;
  }

  bool Matches(Owner owner) const { return owner.stream && m_owner == owner; }
  bool IsStale(Owner owner) const { return m_owner.stream && !Matches(owner); }

  // Re-admission after an EDID withdrawal can reuse the active HDMI mode.
  // The last presentation on this link may belong to a previous owner.
  bool NeedsFirstFrame() const { return m_recentUntil && !m_committedUntil && !m_deadline; }

  void FirstPresented(Owner owner, uint64_t now)
  {
    if (Matches(owner))
    {
      CancelStopCheck();
      m_committedUntil = now + WINDOW_MS;
      m_lastPresentedGeneration = owner.generation;
      m_presentedOnLink = true;
      m_handoffUntil = 0;
      m_handoffUsed = false;
    }
  }

  void CancelStopCheck()
  {
    m_stopCheckAt = 0;
    m_waitForHome = false;
  }

  void Stop(bool leavingTVLed)
  {
    // A seek can replace the stream owner without activating HDMI again.
    if (m_presentedOnLink && leavingTVLed)
      m_waitForHome = true;
    m_presentedOnLink = false;
    Finish();
    m_recentUntil = 0;
    m_committedUntil = 0;
  }

  // A mode change may temporarily drop HPD without a second interrupt.
  // Allow one check after the link has settled, never on a later playback.
  bool StopCheckPending() const { return m_waitForHome || m_stopCheckAt; }

  uint32_t TakeStopCheck(uint64_t now)
  {
    if (m_waitForHome)
    {
      m_waitForHome = false;
      m_stopCheckAt = now + 1000;
    }
    if (!m_stopCheckAt || now < m_stopCheckAt)
      return 0;
    const bool current = now - m_stopCheckAt < WAKE_MS;
    m_stopCheckAt = 0;
    return current ? m_connector : 0;
  }

  bool PublishedLoss(uint32_t connector, const std::vector<uint8_t>& previousEdid, uint64_t now)
  {
    if (m_deadline || m_handoffUsed || now < m_handoffUntil || !m_lastPresentedGeneration ||
        connector != m_connector ||
        !SameVideoSink(previousEdid, m_edid))
      return false;

    m_handoffUntil = now + WINDOW_MS;
    return true;
  }

  bool BeginHandoff(Owner owner, uint64_t now)
  {
    if (now >= m_handoffUntil || !owner.stream || !owner.generation ||
        owner.generation == m_lastPresentedGeneration)
      return false;

    m_owner = owner;
    m_deadline = m_handoffUntil;
    m_handoffUntil = 0;
    m_handoffUsed = true;
    m_testUsed = m_commitUsed = false;
    m_cause = Cause::Handoff;
    m_sawAbsence = true;
    return true;
  }

  // A chapter change can replace the owner while HDMI is still renegotiating.
  // Transfer only ownership. Stale pictures must not consume or extend the wait.
  bool DeferStaleHandoff(Owner owner, uint64_t generation, uint64_t now)
  {
    if (!Active(Cause::Handoff) || now >= m_deadline || !owner.stream ||
        !owner.generation || owner.policy != m_owner.policy)
      return false;
    if (owner.generation != generation || owner.generation < m_owner.generation ||
        (owner.generation == m_owner.generation && owner.stream < m_owner.stream))
      return true;
    m_owner = owner;
    return false;
  }

  bool PauseRecovery() const { return Active(Cause::Paused) || Active(Cause::Resuming); }

  // A paused frame can outlive the activation window by hours. Bound the fast
  // polls on loss, then give the HDMI chain one fresh budget on resume.
  bool UpdatePause(Owner owner, bool paused, uint64_t now)
  {
    if (!Matches(owner) || !m_committedUntil || !owner.generation ||
        owner.generation != m_lastPresentedGeneration)
      return false;

    if (paused && (!m_deadline || Active(Cause::Committed)))
    {
      m_cause = Cause::Paused;
      m_sawAbsence = true;
      m_handoffUntil = 0;
    }
    else if (!paused && Active(Cause::Paused))
      m_cause = Cause::Resuming;
    else
      return false;

    m_deadline = now + WAKE_MS;
    return true;
  }

  bool Begin(Cause cause, Owner owner, uint64_t now)
  {
    if (cause != Cause::Committed && cause != Cause::RejectedTest)
      return false;
    auto& used = cause == Cause::Committed ? m_commitUsed : m_testUsed;
    if (!Matches(owner) || m_deadline || used ||
        now >= (cause == Cause::Committed ? m_committedUntil : m_recentUntil))
      return false;

    used = true;
    m_cause = cause;
    if (cause == Cause::Committed)
      m_handoffUntil = 0;
    m_sawAbsence = cause == Cause::Committed;
    // The film is on the screen already. A DP to HDMI converter can take over two
    // seconds to bring the EDID back, and giving up stops playback.
    m_deadline = now + (cause == Cause::Committed ? WAKE_MS : WINDOW_MS);
    m_probeAt = now + PROBE_MS;
    return true;
  }

  // The interrupt for the returning link can get lost, and then only a new probe
  // of the connector brings its EDID back. Ask for one a second at most.
  bool TakeProbe(uint64_t now)
  {
    if (!Active(Cause::Committed) || now >= m_deadline || now < m_probeAt)
      return false;
    m_probeAt = now + PROBE_MS;
    return true;
  }

  bool Active(Cause cause) const { return m_deadline && m_cause == cause; }
  bool Polling(uint64_t now) const { return now < m_deadline; }

  // VAAPI can run out of output surfaces whilst the renderer holds the picture.
  // Count only polls which actually defer it, so a stalled renderer cannot
  // keep the decoder waiting indefinitely.
  static uint64_t CommittedWaits() { return m_committedWaits.load(std::memory_order_relaxed); }

  Result Inspect(uint32_t connector, uint64_t blob, const std::vector<uint8_t>& edid,
                 bool supportsTVLed, uint64_t now)
  {
    if (!m_deadline || connector != m_connector ||
        (now >= m_deadline && !Active(Cause::Paused)))
      return Result::Failed;

    if (edid.empty())
    {
      if (blob && !(PauseRecovery() && blob == UINT64_MAX))
        return Result::Failed;
      m_sawAbsence = true;
      if (Active(Cause::Committed))
        m_committedWaits.fetch_add(1, std::memory_order_relaxed);
      return Result::Waiting;
    }

    return supportsTVLed && SameVideoSink(edid, m_edid) && (m_sawAbsence || blob != m_blob)
               ? Result::Ready
               : Result::Failed;
  }

  void Finish() { m_deadline = 0; }

private:
  // The KMS connector can be unavailable for roughly one second after a modeset.
  static constexpr uint64_t WINDOW_MS = 1800;
  static constexpr uint64_t WAKE_MS = 5000;
  static constexpr uint64_t PROBE_MS = 1000;
  inline static std::atomic<uint64_t> m_committedWaits{};
  Owner m_owner;
  uint64_t m_recentUntil{};
  uint64_t m_deadline{};
  uint64_t m_probeAt{};
  uint64_t m_committedUntil{};
  uint64_t m_handoffUntil{};
  uint64_t m_stopCheckAt{};
  uint64_t m_lastPresentedGeneration{};
  uint64_t m_blob{};
  uint32_t m_connector{};
  std::vector<uint8_t> m_edid;
  Cause m_cause{Cause::RejectedTest};
  bool m_testUsed{};
  bool m_commitUsed{};
  bool m_handoffUsed{};
  bool m_presentedOnLink{};
  bool m_waitForHome{};
  bool m_sawAbsence{};
};
} // namespace KODI::WINDOWING::GBM
