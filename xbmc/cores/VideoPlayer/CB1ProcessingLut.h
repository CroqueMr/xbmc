/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <istream>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace CB1::ToneCurves
{
enum class Route;
}

namespace CB1::Processing
{
// The LUT works on target-linear RGB normalized to the declared display peak.
// All admitted output primaries use the D65 white point. No encoded-domain
// LUT, implicit colour-space conversion, or extrapolation is performed.
enum class LutPrimaries { Bt709, Bt2020, P3D65, CustomD65 };
using LutXY = std::array<float, 6>;
template<typename Coordinates> LutXY LutCoordinates(const Coordinates& coordinates)
{
  LutXY xy{};
  std::copy_n(coordinates.begin(), xy.size(), xy.begin());
  return xy;
}
enum class LutTransfer { Linear };
using LutRGB = std::array<float, 3>;

struct LutContract
{
  ToneCurves::Route route{};
  LutPrimaries primaries{LutPrimaries::Bt709};
  LutTransfer transfer{LutTransfer::Linear};
  float targetNits{100};
  LutXY xy{};
  bool operator==(const LutContract&) const = default;
};

class Lut1D
{
public:
  // 4096 RGB samples require at most 48 KiB of stored floats. The separate
  // import bound permits decimal .cube files with comments but no giant text.
  static constexpr size_t MAX_SAMPLES = 4096;
  static constexpr size_t MAX_CUBE_BYTES = 512 * 1024;

  const LutContract& Contract() const { return m_contract; }
  const LutRGB& DomainMin() const { return m_min; }
  const LutRGB& DomainMax() const { return m_max; }
  const std::vector<LutRGB>& Samples() const { return m_samples; }
  bool Matches(const LutContract& contract) const { return m_contract == contract; }
  bool Identity() const { return m_identity; }
  bool ClfAsset() const { return m_clfAsset; }

  std::optional<LutRGB> Sample(const LutRGB& input) const
  {
    LutRGB result{};
    for (size_t channel = 0; channel < result.size(); ++channel)
    {
      if (!std::isfinite(input[channel]))
        return {};
      const double minimum = m_min[channel], maximum = m_max[channel];
      const double position = (std::clamp<double>(input[channel], minimum, maximum) - minimum) /
                              (maximum - minimum) * (m_samples.size() - 1);
      const size_t base = std::min(static_cast<size_t>(position), m_samples.size() - 2);
      result[channel] = std::lerp(m_samples[base][channel], m_samples[base + 1][channel],
                                  static_cast<float>(position - base));
    }
    return result;
  }

  // Preserve imported knots and per-channel domains without resampling.
  static std::shared_ptr<const Lut1D> FromSamples(LutContract contract, const LutRGB& minimum,
      const LutRGB& maximum, std::vector<LutRGB> samples, bool clfAsset = false)
  {
    if (!ValidContract(contract) || samples.size() < 2 || samples.size() > MAX_SAMPLES)
      return {};
    for (size_t c = 0; c < minimum.size(); ++c)
      if (!std::isfinite(minimum[c]) || !std::isfinite(maximum[c]) ||
          minimum[c] < 0 || maximum[c] > 1 || minimum[c] >= maximum[c])
        return {};
    for (const auto& sample : samples)
      for (const auto v : sample)
        if (!std::isfinite(v) || v < 0 || v > 1)
          return {};
    Lut1D draft(contract);
    draft.m_min = minimum;
    draft.m_max = maximum;
    draft.m_samples = std::move(samples);
    draft.m_clfAsset = clfAsset;
    return Finish(std::move(draft));
  }

  // The caller opens a permitted local file and supplies the explicit contract.
  static std::shared_ptr<const Lut1D> ParseCube(std::istream& input, LutContract contract)
  {
    if (!ValidContract(contract))
      return {};
    // Do not allocate according to untrusted file size or an unterminated line.
    std::string bytes(MAX_CUBE_BYTES + 1, '\0');
    try
    {
      input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }
    catch (const std::ios_base::failure&)
    {
      return {};
    }
    if (input.bad() || !input.eof() || input.gcount() > static_cast<std::streamsize>(MAX_CUBE_BYTES))
      return {};
    bytes.resize(static_cast<size_t>(input.gcount()));
    if (bytes.find('\0') != std::string::npos)
      return {};

    Lut1D draft(contract);
    std::istringstream file(std::move(bytes));
    file.imbue(std::locale::classic());
    size_t count{};
    bool title{}, domainMin{}, domainMax{};
    std::string line;
    while (std::getline(file, line))
    {
      // An inline comment does not end a quoted TITLE.
      bool quoted = false;
      for (size_t i = 0; i < line.size(); ++i)
      {
        if (quoted && line[i] == '\\' && i + 1 < line.size())
          ++i;
        else if (line[i] == '"')
          quoted = !quoted;
        else if (!quoted && line[i] == '#')
        {
          line.resize(i);
          break;
        }
      }
      std::istringstream row(std::move(line));
      row.imbue(std::locale::classic());
      std::string token;
      if (!(row >> token))
        continue;

      if (token == "TITLE")
      {
        std::string name;
        row >> std::ws;
        if (title || !draft.m_samples.empty() || row.peek() != '"' ||
            !(row >> std::quoted(name)))
          return {};
        title = true;
      }
      else if (token == "LUT_1D_SIZE")
      {
        std::string size;
        if (count || !draft.m_samples.empty() || !(row >> size))
          return {};
        const auto [end, error] = std::from_chars(size.data(), size.data() + size.size(), count);
        if (error != std::errc{} || end != size.data() + size.size() ||
            count < 2 || count > MAX_SAMPLES)
          return {};
        draft.m_samples.reserve(count);
      }
      else if (token == "DOMAIN_MIN" || token == "DOMAIN_MAX")
      {
        auto& seen = token == "DOMAIN_MIN" ? domainMin : domainMax;
        auto& domain = token == "DOMAIN_MIN" ? draft.m_min : draft.m_max;
        if (seen || !draft.m_samples.empty() || !(row >> token) || !ReadRGB(row, token, domain))
          return {};
        seen = true;
      }
      else
      {
        LutRGB rgb{};
        if (!count || draft.m_samples.size() >= count || !ReadRGB(row, token, rgb))
          return {};
        draft.m_samples.push_back(rgb);
      }
      row >> std::ws;
      if (!row.eof())
        return {};
    }
    if (draft.m_samples.size() != count || domainMin != domainMax)
      return {};
    return Finish(std::move(draft));
  }

  static nlohmann::json EncodeContract(const LutContract& contract)
  {
    nlohmann::json value = {{"version", contract.primaries == LutPrimaries::CustomD65 ? 2 : 1},
            {"route", static_cast<int>(contract.route)},
            {"primaries", PrimariesKey(contract.primaries)}, {"transfer", "linear"},
            {"targetNits", contract.targetNits}};
    if (contract.primaries == LutPrimaries::CustomD65)
      value["xy"] = contract.xy;
    return value;
  }

  nlohmann::json Encode() const
  {
    auto value = EncodeContract(m_contract);
    value["domainMin"] = m_min;
    value["domainMax"] = m_max;
    value["samples"] = m_samples;
    return value;
  }

  static std::optional<LutContract> DecodeContract(const nlohmann::json& value)
  {
    try
    {
      if (!value.is_object() || !value.at("version").is_number_integer() ||
          (value.at("version") != 1 && value.at("version") != 2) ||
          value.size() != (value.at("version") == 2 ? 6 : 5) || !value.at("route").is_number_integer() ||
          !value.at("primaries").is_string() || value.at("transfer") != "linear" ||
          !value.at("targetNits").is_number())
        return {};
      const double route = value.at("route").get<double>();
      const double target = value.at("targetNits").get<double>();
      if (route < 0 || route > 3 || !ValidTarget(static_cast<int>(route), target))
        return {};
      const auto primaries = value.at("primaries").get<std::string_view>();
      LutContract contract{static_cast<ToneCurves::Route>(static_cast<int>(route)),
                           LutPrimaries::Bt709, LutTransfer::Linear, static_cast<float>(target)};
      if (primaries == "bt2020")
        contract.primaries = LutPrimaries::Bt2020;
      else if (primaries == "p3d65")
        contract.primaries = LutPrimaries::P3D65;
      else if (primaries == "custom-d65" && value.at("version") == 2)
      {
        contract.primaries = LutPrimaries::CustomD65;
        const auto& xy = value.at("xy");
        if (!xy.is_array() || xy.size() != contract.xy.size())
          return {};
        for (size_t i = 0; i < contract.xy.size(); ++i)
          if (!xy[i].is_number() || !Unit(xy[i].get<double>(), contract.xy[i]))
            return {};
      }
      else if (primaries != "bt709")
        return {};
      if (!ValidContract(contract) || (value.at("version") == 2) != (contract.primaries == LutPrimaries::CustomD65))
        return {};
      return contract;
    }
    catch (const nlohmann::json::exception&)
    {
      return {};
    }
  }

  static std::shared_ptr<const Lut1D> Decode(const nlohmann::json& value)
  {
    try
    {
      if (!value.is_object() || !value.contains("version") ||
          value.size() != (value["version"] == 2 ? 9 : 8))
        return {};
      const nlohmann::json metadata = value.contains("xy") ?
          nlohmann::json{{"version",value.at("version")},{"route",value.at("route")},
              {"primaries",value.at("primaries")},{"transfer",value.at("transfer")},
              {"targetNits",value.at("targetNits")},{"xy",value.at("xy")}} :
          nlohmann::json{{"version",value.at("version")},{"route",value.at("route")},
              {"primaries",value.at("primaries")},{"transfer",value.at("transfer")},
              {"targetNits",value.at("targetNits")}};
      const auto contract = DecodeContract(metadata);
      if (!contract) return {};
      Lut1D draft(*contract);
      const auto& samples = value.at("samples");
      if (!samples.is_array() || samples.size() < 2 || samples.size() > MAX_SAMPLES ||
          !ReadRGB(value.at("domainMin"), draft.m_min) || !ReadRGB(value.at("domainMax"), draft.m_max))
        return {};
      draft.m_samples.reserve(samples.size());
      for (const auto& sample : samples)
      {
        LutRGB rgb{};
        if (!ReadRGB(sample, rgb))
          return {};
        draft.m_samples.push_back(rgb);
      }
      return Finish(std::move(draft));
    }
    catch (const nlohmann::json::exception&)
    {
      return {};
    }
  }

private:
  explicit Lut1D(LutContract contract) : m_contract(contract) {}

  // Route's numeric values are the existing persisted profile format.
  static bool ValidTarget(int route, double peak)
  {
    const bool hdr = route == 1 || route == 3;
    return route >= 0 && route <= 3 && std::isfinite(peak) &&
           peak >= (hdr ? 50 : 20) && peak <= (hdr ? 10000 : 500);
  }

  static bool ValidContract(const LutContract& contract)
  {
    if (!ValidTarget(static_cast<int>(contract.route), contract.targetNits) ||
        PrimariesKey(contract.primaries).empty() || contract.transfer != LutTransfer::Linear)
      return false;
    if (contract.primaries != LutPrimaries::CustomD65)
      return contract.xy == LutXY{};
    // EDID supplies the actual target triangle. Require a finite triangle
    // that encloses D65, matching the engine's player-led policy.
    for (size_t i = 0; i < contract.xy.size(); i += 2)
    {
      const auto j = (i + 2) % contract.xy.size();
      const auto x = contract.xy[i], y = contract.xy[i+1];
      if (!std::isfinite(x) || !std::isfinite(y) || x <= 0 || y <= 0 ||
          x+y > 1.000001f ||
          (contract.xy[j]-x)*(.3290f-y)-(contract.xy[j+1]-y)*(.3127f-x) <= .000001f)
        return false;
    }
    return true;
  }

  static std::string_view PrimariesKey(LutPrimaries primaries)
  {
    switch (primaries)
    {
      case LutPrimaries::Bt709: return "bt709";
      case LutPrimaries::Bt2020: return "bt2020";
      case LutPrimaries::P3D65: return "p3d65";
      case LutPrimaries::CustomD65: return "custom-d65";
    }
    return {};
  }

  static bool Unit(double number, float& result)
  {
    if (!std::isfinite(number) || number < 0 || number > 1)
      return false;
    result = static_cast<float>(number);
    return true;
  }

  static bool ReadRGB(std::istream& row, std::string token, LutRGB& rgb)
  {
    for (size_t i = 0; i < rgb.size(); ++i)
    {
      if (i && !(row >> token))
        return false;
      std::string_view number(token);
      if (number.starts_with('+'))
      {
        number.remove_prefix(1);
        if (number.starts_with('-'))
          return false;
      }
      double value{};
      const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), value);
      if (error != std::errc{} || end != number.data() + number.size() || !Unit(value, rgb[i]))
        return false;
    }
    return true;
  }

  static bool ReadRGB(const nlohmann::json& value, LutRGB& rgb)
  {
    if (!value.is_array() || value.size() != rgb.size())
      return false;
    for (size_t i = 0; i < rgb.size(); ++i)
      if (!value[i].is_number() || !Unit(value[i].get<double>(), rgb[i]))
        return false;
    return true;
  }

  static std::shared_ptr<const Lut1D> Finish(Lut1D draft)
  {
    if (draft.m_samples.size() < 2)
      return {};
    for (size_t i = 0; i < draft.m_min.size(); ++i)
      if (draft.m_min[i] >= draft.m_max[i])
        return {};
    draft.m_identity = draft.m_min == LutRGB{0, 0, 0} && draft.m_max == LutRGB{1, 1, 1};
    for (size_t i = 0; draft.m_identity && i < draft.m_samples.size(); ++i)
    {
      const float expected = static_cast<float>(i) / static_cast<float>(draft.m_samples.size() - 1);
      draft.m_identity = draft.m_samples[i] == LutRGB{expected, expected, expected};
    }
    return std::shared_ptr<const Lut1D>(new Lut1D(std::move(draft)));
  }

  LutContract m_contract;
  LutRGB m_min{0, 0, 0}, m_max{1, 1, 1};
  std::vector<LutRGB> m_samples;
  bool m_identity{};
  bool m_clfAsset{};
};
}
