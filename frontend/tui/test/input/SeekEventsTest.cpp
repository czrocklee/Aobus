// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/TrackTestSupport.h"
#include "media/testing/wav/TestWav.h"
#include "testing/TestFixtureSupport.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/list/NavigationGeometry.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include <ao/audio/Transport.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("EventController - relative seek is inert without a known duration")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto snapshots = std::vector<rt::PlaybackSnapshot>{};
    auto const snapshotSub = playback.events().onSnapshot([&snapshots](rt::PlaybackSnapshot const& snapshot) noexcept
                                                          { snapshots.push_back(snapshot); });

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("[")));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("]")));

    CHECK(snapshots.empty());
    CHECK(playback.snapshot().transport.duration == std::chrono::milliseconds{0});
  }

  TEST_CASE("EventController - mouse click on seek rail previews then commits the target position")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto const duration = playback.snapshot().transport.duration;

    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto snapshots = std::vector<rt::PlaybackSnapshot>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto const snapshotSub = playback.events().onSnapshot([&snapshots](rt::PlaybackSnapshot const& snapshot) noexcept
                                                          { snapshots.push_back(snapshot); });
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1};
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 20, .y = 1};

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));

    REQUIRE(seekPreviews.size() == 1);
    CHECK(seekPreviews[0] == duration / 2);
    REQUIRE(snapshots.size() == 1);
    CHECK(snapshots[0].transport.elapsed == duration / 2);
  }

  TEST_CASE("EventController - mouse drag on seek rail clamps release outside the rail")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto const before = playback.snapshot().transport;
    auto const duration = before.duration;

    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto snapshots = std::vector<rt::PlaybackSnapshot>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto const snapshotSub = playback.events().onSnapshot([&snapshots](rt::PlaybackSnapshot const& snapshot) noexcept
                                                          { snapshots.push_back(snapshot); });
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 1};
    auto const dragOutside = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 99, .y = 1};
    auto const releaseOutside =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 99, .y = 1};

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", dragOutside)));
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", releaseOutside)));

    REQUIRE(seekPreviews.size() == 2);
    CHECK(seekPreviews[0] == std::chrono::milliseconds{0});
    CHECK(seekPreviews[1] == duration);
    REQUIRE(snapshots.size() == 1);
    // Releasing at the clamped end completes the occurrence and advances the
    // view, rather than parking its decoder at the floored duration.
    CHECK(snapshots[0].transport.transport == audio::Transport::Playing);
    CHECK(snapshots[0].transport.occurrenceId != before.occurrenceId);
    CHECK(snapshots[0].transport.nowPlaying.trackId != before.nowPlaying.trackId);
    CHECK(snapshots[0].transport.elapsed == std::chrono::milliseconds{0});
    CHECK(snapshots[0].transport.duration == duration);
  }

  TEST_CASE("EventController - interrupting a seek drag ends its preview before handling the new press")
  {
    using ftxui::Mouse;
    auto const button = GENERATE(Mouse::Left, Mouse::WheelDown);
    auto fixture = EventControllerFixture{};
    fixture.preferences.wheelStep = 1;
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    playback.commands().pause();
    auto const before = playback.snapshot().transport;
    REQUIRE(library.tracks().size() == 2);
    auto& hit = fixture.hitRegions;
    hit.seekRailBox = {.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    hit.trackTableBox = {.x_min = 0, .x_max = 79, .y_min = 2, .y_max = 22};
    hit.trackRows = {
      {.id = library.tracks()[1].id, .rowIndex = 1, .box = {.x_min = 3, .x_max = 40, .y_min = 5, .y_max = 5}},
    };
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.selectedTrack() == 0);

    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview([&](std::chrono::milliseconds const elapsed) noexcept
                                                            { previews.push_back(elapsed); });
    auto endedPreviews = std::vector<std::pair<rt::PlaybackOccurrenceId, std::int32_t>>{};
    auto const endedSub =
      playback.events().onSeekPreviewEnded([&](rt::PlaybackOccurrenceId const occurrenceId) noexcept
                                           { endedPreviews.emplace_back(occurrenceId, library.selectedTrack()); });

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Pressed, .x = 30, .y = 1})));
    REQUIRE(previews == std::vector{before.duration});
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = button, .motion = Mouse::Pressed, .x = 10, .y = 5})));
    REQUIRE(endedPreviews.size() == 1);
    CHECK(endedPreviews.front().first == before.occurrenceId);
    CHECK(endedPreviews.front().second == 0);
    CHECK(library.selectedTrack() == 1);

    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Released, .x = 25, .y = 1})));
    CHECK(playback.snapshot().transport.finalSeekRevision == before.finalSeekRevision);
    CHECK(playback.snapshot().transport.elapsed == before.elapsed);
  }

  TEST_CASE("EventController - replacement makes a held seek inert until a fresh gesture")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&previews](std::chrono::milliseconds const elapsed) noexcept { previews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);
    auto const trackId = playback.snapshot().transport.nowPlaying.trackId;
    auto const firstOccurrenceId = playback.snapshot().transport.occurrenceId;

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 1})));
    REQUIRE(previews.size() == 1);
    REQUIRE(playback.commands().startFromView(library.activeViewId(), trackId));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    auto const replacement = playback.snapshot().transport;
    REQUIRE(replacement.occurrenceId != firstOccurrenceId);

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 1})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 1})));
    CHECK(previews.size() == 1);
    CHECK(playback.snapshot().transport.finalSeekRevision == replacement.finalSeekRevision);

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 20, .y = 1})));
    REQUIRE(previews.size() == 2);
    CHECK(playback.snapshot().transport.finalSeekRevision.value == replacement.finalSeekRevision.value + 1);
  }

  TEST_CASE("EventController - seek drag releases over the docked Lists pane")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    playback.commands().pause();
    auto const before = playback.snapshot().transport;
    fixture.hitRegions.navigationLayout = navigationGeometry(120, 0, true);
    fixture.hitRegions.navigation.panel.box = {.x_min = 0, .x_max = 25, .y_min = 2, .y_max = 15};
    fixture.hitRegions.seekRailBox = {.x_min = 30, .x_max = 50, .y_min = 18, .y_max = 18};
    auto previews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&previews](std::chrono::milliseconds const elapsed) noexcept { previews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 50, .y = 18})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 5, .y = 5})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 5, .y = 5})));

    CHECK(previews.size() == 2);
    CHECK(previews.back() == std::chrono::milliseconds{0});
    auto const released = playback.snapshot().transport;
    CHECK(released.finalSeekRevision.value == before.finalSeekRevision.value + 1);
    CHECK(released.elapsed == std::chrono::milliseconds{0});
    CHECK_FALSE(fixture.shell.isNavigationFocused());
    controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 50, .y = 18}));
    CHECK(previews.size() == 2);
    CHECK(playback.snapshot().transport.finalSeekRevision == released.finalSeekRevision);
  }

  TEST_CASE("EventController - teardown cancellation stabilizes an active seek drag")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& playback = fixture.runtime.playback();
    playback.commands().pause();
    auto const before = playback.snapshot().transport;
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 30, .y = 1};
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 1};

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(seekPreviews.size() == 1);
    CHECK(seekPreviews[0] == before.duration);
    CHECK(playback.snapshot().transport.finalSeekRevision == before.finalSeekRevision);

    controller.cancelTransientInteractions();

    auto const stabilized = playback.snapshot().transport;
    CHECK(stabilized.elapsed == before.elapsed);
    CHECK(stabilized.finalSeekRevision.value == before.finalSeekRevision.value + 1);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(playback.snapshot().transport.finalSeekRevision == stabilized.finalSeekRevision);
  }

  TEST_CASE("EventController - a stale seek target cannot seek a current track of unknown duration")
  {
    auto fixture = EventControllerFixture{};
    // A one-frame whole file has a zero-millisecond duration.
    auto const bytes = ao::test::wav::makeWav(ao::test::wav::Spec{
      .sampleRate = 44100,
      .audioData = std::vector<std::uint8_t>(2, 0x21),
    });
    auto const file = ao::test::TempFile{bytes, ".wav"};
    std::filesystem::copy_file(file.path, fixture.runtime.musicRoot() / "unknown.wav");
    auto const trackId = fixture.addTrack(library::test::TrackSpec{.title = "Unknown duration", .uri = "unknown.wav"});
    auto library = fixture.makeLibrary();
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.commands().startFromView(library.activeViewId(), trackId));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    auto const before = playback.snapshot().transport;
    REQUIRE(before.occurrenceId.value != 0);
    REQUIRE(before.duration == std::chrono::milliseconds::zero());

    fixture.hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1})));
    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 25, .y = 1})));
    CHECK(seekPreviews.empty());
    CHECK(playback.snapshot().transport.finalSeekRevision == before.finalSeekRevision);
  }

  TEST_CASE("EventController - modal overlays block seek rail mouse clicks")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = fixture.runtime.playback().events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    fixture.shell.openOverlay(Overlay::Help);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1};

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(seekPreviews.empty());
  }

  TEST_CASE("EventController - text input blocks seek rail mouse clicks")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = fixture.runtime.playback().events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("/")));
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 1};

    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    CHECK(seekPreviews.empty());
  }

  TEST_CASE("EventController - modal overlays cancel active seek rail drags")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto& hitRegions = fixture.hitRegions;
    hitRegions.seekRailBox = ftxui::Box{.x_min = 10, .x_max = 30, .y_min = 1, .y_max = 1};
    auto& playback = fixture.runtime.playback();
    auto seekPreviews = std::vector<std::chrono::milliseconds>{};
    auto const previewSub = playback.events().onSeekPreview(
      [&seekPreviews](std::chrono::milliseconds const elapsed) noexcept { seekPreviews.push_back(elapsed); });
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 1};
    auto const drag = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 1};
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 1};

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(seekPreviews.size() == 1);
    CHECK(seekPreviews[0] == std::chrono::milliseconds{0});

    fixture.shell.openOverlay(Overlay::Help);
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", drag)));
    CHECK(seekPreviews.size() == 1);
    CHECK(playback.snapshot().transport.elapsed == std::chrono::milliseconds{0});

    fixture.shell.closeOverlay();
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(seekPreviews.size() == 1);
  }
} // namespace ao::tui::test
