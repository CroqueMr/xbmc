/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "CB1ProcessingLut.h"
#include "CB1ProcessingTweaks.h"

#include <initializer_list>
#include <limits>
#include <tinyxml2.h>

namespace CB1::Processing::Clf
{
inline constexpr std::string_view CLF_NAMESPACE = "http://www.smpte-ra.org/ns/2136-1/2024";

namespace detail
{
using tinyxml2::XMLElement;

inline bool Attributes(const XMLElement& e, std::initializer_list<std::string_view> allowed)
{
  for (auto* a = e.FirstAttribute(); a; a = a->Next())
    if (std::find(allowed.begin(), allowed.end(), a->Name()) == allowed.end())
      return false;
  return true;
}

inline bool Attribute(const XMLElement& e, const char* key, std::string_view value)
{
  const auto* actual = e.Attribute(key);
  return actual && actual == value;
}

inline bool TextOnly(const XMLElement& e)
{
  bool text = false;
  for (auto* child = e.FirstChild(); child; child = child->NextSibling())
  {
    if (child->ToText())
    {
      // GetText() must cover the whole numeric payload.
      if (text || child != e.FirstChild()) return false;
      text = true;
    }
    else if (!child->ToComment()) return false;
  }
  return text;
}

inline bool FloatNode(const XMLElement& e, std::initializer_list<std::string_view> extra = {})
{
  if (!Attribute(e,"inBitDepth","32f") || !Attribute(e,"outBitDepth","32f"))
    return false;
  for (auto* a = e.FirstAttribute(); a; a = a->Next())
  {
    const std::string_view key = a->Name();
    if (key != "inBitDepth" && key != "outBitDepth" && key != "id" && key != "name" &&
        std::find(extra.begin(), extra.end(), key) == extra.end())
      return false;
  }
  return true;
}

inline bool End(std::istream& input)
{
  input >> std::ws;
  return input.eof();
}

// Description elements are standard non-executable metadata. All other
// children of supported Matrix/LUT nodes must be the one numeric Array.
inline const XMLElement* Array(const XMLElement& node)
{
  const XMLElement* result{};
  for (auto* child=node.FirstChildElement();child;child=child->NextSiblingElement())
  {
    const std::string_view name=child->Name();
    if (name=="Description") continue;
    if (name!="Array" || result) return nullptr;
    result=child;
  }
  return result;
}

struct Diagonal
{
  std::array<double,3> scale{}, offset{};
};

inline std::optional<Diagonal> ReadMatrix(const XMLElement& matrix)
{
  if (!FloatNode(matrix)) return {};
  const auto* a = Array(matrix);
  if (!a || !Attributes(*a,{"dim"}) || !a->Attribute("dim") || !TextOnly(*a))
    return {};
  std::istringstream dims(a->Attribute("dim"));
  size_t rows{}, columns{};
  if (!(dims >> rows >> columns) || !End(dims) || rows!=3 || columns!=4)
    return {};
  std::istringstream input(a->GetText());
  input.imbue(std::locale::classic());
  Diagonal matrixValues;
  for (size_t channel = 0; channel < 3; ++channel)
  {
    for (size_t column=0;column<3;++column)
    {
      double v;
      if (!(input >> v) || !std::isfinite(static_cast<float>(v)) ||
          (column!=channel && v!=0))
        return {};
      if (column==channel) matrixValues.scale[channel]=v;
    }
    auto& offset=matrixValues.offset[channel];
    if (!(input >> offset) || !std::isfinite(static_cast<float>(offset)) ||
        !(static_cast<float>(matrixValues.scale[channel])>0))
      return {};
  }
  return End(input) ? std::optional<Diagonal>{matrixValues} : std::nullopt;
}

// Only a lossless diagonal normalization of the LUT's native domain is
// supported. Canonical files subtract the low endpoint before multiplying,
// so 32f CLF consumers cannot lose narrow ranges to cancellation.
inline bool Domain(const std::vector<Diagonal>& matrices, LutRGB& minimum, LutRGB& maximum)
{
  if (matrices.empty()) return true;
  const bool separate=matrices.size()==2;
  const auto& first=matrices.front();
  const auto& last=matrices.back();
  constexpr double epsilon=4*std::numeric_limits<float>::epsilon();
  for (size_t c=0;c<3;++c)
  {
    if (separate && (first.scale[c]!=1 || last.offset[c]!=0))
      return false;
    const double scale=last.scale[c];
    const double low=separate ? -first.offset[c] : -first.offset[c]/scale;
    const double high=separate ? low+1/scale : (1-first.offset[c])/scale;
    if (low < -epsilon || high > 1+epsilon || low>=high)
      return false;
    minimum[c]=static_cast<float>(std::clamp(low,0.0,1.0));
    maximum[c]=static_cast<float>(std::clamp(high,0.0,1.0));
    const double width=double(maximum[c])-minimum[c];
    const auto floatScale=static_cast<float>(scale);
    const auto floatOffset=static_cast<float>(first.offset[c]);
    if (width<=0 || !std::isfinite(static_cast<float>(1/width)) ||
        std::abs(scale*width-1)>epsilon || std::abs(floatScale*width-1)>epsilon)
      return false;

    // Separate translation and scale preserve the subtraction's relative
    // accuracy, including narrow domains. A combined affine is admissible
    // only without cancellation, or when multiplication scales the binary
    // significand exactly and the offset has the identical scaled endpoint.
    if (separate)
    {
      if (floatOffset!=-minimum[c]) return false;
    }
    else if (first.offset[c]==0)
    {
      if (minimum[c]!=0) return false;
    }
    else
    {
      int exponent{};
      if (scale!=floatScale || std::frexp(floatScale,&exponent)!=.5f ||
          first.offset[c]!=floatOffset ||
          double(floatOffset)!=-double(minimum[c])*floatScale)
        return false;
    }
  }
  return true;
}

inline bool Clamp(const XMLElement& range)
{
  if (!FloatNode(range,{"style"}) ||
      (range.Attribute("style") && !Attribute(range,"style","Clamp")))
    return false;
  constexpr std::array keys{"minInValue","maxInValue","minOutValue","maxOutValue"};
  std::array<bool,4> found{};
  for (auto* child = range.FirstChildElement(); child; child = child->NextSiblingElement())
  {
    const std::string_view name = child->Name();
    if (name=="Description") continue;
    const auto p = std::find(keys.begin(),keys.end(),name);
    if (p == keys.end() || !Attributes(*child,{}) || !TextOnly(*child)) return false;
    const auto i = p-keys.begin();
    if (found[i]) return false;
    std::istringstream input(child->GetText());
    input.imbue(std::locale::classic());
    double value;
    if (!(input >> value) || value != (i%2) || !End(input)) return false;
    found[i] = true;
  }
  return std::all_of(found.begin(),found.end(),[](bool present){return present;});
}

inline std::shared_ptr<const Lut1D> ReadLut(const XMLElement& lut, const LutContract& contract,
                                           const LutRGB& minimum, const LutRGB& maximum)
{
  if (!FloatNode(lut,{"interpolation"}) ||
      (lut.Attribute("interpolation") && !Attribute(lut,"interpolation","linear")))
    return {};
  const auto* a = Array(lut);
  if (!a || !Attributes(*a,{"dim"}) || !a->Attribute("dim") || !TextOnly(*a))
    return {};
  std::istringstream dims(a->Attribute("dim"));
  size_t count, components;
  if (!(dims >> count >> components) || !End(dims) || count < 2 || count > Lut1D::MAX_SAMPLES ||
      (components != 1 && components != 3))
    return {};
  std::istringstream input(a->GetText());
  input.imbue(std::locale::classic());
  std::vector<LutRGB> samples(count);
  for (auto& row : samples)
    for (size_t c = 0; c < components; ++c)
    {
      double value;
      if (!(input >> value) || !std::isfinite(value) || value < 0 || value > 1) return {};
      row[c] = static_cast<float>(value);
      if (components == 1) row.fill(row[0]);
    }
  return End(input) ? Lut1D::FromSamples(contract,minimum,maximum,std::move(samples),true) : nullptr;
}

inline std::ostringstream Document()
{
  std::ostringstream out;
  out.imbue(std::locale::classic());
  out << std::setprecision(std::numeric_limits<double>::max_digits10);
  return out;
}

inline void Head(std::ostringstream& out)
{
  out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      << "<ProcessList xmlns=\"" << CLF_NAMESPACE << "\" id=\"cb1-static-calibration\" compCLFversion=\"3.0\">\n"
      << "  <InputDescriptor>Target linear RGB normalized to display peak</InputDescriptor>\n"
      << "  <OutputDescriptor>Target linear RGB normalized to display peak</OutputDescriptor>\n";
}

inline void Matrix(std::ostringstream& out, const std::array<double,3>& scale,
                   const std::array<double,3>& offset)
{
  out << "  <Matrix inBitDepth=\"32f\" outBitDepth=\"32f\">\n"
      << "    <Array dim=\"3 4\">\n";
  for (size_t c = 0; c < 3; ++c)
  {
    out << "      ";
    for (size_t column = 0; column < 3; ++column)
      out << (c == column ? scale[c] : 0) << ' ';
    out << offset[c] << '\n';
  }
  out << "    </Array>\n  </Matrix>\n";
}

inline void Range(std::ostringstream& out)
{
  out << "  <Range inBitDepth=\"32f\" outBitDepth=\"32f\" style=\"Clamp\">\n"
      << "    <minInValue>0</minInValue><maxInValue>1</maxInValue>\n"
      << "    <minOutValue>0</minOutValue><maxOutValue>1</maxOutValue>\n"
      << "  </Range>\n";
}

inline bool Lut(std::ostringstream& out, const Lut1D& lut)
{
  if (lut.DomainMin() != LutRGB{0,0,0} || lut.DomainMax() != LutRGB{1,1,1})
  {
    std::array<double,3> scale, offset;
    for (size_t c = 0; c < 3; ++c)
    {
      scale[c] = 1 / (double(lut.DomainMax()[c])-lut.DomainMin()[c]);
      offset[c] = -double(lut.DomainMin()[c]);
      if (!std::isfinite(static_cast<float>(scale[c]))) return false;
    }
    Matrix(out,{1,1,1},offset);
    // The intervening unit clamp is harmless to x-min when it is in the
    // native domain; outside it the final LUT clamp yields the same endpoint.
    // It also prevents a CLF optimizer from merging the two affine nodes.
    Range(out);
    Matrix(out,scale,{0,0,0});
    Range(out);
  }
  out << "  <LUT1D inBitDepth=\"32f\" outBitDepth=\"32f\" interpolation=\"linear\">\n"
      << "    <Array dim=\"" << lut.Samples().size() << " 3\">\n";
  for (const auto& row : lut.Samples())
    out << "      " << row[0] << ' ' << row[1] << ' ' << row[2] << '\n';
  out << "    </Array>\n  </LUT1D>\n";
  return true;
}
}

// CLF interchange intentionally admits only the executable 1D asset subset:
// a 32f LUT and, optionally, its explicit affine domain and unit clamp. A
// general analytic calibration export is not an editable/importable profile.
inline std::shared_ptr<const Lut1D> ImportLut(std::string_view xml, const LutContract& contract)
{
  if (xml.empty() || xml.size() > Lut1D::MAX_CUBE_BYTES ||
      xml.find('\0') != std::string_view::npos || xml.find("<!DOCTYPE") != std::string_view::npos)
    return {};
  tinyxml2::XMLDocument doc(false);
  if (doc.Parse(xml.data(),xml.size()) != tinyxml2::XML_SUCCESS) return {};
  const auto* root = doc.RootElement();
  if (!root || root->NextSiblingElement() || std::string_view(root->Name()) != "ProcessList" ||
      !detail::Attributes(*root,{"xmlns","xmlns:xsi","xsi:schemaLocation","id","name","inverseOf","compCLFversion"}))
    return {};
  if (root->Attribute("xmlns") && !detail::Attribute(*root,"xmlns",CLF_NAMESPACE)) return {};
  if (root->Attribute("compCLFversion") && !detail::Attribute(*root,"compCLFversion","3.0") &&
      !detail::Attribute(*root,"compCLFversion","2.0")) return {};
  if (!root->Attribute("xmlns") && (!root->Attribute("compCLFversion") ||
      !root->Attribute("id") || !*root->Attribute("id"))) return {};
  LutRGB low{0,0,0}, high{1,1,1};
  std::vector<detail::Diagonal> matrices;
  bool middleRange{}, trailingRange{};
  std::shared_ptr<const Lut1D> result;
  for (const auto* node = root->FirstChildElement(); node; node = node->NextSiblingElement())
  {
    const std::string_view name = node->Name();
    if (name == "Id" || name == "Description" || name == "InputDescriptor" || name == "OutputDescriptor" || name == "Info")
      continue;
    if (result) return {};
    if (name == "Matrix" && matrices.size()<2 && !trailingRange)
    {
      const auto matrix=detail::ReadMatrix(*node);
      if (!matrix) return {};
      matrices.push_back(*matrix);
    }
    else if (name == "Range" && !trailingRange && detail::Clamp(*node))
    {
      if (matrices.size()==1)
      {
        if (middleRange) return {};
        middleRange=true;
      }
      else trailingRange=true;
    }
    else if (name == "LUT1D")
    {
      if (!detail::Domain(matrices,low,high)) return {};
      result = detail::ReadLut(*node,contract,low,high);
      if (!result) return {};
    }
    else return {};
  }
  return result;
}

inline std::string ExportLut(const Lut1D& lut)
{
  auto out = detail::Document();
  detail::Head(out);
  if (!detail::Lut(out,lut)) return {};
  out << "</ProcessList>\n";
  return out.str();
}

// Export just the static display calibration, not the circuit's source
// analysis, dynamic tone mapping, or its chromatic look. Never bake the
// analytical exponent into a sparse table or infer sliders from an asset.
inline std::string ExportCalibration(const Tweaks& tweaks, const Lut1D* lut = nullptr)
{
  auto out = detail::Document();
  detail::Head(out);
  const bool calibrated = std::any_of(DESCRIPTORS.begin(),DESCRIPTORS.end(),[&](const auto& d) {
    return d.stage==Stage::Calibration && tweaks.Effective(d.id);
  });
  if (!calibrated)
  {
    // The neutral runtime bypasses the clamped analytical stage entirely.
    // An imported LUT has its own clamp; otherwise export a true identity.
    if (lut)
    {
      if (!detail::Lut(out,*lut)) return {};
    }
    else detail::Matrix(out,{1,1,1},{0,0,0});
    out << "</ProcessList>\n";
    return out.str();
  }
  const double white = tweaks.Get(Tweak::WhiteLevel), black = tweaks.Get(Tweak::BlackLevel);
  constexpr std::array gains{Tweak::RedGain,Tweak::GreenGain,Tweak::BlueGain};
  constexpr std::array offsets{Tweak::RedOffset,Tweak::GreenOffset,Tweak::BlueOffset};
  std::array<double,3> scale, bias;
  for (size_t c=0;c<3;++c)
  {
    scale[c] = tweaks.Get(gains[c])*white;
    bias[c] = tweaks.Get(offsets[c])*white+black;
  }
  detail::Range(out); // Calibration receives clamped normalized target-linear RGB.
  detail::Matrix(out,scale,bias);
  detail::Range(out);
  out << "  <Exponent inBitDepth=\"32f\" outBitDepth=\"32f\" style=\"basicFwd\">\n"
      << "    <ExponentParams exponent=\"" << 1.0/tweaks.Get(Tweak::Gamma) << "\"/>\n"
      << "  </Exponent>\n";
  if (lut && !detail::Lut(out,*lut)) return {};
  out << "</ProcessList>\n";
  return out.str();
}
}