/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>

namespace CB1::ToneCurves { struct Curve; }

namespace CB1::Studio
{
using Profile = std::shared_ptr<const ToneCurves::Curve>;

struct FrameDraft
{
  uint64_t revision{};
  size_t circuit{};
  Profile profile;
  bool neutral{};
};

// Owned by the native frame selector mutex. Nothing in this transaction is
// written to the profile library or the playback's remembered selection.
class LiveEdit
{
public:
  using Clock = std::chrono::steady_clock;

  bool Begin(uint64_t id, uint64_t owner, uint64_t gen, size_t slot,
             uint64_t baselineId, uint64_t baselineRevision, Profile profile,
             Clock::time_point now, bool neutral = false)
  {
    if (!access || Active() || !id || !gen || !profile)
      return false;
    *this = {};
    access = true;
    token = revision = id;
    opening = owner;
    generation = gen;
    circuit = slot;
    originalId = baselineId;
    originalRevision = baselineRevision;
    draft = std::move(profile);
    identity = neutral;
    adjusted = true;
    deadline = now + Timeout;
    return true;
  }

  // Called only while holding the native selector mutex, together with Begin.
  // A worker admitted by HTTP before Studio was disabled cannot reopen it.
  bool SetAccess(bool allowed)
  {
    access = allowed;
    if (!allowed && Active())
    {
      Obsolete();
      return true;
    }
    return false;
  }

  bool AccessAllowed() const { return access; }
  bool Active() const { return token && !finished && !obsolete && !refused; }
  bool Expired(Clock::time_point now) const { return Active() && now >= deadline; }

  bool Check(uint64_t owner, uint64_t gen, Clock::time_point now)
  {
    if (Active() && (opening != owner || now >= deadline || !gen))
      Obsolete();
    if (Active() && generation != gen)
    {
      if (restoring)
        Obsolete();
      else
      {
        generation = gen;
        suspended = true;
        ClearPresentation();
      }
    }
    return Active();
  }

  void Obsolete()
  {
    if (!Active())
      return;
    obsolete = true;
    ClearPresentation();
    draft.reset();
  }

  bool Resume(uint64_t gen, uint64_t rev)
  {
    if (!Active() || !suspended || gen != generation || rev <= revision)
      return false;
    revision = rev;
    suspended = false;
    return true;
  }

  void Refuse()
  {
    if (!Active())
      return;
    refused = true;
    ClearPresentation();
    draft.reset();
  }

  FrameDraft Frame() const
  {
    if (!Active() || suspended)
      return {};
    return {revision, circuit, adjusted && !restoring ? draft : nullptr, identity};
  }

  bool Revise(uint64_t id, uint64_t seq, uint64_t rev, Profile profile,
              Clock::time_point now, bool neutral = false)
  {
    if (!profile || !Change(id, seq, rev, now))
      return false;
    draft = std::move(profile);
    identity = neutral;
    return true;
  }

  bool Compare(uint64_t id, uint64_t seq, uint64_t rev, bool showDraft, Clock::time_point now)
  {
    if (!Change(id, seq, rev, now))
      return false;
    adjusted = showDraft;
    return true;
  }

  bool Restore(uint64_t id, uint64_t seq, uint64_t rev, Clock::time_point now)
  {
    if (!Change(id, seq, rev, now))
      return false;
    restoring = true;
    suspended = false;
    adjusted = false;
    return true;
  }

  FrameDraft FreezeSave(uint64_t id, uint64_t seq)
  {
    if (!Active() || saving || token != id || sequence != seq || !presented ||
        suspended || restoring || !adjusted)
      return {};
    saving = true;
    return Frame();
  }

  bool OwnsSave(uint64_t id, const FrameDraft& frozen) const
  {
    return Active() && saving && token == id && revision == frozen.revision &&
        draft == frozen.profile && presented && !suspended && adjusted && !restoring;
  }

  void EndSave(uint64_t id)
  {
    if (token == id)
      saving = false;
  }

  bool Touch(uint64_t id, Clock::time_point now)
  {
    if (!Active() || id != token || now >= deadline)
      return false;
    deadline = now + Timeout;
    return true;
  }

  // Only the native accepted-frame cache can supply these values. The caller
  // has already verified the effective route and target.
  bool Presented(uint64_t gen, uint64_t stream, uint64_t selection, uint64_t id,
                 uint64_t profileRevision, uint64_t picture)
  {
    if (!Active() || suspended || gen != generation || !stream || !picture || selection != revision)
      return false;
    const bool creative = adjusted && !restoring && !identity;
    const uint64_t expectedId = adjusted && !restoring ? 0 : originalId;
    const uint64_t expectedRevision = creative ? revision :
        adjusted && !restoring ? 0 : originalRevision;
    if (id != expectedId || profileRevision != expectedRevision)
      return false;
    presented = picture;
    presentedStream = stream;
    presentedProfileId = id;
    presentedProfileRevision = profileRevision;
    if (restoring)
    {
      finished = true;
      draft.reset();
    }
    return true;
  }

  uint64_t token{}, sequence{}, revision{}, opening{}, generation{}, presented{};
  uint64_t presentedStream{}, presentedProfileId{}, presentedProfileRevision{};
  size_t circuit{};
  uint64_t originalId{}, originalRevision{};
  bool adjusted{}, restoring{}, obsolete{}, finished{}, suspended{}, refused{};
  Profile draft;

private:
  void ClearPresentation()
  {
    presented = presentedStream = presentedProfileId = presentedProfileRevision = 0;
  }

  bool Change(uint64_t id, uint64_t seq, uint64_t rev, Clock::time_point now)
  {
    if (!Active() || id != token || seq <= sequence || rev <= revision || restoring ||
        now >= deadline)
      return false;
    sequence = seq;
    revision = rev;
    ClearPresentation();
    deadline = now + Timeout;
    return true;
  }

  static constexpr auto Timeout = std::chrono::seconds(20);
  Clock::time_point deadline{};
  bool identity{}, saving{}, access{};
};
}
