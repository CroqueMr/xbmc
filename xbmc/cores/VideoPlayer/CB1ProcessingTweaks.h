/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <array>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace CB1::Processing
{
// Persist these keys, never the ordinal. All scalar values are finite, bounded,
// and have an explicit identity. Display calibration is not a transport setting.
enum class Tweak : size_t
{
  Exposure, Brightness, Contrast, Pivot, Punch, MidtoneContrast,
  Shadows, ShadowDepth, ShadowDetail, Highlights, HighlightDimming, Knee, RollOff, Mapping,
  Saturation, Vibrance, Hue, RedSaturation, GreenSaturation, BlueSaturation,
  ShadowHue, ShadowTint, HighlightHue, HighlightTint, Temperature, WhiteHot, HueProtection, ClipGuard, GamutMapping,
  RedGain, GreenGain, BlueGain, RedOffset, GreenOffset, BlueOffset, BlackLevel, WhiteLevel, Gamma,
  Count
};
enum class Stage { Luminance, Color, Calibration };
struct Descriptor
{
  Tweak id;
  std::string_view key, units;
  Stage stage;
  float minimum, maximum, neutral;
  bool discrete{};
};
inline constexpr std::array DESCRIPTORS{
    Descriptor{Tweak::Exposure,"exposure","EV",Stage::Luminance,-4,4,0},
    Descriptor{Tweak::Brightness,"brightness","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::Contrast,"contrast","ratio",Stage::Luminance,0.25f,4,1},
    Descriptor{Tweak::Pivot,"contrastPivot","relative",Stage::Luminance,0.02f,0.8f,0.18f},
    Descriptor{Tweak::Punch,"punch","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::MidtoneContrast,"midtoneContrast","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::Shadows,"shadows","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::ShadowDepth,"shadowDepth","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::ShadowDetail,"shadowDetail","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::Highlights,"highlights","relative",Stage::Luminance,-1,1,0},
    Descriptor{Tweak::HighlightDimming,"highlightDimming","relative",Stage::Luminance,0,1,0},
    Descriptor{Tweak::Knee,"knee","relative",Stage::Luminance,0,1,0},
    Descriptor{Tweak::RollOff,"rollOff","relative",Stage::Luminance,0,1,0},
    Descriptor{Tweak::Mapping,"mapping","mode",Stage::Luminance,0,2,0,true},
    Descriptor{Tweak::Saturation,"saturation","ratio",Stage::Color,0,2,1},
    Descriptor{Tweak::Vibrance,"vibrance","relative",Stage::Color,-1,1,0},
    Descriptor{Tweak::Hue,"hue","degrees",Stage::Color,-180,180,0},
    Descriptor{Tweak::RedSaturation,"redSaturation","ratio",Stage::Color,0,2,1},
    Descriptor{Tweak::GreenSaturation,"greenSaturation","ratio",Stage::Color,0,2,1},
    Descriptor{Tweak::BlueSaturation,"blueSaturation","ratio",Stage::Color,0,2,1},
    Descriptor{Tweak::ShadowHue,"shadowHue","degrees",Stage::Color,-180,180,0},
    Descriptor{Tweak::ShadowTint,"shadowTint","relative",Stage::Color,0,1,0},
    Descriptor{Tweak::HighlightHue,"highlightHue","degrees",Stage::Color,-180,180,0},
    Descriptor{Tweak::HighlightTint,"highlightTint","relative",Stage::Color,0,1,0},
    Descriptor{Tweak::Temperature,"temperature","relative",Stage::Color,-1,1,0},
    Descriptor{Tweak::WhiteHot,"whiteHot","relative",Stage::Color,0,1,0},
    Descriptor{Tweak::HueProtection,"hueProtection","relative",Stage::Color,0,1,0},
    Descriptor{Tweak::ClipGuard,"clipGuard","relative",Stage::Color,0,1,0},
    Descriptor{Tweak::GamutMapping,"gamutMapping","mode",Stage::Color,0,2,0,true},
    Descriptor{Tweak::RedGain,"redGain","ratio",Stage::Calibration,0.25f,4,1},
    Descriptor{Tweak::GreenGain,"greenGain","ratio",Stage::Calibration,0.25f,4,1},
    Descriptor{Tweak::BlueGain,"blueGain","ratio",Stage::Calibration,0.25f,4,1},
    Descriptor{Tweak::RedOffset,"redOffset","relative",Stage::Calibration,-0.25f,0.25f,0},
    Descriptor{Tweak::GreenOffset,"greenOffset","relative",Stage::Calibration,-0.25f,0.25f,0},
    Descriptor{Tweak::BlueOffset,"blueOffset","relative",Stage::Calibration,-0.25f,0.25f,0},
    Descriptor{Tweak::BlackLevel,"blackLevel","relative",Stage::Calibration,-0.1f,0.1f,0},
    Descriptor{Tweak::WhiteLevel,"whiteLevel","ratio",Stage::Calibration,0.5f,1.5f,1},
    Descriptor{Tweak::Gamma,"gamma","ratio",Stage::Calibration,0.5f,2,1},
};
inline constexpr size_t COUNT=static_cast<size_t>(Tweak::Count);
static_assert(DESCRIPTORS.size()==COUNT);
constexpr bool Ordered()
{
  for(size_t i=0;i<COUNT;++i)
    if(static_cast<size_t>(DESCRIPTORS[i].id)!=i) return false;
  return true;
}
static_assert(Ordered());

// These controls describe the shape of another operation. Their values stay
// saved when the owning operation is neutral, but do not activate a shader.
inline constexpr Tweak Driver(Tweak id)
{
  switch (id)
  {
    case Tweak::Pivot: return Tweak::Contrast;
    case Tweak::ShadowHue: return Tweak::ShadowTint;
    case Tweak::HighlightHue: return Tweak::HighlightTint;
    case Tweak::HueProtection: return Tweak::Hue;
    default: return Tweak::Count;
  }
}

class Tweaks
{
public:
  Tweaks()
  {
    for(const auto& d:DESCRIPTORS) m_values[static_cast<size_t>(d.id)]=d.neutral;
  }
  bool Set(Tweak id,float value)
  {
    const auto i=static_cast<size_t>(id);
    if(i>=COUNT) return false;
    const auto& d=DESCRIPTORS[i];
    if(!std::isfinite(value)||value<d.minimum||value>d.maximum||(d.discrete&&std::trunc(value)!=value))
      return false;
    m_values[i]=value;
    return true;
  }
  bool Set(std::string_view key,float value)
  {
    for(const auto& d:DESCRIPTORS) if(d.key==key) return Set(d.id,value);
    return false;
  }
  float Get(Tweak id)const{return m_values.at(static_cast<size_t>(id));}
  bool Effective(Tweak id) const
  {
    const auto& d = DESCRIPTORS.at(static_cast<size_t>(id));
    if (Get(id) == d.neutral)
      return false;
    const auto driver = Driver(id);
    return driver == Tweak::Count ||
        Get(driver) != DESCRIPTORS[static_cast<size_t>(driver)].neutral;
  }
  bool EffectiveNeutral() const
  {
    for (const auto& d : DESCRIPTORS)
      if (Effective(d.id)) return false;
    return true;
  }
  bool Neutral()const
  {
    for(const auto& d:DESCRIPTORS) if(Get(d.id)!=d.neutral) return false;
    return true;
  }
  bool operator==(const Tweaks&)const=default;
private:
  std::array<float,COUNT> m_values{};
};

// Capability is an explicit grant from the backend/circuit. Adding a catalog
// entry alone never makes it executable or available in the UI/API.
struct Capabilities
{
  bool curve{};
  std::bitset<COUNT> tweaks{};
  bool lut{};
  bool advanced{};
  void Allow(Tweak id){tweaks.set(static_cast<size_t>(id));}
  bool Supports(const Tweaks& values)const
  {
    for(const auto& d:DESCRIPTORS)
      if(values.Effective(d.id) && !tweaks.test(static_cast<size_t>(d.id))) return false;
    return true;
  }
};
}
