/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "VideoAnalyzerPanel.h"
#include "OmniphonyScope.h"

#include "LangInfo.h"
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
constexpr int headingX = 83, expandedHeadingX = 91;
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

const std::string& ActiveObjects(int count)
{
  const auto language = g_langInfo.GetLocale().GetLanguageCode();
  if (count == 1 || (language == "ru" && count % 10 == 1 && count % 100 != 11))
    return Text(44834);
  if ((language == "pl" || language == "ru") && count % 10 >= 2 && count % 10 <= 4 &&
      (count % 100 < 12 || count % 100 > 14))
    return Text(44843);
  return Text(44811);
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
             const KODI::AUDIO::OMNIPHONY::Signal& signal,
             int audioView);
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

  void Legend(int x, int y, const std::string& caption, Colour colour, const char* font,
              Colour textColour = 0)
  {
    const int end = x - TextWidth(caption, font) - 9;
    for (int j = -1; j <= 1; ++j)
      Line(end - 21, y + j, end, y + j, colour);
    LabelAt(x, y, caption, textColour ? textColour : colour, XBFONT_RIGHT, font);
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
using KODI::AUDIO::OMNIPHONY::Position;

Colour Mix(Colour a, Colour b, float fraction)
{
  const auto t = static_cast<unsigned>(std::clamp(fraction, 0.f, 1.f) * 256);
  const auto blend = [=](Colour mask)
  {
    return (((a & mask) * (256 - t) + (b & mask) * t) >> 8) & mask;
  };
  return 0xff000000 | blend(0xff00ff) | blend(0xff00);
}

struct Room
{
  Panel& panel;
  const bool big;
  const int shift;
  const Colour accent;

  const KODI::AUDIO::OMNIPHONY::SceneLayout& geometry;
  const float halfX = geometry.width / 2, halfY = geometry.depth / 2, ceilingZ = geometry.height;
  const float fit = std::min({2.9f / halfX, 3.3f / halfY, 2.95f / ceilingZ});

  Position Project(float x, float y, float z) const
  {
    constexpr float yaw = -22.f * std::numbers::pi_v<float> / 180.f;
    constexpr float pitch = 24.f * std::numbers::pi_v<float> / 180.f;
    x *= fit;
    y *= fit;
    const float u = std::cos(yaw) * x + std::sin(yaw) * y;
    const float v = std::cos(yaw) * y - std::sin(yaw) * x;
    z = (z - ceilingZ / 2) * fit;
    const float depth = std::cos(pitch) * v - std::sin(pitch) * z;
    const float scale = (big ? 69.12f : 32.25f) / (1 + depth / 18);
    return {(big ? 372.f - shift : 188.f) + scale * u,
            (big ? 345.f : 143.f) - scale * (std::sin(pitch) * v + std::cos(pitch) * z), depth};
  }

  Position Object(Position p, bool floor = false) const
  {
    // ADM zero elevation is ear height, with floor and ceiling at -1 and +1.
    const float z = std::clamp(p.z, -1.f, 1.f);
    return Project(halfX * std::clamp(p.x, -1.f, 1.f), halfY * std::clamp(p.y, -1.f, 1.f),
                   floor ? 0.f : 1.12f + z * (z > 0 ? ceilingZ - 1.12f : 1.12f));
  }

  void Paint(int x, int y, Colour c, float opacity) const
  {
    if (static_cast<unsigned>(x) >= width || static_cast<unsigned>(y) >= unsigned(panel.rows))
      return;
    auto& pixel = panel.pixels[y * width + x];
    const unsigned alpha = std::clamp(int(255 * opacity), 0, 255);
    if (!alpha)
      return;
    const unsigned coverage = alpha + (pixel >> 24) * (255 - alpha) / 255;
    pixel = (coverage << 24) | (Mix(pixel, c, float(alpha) / coverage) & 0x00ffffff);
  }

  void Stroke(Position a, Position b, Colour c, float opacity, int dash = 0) const
  {
    const float dx = b.x - a.x, dy = b.y - a.y;
    const int steps = std::max(1, int(std::round(std::max(std::abs(dx), std::abs(dy)))));
    for (int i = 0; i <= steps; ++i)
    {
      if (dash && i % (2 * dash + 1) >= dash)
        continue;
      const float t = float(i) / steps;
      const float x = a.x + dx * t, y = a.y + dy * t;
      if (std::abs(dx) > std::abs(dy))
      {
        Paint(int(x + .5f), int(y), c, opacity * (1 - (y - int(y))));
        Paint(int(x + .5f), int(y) + 1, c, opacity * (y - int(y)));
      }
      else
      {
        Paint(int(x), int(y + .5f), c, opacity * (1 - (x - int(x))));
        Paint(int(x) + 1, int(y + .5f), c, opacity * (x - int(x)));
      }
    }
  }

  template<size_t N = 4>
  void Face(const std::array<Position, N>& corners, Colour fill, Colour edge, float opacity,
            Colour fade = 0) const
  {
    float topY = corners[0].y, bottomY = topY;
    for (const auto& p : corners)
    {
      topY = std::min(topY, p.y);
      bottomY = std::max(bottomY, p.y);
    }
    for (int y = int(std::ceil(topY)); y < bottomY; ++y)
    {
      float leftX = width, rightX = 0;
      auto a = corners.back();
      for (auto b : corners)
      {
        if ((a.y > y) != (b.y > y))
        {
          const float x = a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y);
          leftX = std::min(leftX, x);
          rightX = std::max(rightX, x);
        }
        a = b;
      }
      for (int x = int(std::ceil(leftX)); x <= rightX; ++x)
      {
        if (fade)
          Paint(x, y, Mix(fill, fade, (x - leftX) / std::max(1.f, rightX - leftX)), opacity);
        else
          panel.Pixel(x, y, (fill & 0xffffff) | (unsigned(opacity * 255) << 24));
      }
    }
    if (edge)
      for (size_t i = 0; i < N; ++i)
        Stroke(corners[i], corners[(i + 1) % N], edge, opacity < 1.f ? .54f : .85f);
  }

  void Dot(Position p, float radius, Colour c, float opacity = 1.f, bool glow = false) const
  {
    const int first = std::max(glow ? (big ? 162 : 56) : 0, int(p.y - radius));
    for (int y = first; y <= p.y + radius + .5f; ++y)
      for (int x = int(p.x - radius); x <= p.x + radius + .5f; ++x)
      {
        const float dx = x - p.x, dy = y - p.y;
        const float distance = std::sqrt(dx * dx + dy * dy);
        const float coverage =
            glow ? 1 - distance / radius : std::min(1.f, radius + .5f - distance);
        if (coverage > 0)
          Paint(x, y, c, opacity * coverage);
      }
  }

  void Ball(Position p, float radius, Colour c) const
  {
    Dot(p, radius * 3.7f, c, .32f, true);
    Dot(p, radius + .38f, c);
    Dot(p, radius - .54f, Mix(c, 0xff091425, .38f));
    Dot(p, radius - .54f, c, 1.f, true);
    Dot({p.x - radius * .35f, p.y - radius * .34f, p.z}, radius * .55f, white, 1.f, true);
  }

  auto Corners(float z) const
  {
    return std::array{Project(-halfX, halfY, z), Project(halfX, halfY, z),
                      Project(halfX, -halfY, z), Project(-halfX, -halfY, z)};
  }

  void DrawRoom() const
  {
    const auto floor = Corners(0), ceiling = Corners(ceilingZ);
    for (int i = 0; i < 2; ++i)
      Face({floor[i], floor[i + 1], ceiling[i + 1], ceiling[i]}, 0x528ab0, 0x7caccc, .1f);
    Face(floor, 0x47799c, 0x7db8d4, .19f);
    for (int i = 1; i < 12; ++i)
    {
      const float x = halfX * (i / 6.f - 1), y = halfY * (i / 6.f - 1);
      const float opacity = i == 6 ? .36f : .14f;
      Stroke(Project(x, -halfY, 0), Project(x, halfY, 0), 0x98c2e3, opacity);
      Stroke(Project(-halfX, y, 0), Project(halfX, y, 0), 0x98c2e3, opacity);
    }
    for (float r : {.42f, 1.f, 2.f})
    {
      if (r > std::min(halfX,halfY)) continue;
      auto a = Project(r, 0, 0);
      for (int i = 1; i <= 96; ++i)
      {
        const float angle = i * std::numbers::pi_v<float> / 48;
        auto b = Project(r * std::cos(angle), r * std::sin(angle), 0);
        if (r < 1 || i % 2)
          Stroke(a, b, r < 1 ? accent : 0xb3d5fc, r < 1 ? .51f : .36f);
        a = b;
      }
    }
    Stroke(floor[1], ceiling[1], 0x94cbe5, .28f);
    const float w = std::min(1.65f,halfX*.8f), y = halfY-.025f, top = std::min(2.43f, ceilingZ - .1f);
    Face({Project(-w, y, .95f), Project(w, y, .95f),
          Project(w, y, top), Project(-w, y, top)},
         0xb9def9, 0xabd5f3, .32f, 0x305477);
  }

  void Listener(Position center, const KODI::AUDIO::OMNIPHONY::Snapshot& scene) const
  {
    using namespace KODI::AUDIO::OMNIPHONY;
    const bool headphones = scene.active == BINAURAL;
    const auto [right, front, up] = ListenerOrientation(scene.head);
    const auto head = [&](float x, float y, float z)
    {
      return Project(x * right.x + y * front.x + z * up.x,
                     x * right.y + y * front.y + z * up.y,
                     1.12f + x * right.z + y * front.z + z * up.z);
    };
    const float scale = big ? 1.f : .48f;
    const auto at = [&](float x, float y)
    {
      return Position{center.x + x * scale, center.y + y * scale, center.z};
    };
    constexpr Colour mint = 0x7decda, pale = 0xc6deef, ink = 0x102036;
    Stroke(Project(0, 0, 0), center, accent, .48f, 2);
    if (scene.headTracked)
    {
      const auto aim = head(0, 1, 0);
      const float dx = aim.x - center.x, dy = aim.y - center.y;
      const float length = std::hypot(dx, dy);
      if (length > .01f)
      {
        const auto tip = [&](float offset, float along)
        {
          return at((along * dx - offset * dy) / length, (along * dy + offset * dx) / length);
        };
        // Keep the cue clear of the head even at grazing angles.
        const float reach = std::clamp(length / scale, 37.f, 52.f);
        Face(std::array{center, tip(-6, reach - 4), tip(6, reach - 4)}, mint, 0, .23f);
        Face({tip(-6, reach - 4), tip(0, reach + 6), tip(6, reach - 4), tip(0, reach - 2)},
             mint, mint, 1);
      }
    }

    // Shoulders remain aligned with the screen, independent of the headset.
    Face(std::array{at(-6, 5), at(6, 5), at(6, 13), at(17, 15), at(23, 18), at(26, 22),
                    at(25, 26), at(18, 29), at(5, 32), at(-12, 33), at(-23, 32),
                    at(-27, 29), at(-25, 24), at(-19, 20), at(-6, 16)}, pale, ink, 1);
    Face({at(-6, 7), at(6, 7), at(6, 12), at(-6, 15)}, 0x88abc9, 0, 1);

    const auto ear = [&](float side)
    {
      if (!headphones)
        return;
      const auto p = head(side * .20f, 0, 0);
      const auto pad = [&](float radius, Colour colour)
      {
        for (int i = -3; i <= 3; ++i)
          Dot({p.x, p.y + i * scale, p.z}, radius, colour);
      };
      pad(5 * scale, ink);
      pad(4 * scale, mint);
    };
    const float near = head(.20f, 0, 0).z < center.z ? 1.f : -1.f;
    ear(-near);
    Dot(at(0, -6), 15 * scale, ink);
    Dot(at(0, -6), 14 * scale, 0x507493);
    Face(std::array{at(-13, -5), at(-8, -8), at(1, -9), at(9, -8), at(14, -5),
                    at(12, 2), at(7, 8), at(-6, 8), at(-12, 4)}, 0x344e67, 0, 1);
    if (headphones)
    {
      // Draw only the visible side of the band into the existing panel texture.
      std::array<Position, 45> band;
      size_t count = 0;
      for (size_t i = 0; i < band.size(); ++i)
      {
        const float angle = i * std::numbers::pi_v<float> / (band.size() - 1);
        const auto p = head(near * .22f * std::cos(angle), 0, .34f * std::sin(angle));
        if (p.z < center.z || p.y < center.y - 17 * scale)
        {
          band[count++] = p;
          Dot(p, 2.8f * scale, ink);
        }
      }
      for (size_t i = 0; i < count; ++i)
        Dot(band[i], 1.5f * scale, pale);
    }
    ear(near);
  }

  void PlanListener(Position center, const KODI::AUDIO::OMNIPHONY::Snapshot& scene) const
  {
    constexpr float scale = 1.f;
    const auto at = [=](float x, float y) {
      return Position{center.x + scale * x, center.y + scale * y, center.z};
    };
    Dot(center, 49 * scale, accent, .34f);
    Dot(center, 49 * scale - 1.3f, 0x0d1d32);

    // Mirror one side of the Studio listener around the viewing axis.
    const auto outline = [&](Position a, Position b)
    {
      const int steps = std::max(1, int(std::ceil(std::hypot(b.x - a.x, b.y - a.y))));
      for (int i = 0; i <= steps; ++i)
      {
        const float t = float(i) / steps;
        Dot({a.x + t * (b.x - a.x), a.y + t * (b.y - a.y), 0},
            std::max(.6f, scale), accent);
      }
    };
    const auto shape = [&]<size_t N>(const std::array<Position, N>& points, Colour fill)
    {
      std::array<Position, 2 * N> path;
      for (size_t i = 0; i < points.size(); ++i)
      {
        path[i] = at(points[i].x, points[i].y);
        path[path.size() - i - 1] = at(-points[i].x, points[i].y);
      }
      Face(path, fill, 0, 1.f);
      for (size_t i = 0; i < path.size(); ++i)
        outline(path[i], path[(i + 1) % path.size()]);
    };
    constexpr std::array<Position, 8> shoulders{{
        {0, 9, 0}, {13, 9, 0}, {21, 11, 0}, {28, 14, 0},
        {31, 17, 0}, {32, 22, 0}, {29, 25, 0}, {11, 29, 0}}};
    constexpr std::array<Position, 10> head{{
        {0, -23, 0}, {7, -22, 0}, {12, -18, 0}, {14, -12, 0}, {15, -5, 0},
        {14, 2, 0}, {11, 7, 0}, {7, 11, 0}, {3, 13, 0}, {0, 13, 0}}};
    shape(shoulders, 0x213954);
    shape(head, 0x264362);
    if (scene.headTracked)
    {
      const auto front = KODI::AUDIO::OMNIPHONY::ListenerOrientation(scene.head).front;
      const float yaw = std::atan2(front.x, front.y);
      const float x = std::sin(yaw), y = -std::cos(yaw);
      for (int side : {-1, 1})
        outline(at(39 * x, 39 * y), at(33 * x + 6 * side * y, 33 * y - 6 * side * x));
    }
    for (int side : {-1, 1})
    {
      outline(at(19 * side, -7), at(20 * side, -3));
      outline(at(20 * side, -3), at(18 * side, 2));
      if (scene.active == KODI::AUDIO::OMNIPHONY::BINAURAL)
      {
        outline(at(0, -29), at(12 * side, -27));
        outline(at(12 * side, -27), at(21 * side, -19));
        outline(at(21 * side, -19), at(24 * side, -6));
        Dot(at(23 * side, -2), 5 * scale, accent);
      }
    }
  }

  // Cabinet anchors for each labelled bus, including the non-spatial LFE.
  using Model = KODI::AUDIO::OMNIPHONY::CabinetModel;
  struct Speaker
  {
    uint8_t label;
    Model model;
    bool overhead;
    int x, y;
    Position anchor;
    bool Tower() const { return model == Model::Tower; }
  };
  Speaker At(size_t i) const
  {
    const auto& s = geometry.speakers[i];
    float z = s.z;
    if (!s.Overhead() && s.model == Model::Tower)
      z = std::max(.62f, z - .5f);
    return {s.label, s.model, s.Overhead(), int(243 * s.x / halfX), int(-156 * s.y / halfY),
            {s.x, s.y, z}};
  }

  void Cabinet(const Speaker& box) const
  {
    const auto& speaker = box.anchor;
    const bool sub = box.model == Model::Subwoofer, tower = box.Tower();
    const bool centre = box.model == Model::Horizontal, small = box.model == Model::Satellite;
    const float s = tower ? .156f : centre ? .388f : sub ? .197f : small ? .085f : .124f;
    const float h = tower ? .56f : centre ? .145f : sub ? .235f : small ? .104f : .20f;
    const float depth = tower ? .167f : centre ? .147f : sub ? .18f : s;
    const float angle = std::atan2(-speaker.x,-speaker.y);
    const float sn = std::sin(angle), cs = std::cos(angle);
    const float pitch = small || box.overhead
        ? std::atan2(geometry.EAR - speaker.z, std::hypot(speaker.x, speaker.y)) : 0.f;
    const float cp = std::cos(pitch), sp = std::sin(pitch);
    const float extent = cp * h + std::abs(sp) * depth;
    const float mid = std::clamp(speaker.z, extent, ceilingZ - extent);
    const auto vertex = [&](float a, float b, float z)
    {
      b *= depth / s;
      const float forward = b * cp - z * sp;
      return Project(speaker.x + a * cs + forward * sn, speaker.y - a * sn + forward * cs,
                     mid + b * sp + z * cp);
    };
    const auto center = vertex(0, 0, 0);
    Stroke(Project(speaker.x, speaker.y, box.overhead ? ceilingZ : 0), center, 0x8bbde9, .3f, 2);
    constexpr Colour edge = 0x93bedb;
    Dot(center, (big ? 20.f : 12.f) * (sub ? 1.25f : 1.f), edge, .14f, true);
    const std::array v{vertex(-s, -s, -h), vertex(-s, s, -h), vertex(s, s, -h),
                       vertex(s, -s, -h), vertex(-s, -s, h), vertex(-s, s, h),
                       vertex(s, s, h), vertex(s, -s, h)};
    constexpr std::array<Colour, 4> walls{0x2a4a60, 0x365977, 0x35536a, 0x294359};
    for (int i = 0; i < 4; ++i)
    {
      const int j = (i + 1) % 4;
      if ((v[j].x - v[i].x) * (v[i + 4].y - v[i].y) <= (v[j].y - v[i].y) * (v[i + 4].x - v[i].x))
        continue;
      Face({v[i], v[j], v[j + 4], v[i + 4]}, walls[i], edge, 1);
      if (i != 1)
        continue;
      for (int k = 0; k < (sub || small ? 1 : tower || centre ? 3 : 2); ++k)
      {
        const float r = centre ? (k==1 ? .036f : .084f) : tower ? (k==2 ? .041f : .092f)
                                                        : s * (k ? .24f : .63f);
        const float z = centre || sub || small ? 0.f : tower ? -.31f+k*.33f : k ? .10f : -.05f;
        std::array<Position, 16> cone;
        for (size_t n = 0; n < cone.size(); ++n)
        {
          const float angle = n * std::numbers::pi_v<float> / 8;
          cone[n] = vertex((centre ? (k-1)*.235f : 0.f) + r * std::cos(angle), s, z + r * std::sin(angle));
        }
        Face(cone, 0x0a1a2c, edge, 1);
      }
    }
    const int cap = (v[5].x - v[4].x) * (v[7].y - v[4].y) >
                    (v[5].y - v[4].y) * (v[7].x - v[4].x) ? 4 : 0;
    Face({v[cap], v[cap + 1], v[cap + 2], v[cap + 3]}, edge, edge, 1);
  }

  void PlanSpeaker(Position p, const Speaker& box, float level) const
  {
    const bool centre = box.model == Model::Horizontal;
    const bool sub = box.model == Model::Subwoofer, small = box.model == Model::Satellite;
    const int w = centre ? 30 : sub ? 15 : box.Tower() ? 12 : small ? 8 : 11;
    const int h = centre ? 11 : box.Tower() ? 28 : small ? 9 : 15;
    const Colour edge = Mix(0xbbd9f6, 0x80ebd7, level);
    const Colour fill = Mix(0x0e2038, 0x103339, level);
    if (level > 0)
      Dot(p, 46, edge, .24f * level, true);
    for (int y = -h; y <= h; ++y)
    {
      const int dy = std::max(0, std::abs(y) - h + 5);
      const int outer = w - 5 + std::lround(std::sqrt(25 - dy * dy));
      panel.Line(p.x - outer, p.y + y, p.x + outer, p.y + y, edge);
      if (dy <= 3)
      {
        const int inner = w - 5 + std::lround(std::sqrt(9 - dy * dy));
        panel.Line(p.x - inner, p.y + y, p.x + inner, p.y + y, fill);
      }
    }
    const auto cone = [&](float x, float y, float radius)
    {
      const Position center{p.x + x, p.y + y, 0};
      Dot(center, radius, edge);
      if (radius > 3)
        Dot(center, radius - 1.8f, fill);
    };
    if (sub || small)
      cone(0, 0, small ? 5.f : 9.5f);
    else if (centre)
    {
      cone(-17, 0, 6.4f);
      cone(0, 0, 2.2f);
      cone(17, 0, 6.4f);
    }
    else if (box.Tower())
    {
      cone(0, -17, 2.2f);
      cone(0, -2.5f, 7);
      cone(0, 14, 7);
    }
    else
    {
      cone(0, -7, 2.2f);
      cone(0, 5, 6.2f);
    }
    const int side = box.label == 1 || (box.label != 0 && box.x < 0) ? -1 : 1;
    panel.LabelAt(p.x + side * (w + 14), p.y, KODI::AUDIO::OMNIPHONY::channels[box.label],
                  white, side < 0 ? XBFONT_RIGHT : 0, "CB1.InfoCaption");
  }

  void Layout(const KODI::AUDIO::OMNIPHONY::Snapshot& scene, float center) const
  {
    using namespace KODI::AUDIO::OMNIPHONY;
    const auto at = [center](float x, float y) { return Position{center + x, 388 + y, 0}; };
    const auto ellipse = [&](float rx, float ry, float opacity, bool dashed)
    {
      Position last = at(rx, 0);
      for (int i = 1; i <= 192; ++i)
      {
        const float angle = i * std::numbers::pi_v<float> / 96;
        const auto next = at(rx * std::cos(angle), ry * std::sin(angle));
        if (!dashed || i % 2)
          Stroke(last, next, 0x98c2e3, opacity);
        last = next;
      }
    };
    ellipse(248, 154, .36f, false);
    ellipse(164, 105, .33f, true);
    ellipse(86, 57, .25f, false);
    Stroke(at(-301, 0), at(301, 0), 0x98c2e3, .45f, 3);
    Stroke(at(0, -180), at(0, 185), 0x98c2e3, .45f, 3);
    for (int i = 0; i < 3; ++i)
      Stroke(at(-96, -205 + i), at(96, -205 + i), muted, .9f);
    const bool ears = scene.active == BINAURAL && !scene.room;
    // The headphone meters are stereo, not per-virtual-speaker measurements.
    const bool virtualBus = scene.active == BINAURAL && scene.room;
    const auto end = scene.labels.begin() + scene.channels;
    for (size_t i=0; i<geometry.speakers.size(); ++i)
    {
      const auto speaker = At(i);
      const auto found = std::find(scene.labels.begin(), end, speaker.label);
      if ((ears && speaker.label > 1) || (!virtualBus && found == end))
        continue;
      const float level = virtualBus ? 0.f :
          1.f + Level(scene.levels[found - scene.labels.begin()]) / 60.f;
      const auto p = ears ? at(speaker.label == 0 ? -164 : 164, 0) : at(speaker.x, speaker.y);
      if (speaker.label != 3)
        Stroke(at(0, 0), p, accent, .18f + .38f * level, 4);
      if (ears)
      {
        Dot(p, 26, accent, .3f + .6f * level);
        Dot(p, 24, 0x112235);
        panel.LabelAt(p.x, p.y, Text(44837 + speaker.label), white, XBFONT_CENTER_X, "CB1.InfoCaption");
      }
      else
        PlanSpeaker(p, speaker, level);
    }
    PlanListener(at(0, 0), scene);
  }

  void Draw(const KODI::AUDIO::OMNIPHONY::Snapshot& scene,
            const KODI::AUDIO::OMNIPHONY::History& history) const
  {
    using namespace KODI::AUDIO::OMNIPHONY;
    DrawRoom();

    struct Actor
    {
      Position point;
      enum { HEAD, SPEAKER, OBJECT } kind;
      size_t index;
    };
    std::array<Actor, 1 + SceneLayout::MAX_CHANNELS + std::tuple_size_v<decltype(scene.objects)>> actors;
    auto last = actors.begin();
    *last++ = {Project(0, 0, 1.12f), Actor::HEAD, 0};
    const auto end = scene.labels.begin() + scene.channels;
    for (size_t i = 0; i < geometry.speakers.size(); ++i)
    {
      // The binaural renderer uses the 7.1 layout before the stereo output stage.
      // Direct HRTF rendering skips that stage entirely.
      if (scene.active == BINAURAL ? !scene.room :
          std::find(scene.labels.begin(), end, geometry.speakers[i].label) == end)
        continue;
      const auto p = At(i).anchor;
      *last++ = {Project(p.x, p.y, p.z), Actor::SPEAKER, i};
    }
    for (size_t i = 0; i < scene.count; ++i)
    {
      const auto& o = scene.objects[i];
      if (!Audible(o))
        continue;
      const auto pos = Coordinates(o);
      const auto point = Object(pos), foot = Object(pos, true);
      const Colour c = colours[o.id % colours.size()];
      Stroke(foot, point, c, .5f, 3);
      Dot(foot, 1.5f, c, .7f);
      const auto& trail = history.trails[i];
      for (size_t j = 0; j < trail.size; ++j)
      {
        const auto a = Object(trail.path[j]);
        const auto b = j + 1 == trail.size ? point : Object(trail.path[j + 1]);
        const auto dx = b.x - a.x, dy = b.y - a.y;
        if (dx * dx + dy * dy < .25f)
          continue;
        const float strength = float(j + 1) / trail.size;
        const Position edge = std::abs(dx) > std::abs(dy) ? Position{0, 1, 0} : Position{1, 0, 0};
        for (int k = big ? -2 : -1; k <= (big ? 2 : 1); ++k)
        {
          const float alpha = k == 0 ? .98f : std::abs(k) == 1 ? .45f : .14f;
          Stroke({a.x + k * edge.x, a.y + k * edge.y, 0},
                 {b.x + k * edge.x, b.y + k * edge.y, 0}, c, strength * alpha);
        }
      }
      *last++ = {point, Actor::OBJECT, i};
    }
    std::sort(actors.begin(), last,
              [](const Actor& a, const Actor& b) { return a.point.z > b.point.z; });
    for (auto it = actors.begin(); it != last; ++it)
    {
      if (it->kind == Actor::HEAD)
        Listener(it->point, scene);
      else if (it->kind == Actor::SPEAKER)
        Cabinet(At(it->index));
      else
      {
        const auto& o = scene.objects[it->index];
        const float radius = big ? std::max(5.1f, 10.1f + .115f * Level(o.peak))
                                 : std::max(2.35f, 4.41f + Level(o.peak) / 24);
        Ball(it->point, radius, colours[o.id % colours.size()]);
      }
    }

    // The fixed camera sees the ceiling, the left wall and the rear wall.
    const auto floor = Corners(0), ceiling = Corners(ceilingZ);
    for (int i = 0; i < 4; ++i)
    {
      Stroke(ceiling[i], ceiling[(i + 1) % 4], 0x94cbe5, .47f);
      if (i != 1)
        Stroke(floor[i], ceiling[i], 0x94cbe5, .28f);
      if (i >= 2)
        Stroke(floor[i], floor[(i + 1) % 4], 0x7db8d4, .45f);
    }
  }
};

void Panel::Audio(const KODI::AUDIO::OMNIPHONY::Snapshot& scene,
                  const KODI::AUDIO::OMNIPHONY::History& history,
                  const KODI::AUDIO::OMNIPHONY::Signal& signal,
                  int audioView)
{
  using namespace KODI::AUDIO::OMNIPHONY;
  const bool big = rows != height;
  const bool headphones = scene.active == BINAURAL;
  const Colour accent = CServiceBroker::GetGUI()->GetColorManager().GetColor("CB1Accent");
  std::fill(pixels.begin(), pixels.end(), 0);
  labels.clear();
  if (big)
  {
    heading.Update(Text(tabs[Objects]));
    Line(40, 91, width - 40, 91, grid);
    int tabStart = width / 2;
    if (scene.active)
    {
      const std::array<unsigned, 3> views{44810, headphones && !scene.room ? 44836u : 44839u, 44844};
      int span = 200;
      for (const auto id : views)
        span = std::max(span, TextWidth(Text(id), "CB1.AnalyzerTab") + 32);
      const int start = (width - 3 * span) / 2;
      tabStart = start;
      Title(start - 8, 45, "‹", muted, XBFONT_RIGHT);
      Title(width - start + 8, 45, "›", muted);
      for (int i = 0; i < 3; ++i)
      {
        const int x = start + i * span;
        const bool selected = i == audioView;
        LabelAt(x + span / 2, 46, Text(views[i]), selected ? accent : muted, XBFONT_CENTER_X,
                "CB1.AnalyzerTab");
        if (selected)
          for (int y = 89; y <= 91; ++y)
            Line(x + 10, y, x + span - 10, y, accent);
      }
    }
    const int divider = expandedHeadingX + static_cast<int>(std::ceil(heading.GetTextWidth())) + 26;
    const auto& mode = Text(!scene.active ? 44802 : scene.active == MONITOR ? 44859 : headphones ? 44821 : 44813);
    if (divider + 64 + TextWidth(mode, "CB1.InfoLead") < tabStart)
    {
      Line(divider, 30, divider, 60, grid);
      Title(divider + 26, 46, mode, muted);
    }
    Title(width-40, 46, signal.output, accent, XBFONT_RIGHT);
    const int inputRight = width - 66 - TextWidth(signal.output, "CB1.InfoLead");
    const auto source = signal.input + "    ›";
    if (!signal.input.empty() && inputRight - TextWidth(source, "CB1.InfoLead") > width - tabStart + 32)
      Title(inputRight, 46, source, muted, XBFONT_RIGHT);
  }
  else
  {
    Header(Objects);
    Title(width - 95, 27, Text(44816), white, XBFONT_RIGHT);
    for (int dy = -15; dy <= 15; ++dy)
    {
      const int radius = int(std::sqrt(225 - dy * dy));
      Line(width - 69 - radius, 28 + dy, width - 49 + radius, 28 + dy, 0xff344b60);
    }
    LabelAt(width - 59, 28, "OK", white, XBFONT_CENTER_X, "CB1.InfoCaption");
  }
  if (!scene.active)
  {
    Title(width/2, rows/2 + 20, Text(scene.reason.empty() ? 44817 : 44809), white, XBFONT_CENTER_X);
    LabelAt(width/2, rows/2 + 58, Text(44818), muted, XBFONT_CENTER_X);
    return;
  }
  const int count = static_cast<int>(scene.audible);
  // Reserve the room once per stream, but only divide the meter area
  // when the audible objects actually need another column.
  const bool wide = history.objectSlots > 10;
  const int columns = std::max(1, (count + 9) / 10);
  const bool dense = columns > 1;
  const int head = big ? 135 : 78;
  const int base = big ? 350 : scene.channels > 10 ? 224 : 242;
  const int objX = big ? (wide ? 767 : 832) : 574;
  const int speakerX = big ? (wide ? 1335 : 1310) : 1006;
  const int objRight = speakerX - (big ? 67 : 53);
  const int bottom = big ? 604 : 266;
  const int upper = big ? 177 : 105;
  const auto section = [&](int x, int y, const std::string& title)
  {
    LabelAt(x, y, title, white, 0, big ? "CB1.AnalyzerTitle" : "CB1.AnalyzerTab");
  };
  const auto value = [](float v)
  {
    return v > 0 ? StringUtils::FormatNumber(20.f * std::log10(v)) : std::string{"−∞"};
  };
  const auto bar = [](float v) { return (60.f + Level(v)) / 60.f; };
  constexpr Colour mint = 0xff62e3cf, ice = 0xff9fceff, rail = 0xff233549;
  const auto meterColour = [](float t)
  {
    if (t < .78f)
      return Mix(0x64b9ec, 0x63e6cb, t / .78f);
    if (t < .94f)
      return Mix(0x63e6cb, 0xffcf77, (t - .78f) / .16f);
    return Mix(0xffcf77, 0xff8a82, (t - .94f) / .06f);
  };
  const auto scale = [&](int start, int end, int y, int bottomY)
  {
    const int steps = end - start < 176 ? 2 : 5;
    for (int step = 0; step <= steps; ++step)
    {
      const int x = start + (end - start) * step / steps;
      LabelAt(x, y, std::to_string(-60 + step * 60 / steps), muted, XBFONT_CENTER_X, "CB1.InfoBodyCompact");
      Line(x, y + 15, x, bottomY, 0xff1a2c3d);
    }
  };
  const auto meter = [&](int start, int end, int y, float level, float held, int radius)
  {
    const int length = end - start;
    const int pos = std::lround(bar(level) * length);
    const int tick = std::lround(bar(held) * length);
    for (int dx = 0; dx < length; ++dx)
    {
      const int edge = std::min(dx, length - 1 - dx);
      const int r = edge == 0 ? radius / 2 : edge == 1 ? radius - 1 : radius;
      Line(start + dx, y - r, start + dx, y + r, dx < pos ? meterColour(float(dx) / length) : rail);
    }
    if (tick > pos)
      for (int x : {start + tick - 1, start + tick})
        Line(x, y - radius - 2, x, y + radius + 2, white);
  };
  const auto& geometry = scene.room ? *scene.room : *Preset("7.1");
  const Room room{*this, big, wide ? 33 : 0, accent, geometry};
  if (big && audioView == 2)
  {
    constexpr int mid = 562, last = 1180;
    const bool stereo = signal.stereoMix && scene.stereo && scene.stereo->blocks.load();
    const auto db = [](float number) { return StringUtils::Format("{:.1f} dB", number); };
    const auto reading = [&](int x, unsigned label, const std::string& number,
                             const char* unit, Colour colour)
    {
      LabelAt(x, 190, Text(label));
      LabelAt(x, 234, number, colour, 0, "CB1.ObjectCount");
      if (number != "—")
        LabelAt(x + TextWidth(number, "CB1.ObjectCount") + 11, 242, unit);
    };
    const auto metric = [&](int x, int end, int y, const std::string& label, const std::string& data)
    {
      LabelAt(x, y, label);
      LabelAt(end, y, data, white, XBFONT_RIGHT);
    };
    Line(mid - 35, 120, mid - 35, bottom, 0xff26394b);
    Line(last - 35, 120, last - 35, bottom, 0xff26394b);
    section(40, head, Text(44845));
    reading(40, 44846, scene.active == MONITOR ? "—" : StringUtils::FormatNumber(scene.gain.master), "dB", white);
    reading(279, 44847, scene.gainValid ? StringUtils::FormatNumber(scene.effective) : "—",
            "dB", mint);
    Line(40, 278, mid - 70, 278, grid);
    const auto detail = [&](int y, const std::string& label, const std::string& data)
    {
      LabelAt(40, y, label, muted, 0, "CB1.InfoBody");
      LabelAt(mid - 70, y, data, white, XBFONT_RIGHT, "CB1.InfoBody");
    };
    detail(321, Text(44849), scene.gainValid ? db(std::min(0.f, scene.effective - scene.gain.master)) : "—");
    detail(381, Text(44850), scene.gain.automatic ? db(scene.gain.ceiling) + "FS" : "—");
    detail(441, "DialNorm", scene.dialnorm != INT32_MIN ? db(scene.correctionDb) : "—");
    detail(501, "DRC", scene.dolby && scene.drc ?
        Text(scene.drc == 2 ? 44855 : 44854) + StringUtils::Format(" · {:.0f}%", scene.weight) : "—");
    if (stereo)
      detail(561, Text(44853), db(signal.centre));
    else
      detail(561, Text(44831), scene.correction ? Text(44856) : "—");

    section(mid, head, stereo ? "PCM 2.0" : Text(scene.referenceMix ? 44862 : 44851));
    const float peak = history.points.empty() ? 0.f : history.points.back().mixPeak;
    reading(mid, 44815, value(peak), "dBFS", white);
    reading(mid + 290, 44848, peak > 0 ? StringUtils::FormatNumber(-20.f * std::log10(peak)) : "—",
            "dB", peak > 1.f ? 0xffff948d : mint);
    constexpr int meterLeft = mid + 64, valueRight = last - 70;
    constexpr int meterRight = valueRight - 96;
    const unsigned size = stereo ? 2 : scene.channels;
    const int spacing = size <= 2 ? 96 : size > 6 ? 35 : 48;
    const int split = size > 8 ? (valueRight - mid + 24) / 2 : 0;
    for (int offset : {0, split})
    {
      scale(meterLeft + offset, meterRight - split + offset, 296, size <= 2 ? 455 : 590);
      if (!split)
        break;
    }
    LabelAt(valueRight, 296, "dBFS", muted, XBFONT_RIGHT, "CB1.InfoBodyCompact");
    for (unsigned i = 0; i < size; ++i)
    {
      const int rowsPerColumn = split ? (size + 1) / 2 : size;
      const int offset = (i / rowsPerColumn) * split;
      const int y = 336 + (i % rowsPerColumn) * spacing;
      const float amp = stereo ? scene.stereo->channel[i].peak.load() : scene.levels[i];
      const float held = stereo ? history.mixPeaks[i].value : history.peaks[i].value;
      LabelAt(mid + offset, y, stereo || headphones ? Text(44837 + i) : channels[scene.labels[i]], white, 0,
              split ? "CB1.InfoCaption" : "CB1.InfoBody");
      meter(meterLeft + offset, meterRight - split + offset, y, amp, held, 5);
      LabelAt(valueRight - split + offset, y, value(amp), white, XBFONT_RIGHT, split ? "CB1.InfoCaption" : "CB1.InfoBody");
    }
    if (stereo)
      metric(mid, valueRight, 500, Text(44857), "5.1  ›  2.0");
    section(last, head, "10 s");
    Legend(width - 157, head, Text(44815), ice, "CB1.InfoLeadCompact", white);
    Legend(width - 40, head, "RMS", mint, "CB1.InfoLeadCompact", white);
    const Box chart{last + 43, 190, width - 44, 375};
    for (int level : {0,-12,-24,-36,-48})
      Grid(chart,chart.Y(1.f+level/48.f),std::to_string(level));
    for (int i=0;i<=5;++i)
      LabelAt(chart.X(i * .2f), 405, std::to_string(2 * i - 10) + " s", muted,
              i == 5 ? XBFONT_RIGHT : i == 0 ? 0 : XBFONT_CENTER_X, "CB1.InfoBodyCompact");
    if (!history.points.empty())
    {
      const auto& latest=history.points.back();
      auto prev=history.points.front();
      const auto xAt=[&](unsigned time){return float(chart.X(1.f-float(latest.time-time)/10000.f));};
      const auto yAt=[&](float v){return float(chart.Y(std::max(0.f,1.f+Level(v)/48.f)));};
      for (const auto& point : history.points)
      {
        if (point.time-prev.time < 300)
        {
          room.Stroke({xAt(prev.time),yAt(prev.mixPeak),0},{xAt(point.time),yAt(point.mixPeak),0},ice,1);
          room.Stroke({xAt(prev.time),yAt(prev.mixRms),0},{xAt(point.time),yAt(point.mixRms),0},mint,1);
        }
        prev=point;
      }
      metric(last,width-40,458,"RMS",value(latest.mixRms)+" dBFS");
    }
    std::string clips = scene.gainValid ? std::to_string(scene.clips) : "—";
    if (scene.clips && scene.clipChannel >= 0 && unsigned(scene.clipChannel)<scene.channels)
      clips += std::string(" · ") + channels[scene.labels[scene.clipChannel]];
    metric(last,width-40,516,Text(44852),clips);
    if (scene.active == MONITOR)
      metric(last, width - 40, 574, Text(613), scene.rate ? StringUtils::Format("{} Hz", scene.rate) : "—");
    else
      metric(last,width-40,574,Text(44858),scene.rate ?
          StringUtils::Format("{} Hz  ·  {:.1f} ms",scene.rate,1000.f*scene.latency/scene.rate) : "—");
    return;
  }
  const int margin = big ? 35 : 27;
  Line(objX - margin, head - 22, objX - margin, bottom, grid);
  Line(speakerX - margin, head - 22, speakerX - margin, big ? 380 : bottom, grid);
  const std::string layout = scene.room && !headphones ? " " + std::string(geometry.name) : scene.channels == 8 ? " 7.1" : scene.channels == 6 ? " 5.1" :
                             scene.channels == 2 ? " 2.0" : "";
  if (big && headphones)
  {
    const auto title = scene.room ? Text(44835) + " " + std::string(geometry.name)
                                  : Text(44821) + (scene.brir ? " · BRIR" : " · Direct");
    section(40, head, title);
  }
  else if (big && audioView)
    section(40, head, Text(scene.referenceMix ? 44862 : 44813) + layout);
  else
    section(big ? 40 : 393, head, Text(44810));
  const auto& objectsLabel = ActiveObjects(count);
  if (big)
    LabelAt(objX - 69, head, std::to_string(count) + " " + objectsLabel, accent, XBFONT_RIGHT,
            "CB1.AnalyzerTab");
  else
  {
    LabelAt(393, 155, std::to_string(count), accent, 0, "CB1.ObjectCount");
    LabelAt(393, 195, objectsLabel);
  }
  if (big && audioView)
    room.Layout(scene, (40 + objX - 70) / 2);
  else
    room.Draw(scene, history);

  section(objX, head, Text(44812));
  LabelAt(objRight, head, Text(44815) + " · dBFS", muted, XBFONT_RIGHT);
  const int gap = dense ? (columns > 3 ? 5 : 14) : 0;
  const int colWidth = (objRight - objX + gap) / columns;
  const int lines = (count + columns - 1) / columns;
  const int first = big ? (dense ? 176 : 195) : (dense ? 101 : 104);
  const int last = big ? 370 : (dense ? 258 : 254);
  const int step = std::min(big ? 36 : 28, (last - first) / std::max(1, lines - 1));
  const bool small = dense || !big || lines > 8;
  const int gutter = small ? 68 : 96;
  if (count && big && !dense)
    scale(objX + 26, objRight - gutter, 166, 380);
  if (!count)
    LabelAt(objX, (base + upper) / 2, Text(scene.count ? 44819 : 44820));
  int slot = 0;
  for (size_t i = 0; i < scene.count; ++i)
  {
    const auto& o = scene.objects[i];
    if (!Audible(o))
      continue;
    const int column = slot % columns;
    const int rowsHere = (count + columns - 1 - column) / columns;
    const int x = objX + column * colWidth;
    const int y = (first + last + (2 * (slot / columns) + 1 - rowsHere) * step) / 2;
    ++slot;
    const int right = column + 1 == columns ? objRight : x + colWidth - gap;
    const int start = x + (dense ? (columns > 6 ? 8 : 11) : 26);
    const int end = columns > 3 ? right : right - gutter;
    room.Dot({float(x + (dense ? 3 : 6)), float(y), 0}, dense ? 3 : big ? 5 : 4,
             colours[o.id % colours.size()]);
    meter(start, end, y, o.peak, history.trails[i].peak.value, small ? 3 : 5);
    if (columns <= 3)
      LabelAt(right, y, value(o.peak), white, XBFONT_RIGHT,
              small ? "CB1.InfoBodyCompact" : "CB1.InfoBody");
  }
  const int right = big ? width - 40 : 1380;
  section(speakerX, head,
          headphones ? Text(big ? 44836 : 44821) : Text(scene.referenceMix ? 44862 : 44813) + (big ? layout : ""));
  LabelAt(right, head, "dBFS", muted, XBFONT_RIGHT);
  const Box meters{speakerX + 32, upper, right - 12, base};
  const int split = scene.channels > 8 ? (right - speakerX + 22) / 2 : 0;
  if (big)
  {
    scale(speakerX + 56, right - 96 - split, 166, 380);
    if (split)
      scale(speakerX + split + 56, right - 96, 166, 380);
  }
  else
    for (int db : {0, -20, -40, -60})
      Grid(meters, meters.Y(1.f + db / 60.f), std::to_string(db));
  // Keep the output order identical to the gain tab, independent of room geometry.
  const int channelCount = static_cast<int>(scene.channels);
  for (int i = 0; i < channelCount; ++i)
  {
    const auto label = headphones ? Text(44837 + i) : channels[scene.labels[i]];
    if (big)
    {
      const int rowsPerColumn = split ? (channelCount + 1) / 2 : channelCount;
      const int offset = (i / rowsPerColumn) * split;
      const int spacing = rowsPerColumn <= 2 ? 64 : rowsPerColumn <= 6 ? 35 : 25;
      const int y = 283 + (2 * (i % rowsPerColumn) + 1 - rowsPerColumn) * spacing / 2;
      const char* font = split ? "CB1.InfoCaption" : "CB1.InfoBody";
      LabelAt(speakerX + offset, y, label, white, 0, font);
      meter(speakerX + offset + 56, right - split + offset - 96, y,
            scene.levels[i], history.peaks[i].value, 5);
      LabelAt(right - split + offset, y, value(scene.levels[i]), white, XBFONT_RIGHT, font);
      continue;
    }
    const int x = meters.X((i + .5f) / channelCount);
    const int radius = std::min(12, (meters.r - meters.l) / channelCount / 4);
    const int at = meters.Y(bar(scene.levels[i]));
    for (int y = upper; y < base; ++y)
      Line(x - radius, y, x + radius, y, y >= at ? meterColour(float(base - y) / (base - upper)) : rail);
    const int peak = meters.Y(bar(history.peaks[i].value));
    if (peak < at)
      for (int offset : {-1, 0})
        Line(x - radius, peak + offset, x + radius, peak + offset, white);
    LabelAt(x, base + 14 + (channelCount > 10 ? (i % 2) * 18 : 0), label, muted, XBFONT_CENTER_X, "CB1.InfoCaption");
  }
  if (big)
    Line(objX, 395, width - 40, 395, grid);
  else
    Line(1405, 57, 1405, bottom, grid);
  const int chartX = big ? objX : 1432;
  const int labelY = big ? 428 : head;
  const Box chart{chartX + (big ? 35 : 32), big ? 463 : upper,
                  big ? width - 54 : width - 33, big ? 576 : 217};
  section(chartX, labelY, Text(44814));
  if (!big)
    LabelAt(width - 21, head, "dBFS", muted, XBFONT_RIGHT);
  for (int db : {0, -20, -40, -60})
    Grid(chart, chart.Y(1.f + db / 60.f), std::to_string(db));
  if (history.points.empty())
    return;
  const auto& latest = history.points.back();
  const int y = big ? labelY : 254;
  if (big)
  {
    const auto reading = [&](int x, const std::string& name, float level, Colour colour)
    {
      Legend(x, y, name, colour, "CB1.InfoLeadCompact", white);
      LabelAt(x + 115, y, value(level), colour, XBFONT_RIGHT, "CB1.InfoMetric");
      LabelAt(x + 125, y + 2, "dBFS");
    };
    reading(width - 502, Text(44815), latest.peak, ice);
    reading(width - 211, "RMS", latest.rms, mint);
  }
  else
  {
    LabelAt(chartX, y, Text(44815) + " " + value(latest.peak), ice);
    LabelAt(width - 21, y, "RMS " + value(latest.rms), mint, XBFONT_RIGHT);
  }
  for (int i = 0; i <= 5; ++i)
    LabelAt(chart.X(i * .2f), chart.b + 14, i == 5 ? "0" : std::to_string(i - 5) + " s", muted,
            !i ? 0 : i == 5 ? XBFONT_RIGHT : XBFONT_CENTER_X, "CB1.InfoBodyCompact");

  const auto xAt = [&](unsigned t) { return chart.X(1.f - float(latest.time - t) / 5000.f); };
  auto prev = history.points.front();
  for (const auto& p : history.points)
  {
    if (latest.time - prev.time <= 5000 && p.time - prev.time < 300)
    {
      const int a = xAt(prev.time), b = xAt(p.time);
      const int from = chart.Y(bar(prev.rms)), to = chart.Y(bar(p.rms));
      for (int x = a; x < b; ++x)
        for (int row = from + (to - from) * (x - a) / (b - a); row < chart.b; ++row)
          room.Paint(x, row, mint, .01f + .13f * (chart.b - row) / (chart.b - chart.t));
      room.Stroke({float(a), float(from), 0}, {float(b), float(to), 0}, mint, 1);
      room.Stroke({float(a), float(chart.Y(bar(prev.peak))), 0},
                  {float(b), float(chart.Y(bar(p.peak))), 0}, ice, 1);
    }
    prev = p;
  }
  room.Dot({float(chart.r), float(chart.Y(bar(latest.rms))), 0}, 3, mint);
  room.Dot({float(chart.r), float(chart.Y(bar(latest.peak))), 0}, 3, ice);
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
  int inputRight = 294;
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
      inputRight = x - TextWidth(caption, font) - 16;
      LabelAt(inputRight, y, Text(41654), input, XBFONT_RIGHT, font);
      LabelAt(x, y, caption, output, XBFONT_RIGHT, font);
      return;
    }
    if (pair)
    {
      const int pitch = tab == Overview ? TextWidth(caption, font) + 52
                                        : std::max(149, TextWidth(caption, font) + 45);
      inputRight = x - pitch;
      Legend(inputRight, y, Text(41654), input, font);
    }
    Legend(x, y, caption, b ? output : input, font);
  };
  const auto levels = [&](int right, bool compare)
  {
    constexpr int first = 150, second = 222;
    const auto column = [&](int x, const AnalyzerScope& scope)
    {
      // Only a mixed-precision column needs a spare digit to align the decimal points.
      const auto subNit = [](float n) { return n > 0.f && n < 1.f; };
      const int digit =
          subNit(scope.peak) != subNit(scope.mean) ? TextWidth("0", "CB1.InfoLead") : 0;
      const int units = compare ? 0 : TextWidth(" nits", "CB1.InfoLead");
      const auto number = [&](int y, float n)
      {
        const int pad = subNit(n) ? 0 : digit;
        Title(x - units - pad, y, Number(n), white, XBFONT_RIGHT);
        if (!compare)
          Title(x, y, "nits", white, XBFONT_RIGHT);
      };
      number(first, scope.peak);
      number(second, scope.mean);
    };
    Title(28, first, Text(41777));
    Title(28, second, Text(41778));
    if (compare)
      column(inputRight, *a);
    column(right, signal);
    Line(27, (first + second) / 2, right, (first + second) / 2, grid);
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
      levels(443, pair);
      History({553, 80, 1818, 232}, page.history, limit, false);
    }
  }
  else if (tab == Waveform)
  {
    Line(395, 69, 395, 258, grid);
    Title(28, 92, Text(41780) + "  ·  " + Text(b ? 40879 : 41781));
    Line(27, 114, 370, 114, grid);
    levels(370, false);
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
  int audioView{};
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
  if (m_view->expanded)
  {
    m_view->audioView = (m_view->audioView + 3 + step) % 3;
    m_view->next = 0;
    return;
  }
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
    v.audioView = 0;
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
    const auto scene = ReadScope();
    if (!v.next || time >= v.signalRefresh || v.audioHistory.generation != scene.generation)
    {
      v.signal = GetSignal(scene.serial);
      v.signalRefresh = time + 500;
    }
    v.audioHistory.Update(scene, time);
    // A 50 ms gate skips every other update at film rates.
    v.next = time + (scene.active ? 32 : 50);
    v.panel.Audio(scene, v.audioHistory, v.signal, v.audioView);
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
  v.panel.heading.Render(left + (v.expanded ? expandedHeadingX : headingX),
                         origin + (v.expanded ? 46 : 27), 0.0f, white, 0, XBFONT_CENTER_Y, 0);
  for (const auto& label : v.panel.labels)
    if (auto* font = g_fontManager.GetFont(label.font))
      CGUITextLayout::DrawText(font, label.x, label.y, label.colour, 0, label.value, label.align);
  gfx.RestoreClipRegion();
}
