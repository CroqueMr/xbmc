// SPDX-License-Identifier: GPL-2.0-or-later
// g++ -std=c++20 -Ixbmc tools/test_omniphony_layout.cpp -o /tmp/test-layout && /tmp/test-layout
#include "cores/VideoPlayer/OmniphonyTuning.h"
#include "network/httprequesthandler/CB1StudioProtocol.h"

#include <cassert>
#include <set>

using namespace KODI::AUDIO::OMNIPHONY;
using namespace KODI::AUDIO::OMNIPHONY::TUNING;

int main()
{
  using namespace CB1::Studio;
  std::set<std::string_view> names;
  const auto config = [](Json tuning, int route) {
    auto result = Compile(tuning, "/tmp", route);
    assert(result.is_object());
    result.erase("cb1");
    return result;
  };
  assert(AllowedOperation("omniLayouts") && AllowedOperation("omniSaveReference"));
  assert(!RemoteOperation("omniSaveReference"));
  for (const auto& layout : Layouts())
  {
    assert(names.insert(layout.name).second);
    const auto room = Geometry(layout);
    if (layout.name == "2.0")
    {
      assert(!ParseGeometry(room));
      continue;
    }
    const auto restored = ParseGeometry(room);
    assert(restored && restored->Mask() == layout.Mask());
    assert(restored->speakers.size() <= SceneLayout::MAX_CHANNELS);
    for (const auto& s : restored->speakers)
      if (s.Overhead())
        assert(s.model == CabinetModel::Satellite && s.z > SceneLayout::EAR);

    Json reference{{"revision", "0"}, {"room", room}};
    Json request{{"op","omniSaveReference"}, {"version",1}, {"tuning",reference}};
    assert(DecodeRequestIdentifiers(request));
    reference = request.at("tuning");
    const auto original = config(reference, REFERENCE);
    assert(original.at("speakers").size() == layout.speakers.size());
    for (const auto& model : {"tower","bookshelf","satellite","horizontal"})
    {
      for (const auto& s : restored->speakers)
        reference["models"][KODI::AUDIO::OMNIPHONY::channels[s.label]] = model;
      assert(config(reference, REFERENCE) == original);
      const auto scene = DisplayLayout(reference, REFERENCE);
      assert(Geometry(*scene,true).at("models") == reference.at("models"));
    }
    auto headset = Default(2);
    assert(headset.at("controls").at("mode") == "direct");
    headset["room"] = room;
    assert(config(headset, 2) == config(Default(2), 2));
    headset["controls"]["mode"] = "cascaded";
    assert(config(headset, 2).at("speakers").size() == layout.speakers.size());

    headset["controls"]["source"] = "brir";
    const auto measured = config(headset, 2);
    assert(measured.at("render").at("binaural").at("brir_sofa_path") == "/tmp/omniphony/room.sofa");
    assert(!measured.contains("speakers"));
    headset.erase("room");
    assert(config(headset, 2) == measured);
    headset["controls"]["mode"] = "direct";
    assert(!Compile(headset, "/tmp", 2).is_object());

    for (const int n : {STEREO, 6, 8})
    {
      auto speaker = Default(n);
      speaker["room"] = room;
      const bool matches = (n == 6 && layout.name == "5.1") || (n == 8 && layout.name == "7.1");
      assert(Compile(speaker, "/tmp", n).is_object() == matches);
      if (matches)
      {
        const auto baseline = config(Default(n), n);
        speaker.erase("room");
        speaker["models"]["C"] = "tower";
        assert(config(speaker, n) == baseline && Flat(speaker, n));
        speaker["controls"]["FL"]["xyz"] = {-1.3,1.4,.4};
        const auto old = PhysicalLayout(speaker,n);
        assert(old && std::abs(old->speakers[0].z - 1.52f) < .001f);
      }
    }
  }
  auto input = Default(REFERENCE);
  const auto room = Geometry(*Preset("7.1.4"));
  for (int i = 0; i < 3; ++i)
  {
    auto bad = room;
    bad["size"][i] = 0;
    assert(!ParseGeometry(bad));
    bad = room;
    bad["positions"]["TFL"][i] = 10;
    assert(!ParseGeometry(bad));
  }
  auto fronts = Geometry(*Preset("3.1"));
  fronts["positions"]["L"][0] = -1.;
  assert(!ParseGeometry(fronts));
  auto invalid = room;
  invalid["positions"]["TFL"] = room["positions"]["TFR"];
  assert(!ParseGeometry(invalid));
  invalid["positions"]["TFL"] = {0,0,1.12};
  assert(!ParseGeometry(invalid));
  input["room"] = room;
  for (const auto& bad : {Json{{"C","unknown"}}, Json{{"C","subwoofer"}}, Json{{"RC","tower"}}})
  {
    input["models"] = bad;
    assert(Compile(input,"/tmp",REFERENCE).is_null());
  }
}
