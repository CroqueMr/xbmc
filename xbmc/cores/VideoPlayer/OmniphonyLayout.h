// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace KODI::AUDIO::OMNIPHONY
{
// Indexed by OrenderChannelLabel, not by the number or order of outputs.
inline constexpr std::array<const char*, 22> channels{
    "L", "R", "C", "LFE", "SL", "SR", "TFL", "TFR", "TSL", "TSR", "TBL", "TBR",
    "Lw", "Rw", "BL", "BR", "RC", "", "", "", "FWL", "FWR"};

enum class CabinetModel : uint8_t { Tower, Bookshelf, Satellite, Horizontal, Subwoofer };
inline constexpr std::array<std::string_view, 5> cabinetNames{
    "tower", "bookshelf", "satellite", "horizontal", "subwoofer"};

struct SceneLayout
{
  static constexpr size_t MAX_CHANNELS = 16;
  static constexpr float EAR = 1.12f;
  struct Speaker
  {
    uint8_t label;
    float x, y, z; // metres from the centre of the floor, positive Y towards the screen
    bool Overhead() const { return label >= 6 && label <= 11; }
    CabinetModel model{label < 2 ? CabinetModel::Tower :
                       label == 2 ? CabinetModel::Horizontal :
                       label == 3 ? CabinetModel::Subwoofer :
                       label >= 6 && label <= 11 ? CabinetModel::Satellite : CabinetModel::Bookshelf};
  };
  std::string_view name;
  float width{5.8f}, depth{6.6f}, height{2.95f};
  std::vector<Speaker> speakers;

  uint32_t Mask() const
  {
    uint32_t mask = 0;
    for (const auto& s : speakers)
      mask |= 1u << s.label;
    return mask;
  }
};

inline const std::array<SceneLayout, 17>& Layouts()
{
  static const auto layouts = [] {
    using S = SceneLayout::Speaker;
    const auto preset = [](std::string_view name, std::initializer_list<uint8_t> labels) {
      SceneLayout room;
      room.name = name;
      constexpr S positions[] = {
          {0,-1.99f,2.95f,1.12f}, {1,1.99f,2.95f,1.12f}, {2,0,3.04f,1.12f},
          {3,2.52f,2.77f,.27f}, {4,-2.67f,-.62f,1.12f}, {5,2.67f,-.62f,1.12f},
          {6,-1.32f,1.65f,2.7f}, {7,1.32f,1.65f,2.7f}, {8,-1.32f,0,2.7f},
          {9,1.32f,0,2.7f}, {10,-1.32f,-1.65f,2.7f}, {11,1.32f,-1.65f,2.7f},
          {14,-1.93f,-2.97f,1.12f}, {15,1.93f,-2.97f,1.12f}, {16,0,-2.97f,1.12f},
          {20,-2.64f,1.42f,1.12f}, {21,2.64f,1.42f,1.12f}};
      for (const auto& s : positions)
        if (std::find(labels.begin(), labels.end(), s.label) != labels.end())
        {
          auto speaker = s;
          // With only three front speakers the virtual bed must lie inside the front arc.
          if ((name=="3.0" || name=="3.1") && s.label<2)
          {
            speaker.x = s.label ? 2.7f : -2.7f;
            speaker.y = 2.7f;
          }
          room.speakers.push_back(speaker);
        }
      return room;
    };
    return std::array{
        preset("2.0",{0,1}), preset("2.1",{0,1,3}), preset("3.0",{0,1,2}),
        preset("3.1",{0,1,2,3}), preset("4.0",{0,1,4,5}), preset("4.1",{0,1,3,4,5}),
        preset("5.0",{0,1,2,4,5}), preset("5.1",{0,1,2,3,4,5}),
        preset("6.1",{0,1,2,3,4,5,16}), preset("7.1",{0,1,2,3,4,5,14,15}),
        preset("5.1.2",{0,1,2,3,4,5,6,7}), preset("5.1.4",{0,1,2,3,4,5,6,7,10,11}),
        preset("7.1.2",{0,1,2,3,4,5,14,15,6,7}),
        preset("7.1.4",{0,1,2,3,4,5,14,15,6,7,10,11}),
        preset("7.1.6",{0,1,2,3,4,5,14,15,6,7,8,9,10,11}),
        preset("9.1.4",{0,1,2,3,4,5,14,15,20,21,6,7,10,11}),
        preset("9.1.6",{0,1,2,3,4,5,14,15,20,21,6,7,8,9,10,11})};
  }();
  return layouts;
}

inline const SceneLayout* Preset(std::string_view name)
{
  for (const auto& layout : Layouts())
    if (layout.name == name)
      return &layout;
  return nullptr;
}
}
