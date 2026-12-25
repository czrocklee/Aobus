// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/playback/PlaybackPanel.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackSection.h"
#include <ao/CoreIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/Transport.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("EventController - named playback commands route to transport actions")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "play");
    REQUIRE(fixture.tryWaitForPlayback(library.tracks()[library.selectedTrack()].id));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == library.tracks()[library.selectedTrack()].id);

    REQUIRE(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    enterCommand(controller, "toggle");
    auto const paused = currentPlayback(fixture).transport;
    CHECK(paused.nowPlaying.trackId == library.tracks()[library.selectedTrack()].id);
    REQUIRE(paused.transport == audio::Transport::Paused);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const cursorTrack = library.selectedTrackRow()->id;
    REQUIRE(cursorTrack != paused.nowPlaying.trackId);
    fixture.observedPositionRevision = paused.positionRevision;
    enterCommand(controller, "play");
    REQUIRE(fixture.tryWaitForPlayback(cursorTrack));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);

    enterCommand(controller, "stop");
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
  }

  TEST_CASE("EventController - clicking the soul button toggles playback")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    auto renderScreen = ftxui::Screen::Create(ftxui::Dimension::Fixed(80), ftxui::Dimension::Fixed(1));
    auto const playbackSnapshot = currentPlayback(fixture);
    ftxui::Render(renderScreen,
                  playbackBar(ao::test::englishMessageCatalog(),
                              PlaybackBarViewState{
                                .playbackState = &playbackSnapshot.transport,
                                .soulButtonBox = &hitRegions.soulButtonBox,
                                .terminalColumns = 80,
                              }));
    auto controller = fixture.makeEvents(library);

    REQUIRE(hitRegions.soulButtonBox.x_min < hitRegions.soulButtonBox.x_max);

    auto const clickSoulButton = ftxui::Mouse{
      .button = ftxui::Mouse::Left,
      .motion = ftxui::Mouse::Pressed,
      .x = hitRegions.soulButtonBox.x_min,
      .y = hitRegions.soulButtonBox.y_min,
    };
    REQUIRE(library.selectedTrack() == 0);
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const initialTrack = library.selectedTrackRow()->id;
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoulButton)));
    REQUIRE(fixture.tryWaitForPlayback(initialTrack));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == initialTrack);

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoulButton)));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Paused);

    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickSoulButton)));
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == initialTrack);
  }

  TEST_CASE("EventController - playback is unavailable while the filter leaves no track cursor")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE_FALSE(library.tracks().empty());

    auto& actions = controller.playbackActions();
    REQUIRE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    library.setFilterDraft({.text = "No such track"});
    REQUIRE(library.applyFilter());
    REQUIRE(library.tracks().empty());
    CHECK_FALSE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    CHECK_FALSE(actions.isCapable(uimodel::PlaybackCommand::Play));
    auto const notificationsBeforePlay = notificationCount(fixture);
    CHECK_FALSE(actions.tryExecute(uimodel::PlaybackCommand::Play));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(notificationCount(fixture) == notificationsBeforePlay);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == kInvalidTrackId);
    CHECK(notificationCount(fixture) == notificationsBeforePlay + 1);
    CHECK(lastNotification(fixture) == "Playback control unavailable");

    library.setFilterDraft({});
    REQUIRE(library.applyFilter());
    REQUIRE(actions.isEnabled(uimodel::PlaybackCommand::PlayPause));
    auto const* selectedTrack = library.selectedTrackRow();
    REQUIRE(selectedTrack != nullptr);
    auto const trackId = selectedTrack->id;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
  }

  TEST_CASE("EventController - transport starts the track cursor rather than marks or a group boundary")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    fixture.addTrack(library::test::TrackSpec{
      .title = "Grouped",
      .artist = "Artist",
      .album = "Grouped Album",
      .albumArtist = "Artist",
    });
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
    REQUIRE(library.sections().size() == 2);
    auto const pairIt = std::ranges::find(library.sections(), std::size_t{2}, &TrackSection::rowCount);
    REQUIRE(pairIt != library.sections().end());
    library.setSelectedTrackIndex(static_cast<std::int32_t>(pairIt->rowBegin));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const markedTrack = library.selectedTrackRow()->id;
    library.toggleFocusedMark();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const cursorTrack = library.selectedTrackRow()->id;
    REQUIRE(cursorTrack != markedTrack);
    REQUIRE(cursorTrack != library.tracks().front().id);
    REQUIRE(library.selectedTrackIds() == std::vector{markedTrack});

    SECTION("Space starts the cursor")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    }

    SECTION("Play starts the cursor directly")
    {
      auto& actions = controller.playbackActions();
      REQUIRE(actions.isCapable(uimodel::PlaybackCommand::Play));
      REQUIRE(actions.tryExecute(uimodel::PlaybackCommand::Play));
    }

    REQUIRE(fixture.tryWaitForPlayback(cursorTrack));
    CHECK(currentPlayback(fixture).transport.nowPlaying.sourceListId == library.currentListId());
  }

  TEST_CASE("EventController - primary play resumes its subject and offset while browsing another list")
  {
    auto fixture = EventControllerFixture{};
    auto const browsingList = fixture.addList("Other list");
    auto library = fixture.makeLibrary();
    auto const sourceList = library.currentListId();
    REQUIRE(browsingList != sourceList);
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto const subject = playback.snapshot().transport.nowPlaying.trackId;
    auto const offset = playback.snapshot().transport.duration / 2;
    playback.commands().pause();
    playback.commands().seek(offset);
    REQUIRE(playback.snapshot().transport.elapsed == offset);
    REQUIRE(library.openList(browsingList));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrackRow() != nullptr);
    auto const browsedTrack = library.selectedTrackRow()->id;
    REQUIRE(browsedTrack != subject);

    SECTION("Paused")
    {
      REQUIRE(playback.snapshot().transport.transport == audio::Transport::Paused);
    }

    SECTION("Restored")
    {
      REQUIRE(fixture.runtime.savePlaybackSession());
      playback.commands().stop();
      auto const restoredRes = fixture.runtime.restorePlaybackSession();
      REQUIRE(restoredRes);
      REQUIRE(restoredRes->restored);
      REQUIRE(playback.snapshot().transport.transport == audio::Transport::Idle);
    }

    REQUIRE(library.currentListId() == browsingList);
    REQUIRE(playback.snapshot().transport.nowPlaying.sourceListId == sourceList);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    REQUIRE(fixture.executor->tryDrainUntil(
      [&] { return playback.snapshot().transport.transport == audio::Transport::Playing; }, std::chrono::seconds{10}));
    CHECK(playback.snapshot().transport.nowPlaying.trackId == subject);
    CHECK(playback.snapshot().transport.nowPlaying.sourceListId == sourceList);
    CHECK(playback.snapshot().transport.elapsed == offset);
    CHECK(library.currentListId() == browsingList);
    REQUIRE(library.selectedTrackRow() != nullptr);
    CHECK(library.selectedTrackRow()->id == browsedTrack);
  }

  TEST_CASE("EventController - unavailable transport command is gated and reported")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(" ")));

    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Warning);
    CHECK(std::get<std::string>(feed.entries.back().message) == "Playback control unavailable");
  }

  TEST_CASE("EventController - Space reports only start failure when the runtime filter excludes the cursor")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    // Commit the filter in the runtime, then press Space before the TUI sees the projection change.
    auto& views = fixture.runtime.views();
    auto const viewId = library.activeViewId();
    REQUIRE(views.setFilter(viewId, R"($title = "Second")"));
    auto const projectionPtr = ao::test::requireValue(views.findTrackListProjection(viewId));
    REQUIRE(projectionPtr->size() == 1);
    auto const* cursor = library.selectedTrackRow();
    REQUIRE(cursor != nullptr);
    REQUIRE_FALSE(projectionPtr->indexOf(cursor->id));
    REQUIRE(controller.playbackActions().isEnabled(uimodel::PlaybackCommand::PlayPause));
    auto const notificationsBefore = notificationCount(fixture);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));

    auto const transport = currentPlayback(fixture).transport;
    CHECK(transport.transport == audio::Transport::Idle);
    CHECK(transport.nowPlaying.trackId == kInvalidTrackId);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == notificationsBefore + 1);
    auto const& warning = feed.entries.back();
    CHECK(warning.severity == rt::NotificationSeverity::Warning);
    CHECK(std::get<std::string>(warning.message) ==
          i18n::requiredText(library.textCatalog(), i18n::SharedMessageId::PlaybackStartFailed));
  }

  TEST_CASE("EventController - idle stop is a silent no-op")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("s")));

    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Idle);
    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("EventController - space reports playback unavailable while the interrupted track waits for its output")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    REQUIRE_FALSE(library.tracks().empty());
    auto& playback = fixture.runtime.playback();
    auto& commands = playback.commands();
    auto const trackId = library.tracks()[0].id;
    REQUIRE(commands.startFromView(library.activeViewId(), trackId));
    REQUIRE(fixture.tryWaitForPlayback(trackId));
    auto controller = fixture.makeEvents(library);
    auto const selected = playback.snapshot().transport.output.selectedDevice;

    commands.setOutputDevice(selected.backendId, audio::DeviceId{"pending-device"}, selected.profileId);

    auto transport = playback.snapshot().transport;
    REQUIRE_FALSE(transport.ready);
    REQUIRE(transport.transport == audio::Transport::Paused);
    auto const notificationCount = fixture.runtime.notifications().feed().entries.size();

    CHECK(controller.tryHandleEvent(ftxui::Event::Character(" ")));

    transport = playback.snapshot().transport;
    CHECK(transport.transport == audio::Transport::Paused);
    CHECK(transport.nowPlaying.trackId == trackId);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == notificationCount + 1);
    CHECK(std::get<std::string>(feed.entries.back().message) == "Playback control unavailable");
  }

  TEST_CASE("EventController - playback shortcuts update controls")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto& commands = playback.commands();
    auto const before = playback.snapshot().transport;

    commands.setVolume(0.50F);
    commands.setMuted(true);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("[")));
    CHECK(playback.snapshot().transport.elapsed == std::chrono::milliseconds{0});
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("]")));
    auto transport = playback.snapshot().transport;
    CHECK(transport.transport == audio::Transport::Playing);
    CHECK(transport.occurrenceId != before.occurrenceId);
    CHECK(transport.nowPlaying.trackId != before.nowPlaying.trackId);
    CHECK(transport.elapsed == std::chrono::milliseconds{0});

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("-")));
    transport = playback.snapshot().transport;
    CHECK(transport.volume.level < 0.50F);
    CHECK(transport.volume.muted);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("+")));
    transport = playback.snapshot().transport;
    CHECK(transport.volume.level > 0.49F);
    CHECK_FALSE(transport.volume.muted);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("s")));
    CHECK(playback.snapshot().transport.nowPlaying.trackId == kInvalidTrackId);
  }

  TEST_CASE("EventController - current track shortcut reveals playback selection")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    REQUIRE(library.selectedTrack() == 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(library.selectedTrack() == 1);
    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    REQUIRE(fixture.tryWaitForPlayback(library.tracks()[1].id));
    REQUIRE(currentPlayback(fixture).transport.nowPlaying.trackId == library.tracks()[1].id);

    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    REQUIRE(library.selectedTrack() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("c")));
    fixture.executor->drain();
    CHECK(library.selectedTrack() == 1);
  }

  TEST_CASE("EventController - one stable mode button cycles every playback preset")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed};
    auto const expected = std::array{
      PlaybackModeChoice{.repeat = rt::RepeatMode::All},
      PlaybackModeChoice{.shuffle = rt::ShuffleMode::On},
      PlaybackModeChoice{.shuffle = rt::ShuffleMode::On, .repeat = rt::RepeatMode::All},
      PlaybackModeChoice{.repeat = rt::RepeatMode::One},
      PlaybackModeChoice{},
    };

    for (std::size_t index = 0; index < expected.size(); ++index)
    {
      auto const choice = expected[index];
      auto const state = currentPlayback(fixture).succession;
      auto const rendered = renderElement(
        playbackBar(
          library.textCatalog(),
          {.succession = &state, .playbackModeBox = &fixture.hitRegions.playbackModeBox, .terminalColumns = 80}),
        80,
        1);
      REQUIRE_FALSE(rendered.text.empty());
      auto const& box = fixture.hitRegions.playbackModeBox;
      REQUIRE(box.x_max - box.x_min + 1 == 6);

      if (index == 0)
      {
        mouse.x = box.x_max;
        mouse.y = box.y_min;
      }

      CHECK(box.Contain(mouse.x, mouse.y));
      mouse.motion = ftxui::Mouse::Moved;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      CHECK(controller.hoveredButton() == HoveredButton::PlaybackMode);
      mouse.motion = ftxui::Mouse::Pressed;
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).succession.shuffle == choice.shuffle);
      CHECK(currentPlayback(fixture).succession.repeat == choice.repeat);
      CHECK(library.selectedTrack() == 0);
    }

    fixture.runtime.playback().commands().setShuffleMode(rt::ShuffleMode::On);
    fixture.runtime.playback().commands().setRepeatMode(rt::RepeatMode::One);
    fixture.executor->drain();
    auto const state = currentPlayback(fixture).succession;
    auto const rendered = renderElement(
      playbackBar(
        library.textCatalog(),
        {.succession = &state, .playbackModeBox = &fixture.hitRegions.playbackModeBox, .terminalColumns = 80}),
      80,
      1);
    REQUIRE(rendered.text.contains("SHF1"));
    auto const& box = fixture.hitRegions.playbackModeBox;
    REQUIRE(box.x_max - box.x_min + 1 == 6);
    REQUIRE(box.Contain(mouse.x, mouse.y));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    fixture.executor->drain();
    CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::Off);
    CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
  }

  TEST_CASE("EventController - mode clicks respect mouse preferences and foreground ownership")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.playbackModeBox = {.x_min = 40, .x_max = 43, .y_min = 0, .y_max = 0};

    auto const checkModesUnchanged = [&fixture]
    {
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::Off);
      CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
    };

    for (auto const column : {40, 42})
    {
      auto mouse = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = column, .y = 0};
      fixture.preferences.mouseEnabled = false;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      fixture.preferences.mouseEnabled = true;
      mouse.button = ftxui::Mouse::Right;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      mouse.button = ftxui::Mouse::Left;
      mouse.motion = ftxui::Mouse::Released;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      mouse.motion = ftxui::Mouse::Moved;
      controller.tryHandleEvent(ftxui::Event::Mouse("", mouse));
      checkModesUnchanged();
      mouse.motion = ftxui::Mouse::Pressed;

      fixture.shell.toggleDetail();
      fixture.hitRegions.detailPanel.box = {.x_min = 0, .x_max = 79, .y_min = 0, .y_max = 10};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      checkModesUnchanged();
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("d")));
      fixture.shell.openOverlay(Overlay::Help);
      fixture.hitRegions.overlayPanel.box = {.x_min = 10, .x_max = 60, .y_min = 2, .y_max = 10};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      CHECK(fixture.shell.overlay() == Overlay::None);
      checkModesUnchanged();
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(":")));
      fixture.hitRegions.inputPanel.box = {.x_min = 10, .x_max = 60, .y_min = 2, .y_max = 10};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
      CHECK_FALSE(fixture.shell.isInputActive());
      checkModesUnchanged();
    }
  }

  TEST_CASE("EventController - unavailable mode click preserves modes and reports the playback warning")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.playbackModeBox = {.x_min = 40, .x_max = 44, .y_min = 0, .y_max = 0};
    auto const beforeNotifications = fixture.runtime.notifications().feed().entries.size();

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 42, .y = 0})));
    fixture.executor->drain();

    auto const& playback = fixture.runtime.playback().snapshot();
    CHECK(playback.succession.shuffle == rt::ShuffleMode::Off);
    CHECK(playback.succession.repeat == rt::RepeatMode::Off);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE(feed.entries.size() == beforeNotifications + 1);
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Warning);
    auto const* message = std::get_if<std::string>(&feed.entries.back().message);
    REQUIRE(message != nullptr);
    CHECK(*message == i18n::requiredText(library.textCatalog(), i18n::SharedMessageId::PlaybackControlUnavailable));
  }

  TEST_CASE("EventController - stale mode targets do not normalize an unrecognized mode")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    fixture.addReadyAudioProvider();
    fixture.executor->drain();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.playbackModeBox = {.x_min = 40, .x_max = 44, .y_min = 0, .y_max = 0};
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.snapshot().transport.ready);

    for (auto const choice : {
           PlaybackModeChoice{.shuffle = static_cast<rt::ShuffleMode>(2)},
           PlaybackModeChoice{.repeat = static_cast<rt::RepeatMode>(3)},
         })
    {
      playback.commands().setPlaybackMode(choice.shuffle, choice.repeat);
      auto const before = playback.snapshot();
      REQUIRE(before.succession.shuffle == choice.shuffle);
      REQUIRE(before.succession.repeat == choice.repeat);

      REQUIRE(controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 42, .y = 0})));
      fixture.executor->drain();

      CHECK(playback.snapshot() == before);
    }
  }

  TEST_CASE("EventController - the mute command and shortcut preserve the volume level")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    fixture.addReadyAudioProvider();
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    auto const level = GENERATE(0.5F, 1.0F);
    playback.commands().setVolume(level);
    REQUIRE_FALSE(playback.snapshot().transport.volume.muted);

    enterCommand(controller, "mute");
    CHECK(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == level);

    fixture.shell.openOverlay(Overlay::Help);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("M")));
    CHECK(fixture.shell.overlay() == Overlay::Help);
    CHECK_FALSE(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == level);
  }

  TEST_CASE("EventController - wheel and keyboard share the configured volume step across mute")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    prepareSeekablePlayback(fixture, library);
    fixture.preferences.volumePercent = 10;
    auto controller = fixture.makeEvents(library);
    auto& playback = fixture.runtime.playback();
    playback.commands().setVolume(1.0F);
    fixture.hitRegions.volumeBox = {.x_min = 70, .x_max = 79, .y_min = 0, .y_max = 0};
    auto mouse = ftxui::Mouse{.button = ftxui::Mouse::WheelDown, .motion = ftxui::Mouse::Pressed, .x = 75, .y = 0};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(playback.snapshot().transport.volume.level == 0.9F);

    mouse.button = ftxui::Mouse::Left;
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", mouse)));
    CHECK(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == 0.9F);

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("+")));
    CHECK_FALSE(playback.snapshot().transport.volume.muted);
    CHECK(playback.snapshot().transport.volume.level == 1.0F);
  }

  TEST_CASE("EventController - browse overlays admit transport while retaining navigation and activation")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    prepareSeekablePlayback(fixture, library);
    auto const track = currentPlayback(fixture).transport.nowPlaying.trackId;

    for (auto const overlay : {
           Overlay::QualityPanel,
           Overlay::Help,
           Overlay::OutputDevices,
           Overlay::PresentationPanel,
           Overlay::Notifications,
         })
    {
      fixture.shell.openOverlay(overlay);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Paused);
      CHECK(fixture.shell.overlay() == overlay);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
      CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == track);
    }

    fixture.shell.openOverlay(Overlay::Help);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::F1));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - text entry and editors own playback letters and space")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    prepareSeekablePlayback(fixture, library);
    fixture.shell.focusNavigation();
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("/")));

    for (auto const* value : {" ", "S", "r", ">"})
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(value)));
    }

    fixture.executor->drain();
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::Off);
    CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
    CHECK(library.navigation().search().matches(" Sr>"));
    CHECK_FALSE(library.navigation().search().matches("Other"));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("e")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(" ")));
    fixture.executor->drain();
    CHECK(currentPlayback(fixture).transport.transport == audio::Transport::Playing);
    CHECK(currentPlayback(fixture).succession.repeat == rt::RepeatMode::Off);
  }

  TEST_CASE("EventController - transport keys change the playback sequence without moving library focus")
  {
    auto fixture = EventControllerFixture{};
    fixture.addReadyAudioProvider();
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const first = library.tracks()[0].id;
    auto const second = library.tracks()[1].id;
    prepareSeekablePlayback(fixture, library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character(">")));
    REQUIRE(fixture.tryWaitForPlayback(second));
    CHECK(library.selectedTrack() == 0);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowLeftCtrl));
    REQUIRE(fixture.tryWaitForPlayback(first));
    CHECK(library.selectedTrack() == 0);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("S")));
    fixture.executor->drain();
    CHECK(currentPlayback(fixture).succession.shuffle == rt::ShuffleMode::On);

    for (auto const repeat : {rt::RepeatMode::All, rt::RepeatMode::One, rt::RepeatMode::Off})
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("r")));
      fixture.executor->drain();
      CHECK(currentPlayback(fixture).succession.repeat == repeat);
    }
  }
} // namespace ao::tui::test
