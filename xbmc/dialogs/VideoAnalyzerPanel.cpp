/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "VideoAnalyzerPanel.h"
#include "OmniphonyScope.h"

#include "ServiceBroker.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackInfo.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIFontManager.h"
#include "guilib/GUITextLayout.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "rendering/capture/StudioVideoAnalyzer.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <vector>

namespace
{
using namespace KODI::RENDERING::CAPTURE;
using Colour = uint32_t;
constexpr Colour input = 0xff64e5f4, output = 0xff65e18d, white = 0xfff2f5f6;
constexpr Colour muted = 0xffb6c1c6, grid = 0xff384045;
constexpr int width = 1856, height = 276, left = 32, top = 1080 - height - 24;
constexpr int headingX = 83;
enum Tab
{
  Overview,
  Histogram,
  Luminance,
  Waveform,
  Chromaticity,
  Objects,
  Count
};
constexpr std::array<unsigned, Count> tabs{41771, 41772, 41773, 41774, 41617, 44822};
int TabCount()
{
  return KODI::AUDIO::OMNIPHONY::Version().empty() ? int(Objects) : int(Count);
}

const std::string& Text(unsigned id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::string Number(float n)
{
  return n < 0              ? "—"
         : n > 0 && n < 1.f ? StringUtils::Format("{:.2f}", n)
                            : StringUtils::Format("{:.1f}", n);
}

struct Box
{
  int l, t, r, b;
  int X(float f) const { return l + std::lround((r - l) * std::clamp(f, 0.f, 1.f)); }
  int Y(float f) const { return b - std::lround((b - t) * std::clamp(f, 0.f, 1.f)); }
};

struct Label
{
  std::string value;
  float x, y;
  Colour colour;
  int align;
  const char* font;
};

// One texture per refresh. Text stays in Kodi's font pipeline at the GUI resolution.
struct Panel
{
  int rows{height};
  void Resize(int n)
  {
    rows = n;
    pixels.resize(width * n);
  }
#ifdef CB1_HAS_OMNIPHONY
  void Audio(const KODI::AUDIO::OMNIPHONY::Snapshot& scene,
             const KODI::AUDIO::OMNIPHONY::History& history,
             const KODI::AUDIO::OMNIPHONY::Signal& signal);
#endif
  std::vector<uint32_t> pixels = std::vector<uint32_t>(width * height);
  std::vector<uint16_t> exposure;
  std::vector<Colour> cieBackground;
  std::vector<Label> labels;
  CGUITextLayout heading{g_fontManager.GetFont("CB1.AnalyzerTitle"), false};

  void Pixel(int x, int y, Colour colour)
  {
    if (static_cast<unsigned>(x) < width && static_cast<unsigned>(y) < static_cast<unsigned>(rows))
      pixels[y * width + x] = colour;
  }

  void Line(int x, int y, int endX, int endY, Colour colour, int dash = 0)
  {
    const int steps = std::max({std::abs(endX - x), std::abs(endY - y), 1});
    for (int i = 0; i <= steps; ++i)
      if (!dash || (i / dash) % 2 == 0)
        Pixel(x + (endX - x) * i / steps, y + (endY - y) * i / steps, colour);
  }

  void LabelAt(int x,
               int y,
               std::string value,
               Colour colour = muted,
               int align = 0,
               const char* font = "CB1.InfoLeadCompact")
  {
    labels.push_back(
        {std::move(value), float(x + left), float(y + top + height - rows), colour, align | XBFONT_CENTER_Y, font});
  }

  void Title(int x, int y, const std::string& value, Colour colour = white, int align = 0)
  {
    LabelAt(x, y, value, colour, align, "CB1.InfoLead");
  }

  int TextWidth(const std::string& caption, const char* font)
  {
    CGUITextLayout measure(g_fontManager.GetFont(font), false);
    measure.Update(caption);
    return static_cast<int>(std::ceil(measure.GetTextWidth()));
  }

  void Legend(int x, int y, const std::string& caption, Colour colour, const char* font)
  {
    const int end = x - TextWidth(caption, font) - 9;
    for (int j = -1; j <= 1; ++j)
      Line(end - 21, y + j, end, y + j, colour);
    LabelAt(x, y, caption, colour, XBFONT_RIGHT, font);
  }

  void Grid(const Box& box, int y, const std::string& caption)
  {
    Line(box.l, y, box.r, y, grid);
    LabelAt(box.l - 9, y, caption, muted, XBFONT_RIGHT);
  }

  void Header(Tab tab)
  {
    const auto accent = CServiceBroker::GetGUI()->GetColorManager().GetColor("CB1Accent");
    for (int i = 0; i < 5; ++i)
    {
      const int h = std::array{4, 10, 15, 10, 4}[i];
      for (int j = 0; j < 3; ++j)
        Line(30 + 8 * i + j, 28 - h, 30 + 8 * i + j, 28 + h, accent);
    }
    const int count = TabCount();
    heading.Update(Text(count == Count ? 44823 : 41770));
    Line(20, 54, width - 20, 54, grid);
    int total = 0;
    std::array<int, Count> sizes{};
    const int margin = headingX + static_cast<int>(std::ceil(heading.GetTextWidth())) + 44;
    for (int i = 0; i < count; ++i)
    {
      sizes[i] = std::max(130, TextWidth(Text(tabs[i]), "CB1.AnalyzerTab") + 54);
      total += sizes[i];
    }
    const int trim = std::clamp((total + 2 * margin - width + count - 1) / count, 0, 40);
    for (int& size : sizes)
      size -= trim;
    total -= trim * count;
    int x = (width - total) / 2;
    Title(x - 14, 26, "‹", muted, XBFONT_RIGHT);
    for (int i = 0; i < count; ++i)
    {
      LabelAt(x + sizes[i] / 2, 27, Text(tabs[i]), i == tab ? accent : muted, XBFONT_CENTER_X,
              "CB1.AnalyzerTab");
      if (i == tab)
        for (int y = 52; y < 55; ++y)
          Line(x + 9, y, x + sizes[i] - 9, y, accent);
      x += sizes[i];
    }
    Title(x + 14, 26, "›", muted);
  }

  void HistogramPlot(
      const Box& box, const AnalyzerScope* a, const AnalyzerScope* b, int limit, bool mini);
  void History(const Box& box, const std::vector<AnalyzerPoint>& points, int limit, bool mini);
  void Signal(const Box& box, const AnalyzerScope& scope, int channel, int limit, bool mini);
  void Gamut(int x, int y, int size, const AnalyzerScope& scope, bool mini);
  void Draw(Tab tab, const StudioVideoAnalyzer::Page& page, int limit, bool tvLed);
};

const auto pq = []
{
  std::array<float, AnalyzerScope::Bins> values{};
  for (size_t i = 0; i < values.size(); ++i)
  {
    const double v = std::pow(i / 1023.0, 32.0 / 2523);
    values[i] = static_cast<float>(std::pow(
        std::max(0.0, v - 3424.0 / 4096) / (2413.0 / 128 - 2392.0 / 128 * v), 16384.0 / 2610));
  }
  return values;
}();

void Panel::HistogramPlot(
    const Box& box, const AnalyzerScope* a, const AnalyzerScope* b, int limit, bool mini)
{
  const int count = mini ? 80 : 256;
  std::array<std::array<float, 256>, 2> rows{};
  const auto lastCode = EncodeStudioPq(limit);
  float maximum = 10;
  for (int k = 0; k < 2; ++k)
  {
    const auto* signal = k ? b : a;
    if (!signal)
      continue;
    const auto total = std::accumulate(signal->bands.begin(), signal->bands.end(), 0u);
    if (!total)
      continue;
    for (unsigned i = 0; i < signal->Bins; ++i)
    {
      const float nits = pq[i] * 10000.f;
      if (i > lastCode)
        break;
      int bin = std::min(count - 1, static_cast<int>(nits * count / limit));
      rows[k][bin] += signal->histogram[i] * 100.f / total;
      maximum = std::max(maximum, rows[k][bin]);
    }
  }
  maximum = std::min(100.f, 10 * std::ceil(maximum / 10));
  for (int i = 0; i <= 2; ++i)
    Grid(box, box.Y(i * .5f), std::to_string(int(maximum) * i / 2) + "%");
  const int steps = mini ? 2 : 4;
  for (int i = 0; i <= steps; ++i)
  {
    int x = box.X(float(i) / steps);
    Line(x, box.t, x, box.b, grid);
    LabelAt(x, box.b + 17, std::to_string(i * limit / steps) + (i == steps ? " nits" : ""), muted,
            i == 0       ? 0
            : i == steps ? XBFONT_RIGHT
                         : XBFONT_CENTER_X);
  }
  for (int i = 0; i < count; ++i)
  {
    const int x = box.X(float(i) / count), end = box.X(float(i + 1) / count);
    const float bar = rows[b ? 1 : 0][i];
    if (bar > 0)
      for (int j = x; j < end - 1; ++j)
        Line(j, box.b, j, box.Y(bar / maximum), b ? output : 0xff4192a2);
    if (a)
    {
      const int y = box.Y(rows[0][i] / maximum);
      const int previous = box.Y(rows[0][i ? i - 1 : 0] / maximum);
      for (int offset = 0; offset < 2; ++offset)
      {
        if (std::abs(y - previous) > end - x)
          Line(x + offset, previous, end + offset, y, input);
        else
          Line(x, previous + offset, end, y + offset, input);
      }
    }
  }
  const int ax = a ? box.X(a->peak / limit) : 0, bx = b ? box.X(b->peak / limit) : 0;
  auto mark = [&](const AnalyzerScope* scope, int x, Colour colour, bool first)
  {
    if (!scope || scope->peak < 0)
      return;
    const bool paired = a && b && std::abs(ax - bx) < (mini ? 113 : 190);
    const bool toLeft = paired ? (ax == bx ? first : x == std::min(ax, bx)) : x > box.X(.5f);
    const int pad = mini ? 68 : 100;
    const bool useLeft = toLeft ? x - box.l > pad : box.r - x < pad;
    const bool stack = paired && (std::abs(ax - bx) < 19 || std::min(ax, bx) - box.l <= pad ||
                                  box.r - std::max(ax, bx) <= pad);
    int y = box.t + 10 + ((stack && !first) ? 23 : 0);
    for (int j = 0; j < 2; ++j)
      Line(x + j, y + 9, x + j, box.b, colour, 6);
    for (int i = 0; i < 9; ++i)
      Line(x - 8 + i, y - 4 + i, x + 8 - i, y - 4 + i, colour);
    LabelAt(x + (useLeft ? -14 : 14), y,
            mini ? std::to_string(int(std::lround(scope->peak))) : Number(scope->peak), colour,
            useLeft ? XBFONT_RIGHT : 0);
  };
  mark(b, bx, output, false);
  mark(a, ax, input, true);
}

void Panel::History(const Box& box, const std::vector<AnalyzerPoint>& points, int limit, bool mini)
{
  if (!mini)
    for (int i = 1; i < 8; ++i)
      Line(box.l, box.Y(.125f * i), box.r, box.Y(.125f * i), 0xff1d262b);
  for (int i = 0; i <= 2; ++i)
    Grid(box, box.Y(.5f * i), std::to_string(limit * i / 2));
  for (int i = 0; i <= 5; ++i)
  {
    int x = box.X(i / 5.f);
    Line(x, box.t, x, box.b, grid);
    if (!mini || i == 0 || i == 5)
      LabelAt(x, box.b + 17, i == 5 ? Text(19030) : "−" + std::to_string(5 - i) + " s", muted,
              i == 5   ? XBFONT_RIGHT
              : i == 0 ? 0
                       : XBFONT_CENTER_X);
  }
  if (mini)
    LabelAt(box.X(.5f), box.b + 17, "−2.5 s", muted, XBFONT_CENTER_X);
  if (points.empty())
    return;
  for (int index = 1; index >= 0; --index)
  {
    Colour colour = index ? output : input;
    const AnalyzerPoint* last = nullptr;
    int x = 0, y = 0;
    for (const auto& p : points)
    {
      const double age = points.back().seconds - p.seconds;
      const float value = index ? p.outputPeak : p.measuredPeak;
      if (age > 5 || age < 0 || value < 0 || !std::isfinite(value))
      {
        last = nullptr;
        continue;
      }
      const int nextX = box.X(1.f - float(age) / 5.f), nextY = box.Y(value / limit);
      if (last && p.picture == last->picture + 1 && p.seconds - last->seconds < .25)
      {
        for (int offset = -1; offset <= 1; ++offset)
        {
          if (std::abs(nextY - y) > nextX - x)
            Line(x + offset, y, nextX + offset, nextY, colour);
          else
            Line(x, y + offset, nextX, nextY + offset, colour);
        }
      }
      Pixel(nextX, nextY, colour);
      x = nextX;
      y = nextY;
      last = &p;
    }
    if (last)
      for (int i = -3; i <= 3; ++i)
        for (int j = -3; j <= 3; ++j)
          if (i * i + j * j <= 10)
            Pixel(x + i, y + j, colour);
  }
}

// Vary intensity, never coverage. A translucent trace also changes the GUI
// plane's alpha over the movie on compositors using straight-alpha blending.
constexpr Colour TraceColour(Colour base, Colour trace, unsigned density)
{
  if (density > 430)
    return white;
  const unsigned weight = std::min(density, 255u);
  const auto component = [=](unsigned shift) {
    return ((((base >> shift) & 255) * (255 - weight) +
             ((trace >> shift) & 255) * weight + 127) / 255) << shift;
  };
  return 0xff000000 | component(16) | component(8) | component(0);
}

void Panel::Signal(const Box& box, const AnalyzerScope& scope, int channel, int limit, bool mini)
{
  const auto maxCode = EncodeStudioPq(limit);
  if (channel < 1)
  {
    Grid(box, box.t, std::to_string(limit));
    for (const int level : {0, 1, 10, 100, 1000})
    {
      if (level >= limit || (mini && level != 0 && level != (limit <= 200 ? 10 : 100)))
        continue;
      const int y = box.Y(float(EncodeStudioPq(level)) / maxCode);
      if (y - box.t >= 20)
        Grid(box, y, std::to_string(level));
    }
  }
  if (!mini && channel < 0)
    for (int i = 0; i <= 4; ++i)
    {
      const int x = box.X(i * .25f);
      Line(x, box.t, x, box.b, grid);
      LabelAt(x, box.b + 17, std::to_string(i * 25) + "%", muted,
              i == 0   ? 0
              : i == 4 ? XBFONT_RIGHT
                       : XBFONT_CENTER_X);
    }
  if (mini || channel >= 0)
    for (int i = 0; i <= 4; ++i)
      Line(box.X(i * .25f), box.t, box.X(i * .25f), box.b, grid);
  const unsigned columns = channel < 0 ? scope.Columns : scope.rgbWidth;
  if (!columns)
    return;
  const int stride = box.r - box.l + 1;
  exposure.assign(stride * (box.b - box.t + 1), 0);
  const auto shade =
      channel < 0 ? 0x49ff83u : std::array{0xff4444u, 0x40ff71u, 0x5577ffu}[channel];
  auto hit = [&](unsigned col, float code, unsigned count)
  {
    if (!count || code > maxCode)
      return;
    // A soft trace at each measured position. Density changes intensity only.
    const int x = box.X((col + .5f) / columns);
    const int y = box.Y(code / maxCode);
    const int radius = std::max(2, (box.r - box.l) / static_cast<int>(columns));
    for (int j = std::max(box.t, y - 2); j <= std::min(y + 2, box.b); ++j)
      for (int i = std::max(box.l, x - radius); i <= std::min(x + radius, box.r); ++i)
      {
        const int weight = (radius - std::abs(i - x)) * (3 - std::abs(j - y));
        const int density = weight * std::min(count, 5u) * 38 / radius;
        auto& sum = exposure[(j - box.t) * stride + i - box.l];
        sum = std::min(431, sum + density);
      }
  };
  if (channel < 0)
  {
    for (unsigned i = 0; i < scope.waveform.size(); ++i)
      if (scope.waveform[i])
        hit(i % columns, (i / columns) * 1024.f / scope.Levels, scope.waveform[i]);
  }
  else
    for (size_t i = 0; i < scope.pqRgb.size(); ++i)
      if (scope.pqRgb[i])
        hit(i % columns, ((scope.pqRgb[i] - 1) >> (10 * channel)) & 1023, 1);

  for (int y = box.t; y <= box.b; ++y)
    for (int x = box.l; x <= box.r; ++x)
    {
      const auto density = exposure[(y - box.t) * stride + x - box.l];
      if (!density)
        continue;
      auto& pixel = pixels[y * width + x];
      pixel = TraceColour(pixel ? pixel : 0xff101518, shade, density);
    }
}

struct CiePoint
{
  double x, y;
};

std::vector<Colour> MakeCieBackground(int size)
{
  // CIE 1931 2° locus, sampled from the same CIE 018:2019 table as Studio.
  static constexpr CiePoint locus[] = {
      {0.1741, 0.0050}, {0.1740, 0.0050}, {0.1738, 0.0049}, {0.1736, 0.0049}, {0.1733, 0.0048},
      {0.1730, 0.0048}, {0.1726, 0.0048}, {0.1721, 0.0048}, {0.1714, 0.0051}, {0.1703, 0.0058},
      {0.1689, 0.0069}, {0.1669, 0.0086}, {0.1644, 0.0109}, {0.1611, 0.0138}, {0.1566, 0.0177},
      {0.1510, 0.0227}, {0.1440, 0.0297}, {0.1355, 0.0399}, {0.1241, 0.0578}, {0.1096, 0.0868},
      {0.0913, 0.1327}, {0.0687, 0.2007}, {0.0454, 0.2950}, {0.0235, 0.4127}, {0.0082, 0.5384},
      {0.0039, 0.6548}, {0.0139, 0.7502}, {0.0389, 0.8120}, {0.0743, 0.8338}, {0.1142, 0.8262},
      {0.1547, 0.8059}, {0.1929, 0.7816}, {0.2296, 0.7543}, {0.2658, 0.7243}, {0.3016, 0.6923},
      {0.3374, 0.6588}, {0.3731, 0.6245}, {0.4087, 0.5896}, {0.4441, 0.5547}, {0.4788, 0.5202},
      {0.5125, 0.4866}, {0.5448, 0.4544}, {0.5752, 0.4242}, {0.6029, 0.3965}, {0.6270, 0.3725},
      {0.6482, 0.3514}, {0.6658, 0.3340}, {0.6801, 0.3197}, {0.6915, 0.3083}, {0.7006, 0.2993},
      {0.7079, 0.2920}, {0.7140, 0.2859}, {0.7190, 0.2809}, {0.7230, 0.2769}, {0.7260, 0.2740},
      {0.7283, 0.2717}, {0.7300, 0.2700}, {0.7311, 0.2689}, {0.7320, 0.2680}, {0.7327, 0.2673},
      {0.7334, 0.2666}, {0.7340, 0.2660}, {0.7344, 0.2656}, {0.7346, 0.2654}, {0.7347, 0.2653}};
  std::vector<Colour> result(size * (size + 1));
  for (int row = 0; row < size; ++row)
  {
    const double v = (row + .5) / size;
    int lo = size, hi = -1;
    CiePoint prev = locus[std::size(locus) - 1];
    for (auto p : locus)
    {
      if ((prev.y > v) != (p.y > v))
      {
        const int col = int((prev.x + (p.x - prev.x) * (v - prev.y) / (p.y - prev.y)) * size);
        lo = std::min(lo, col);
        hi = std::max(hi, col);
      }
      prev = p;
    }
    for (int col = lo; col <= hi; ++col)
    {
      double u = (col + .5) / size, w = 1 - u - v;
      const double r = 3.241 * u - 1.537 * v - .499 * w, g = -.969 * u + 1.876 * v + .042 * w,
                   b = .056 * u - .204 * v + 1.057 * w;
      double max = std::max({r, g, b, .001});
      auto channel = [&](double c)
      { return unsigned(18 + 200 * std::sqrt(std::max(0., c) / max)); };
      result[(size - row) * size + col] =
          0xff000000 | (channel(r) << 16) | (channel(g) << 8) | channel(b);
    }
  }
  return result;
}

void Panel::Gamut(int x, int y, int size, const AnalyzerScope& scope, bool mini)
{
  // The spectral locus is independent of the image and changes size only on a tab switch.
  if (cieBackground.size() != static_cast<size_t>(size * (size + 1)))
    cieBackground = MakeCieBackground(size);
  for (int row = 0; row <= size; ++row)
    std::copy_n(cieBackground.data() + row * size, size, pixels.data() + (y + row) * width + x);

  const auto X = [&](double v) { return x + int(v * size); };
  const auto Y = [&](double v) { return y + size - int(v * size); };
  const auto& m = scope.rgbToXyz;
  for (uint32_t pixel : scope.pqRgb)
  {
    if (pixel <= 1 || pixel > 0x40000000)
      continue;
    --pixel;
    float r = pq[pixel & 1023], g = pq[(pixel >> 10) & 1023], b = pq[pixel >> 20];
    auto dot = [&](int i) { return m[i] * r + m[i + 1] * g + m[i + 2] * b; };
    const float a = dot(0), d = dot(3), sum = a + d + dot(6);
    if (sum > 0 && a >= 0 && a <= sum && d >= 0 && d <= sum)
      Pixel(X(a / sum), Y(d / sum), 0xff122027);
  }
  // Stroke over the samples so a dense cloud cannot erase a gamut boundary.
  struct GamutGuide
  {
    CiePoint red, green, blue;
    const char* name;
    Colour colour;
    int dash, gap;
  };
  static constexpr GamutGuide guides[] = {
      {{.64, .33}, {.30, .60}, {.15, .06}, "BT.709", 0xffb7ffda, 1, 5},
      {{.68, .32}, {.265, .69}, {.15, .06}, "P3-D65", 0xffffe2bb, 7, 5},
      {{.708, .292}, {.170, .797}, {.131, .046}, "BT.2020", 0xffd5ecff, 0, 0}};
  const int lx = mini ? width - 169 : 274;
  const int ly = mini ? 144 : 127;
  const int spacing = mini ? 37 : 34;
  constexpr Colour rim = 0xff101517;
  int row = 0;
  for (const auto& guide : guides)
  {
    const auto edge = [&](CiePoint a, CiePoint b)
    {
      // Stroke perpendicular to the edge. Equal distances keep dashes uniform on all slopes.
      const double dx = (b.x - a.x) * size, dy = (a.y - b.y) * size;
      const bool steep = std::abs(dy) > std::abs(dx);
      const double len = std::hypot(dx, dy), span = std::max(std::abs(dx), std::abs(dy));
      const int period = guide.dash + guide.gap;
      for (int i = 0; i <= std::lround(span); ++i)
      {
        const double t = i / span;
        const double u = x + a.x * size + t * dx, v = y + (1 - a.y) * size + t * dy;
        for (int offset = -2; offset <= 2; ++offset)
        {
          const int px = std::lround(u) + (steep ? offset : 0);
          const int py = std::lround(v) + (steep ? 0 : offset);
          double dist = std::abs((px - u) * dy - (py - v) * dx) / len;
          if (period)
          {
            const double along = t * len + ((px - u) * dx + (py - v) * dy) / len;
            const double centre = std::abs(std::remainder(along, period));
            dist = std::hypot(dist, std::max(0., centre - guide.dash * .5));
          }
          if (dist >= 2.)
            continue;
          auto& pixel = pixels[py * width + px];
          const auto weight = [dist](double radius)
          { return unsigned(255 * std::clamp(radius + .5 - dist, 0., 1.)); };
          const auto base = TraceColour(pixel ? pixel : rim, rim, weight(1.48));
          pixel = TraceColour(base, guide.colour, weight(.78));
        }
      }
    };
    edge(guide.red, guide.green);
    edge(guide.green, guide.blue);
    edge(guide.blue, guide.red);
    const int pos = ly + spacing * row++;
    for (int i = 0; i < 38; ++i)
      if (!guide.dash || i % (guide.dash + guide.gap) <= guide.dash)
        for (int d : {0, 1})
          Pixel(lx + i, pos + d, guide.colour);
    LabelAt(lx + 48, pos, guide.name, white);
  }
  const int cx = X(.3127), cy = Y(.329);
  for (int d = -2; d <= 2; ++d)
  {
    Line(cx - 9, cy + d, cx + 9, cy + d, rim);
    Line(cx + d, cy - 9, cx + d, cy + 9, rim);
  }
  for (int d : {-1, 0, 1})
  {
    Line(cx - 8, cy + d, cx + 8, cy + d, white);
    Line(cx + d, cy - 8, cx + d, cy + 8, white);
  }
  if (!mini)
  {
    const int pos = ly + spacing * row;
    Line(lx + 11, pos, lx + 27, pos, white);
    Line(lx + 19, pos - 8, lx + 19, pos + 8, white);
    LabelAt(lx + 48, pos, "D65", white);
  }
}

#ifdef CB1_HAS_OMNIPHONY
// Keep the room in the renderer's ADM coordinates. The projection is fixed
// so moving objects cannot change the viewing angle or scale.
void Panel::Audio(const KODI::AUDIO::OMNIPHONY::Snapshot& scene,
                  const KODI::AUDIO::OMNIPHONY::History& history,
                  const KODI::AUDIO::OMNIPHONY::Signal& signal)
{
  using namespace KODI::AUDIO::OMNIPHONY;
  const bool big = rows != height;
  const Colour accent = CServiceBroker::GetGUI()->GetColorManager().GetColor("CB1Accent");
  std::fill(pixels.begin(), pixels.end(), 0);
  labels.clear();
  if (big)
  {
    heading.Update("Omniphony");
    const int x = 56;
    for (auto off : {-1, 0})
    {
      Line(x-15, 38+off, x, 30+off, accent);
      Line(x, 30+off, x+15, 38+off, accent);
      Line(x-15, 38+off, x, 46+off, accent);
      Line(x, 46+off, x+15, 38+off, accent);
      Line(x-15, 54+off, x, 62+off, accent);
      Line(x, 62+off, x+15, 54+off, accent);
      for (int dx : {-15, 0, 15})
        Line(x+dx+off, dx ? 38 : 46, x+dx+off, dx ? 54 : 62, accent);
    }
    Line(20, 91, width-20, 91, grid);
    Title(312, 46, Text(44802 + scene.active), muted);
    Title(width-40, 46, signal.output, accent, XBFONT_RIGHT);
    Title(width-66-TextWidth(signal.output, "CB1.InfoLead"), 46,
          signal.input.empty() ? "" : signal.input + "    ›", muted, XBFONT_RIGHT);
  }
  else
  {
    Header(Objects);
    Title(width-36, 27, Text(44816) + "   OK", white, XBFONT_RIGHT);
  }
  if (!scene.active)
  {
    Title(width/2, rows/2 + 20, Text(scene.reason.empty() ? 44817 : 44809), white, XBFONT_CENTER_X);
    LabelAt(width/2, rows/2 + 58, Text(44818), muted, XBFONT_CENTER_X);
    return;
  }
  const int head = big ? 135 : 79;
  const int base = big ? 352 : 241;
  const int objX = big ? 831 : 573;
  const int speakerX = big ? 1299 : 1005;
  const int bottom = big ? 601 : 266;
  const int upper = big ? 177 : 105;
  Line(objX-26, head-22, objX-26, bottom, grid);
  Line(speakerX-26, head-22, speakerX-26, big ? 376 : bottom, grid);
  Title(big ? 40 : 392, head, Text(44810));
  const auto objectsLabel = Text(scene.audible == 1 ? 44834 : 44811);
  if (big)
    Title(objX-60, head, std::to_string(scene.audible) + " " + objectsLabel, accent, XBFONT_RIGHT);
  else
  {
    LabelAt(392, 152, std::to_string(scene.audible), accent, 0, "CB1.AnalyzerTitle");
    LabelAt(392, 186, objectsLabel);
  }
  auto project = [=](float x,float y,float z) {
    const float u = .5f + .335f*x - .151f*y;
    const float v = .50f - .074f*x - .208f*y - .214f*z;
    return std::pair{int((big ? 66 : 42) + u*(big ? 660 : 308)),
                     int((big ? 164 : 58) + v*(big ? 438 : 207))};
  };
  auto segment = [&](Position a, Position b, Colour value, int dash = 0) {
    auto [x,y] = project(a.x,a.y,a.z);
    auto [u,v] = project(b.x,b.y,b.z);
    Line(x,y,u,v,value,dash);
  };
  auto dot = [&](int x, int y, int r, Colour value) {
    for (int i = -r; i <= r; ++i)
      for (int j = -r; j <= r; ++j)
        if (i*i+j*j <= r*r)
          Pixel(x+i,y+j,value);
  };
  for (int i = 0; i <= 12; ++i)
  {
    const float a = i / 6.f - 1.f;
    segment({a,-1,-1},{a,1,-1},0xff304453);
    segment({-1,a,-1},{1,a,-1},0xff304453);
  }
  for (float a : {-1.f,1.f})
    for (float b : {-1.f,1.f})
    {
      segment({a,b,-1},{a,b,1},0xff608297);
      segment({a,-1,b},{a,1,b},0xff608297);
      segment({-1,a,b},{1,a,b},0xff608297);
    }
  for (int n=0; n<=90; ++n)
  {
    const float z = .08f + n*.008f;
    segment({-.68f,1,z},{.68f,1,z}, n == 0 || n == 90 ? 0xff81a1ba : 0xff344d61);
  }
  for (int i=0; i< (scene.channels==6 ? 5 : 7); ++i)
  {
    const Position pos = std::array<Position,7>{{{-1,1,0},{1,1,0},{0,1,0},
        {-1,0,0},{1,0,0},{-1,-1,0},{1,-1,0}}}[i];
    auto [x,y] = project(pos.x,pos.y,pos.z);
    const int r = big ? 9 : 4;
    for (int n=-r;n<=r;n++)
      Line(x+n,y-r,x+n,y+r,n == -r || n == r ? 0xffaacde2 : 0xff43647e);
    Line(x-r,y-r,x+r,y-r,0xffa4cadc);
    dot(x,y+1,r/2,0xff182c39);
  }
  auto [hx,hy] = project(0,0,0);
  dot(hx,hy,big?10:5,accent);
  dot(hx,hy,big?8:4,white);
  std::vector<const OrenderObject*> objects;
  for (size_t i=0;i<scene.count;++i)
  {
    const auto& o = scene.objects[i];
    if (!Audible(o))
      continue;
    objects.push_back(&o);
    auto pos = Coordinates(o);
    for (float* f : {&pos.x,&pos.y,&pos.z})
      *f = std::clamp(*f,-1.f,1.f);
    auto [x,y] = project(pos.x,pos.y,pos.z);
    const auto c = colours[o.id % colours.size()];
    segment(pos,{pos.x,pos.y,-1},(c&0xffffff)|0x77000000,3);
    const int r = big ? (scene.audible>25?5:7) : (scene.audible>25?3:4);
    dot(x,y,r+3,(c&0xffffff)|0x44000000);
    dot(x,y,r,c);
    dot(x-1,y-1,big ? 2 : 1,white);
  }
  Title(objX,head,Text(44812));
  LabelAt(speakerX-46,head,"dBFS",muted,XBFONT_RIGHT);
  const auto value = [](float v){return v > .001f ? StringUtils::Format("{:.1f}",20.f*std::log10(v)) : std::string{"−∞"};};
  const auto bar = [](float v){return (60.f+Level(v))/60.f;};
  auto blend = [](float t) {
    if (t >= .995f)
      return 0xffff716cu;
    if (t >= .90f)
      return 0xffffc262u;
    const auto p = std::clamp(t,0.f,1.f);
    return 0xff000000u | (uint32_t(78+42*p) << 16) | (uint32_t(157+82*p) << 8) | uint32_t(230-65*p);
  };
  const int count = static_cast<int>(objects.size());
  const int columns = std::max(1,(count+9)/10);
  const int colWidth = (speakerX-46-objX)/columns;
  const int lines = std::max(8,(count+columns-1)/columns);
  if (!count)
    LabelAt(objX,(base+upper)/2,Text(scene.count ? 44819 : 44820));
  for (int i=0;i<count;i++)
  {
    const auto& o = *objects[i];
    const int x = objX + (i/lines)*colWidth;
    const int y = upper + (i%lines)*(base+11-upper)/(lines-1);
    const int length = colWidth - (columns == 1 ? 94 : columns>6 ? 12 : 28);
    const int start = x+(columns>6?8:20);
    const int end = start+std::max(3,length);
    dot(x+4,y,columns>6?2:4,colours[o.id%colours.size()]);
    const int pos = start+int((end-start)*bar(o.peak));
    for (int dy=-(big?4:3);dy<=(big?4:3);++dy)
      for(int dx=start;dx<end;dx++)
        Pixel(dx,y+dy,dx<pos?blend(float(dx-start)/(end-start)):0xff293a45);
    if (columns == 1)
      LabelAt(speakerX-46,y,value(o.peak),white,XBFONT_RIGHT);
  }
  Title(speakerX,head,Text(scene.active == BINAURAL ? 44821 : 44813));
  const int right = big ? width-40 : 1369;
  LabelAt(right,head,"dBFS",muted,XBFONT_RIGHT);
  const Box meters{speakerX+40,upper,right-8,base};
  for (int db : {0,-20,-40,-60})
    Grid(meters,meters.Y(1.f+db/60.f),std::to_string(db));
  for (unsigned i=0;i<scene.channels;++i)
  {
    const int x = meters.X((i+.5f)/scene.channels);
    const int radius = std::min(big?20:12,(meters.r-meters.l)/int(scene.channels)/3);
    const int at = meters.Y(bar(scene.levels[i]));
    for (int y=upper+1;y<base;++y)
      Line(x-radius,y,x+radius,y,y>=at?blend(float(base-y)/(base-upper)):0x662e4556);
    if (at < base)
      Line(x-radius,at,x+radius,at,white);
    LabelAt(x,base+16,channels.at(scene.labels[i]),muted,XBFONT_CENTER_X);
  }
  if (big)
    Line(objX,395,width-40,395,grid);
  else
    Line(1397,57,1397,bottom,grid);
  const int chartX = big ? objX : 1425;
  const int labelY = big ? 427 : head;
  const Box chart{chartX+43,big ? 463 : upper,width-40,big ? 576 : 219};
  Title(chartX,labelY,Text(44814));
  for (int db : {0,-20,-40,-60})
    Grid(chart,chart.Y(1.f+db/60.f),std::to_string(db));
  if (history.points.empty())
    return;
  const auto& latest = history.points.back();
  const int y = big ? labelY : 254;
  LabelAt(big?width-210:chartX,y,Text(44815)+" "+value(latest.peak)+" dBFS",accent,
          big ? XBFONT_RIGHT : 0);
  LabelAt(width-40,y,"RMS "+value(latest.rms)+" dBFS",input,XBFONT_RIGHT);
  for (int i=0;i<=5;++i)
    LabelAt(chart.X(i*.2f),chart.b+14,i==5?"0":std::to_string(i-5)+" s",muted,XBFONT_CENTER_X);
  auto prev = history.points.front();
  auto xAt = [&](unsigned t){return chart.X(1.f-float(latest.time-t)/5000.f);};
  for (const auto& p : history.points)
  {
    if (p.time-prev.time < 300)
    {
      Line(xAt(prev.time),chart.Y(bar(prev.peak)),xAt(p.time),chart.Y(bar(p.peak)),accent);
      Line(xAt(prev.time),chart.Y(bar(prev.rms)),xAt(p.time),chart.Y(bar(p.rms)),input);
    }
    prev = p;
  }
}
#endif

void Panel::Draw(Tab tab, const StudioVideoAnalyzer::Page& page, int limit, bool tvLed)
{
  std::fill(pixels.begin(), pixels.end(), 0);
  labels.clear();
  Header(tab);
  if (!page.scope || (!page.scope->input && !page.scope->output))
  {
    Title(width / 2, 165, Text(41782), muted, XBFONT_CENTER_X);
    return;
  }
  const auto* a = page.scope->input ? &*page.scope->input : nullptr;
  const auto* b = page.scope->output ? &*page.scope->output : nullptr;
  const auto& signal = b ? *b : *a;
  const bool pair = a && b;
  const auto legend = [&](int x, int y)
  {
    const auto& caption = Text(b ? 40879 : 41781);
    const char* font = tab == Overview ? "CB1.InfoLeadCompact" : "CB1.InfoLead";
    auto space = [&]()
    { return TextWidth(caption, font) + (pair ? TextWidth(Text(41654), font) + 52 : 0) + 30; };
    const int available = tab == Overview ? 411 - TextWidth(Text(41772), "CB1.InfoLead")
                          : tvLed && !b && tab == Luminance ? 183
                                                            : 349;
    if (space() > available)
      font = "CB1.InfoBodyCompact";
    if (pair && space() > available)
    {
      // Keep both translated names when their line samples do not fit.
      LabelAt(x - TextWidth(caption, font) - 16, y, Text(41654), input, XBFONT_RIGHT, font);
      LabelAt(x, y, caption, output, XBFONT_RIGHT, font);
      return;
    }
    if (pair)
    {
      const int pitch = tab == Overview ? TextWidth(caption, font) + 52
                                        : std::max(149, TextWidth(caption, font) + 45);
      Legend(x - pitch, y, Text(41654), input, font);
    }
    Legend(x, y, caption, b ? output : input, font);
  };
  if (tab == Overview)
  {
    for (int x : {463, 955, 1442})
      Line(x, 68, x, 259, grid);
    Title(24, 86, Text(41772));
    legend(447, 86);
    HistogramPlot({72, 115, 443, 234}, a, b, limit, true);
    Title(486, 86, Text(41773));
    const auto second = b ? Number(b->peak) + " nits" : "";
    if (a)
      Title(b ? 915 - TextWidth(second, "CB1.InfoLead") : 930, 86,
            Number(a->peak) + (b ? "" : " nits"), input, XBFONT_RIGHT);
    if (b)
      Title(935, 86, second, output, XBFONT_RIGHT);
    History({544, 115, 929, 234}, page.history, limit, true);
    Title(978, 86, Text(41774));
    LabelAt(1422, 86, Text(41780), white, XBFONT_RIGHT);
    Signal({1041, 115, 1421, 251}, signal, -1, limit, true);
    Title(1462, 86, Text(41776));
    LabelAt(1833, 86, "CIE 1931 xy", white, XBFONT_RIGHT);
    Gamut(1490, 73, 188, signal, true);
  }
  else if (tab == Histogram || tab == Luminance)
  {
    Line(467, 69, 467, 258, grid);
    if (tvLed && !b && tab == Luminance)
      Title(28, 92, Text(43865));
    else
      Title(28, 92, "nits");
    legend(443, 92);
    Line(27, 114, 444, 114, grid);
    if (tab == Histogram)
    {
      const std::array ranges{StringUtils::Format("< {}", signal.lowerNits),
                              StringUtils::Format("{}–{}", signal.lowerNits, signal.upperNits),
                              StringUtils::Format("> {}", signal.upperNits)};
      for (int i = 0; i < 3; ++i)
      {
        const int y = 143 + i * 43;
        Title(28, y, ranges[i]);
        const auto percent = [i](const AnalyzerScope* s)
        {
          if (!s)
            return std::string("—");
          const auto count = std::accumulate(s->bands.begin(), s->bands.end(), 0u);
          return count ? Number(100.f * s->bands[i] / count) + "%" : std::string("—");
        };
        if (pair)
          Title(294, y, percent(a), white, XBFONT_RIGHT);
        Title(443, y, percent(&signal), white, XBFONT_RIGHT);
        if (i < 2)
          Line(27, y + 21, 444, y + 21, grid);
      }
      HistogramPlot({546, 79, 1818, 232}, a, b, limit, false);
    }
    else
    {
      for (int i = 0; i < 2; ++i)
      {
        int y = 150 + i * 54;
        Title(28, y, Text(41777 + i));
        auto value = [i](const AnalyzerScope& s) { return Number(i ? s.mean : s.peak); };
        if (pair)
          Title(294, y, value(*a), white, XBFONT_RIGHT);
        Title(443, y, value(signal) + (pair ? "" : " nits"), white, XBFONT_RIGHT);
      }
      Line(27, 177, 444, 177, grid);
      History({553, 80, 1818, 232}, page.history, limit, false);
    }
  }
  else if (tab == Waveform)
  {
    Line(395, 69, 395, 258, grid);
    Title(28, 93, Text(41780) + "  ·  " + Text(b ? 40879 : 41781));
    Line(28, 117, 370, 117, grid);
    Title(28, 152, Text(41777));
    Title(28, 196, Text(41778));
    Title(370, 152, Number(signal.peak) + " nits", white, XBFONT_RIGHT);
    Title(370, 196, Number(signal.mean) + " nits", white, XBFONT_RIGHT);
    Signal({482, 78, 1818, 232}, signal, -1, limit, false);
  }
  else
  {
    Title(275, 92, "CIE 1931 xy");
    Gamut(69, 42, 211, signal, false);
    Line(458, 69, 458, 258, grid);
    for (int i = 0; i < 3; ++i)
    {
      const Box box{540 + i * 431, 80, 960 + i * 431, 232};
      Signal(box, signal, i, limit, false);
      LabelAt(box.X(.5f), 251, Text(std::array{13343, 13341, 762}[i]), white, XBFONT_CENTER_X);
      if (i)
        Line(box.l - 6, 80, box.l - 6, 232, grid);
    }
  }
}
} // namespace

struct CVideoAnalyzerPanel::View
{
  Panel panel;
  std::unique_ptr<CTexture> texture;
  AnalyzerKey key{};
  uint64_t sequence{};
  unsigned next{};
  Tab tab{Overview};
  bool expanded{};
#ifdef CB1_HAS_OMNIPHONY
  KODI::AUDIO::OMNIPHONY::History audioHistory;
  KODI::AUDIO::OMNIPHONY::Signal signal;
  unsigned signalRefresh{};
#endif
  int limit{100};
  bool dirty{true};
};

CVideoAnalyzerPanel::CVideoAnalyzerPanel() : m_view(std::make_unique<View>())
{
}
CVideoAnalyzerPanel::~CVideoAnalyzerPanel() = default;

void CVideoAnalyzerPanel::Move(int step)
{
  const int count = TabCount();
  m_view->tab = static_cast<Tab>((m_view->tab + count + step) % count);
  m_view->next = 0;
}

bool CVideoAnalyzerPanel::IsAudio() const
{
  return m_view->tab == Objects;
}

void CVideoAnalyzerPanel::Select(bool audio, bool expanded)
{
  auto& v = *m_view;
  v.tab = audio ? Objects : Overview;
  v.next = 0;
  if (expanded != v.expanded)
  {
    v.expanded = expanded;
    v.texture.reset();
    v.panel.Resize(expanded ? 634 : height);
  }
}

bool CVideoAnalyzerPanel::Update(unsigned int time)
{
  auto& v = *m_view;
  if (time < v.next)
    return false;
#ifdef CB1_HAS_OMNIPHONY
  if (IsAudio())
  {
    using namespace KODI::AUDIO::OMNIPHONY;
    const auto scene = Read(true);
    if (!v.next || time >= v.signalRefresh || v.audioHistory.generation != scene.generation)
    {
      v.signal = GetSignal(scene.serial);
      v.signalRefresh = time + 500;
    }
    v.audioHistory.Update(scene, time);
    v.next = time + 50;
    v.panel.Audio(scene, v.audioHistory, v.signal);
    v.dirty = true;
    return true;
  }
#endif
  auto& cache = CServiceBroker::GetDataCacheCore();
  const auto data = cache.GetVideoProcessingInfo();
  const auto& f = data.output;
  const AnalyzerKey key{cache.GetVideoProcessingGeneration(), f.stream, f.selectionRevision,
                        f.toneCurveId, f.toneCurveRevision};
  const auto page = VideoAnalyzer().Read(0, StudioVideoAnalyzer::Clock::now(), key);
  const bool same = key == v.key && v.sequence == page.sequence && v.next;
  v.next = time + 100;
  if (same)
    return false;
  if (key != v.key)
    v.limit = 100;
  v.key = key;
  v.sequence = page.sequence;
  if (page.scope)
    for (const auto* signal : {&page.scope->input, &page.scope->output})
      if (*signal && (*signal)->peak > v.limit)
      {
        constexpr std::array ranges{100, 200, 400, 1000, 2000, 4000, 10000};
        const auto it = std::lower_bound(ranges.begin(), ranges.end(), (*signal)->peak);
        v.limit = it == ranges.end() ? ranges.back() : *it;
      }
  v.panel.Draw(v.tab, page, v.limit, (f.flags & CDVPlaybackInfo::HDMI) && !f.lldv);
  v.dirty = true;
  return true;
}

void CVideoAnalyzerPanel::Render()
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  if (gfx.GetRenderOrder() == RENDER_ORDER_FRONT_TO_BACK)
    return;
  auto& v = *m_view;
  const int rows = v.panel.rows;
  const int origin = top + height - rows;
  if (!v.texture)
    v.texture = CTexture::CreateTexture(width, rows, XB_FMT_A8R8G8B8);
  if (!v.texture)
    return;
  const auto rect = gfx.GenerateAABB(CRect(left, origin, left + width, top + height));
  if (v.dirty)
  {
    // At 2x, bilinear filtering mixes single-pixel guides with transparent texels.
    const bool enlarged = rect.Width() >= width && rect.Height() >= rows;
    v.texture->SetScalingMethod(enlarged ? TEXTURE_SCALING::NEAREST : TEXTURE_SCALING::LINEAR);
    v.texture->Update(width, rows, width * 4, XB_FMT_A8R8G8B8,
                      reinterpret_cast<const unsigned char*>(v.panel.pixels.data()), false);
    v.dirty = false;
  }
  CGUITexture::DrawQuad(rect, gfx.MergeAlpha(0xffffffff), v.texture.get(), nullptr, -1.f);
  // The default font clip uses physical pixels, but labels use the panel's GUI coordinates.
  if (!gfx.SetClipRegion(left, origin, width, rows))
    return;
  v.panel.heading.Render(left + headingX, origin + (v.expanded ? 46 : 27), 0.0f, white, 0, XBFONT_CENTER_Y, 0);
  for (const auto& label : v.panel.labels)
    if (auto* font = g_fontManager.GetFont(label.font))
      CGUITextLayout::DrawText(font, label.x, label.y, label.colour, 0, label.value, label.align);
  gfx.RestoreClipRegion();
}
