// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "audio/testing/AudioFixtureSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/command/CommandPalettePanel.h"
#include "tui/command/GoToMenu.h"
#include "tui/input/EventController.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryTrackRows.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/utility/Path.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    void focus(LibraryController& library, TrackId const id)
    {
      auto const optIndex = library.tracks().indexOf(id);
      REQUIRE(optIndex);
      library.setSelectedTrackIndex(static_cast<std::int32_t>(*optIndex));
    }

    void startPlaying(EventControllerFixture& fixture, LibraryController const& library, TrackId const id)
    {
      fixture.addReadyAudioProvider();
      REQUIRE(fixture.runtime.playback().commands().startFromView(library.activeViewId(), id));
      REQUIRE(fixture.tryWaitForPlayback(id));
    }

    std::unordered_set<TrackId> focusedGroup(LibraryController const& library)
    {
      auto const row = static_cast<std::size_t>(library.selectedTrack());
      auto const group =
        std::ranges::find_if(library.sections(),
                             [row](TrackSection const& section)
                             { return row >= section.rowBegin && row < section.rowBegin + section.rowCount; });
      REQUIRE(group != library.sections().end());
      auto const ids = library.tracks().ids().subspan(group->rowBegin, group->rowCount);
      return {ids.begin(), ids.end()};
    }
  } // namespace

  TEST_CASE("Recording navigation - menu and palette distinguish playback from the cursor and marks")
  {
    auto const [key, command] = GENERATE(Catch::Generators::table<char, std::string_view>({
      {'a', "artist"},
      {'b', "album"},
      {'c', "composer"},
      {'w', "work"},
      {'A', "focused artist"},
      {'B', "focused album"},
      {'C', "focused composer"},
      {'W', "focused work"},
    }));
    auto const palette = GENERATE(false, true);
    CAPTURE(key, command, palette);
    auto fixture = EventControllerFixture{};
    auto const playing = fixture.addTrack(library::test::TrackSpec{
      .title = "Playing",
      .artist = "soloist",
      .composer = "Beethoven",
      .work = "Symphony No. 5",
      .uri = audio::test::requireAudioFixture("basic_metadata.flac").string(),
    });
    auto const focused = fixture.addTrack(
      {.title = "Browse here", .artist = "Soloist", .album = "Live", .composer = "Mahler", .work = "Symphony No. 5"});
    auto const other =
      fixture.addTrack({.title = "Studio", .artist = "Soloist", .composer = "MAHLER", .work = "SYMPHONY NO. 5"});
    auto const marked =
      fixture.addTrack({.title = "Browse mark", .artist = "Soloist Ensemble", .composer = "Mozart", .work = "Requiem"});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs));
    startPlaying(fixture, library, playing);
    auto const occurrence = currentPlayback(fixture).transport.occurrenceId;
    auto const preferences = fixture.listPresentations.snapshot();
    enterQuickFilter(events, "Browse");
    REQUIRE(library.tracks().size() == 2);
    auto const previous = library.activeViewId();
    focus(library, marked);
    library.toggleFocusedMark();
    focus(library, focused);
    REQUIRE(library.markedIds() == std::unordered_set<TrackId>{marked});
    press(events, 'D');
    REQUIRE(fixture.shell.isDetailFocused());

    if (palette)
    {
      enterCommand(events, command);
    }
    else
    {
      press(events, 'g');
      press(events, key);
    }

    REQUIRE(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.shell.isTracksFocused());
    CHECK(fixture.shell.isDetailVisible());
    CHECK(library.currentListId() == rt::kAllTracksListId);
    CHECK(fixture.listPresentations.snapshot() == preferences);
    CHECK(currentPlayback(fixture).transport.occurrenceId == occurrence);

    if (key == 'a')
    {
      CHECK(library.filterDraft() == "$artist = \"soloist\"");
      REQUIRE(library.tracks().size() == 1);
      CHECK(library.tracks().front().id == playing);
    }
    else if (key == 'A')
    {
      CHECK(library.filterDraft() == "$artist = \"Soloist\"");
      auto const ids = library.tracks().ids();
      CHECK(std::unordered_set<TrackId>(ids.begin(), ids.end()) == std::unordered_set<TrackId>{focused, other});
    }
    else
    {
      auto const current = key == 'b' || key == 'c' || key == 'w';
      CHECK(library.filterDraft().empty());
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == (current ? playing : focused));

      if (key == 'b' || key == 'B')
      {
        CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
      }
      else
      {
        auto const work = key == 'w' || key == 'W';
        CHECK(library.activePresentation().isPreset(work ? rt::BuiltinPreset::ClassicalWorks
                                                         : rt::BuiltinPreset::ClassicalComposers));
        auto const mahler = std::unordered_set{focused, other};
        auto const beethoven = std::unordered_set{playing};
        CHECK(focusedGroup(library) == (current ? beethoven : mahler));
        press(events, current ? '}' : '{');
        CHECK(focusedGroup(library) == (current ? mahler : beethoven));
      }
    }

    press(events, 'g');
    press(events, '[');
    CHECK(library.activeViewId() == previous);
    CHECK(library.filterDraft() == "Browse");
    CHECK(currentPlayback(fixture).transport.nowPlaying.trackId == playing);
  }

  TEST_CASE("Recording navigation - visual selection cannot redirect a history step")
  {
    auto const forward = GENERATE(false, true);
    auto fixture = EventControllerFixture{};
    fixture.addTrack({.title = "Target", .work = "Mass"});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    enterQuickFilter(events, "Target");
    auto const filtered = library.activeViewId();
    press(events, 'g');
    press(events, 'W');
    auto const grouped = library.activeViewId();
    REQUIRE(filtered != grouped);

    if (forward)
    {
      REQUIRE(library.navigateHistory(false));
    }

    press(events, 'v');
    REQUIRE(library.isVisualSelectionActive());
    press(events, 'g');
    press(events, forward ? ']' : '[');
    CHECK_FALSE(library.isVisualSelectionActive());
    CHECK(library.activeViewId() == (forward ? grouped : filtered));
    CHECK(library.filterDraft() == (forward ? "" : "Target"));
    CHECK(library.canNavigateForward() == !forward);
  }

  TEST_CASE("Recording navigation - a group jump publishes only the requested recording")
  {
    auto fixture = EventControllerFixture{};
    fixture.addTrack({.title = "Earlier", .composer = "Bach", .work = "Concerto"});
    auto const target = fixture.addTrack({.title = "Target", .composer = "Mozart", .work = "Requiem"});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    enterQuickFilter(events, "Target");
    press(events, 'v');
    auto changes = std::vector<std::vector<TrackId>>{};
    auto const sub = fixture.runtime.views().onSelectionChanged([&](rt::ViewService::SelectionChanged const& change)
                                                                { changes.push_back(change.selection); });

    press(events, 'g');
    press(events, 'W');
    REQUIRE(library.activePresentation().isPreset(rt::BuiltinPreset::ClassicalWorks));
    REQUIRE(library.selectedTrack() > 0);
    REQUIRE(changes.size() == 1);
    CHECK(changes.front() == std::vector{target});
  }

  TEST_CASE("Recording navigation - jumping to the playing work in the same view keeps the marked selection")
  {
    auto fixture = EventControllerFixture{};
    auto const marked = fixture.addTrack({.title = "Marked", .composer = "Bach", .work = "Concerto"});
    auto const playing = fixture.addTrack({
      .title = "Playing",
      .composer = "Mozart",
      .work = "Requiem",
      .uri = audio::test::requireAudioFixture("basic_metadata.flac").string(),
    });
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs));
    startPlaying(fixture, library, playing);
    focus(library, marked);
    library.toggleFocusedMark();
    auto const view = library.activeViewId();
    auto cursorAtPublication = kInvalidTrackId;
    auto changes = std::vector<std::vector<TrackId>>{};
    auto const sub = fixture.runtime.views().onSelectionChanged(
      [&](rt::ViewService::SelectionChanged const& change)
      {
        cursorAtPublication = library.focusedTrackId();
        changes.push_back(change.selection);
      });

    press(events, 'g');
    press(events, 'w');
    CHECK(library.activeViewId() == view);
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::ClassicalWorks));
    CHECK(library.focusedTrackId() == playing);
    CHECK(library.markedIds() == std::unordered_set{marked});
    auto const selection = library.trackSelection();
    CHECK(selection.ids == std::vector{marked});
    CHECK(selection.scope == TrackSelectionScope::MarkedWithoutFocus);
    CHECK(cursorAtPublication == playing);
    CHECK(changes == std::vector<std::vector<TrackId>>{{marked}});
  }

  TEST_CASE("Recording navigation - an oversized artist filter preserves the view and marks")
  {
    auto fixture = EventControllerFixture{};
    auto const target = fixture.addTrack({.title = "Target", .artist = std::string(65530, 'A')});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeFilterEvents(library, {});
    focus(library, target);
    press(events, 'v');
    auto const before = fixture.runtime.workspace().snapshot();

    SECTION("Go to menu")
    {
      press(events, 'g');
      press(events, 'A');
    }

    SECTION("The palette checks the filter only on execution")
    {
      typeCommand(events, "focused artist");
      REQUIRE(fixture.shell.commandCompletion());
      CHECK(events.commandHint().empty());
      REQUIRE(events.tryHandleEvent(ftxui::Event::Return));
    }

    CHECK(lastNotification(fixture) == "Artist filter failed");
    CHECK(fixture.runtime.workspace().snapshot() == before);
    CHECK_FALSE(library.canNavigateBack());
    CHECK(library.isVisualSelectionActive());
    CHECK(library.markedIds() == std::unordered_set{target});
    CHECK(library.focusedTrackId() == target);
  }

  TEST_CASE("Recording navigation - the menu identifies an untitled recording by its filename")
  {
    auto fixture = EventControllerFixture{};
    auto const target = fixture.addTrack({.title = ""});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    focus(library, target);
    auto const* row = library.selectedTrackRow();
    REQUIRE(row != nullptr);
    REQUIRE(row->title.empty());
    REQUIRE(row->optUriPath);
    auto const fileName = utility::pathToUtf8(row->optUriPath->filename());
    press(events, 'g');
    auto const menu = renderText(goToMenu(library.textCatalog(), events.goToMenuState(), "g", 0, 60), 60);
    CHECK(menu.contains("Focused track · " + fileName));
  }

  TEST_CASE("Recording navigation - palette explains missing targets before execution")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeFilterEvents(library, {});
    auto const render = [&]
    {
      return renderText(commandPalettePanel(
                          library.textCatalog(), fixture.shell, defaultKeymapPlan(), 37, nullptr, events.commandHint()),
                        37);
    };

    SECTION("Moving from playback to a valid focused artist restores the history hint")
    {
      typeCommand(events, "artist");
      CHECK(render().contains("No current track"));
      REQUIRE(events.tryHandleEvent(ftxui::Event::ArrowDown));
      CHECK(render().contains("Ctrl+P/N history"));
    }

    SECTION("Missing fields explain why the command cannot open a target before and after Enter")
    {
      auto const [command, reason] = GENERATE(Catch::Generators::table<std::string_view, std::string_view>({
        {"focused artist", "No artist to open"},
        {"focused composer", "No composer to open"},
        {"focused work", "No work to open"},
      }));
      focus(library, fixture.addTrack({.title = "Incomplete", .artist = ""}));
      typeCommand(events, command);
      CHECK(render().contains(reason));
      REQUIRE(events.tryHandleEvent(ftxui::Event::Return));
      CHECK(lastNotification(fixture) == reason);
      CHECK_FALSE(library.canNavigateBack());
    }
  }

  TEST_CASE("Recording navigation - a work without a composer has its own group")
  {
    auto fixture = EventControllerFixture{};
    auto const anonymous = fixture.addTrack(library::test::TrackSpec{
      .title = "Anonymous",
      .work = "Mass",
      .uri = audio::test::requireAudioFixture("basic_metadata.flac").string(),
    });
    auto const another = fixture.addTrack({.title = "Another", .work = "MASS"});
    fixture.addTrack({.title = "Attributed", .composer = "Byrd", .work = "Mass"});
    auto const untitled = fixture.addTrack({.title = "Untitled", .composer = "Byrd"});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    startPlaying(fixture, library, anonymous);
    focus(library, untitled);
    auto const previous = library.activeViewId();
    press(events, 'D');
    press(events, 'g');

    SECTION("Missing playing composer does not fall back to the cursor")
    {
      press(events, 'c');
      REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
      CHECK(library.activeViewId() == previous);
      press(events, 'w');
      REQUIRE(fixture.shell.overlay() == Overlay::None);
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == anonymous);
      CHECK(focusedGroup(library) == std::unordered_set<TrackId>{anonymous, another});
    }

    SECTION("Missing focused work does not fall back to playback")
    {
      press(events, 'W');
      REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
      CHECK(fixture.shell.isDetailFocused());
      CHECK(library.activeViewId() == previous);
      press(events, 'C');
      REQUIRE(fixture.shell.overlay() == Overlay::None);
      CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::ClassicalComposers));
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == untitled);
    }
  }
} // namespace ao::tui::test
