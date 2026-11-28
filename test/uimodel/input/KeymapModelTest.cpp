// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/input/KeymapModel.h>

#include <ao/uimodel/input/KeyChord.h>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    KeyChord chord(std::string const& text)
    {
      auto const optChord = KeyChord::parse(text);
      REQUIRE(optChord);
      return *optChord;
    }

    KeymapBindings sampleDefaults()
    {
      return KeymapBindings{
        {"playback.playPause", {chord("Ctrl+P"), chord("Media:Play")}},
        {"playback.next", {chord("Ctrl+Right")}},
      };
    }
  } // namespace

  TEST_CASE("KeymapModel - exposes defaults when no overrides applied")
  {
    auto const model = KeymapModel{sampleDefaults()};
    CHECK(model.chordsFor("playback.playPause") == std::vector<KeyChord>{chord("Ctrl+P"), chord("Media:Play")});
    CHECK(model.chordsFor("playback.next") == std::vector<KeyChord>{chord("Ctrl+Right")});
    CHECK(model.chordsFor("unknown").empty());
  }

  TEST_CASE("KeymapModel - override replaces a single action")
  {
    auto model = KeymapModel{sampleDefaults()};
    auto const diagnostics = model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+N"}}});

    CHECK(diagnostics.empty());
    CHECK(model.chordsFor("playback.next") == std::vector<KeyChord>{chord("Ctrl+N")});
    // Untouched actions keep defaults.
    CHECK(model.chordsFor("playback.playPause") == std::vector<KeyChord>{chord("Ctrl+P"), chord("Media:Play")});
  }

  TEST_CASE("KeymapModel - empty override list means explicitly unbound")
  {
    auto model = KeymapModel{sampleDefaults()};
    model.applyOverrides(KeymapOverrides{{"playback.playPause", {}}});
    CHECK(model.chordsFor("playback.playPause").empty());
  }

  TEST_CASE("KeymapModel - reports unparseable override strings")
  {
    auto model = KeymapModel{sampleDefaults()};
    auto const diagnostics = model.applyOverrides(KeymapOverrides{{"playback.next", {"Bogus+", "Ctrl+N"}}});

    REQUIRE(diagnostics.size() == 1);
    CHECK(diagnostics.front() == "playback.next: Bogus+");
    CHECK(model.chordsFor("playback.next") == std::vector<KeyChord>{chord("Ctrl+N")});
  }

  TEST_CASE("KeymapModel - applyOverrides re-derives from defaults each call")
  {
    auto model = KeymapModel{sampleDefaults()};
    model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+N"}}});
    REQUIRE(model.chordsFor("playback.next") == std::vector<KeyChord>{chord("Ctrl+N")});
    model.applyOverrides(KeymapOverrides{}); // empty overrides -> back to defaults
    CHECK(model.bindings() == sampleDefaults());
  }

  TEST_CASE("KeymapModel - deduplicates chords within an override")
  {
    auto model = KeymapModel{sampleDefaults()};
    model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+N", "ctrl+n"}}});
    CHECK(model.chordsFor("playback.next") == std::vector<KeyChord>{chord("Ctrl+N")});
  }

  TEST_CASE("KeymapModel - actionFor returns the action bound to a chord")
  {
    auto const model = KeymapModel{sampleDefaults()};
    CHECK(model.actionFor(chord("Media:Play")) == "playback.playPause");
    CHECK(model.actionFor(chord("Ctrl+Right")) == "playback.next");
    CHECK(model.actionFor(chord("Ctrl+Z")).has_value() == false);
  }

  TEST_CASE("KeymapModel - detects conflicting chord bindings")
  {
    auto model = KeymapModel{sampleDefaults()};
    model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+P"}}}); // collides with playPause

    auto const conflicts = model.conflicts();
    REQUIRE(conflicts.size() == 1);
    CHECK(conflicts.front().chord == chord("Ctrl+P"));
    CHECK(conflicts.front().actionIds == std::vector<std::string>{"playback.next", "playback.playPause"});
  }

  TEST_CASE("KeymapModel - conflicts count each action once even with repeated caller defaults")
  {
    auto const defaults = KeymapBindings{
      {"playback.stop", {chord("Ctrl+R"), chord("Ctrl+R")}},
      {"playback.playPause", {chord("Ctrl+P"), chord("Ctrl+L"), chord("Ctrl+P")}},
      {"playback.next", {chord("Ctrl+P"), chord("Ctrl+L"), chord("Ctrl+L")}},
    };
    auto const model = KeymapModel{defaults};

    auto const conflicts = model.conflicts();
    auto const sharedActions = std::vector<std::string>{"playback.next", "playback.playPause"};
    REQUIRE(conflicts.size() == 2);
    CHECK(conflicts[0].chord == chord("Ctrl+L"));
    CHECK(conflicts[0].actionIds == sharedActions);
    CHECK(conflicts[1].chord == chord("Ctrl+P"));
    CHECK(conflicts[1].actionIds == sharedActions);
    CHECK(model.bindings() == defaults);
  }

  TEST_CASE("KeymapModel - bind and unbind mutate the effective map")
  {
    auto model = KeymapModel{sampleDefaults()};

    CHECK(model.tryBind("playback.next", chord("Ctrl+N")));
    CHECK(model.bindings() == KeymapBindings{{"playback.next", {chord("Ctrl+Right"), chord("Ctrl+N")}},
                                             {"playback.playPause", {chord("Ctrl+P"), chord("Media:Play")}}});
    CHECK(model.tryBind("playback.next", chord("Ctrl+N")) == false); // duplicate rejected
    CHECK(model.bindings() == KeymapBindings{{"playback.next", {chord("Ctrl+Right"), chord("Ctrl+N")}},
                                             {"playback.playPause", {chord("Ctrl+P"), chord("Media:Play")}}});

    CHECK(model.tryUnbind("playback.next", chord("Ctrl+N")));
    CHECK(model.bindings() == sampleDefaults());
    CHECK(model.tryUnbind("playback.next", chord("Ctrl+N")) == false); // already gone
    CHECK(model.bindings() == sampleDefaults());
  }

  TEST_CASE("KeymapModel - reset restores defaults")
  {
    auto model = KeymapModel{sampleDefaults()};
    model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+N"}}});
    REQUIRE(model.chordsFor("playback.next") == std::vector<KeyChord>{chord("Ctrl+N")});

    model.resetToDefault("playback.next");
    CHECK(model.bindings() == sampleDefaults());

    model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+N"}}, {"playback.playPause", {}}});
    REQUIRE(model.bindings() == KeymapBindings{{"playback.next", {chord("Ctrl+N")}}, {"playback.playPause", {}}});
    model.resetAllToDefault();
    CHECK(model.bindings() == sampleDefaults());
  }

  TEST_CASE("KeymapModel - toOverrides returns only deltas")
  {
    auto model = KeymapModel{sampleDefaults()};
    CHECK(model.toOverrides().empty()); // identical to defaults

    model.applyOverrides(KeymapOverrides{{"playback.next", {"Ctrl+N"}}});
    auto const overrides = model.toOverrides();
    CHECK(overrides.size() == 1);
    REQUIRE(overrides.count("playback.next") == 1);
    CHECK(overrides.at("playback.next") == std::vector<std::string>{"Ctrl+N"});
  }

  TEST_CASE("defaultKeymap matches the shipped command actions")
  {
    auto const expected = KeymapBindings{
      {"playback.playPause", {chord("Ctrl+P"), chord("Media:Play"), chord("Media:Pause")}},
      {"playback.stop", {chord("Media:Stop")}},
      {"playback.next", {chord("Ctrl+Right"), chord("Media:Next")}},
      {"playback.previous", {chord("Ctrl+Left"), chord("Media:Prev")}},
      {"playback.toggleShuffle", {chord("Ctrl+U")}},
      {"playback.cycleRepeat", {chord("Ctrl+R")}},
      {"workspace.revealCurrentTrack", {chord("Ctrl+L")}},
      {"track.orderMoveUp", {chord("Alt+Up")}},
      {"track.orderMoveDown", {chord("Alt+Down")}},
      {"track.orderMoveToTop", {chord("Alt+Home")}},
      {"track.orderMoveToBottom", {chord("Alt+End")}},
    };
    CHECK(defaultKeymap() == expected);
  }
} // namespace ao::uimodel::test
