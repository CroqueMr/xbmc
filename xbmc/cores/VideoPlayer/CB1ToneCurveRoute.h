/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

namespace CB1::ToneCurves
{
enum class Output { Native, SDR, HDR10 };
enum class Circuit { Native, SdrRendering, HdrToSdr, Hdr10Rendering };
enum class Refusal { None, GPU, SDR, HDR, Source };
constexpr int CUSTOM_SDR = 6;
constexpr int CUSTOM_HDR10 = 7;

constexpr Circuit ResolveRenderingCircuit(int selected, bool sourceHdr, bool hdrToSdr = false)
{
  if (selected == CUSTOM_HDR10) return Circuit::Hdr10Rendering;
  if (sourceHdr && (selected == CUSTOM_SDR || hdrToSdr)) return Circuit::HdrToSdr;
  return selected == CUSTOM_SDR ? Circuit::SdrRendering : Circuit::Native;
}

struct Selection
{
  Output output{Output::Native};
  Refusal reason{Refusal::None};
  bool sourceHdr{};
  Circuit circuit{Circuit::Native};
};

constexpr Selection SelectCurveRoute(int selected, bool sourceHdr, bool sourceExcluded,
                                     bool gpu, bool hdr, bool sdr, bool hdrToSdr = false)
{
  const auto circuit = ResolveRenderingCircuit(selected, sourceHdr, hdrToSdr);
  if (circuit == Circuit::Native) return {};
  if (sourceExcluded) return {Output::Native, Refusal::Source, sourceHdr};
  if (!gpu) return {Output::Native, Refusal::GPU, sourceHdr};
  if (circuit == Circuit::Hdr10Rendering)
    return hdr ? Selection{Output::HDR10, Refusal::None, sourceHdr, circuit}
               : Selection{Output::Native, Refusal::HDR, sourceHdr};
  return sdr ? Selection{Output::SDR, Refusal::None, sourceHdr, circuit}
             : Selection{Output::Native, Refusal::SDR, sourceHdr};
}

constexpr bool ConfirmCurveHDR10(int drawableDepth, bool driverGuardStaged)
{
  return drawableDepth >= 10 && driverGuardStaged;
}
}
