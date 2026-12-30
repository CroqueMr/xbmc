#!/usr/bin/env python3
"""Check the units at the DV renderer edge without changing the source clock."""
import subprocess
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
source = (root / "xbmc/cores/VideoPlayer/VideoRenderers/DVBridgeGLES.cpp").read_text()
start = source.index("double EnginePtsSeconds(")
end = source.index("\n}", start) + 2
test = r"""
#include <cassert>
#include <cmath>
#include <initializer_list>
constexpr int AV_TIME_BASE = 1000000;
struct CDVBridgeGLES
{
  struct Layer
  {
    struct { unsigned profile; } sourceInfo;
    double pts;
  };
};
""" + source[start:end] + r"""
int main()
{
  // Dolby PTS are FFmpeg ticks. HDR10 and SDR already carry seconds.
  for (const unsigned profile : {0, 5, 7, 8})
  {
    const double scale = profile ? AV_TIME_BASE : 1;
    CDVBridgeGLES::Layer base{{profile}, 43200 * scale};
    const double first = EnginePtsSeconds(base);
    assert(first == 43200);
    for (const int step : {16683, 33367, 41708, 42000})
    {
      auto next = base;
      next.pts += profile ? step : step / 1e6;
      const double now = EnginePtsSeconds(next);
      assert(std::abs(now - first - step / 1e6) < 1e-10);
      assert(EnginePtsSeconds(next) == now);
    }
    base.pts += 30 * scale;
    assert(EnginePtsSeconds(base) - first == 30);
    assert(EnginePtsSeconds(base) - first > 1);
  }
}
"""
with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / "clock"
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-x", "c++",
                    "-", "-o", str(binary)], input=test, text=True, check=True)
    subprocess.run([str(binary)], check=True)

for entry in ("bool CDVBridgeGLES::Prepare(", "CDVBridgeGLES::FrameStatus CDVBridgeGLES::PrepareFrame("):
    start = source.index(entry)
    body = source[start:source.index("\n}", start)]
    assert body.index("enhancement->pts != base.pts") < body.index("EnginePtsSeconds(base)")
    assert "base.pts,elPts" not in body.replace(" ", "")
    assert "ptsSeconds,elPts" in body.replace(" ", "")
assert "m_hdr10plusSourcePts = base.pts;" in source
print("PASS DV seconds, unchanged plain input, FEL pairing before conversion and HDR10+ replay")
