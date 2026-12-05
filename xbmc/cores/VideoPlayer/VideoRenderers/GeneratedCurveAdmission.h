/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>

namespace CB1
{
// One activation on one render context. Clock readings are monotonic nanoseconds.
struct GeneratedCurveAdmission
{
  enum class Phase { Off, Prime, Draw, Admitted, Refused };
  Phase phase{Phase::Off};
  uint64_t head{}, firstSubmit{}, pending{}, sampleStart{}, completed{}, samples{};
  uint64_t slowest{}, predictionCost{}, analysis{}, drawStart{}, drawSpent{}, budget{};
  bool cadence{};
  uint64_t firstAnalysisPicture{};
  size_t intervals{};
  double period{};

  bool Refuse() { phase = Phase::Refused; return false; }
  void Begin(uint64_t picture)
  {
    *this = {};
    head = picture;
    phase = Phase::Prime;
  }

  template<class Queue, class Pts = std::identity>
  bool Grid(const Queue& q, bool end, Pts pts = {})
  {
    if (q.empty()) return Refuse();
    const double horizon = pts(q.back()) - pts(q.front());
    if (!std::isfinite(horizon)) return Refuse();
    if (!period && horizon >= 1.0 - 1e-9)
    {
      intervals = q.size() - 1;
      if (!intervals || horizon > 1.1) return Refuse();
      period = horizon / intervals;
      // Allow millisecond container quantization. Reserve 20% for presentation and jitter.
      budget = static_cast<uint64_t>(period * 800000000.);
    }
    if (!period && end) return Refuse();
    if (period && horizon >= 1.0 - 1e-9)
    {
      const size_t count = q.size()-1;
      const double tolerance = .00101*(1.0/count + 1.0/intervals);
      if (std::abs(horizon/count-period) > tolerance) return Refuse();
    }
    for (size_t i = 1; i < q.size(); ++i)
    {
      const double step = pts(q[i]) - pts(q[i-1]);
      if (!std::isfinite(step) || step <= 0 || (period && std::abs(step-period) > .00101))
        return Refuse();
    }
    return phase != Phase::Refused;
  }

  void Submit(uint64_t picture, uint64_t now)
  {
    if (phase != Phase::Prime || pending == picture) return;
    if (pending || picture <= completed || (!cadence && !firstSubmit && picture != head) ||
        (cadence && completed && picture != completed+1))
    {
      Refuse();
      return;
    }
    if (!firstSubmit)
    {
      firstSubmit = now;
      firstAnalysisPicture = picture;
    }
    pending = picture;
    sampleStart = now;
  }

  void Completed(uint64_t picture, uint64_t now)
  {
    if (phase != Phase::Prime || !pending || pending != picture) return;
    slowest = std::max(slowest, now - sampleStart);
    completed = pending;
    pending = 0;
    ++samples;
  }

  void Predicted(uint64_t picture, uint64_t now, uint64_t predictionNs)
  {
    if (phase != Phase::Prime) return;
    if (cadence)
    {
      // The batch measures only a necessary condition. Its cost overlaps the draw at steady state.
      if (!picture) return;
      if (!firstSubmit || !intervals || pending || samples<intervals || now<=firstSubmit ||
          completed < picture || completed-picture+1 < intervals || samples!=completed-firstAnalysisPicture+1)
      {
        Refuse();
        return;
      }
      head=picture;
      analysis=(now-firstSubmit+samples-1)/samples;
      phase=analysis<budget ? Phase::Draw : Phase::Refused;
      return;
    }
    predictionCost += predictionNs;
    if (!picture) return;
    if (head != picture || !firstSubmit || !intervals || pending ||
        samples < intervals || samples > intervals+1 || now <= firstSubmit)
    {
      Refuse();
      return;
    }
    analysis = std::max((now-firstSubmit)/intervals, slowest+predictionCost);
    phase = analysis < budget ? Phase::Draw : Phase::Refused;
  }

  void Drawing(uint64_t picture, uint64_t now)
  {
    if (phase != Phase::Draw) return;
    if (picture != head) Refuse();
    else if (!drawStart) drawStart = now;
  }

  uint64_t Remaining(uint64_t picture, uint64_t now) const
  {
    const uint64_t prior = cadence ? 0 : analysis;
    if (phase != Phase::Draw || head != picture || !drawStart || now < drawStart ||
        prior >= budget || drawSpent >= budget-prior || now-drawStart >= budget-prior-drawSpent)
      return 0;
    return budget-prior-drawSpent-(now-drawStart);
  }

  bool Finished(uint64_t picture, uint64_t now, bool fenceReady, bool final = true)
  {
    if (!fenceReady || !Remaining(picture, now)) return Refuse();
    drawSpent += now-drawStart;
    drawStart = 0;
    if (final) phase = Phase::Admitted;
    return true;
  }
};
} // namespace CB1
