// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/command/GoToMenu.h"

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "tui/command/Command.h"
#include "tui/command/GoToMenuHitRegions.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusBar.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/input/KeymapModel.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ao::tui::test
{
  TEST_CASE("GoToMenu - prefix navigation preserves playback and traverses view history")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto& playback = fixture.runtime.playback();
    auto const target = library.tracks().front().id;
    REQUIRE(playback.commands().startFromView(library.activeViewId(), target));
    REQUIRE(fixture.tryWaitForPlayback(target));
    library.setFilterDraft({.text = "Second"});
    REQUIRE(library.applyFilter());
    auto const previous = library.activeViewId();
    press(events, 'g');
    CHECK(fixture.shell.overlay() == Overlay::GoTo);
    CHECK(library.activeViewId() == previous);

    SECTION("Track suffix reveals the playing subject")
    {
      press(events, 't');
      fixture.executor->drain();
      REQUIRE(library.selectedTrackRow() != nullptr);
      CHECK(library.selectedTrackRow()->id == target);
    }

    SECTION("Artist suffix opens exact artist results")
    {
      press(events, 'a');
      CHECK(library.filterDraft() == "$artist = \"Artist\"");
    }

    SECTION("Album suffix opens album groups")
    {
      press(events, 'b');
      CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    }

    SECTION("Menu selection activates with Enter")
    {
      REQUIRE(events.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(events.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.filterDraft() == "$artist = \"Artist\"");
    }

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(playback.snapshot().transport.nowPlaying.trackId == target);
    auto const destination = library.activeViewId();
    press(events, 'g');
    press(events, '[');
    CHECK(library.activeViewId() == previous);
    press(events, 'g');
    press(events, ']');
    CHECK(library.activeViewId() == destination);
  }

  TEST_CASE("GoToMenu - unavailable actions and cancellation never leak into workspace keys")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    library.toggleVisualSelection();
    auto const previous = library.activeViewId();
    press(events, 'g');

    SECTION("Missing playback leaves the menu open")
    {
      press(events, 'a');
      CHECK(fixture.shell.overlay() == Overlay::GoTo);
      REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    }

    SECTION("Unavailable forward history leaves the menu open")
    {
      press(events, ']');
      CHECK(fixture.shell.overlay() == Overlay::GoTo);
      REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    }

    SECTION("An unrelated quit key only cancels the prefix")
    {
      press(events, 'Q');
      CHECK(fixture.exitRequestCount == 0);
    }

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(library.isVisualSelectionActive());
    CHECK(library.activeViewId() == previous);
    REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    CHECK_FALSE(library.isVisualSelectionActive());
  }

  TEST_CASE("GoToMenu - changing the playing track cannot retarget a suffix or Enter across a redraw")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.addReadyAudioProvider();
    auto const first = library.tracks().front().id;
    auto const next = library.tracks().back().id;
    auto& playback = fixture.runtime.playback();
    REQUIRE(playback.commands().startFromView(library.activeViewId(), first));
    REQUIRE(fixture.tryWaitForPlayback(first));
    press(events, 'g');
    auto& hit = fixture.hitRegions.goToMenu;
    auto const initial =
      renderElement(goToMenu(ao::test::englishMessageCatalog(), events.goToMenuState(), "g", 0, 60, &hit), 60, 20);
    REQUIRE(initial.text.contains("Now playing · First"));
    REQUIRE(playback.commands().startFromView(library.activeViewId(), next));
    REQUIRE(fixture.tryWaitForPlayback(next));

    SECTION("Returning to the same track does not revive the old occurrence")
    {
      REQUIRE(playback.commands().startFromView(library.activeViewId(), first));
      REQUIRE(fixture.tryWaitForPlayback(first));
      REQUIRE(playback.snapshot().transport.occurrenceId != hit.state.occurrenceId);
      press(events, 'a');
    }

    SECTION("An artist suffix before repaint does not follow playback")
    {
      press(events, 'a');
    }

    SECTION("Enter after repaint does not reveal the new track")
    {
      auto const state = events.goToMenuState();
      CHECK_FALSE(canActivateGoTo(state, CommandAction::RevealCurrentTrack));
      auto const stale = renderElement(goToMenu(ao::test::englishMessageCatalog(), state, "g", 0, 60, &hit), 60, 20);
      CHECK(stale.text.contains("Now playing · Navigation target unavailable"));
      REQUIRE(events.tryHandleEvent(ftxui::Event::Return));
    }

    CHECK(fixture.shell.overlay() == Overlay::GoTo);
    CHECK(library.focusedTrackId() == first);
    CHECK(library.filterDraft().empty());
    REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    press(events, 'g');
    press(events, 'b');
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(library.focusedTrackId() == playback.snapshot().transport.nowPlaying.trackId);
  }

  TEST_CASE("GoToMenu - a press before the first layout cannot open Views underneath")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    auto& views = fixture.hitRegions.presentationButtonBox;
    renderElement(
      style::titledPanel("", ftxui::text("Tracks"), {.leftFooter = {.label = "view", .value = "Songs", .box = &views}}),
      60,
      5);
    press(events, 'g');
    REQUIRE(fixture.hitRegions.overlayPanel.box.IsEmpty());
    REQUIRE(events.tryHandleEvent(clickBox(views)));
    REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
    REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(events.tryHandleEvent(clickBox(views)));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
  }

  TEST_CASE("GoToMenu - reopened focused artist rows and chips require a repaint before switching tracks")
  {
    auto const footer = GENERATE(false, true);
    CAPTURE(footer);
    auto fixture = EventControllerFixture{};
    auto const first = fixture.addTrack({.title = "Old", .artist = "First artist"});
    auto const next = fixture.addTrack({.title = "New", .artist = "Second artist"});
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    auto& regions = fixture.hitRegions;
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const paintArtist = [&]
    {
      auto const state = events.goToMenuState();
      auto const frame =
        renderElement(ftxui::vbox({
                        mousePanel(goToMenu(catalog, state, "g", 0, 60, &regions.goToMenu), regions.overlayPanel),
                        goToHintBar(catalog, state, 60, &regions.goToStatus),
                      }),
                      60,
                      21);
      auto const& rows = footer ? regions.goToStatus.rows : regions.goToMenu.rows;
      auto const artist = std::ranges::find(rows, CommandAction::OpenFocusedArtist, &GoToMenuRowHitRegion::action);
      REQUIRE(artist != rows.end());
      REQUIRE_FALSE(artist->box.IsEmpty());
      auto const& key = frame.screen.PixelAt(artist->box.x_min, artist->box.y_min);
      REQUIRE(key.character == "A");
      REQUIRE_FALSE(key.dim);
      return artist->box;
    };

    REQUIRE(library.revealTrack(first));
    press(events, 'g');
    REQUIRE(events.goToMenuState().focused.artist == "First artist");
    auto const oldBox = paintArtist();
    REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    REQUIRE(library.revealTrack(next));
    press(events, 'g');
    REQUIRE(events.goToMenuState().focused.artist == "Second artist");
    REQUIRE(events.tryHandleEvent(clickBox(oldBox)));
    REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
    CHECK(library.filterDraft().empty());
    CHECK_FALSE(library.canNavigateBack());

    auto const newBox = paintArtist();
    REQUIRE(events.tryHandleEvent(clickBox(newBox)));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(library.filterDraft() == "$artist = \"Second artist\"");
  }

  TEST_CASE("GoToMenu - a changed cursor invalidates both keyboard and painted focused actions")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    press(events, 'g');
    auto& hit = fixture.hitRegions.goToMenu;
    renderElement(goToMenu(ao::test::englishMessageCatalog(), events.goToMenuState(), "g", 0, 60, &hit), 60, 20);
    fixture.hitRegions.overlayPanel.box = {.x_min = 0, .x_max = 59, .y_min = 0, .y_max = 19};
    auto const album = std::ranges::find(hit.rows, CommandAction::OpenFocusedAlbum, &GoToMenuRowHitRegion::action);
    REQUIRE(album != hit.rows.end());
    REQUIRE(canActivateGoTo(hit.state, album->action));
    library.moveTrackSelection(1);
    REQUIRE(library.focusedTrackId() != hit.state.focused.trackId);
    REQUIRE(events.tryHandleEvent(clickBox(album->box)));
    REQUIRE(fixture.shell.overlay() == Overlay::GoTo);
    press(events, 'B');
    CHECK(fixture.shell.overlay() == Overlay::GoTo);
    CHECK_FALSE(library.canNavigateBack());
  }

  TEST_CASE("GoToMenu - an edit to the same track cannot replace a displayed artist")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    auto const id = library.focusedTrackId();
    press(events, 'g');
    REQUIRE(events.goToMenuState().focused.artist == "Artist");
    rt::test::updateRuntimeTrack(
      *fixture.runtimeOwnerPtr,
      id,
      [](library::test::TrackSpec& spec) { spec.artist = "Replacement"; },
      [&] { fixture.executor->drain(); });
    REQUIRE(library.focusedTrackId() == id);
    press(events, 'A');
    CHECK(fixture.shell.overlay() == Overlay::GoTo);
    CHECK_FALSE(canActivateGoTo(events.goToMenuState(), CommandAction::OpenFocusedArtist));
    CHECK(library.filterDraft().empty());
    REQUIRE(events.tryHandleEvent(ftxui::Event::Escape));
    press(events, 'g');
    press(events, 'A');
    CHECK(library.filterDraft() == "$artist = \"Replacement\"");
  }

  TEST_CASE("GoToMenu - text input retains printable prefix keys")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    fixture.shell.beginInput(ShellInputMode::QuickFilter, ShellInputDraft{});
    press(events, 'g');
    press(events, 'a');
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(fixture.shell.inputDraft() == "ga");
  }

  TEST_CASE("GoToMenu - configurable prefix and direct actions share executable hints")
  {
    auto model = uimodel::KeymapModel{defaultKeymap()};
    model.applyOverrides({{"tui.navigation.openGoTo", {"Z"}}});
    auto const plan = KeymapPlan{model};
    CHECK(commandShortcut(plan, CommandAction::OpenGoTo) == "z");
    CHECK(commandShortcut(plan, CommandAction::OpenCurrentArtist) == "z a");
    CHECK(commandShortcut(plan, CommandAction::OpenCurrentAlbum) == "z b");
    CHECK(commandShortcut(plan, CommandAction::Back) == "z [");
    CHECK(commandShortcut(plan, CommandAction::Forward) == "z ]");
    CHECK(commandShortcut(plan, CommandAction::RevealCurrentTrack) == "c");
    CHECK_FALSE(plan.actionFor(ftxui::Event::Character('g')));
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library, plan);
    fixture.shell.focusNavigation();
    press(events, 'z');
    CHECK(fixture.shell.overlay() == Overlay::GoTo);
    model.applyOverrides({{"tui.navigation.openGoTo", {}}, {"tui.navigation.currentArtist", {"F4"}}});
    auto const directPlan = KeymapPlan{model};
    CHECK(commandShortcut(directPlan, CommandAction::OpenCurrentArtist) == "F4");
    CHECK(commandShortcut(directPlan, CommandAction::OpenCurrentAlbum).empty());
    model.applyOverrides({{"tui.shell.toggleAudioQuality", {"G"}}});
    auto const legacyPlan = KeymapPlan{model};
    CHECK(legacyPlan.actionFor(ftxui::Event::Character('g')) == KeyAction::ToggleAudioPipeline);
    CHECK(commandShortcut(legacyPlan, CommandAction::OpenCurrentArtist).empty());
  }

  TEST_CASE("GoToMenu - focused work remains visible in a short localized menu with no prefix binding")
  {
    auto const* locale = GENERATE("en", "zh-Hans", "zh-Hant", "ja", "de", "fr", "es");
    auto const catalog = ao::test::messageCatalog(locale);
    auto const state = GoToMenuState{.focused = {.trackId = TrackId{8}, .title = "曲目", .work = "Mass"}};
    auto hit = GoToMenuHitRegions{};
    auto const menu = renderElement(goToMenu(catalog, state, {}, 8, 32, &hit), 32, 9);
    INFO(menu.text);
    CHECK(menu.text.contains(":goto"));
    CHECK(menu.text.contains("Mass"));
    auto const work = std::ranges::find(hit.rows, CommandAction::OpenFocusedWork, &GoToMenuRowHitRegion::action);
    REQUIRE(work != hit.rows.end());
    REQUIRE(work->box.y_min > 0);
    REQUIRE(work->box.y_min < 8);
    CHECK(menu.screen.PixelAt(work->box.x_min, work->box.y_min).character == "W");
  }

  TEST_CASE("GoToMenu - idle headings distinguish missing playback and selection")
  {
    auto const menu = renderText(goToMenu(ao::test::englishMessageCatalog(), {}, "g", 0, 60), 60);
    CHECK(menu.contains("Now playing · No current track"));
    CHECK(menu.contains("Focused track · No track selected"));
    CHECK_FALSE(menu.contains("Navigation target unavailable"));
  }

  TEST_CASE("GoToMenu - footer separates subjects without clipping their labels")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const compact = renderText(goToHintBar(catalog, {}, 100), 100);
    CHECK(compact.contains("Now playing: t · a · b · c · w │ Focused track: A · B · C · W │ [ · ]"));
    CHECK_FALSE(compact.contains("…"));
    auto const wide = renderText(goToHintBar(catalog, {}, 164), 164);
    CHECK(wide.contains("Now playing: t track · a Artist"));
    CHECK(wide.contains("│ Focused track: A Artist · B Album · C Composer · W Work │"));
  }

  TEST_CASE("GoToMenu - status hints paint only whole targets")
  {
    auto const [columns, expectedRows] = GENERATE(Catch::Generators::table<std::int32_t, std::size_t>({
      {1, 0},  {2, 0},  {3, 0},  {6, 0},  {7, 1},  {10, 1},  {11, 2},  {14, 2},  {15, 3},  {18, 3},   {19, 4},
      {22, 4}, {23, 5}, {24, 5}, {35, 8}, {40, 9}, {46, 10}, {47, 11}, {48, 11}, {80, 11}, {120, 11}, {140, 11},
    }));
    auto const* locale = GENERATE("en", "zh-Hans", "ja", "de", "fr", "es", "zh-Hant");
    CAPTURE(locale, columns);
    auto const catalog = ao::test::messageCatalog(locale);
    auto shell = ShellInteractionModel{};
    auto hit = GoToMenuHitRegions{};
    shell.openOverlay(Overlay::GoTo);
    auto const rendered = renderElement(
      statusBar(catalog, {.terminalColumns = columns, .shell = &shell, .goToHitRegions = &hit}, defaultKeymapPlan()),
      columns,
      1);
    INFO(rendered.text);
    REQUIRE(hit.rows.size() == expectedRows);
    CHECK_FALSE(rendered.text.contains("…"));

    if (columns < 3)
    {
      CHECK(hit.cancelBox.IsEmpty());
      CHECK(rendered.text.find_first_not_of(" \n\r") == std::string::npos);
    }
    else
    {
      REQUIRE_FALSE(hit.cancelBox.IsEmpty());
      REQUIRE(hit.cancelBox.x_min >= 0);
      REQUIRE(hit.cancelBox.x_max < columns);
      CHECK(hit.cancelBox.x_max == columns - 1);
      REQUIRE(hit.cancelBox.x_max - hit.cancelBox.x_min + 1 >= 3);
      CHECK(rendered.screen.PixelAt(hit.cancelBox.x_min, 0).character == "E");
      CHECK(rendered.screen.PixelAt(hit.cancelBox.x_min + 1, 0).character == "s");
      CHECK(rendered.screen.PixelAt(hit.cancelBox.x_min + 2, 0).character == "c");
      auto const suffixes = std::string{"tabcwABCW[]"};
      std::int32_t previousEnd = -1;
      std::size_t suffixIndex = 0;

      for (auto const& row : hit.rows)
      {
        REQUIRE_FALSE(row.box.IsEmpty());
        REQUIRE(row.box.x_min >= 0);
        REQUIRE(row.box.x_max < columns);
        CHECK(row.box.x_min > previousEnd);
        CHECK(row.box.x_max < hit.cancelBox.x_min);

        if (expectedRows < suffixes.size())
        {
          CHECK(row.box.x_min == row.box.x_max);
        }

        CHECK(rendered.screen.PixelAt(row.box.x_min, 0).character == std::string(1, suffixes[suffixIndex++]));
        CHECK(rendered.screen.PixelAt(row.box.x_min, 0).dim);
        CHECK_FALSE(canActivateGoTo(hit.state, row.action));
        previousEnd = row.box.x_max;
      }
    }
  }

  TEST_CASE("GoToMenu - resize retires omitted footer targets and retains cancellation")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(library.navigateToArtist("Artist"));
    auto const previous = library.activeViewId();
    press(events, 'g');
    // A painted popover panel away from the status row turns an unmatched status press into an outside dismissal.
    fixture.hitRegions.overlayPanel.box = {.x_min = 0, .x_max = 19, .y_min = 1, .y_max = 4};
    auto& hit = fixture.hitRegions.goToStatus;
    renderElement(goToHintBar(ao::test::englishMessageCatalog(), events.goToMenuState(), 80, &hit), 80, 1);
    REQUIRE(hit.rows.size() == 11);
    auto const narrow =
      renderElement(goToHintBar(ao::test::englishMessageCatalog(), events.goToMenuState(), 20, &hit), 20, 1);
    INFO(narrow.text);
    REQUIRE(hit.rows.size() == 4);
    CHECK(std::ranges::none_of(hit.rows, [](auto const& row) { return row.action == CommandAction::Forward; }));
    REQUIRE_FALSE(hit.cancelBox.IsEmpty());
    REQUIRE(hit.cancelBox.x_min >= 0);
    REQUIRE(hit.cancelBox.x_max < 20);
    REQUIRE(narrow.screen.PixelAt(hit.cancelBox.x_min, 0).character == "E");
    // The leading chip is disabled, so a retained copy of its target would swallow a press and keep Go to open.
    REQUIRE(hit.rows.front().action == CommandAction::RevealCurrentTrack);
    REQUIRE_FALSE(canActivateGoTo(hit.state, hit.rows.front().action));
    auto const formerTrackBox = hit.rows.front().box;
    REQUIRE(formerTrackBox.x_min == 1);
    REQUIRE(narrow.screen.PixelAt(formerTrackBox.x_min, 0).character == "t");

    SECTION("the visible cancel chip closes without navigation")
    {
      REQUIRE(events.tryHandleEvent(clickBox(hit.cancelBox)));
    }

    SECTION("an admitted disabled chip remains inert")
    {
      REQUIRE(events.tryHandleEvent(clickBox(formerTrackBox)));
      CHECK(fixture.shell.overlay() == Overlay::GoTo);
      CHECK(library.activeViewId() == previous);
      REQUIRE(events.tryHandleEvent(clickBox(hit.cancelBox)));
    }

    SECTION("a second resize retires the former track target")
    {
      renderElement(goToHintBar(ao::test::englishMessageCatalog(), events.goToMenuState(), 2, &hit), 2, 1);
      CHECK(hit.rows.empty());
      CHECK(hit.cancelBox.IsEmpty());
      // The same cell now misses every footer target and dismisses as an outside press.
      REQUIRE(events.tryHandleEvent(clickBox(formerTrackBox)));
    }

    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(library.activeViewId() == previous);
  }

  TEST_CASE("GoToMenu - footer targets navigate or cancel and reject stale state")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(library.navigateToArtist("Artist"));
    auto const previous = library.activeViewId();
    press(events, 'g');
    // A real popup bounds the workspace; footer targets remain actionable outside it.
    fixture.hitRegions.overlayPanel.box = {.x_min = 10, .x_max = 65, .y_min = 5, .y_max = 18};
    auto& hit = fixture.hitRegions.goToStatus;
    auto const rendered =
      renderElement(goToHintBar(ao::test::englishMessageCatalog(), events.goToMenuState(), 80, &hit), 80, 1);
    INFO(rendered.text);
    auto const back = std::ranges::find(hit.rows, CommandAction::Back, &GoToMenuRowHitRegion::action);
    REQUIRE(back != hit.rows.end());

    SECTION("Back footer chip navigates")
    {
      REQUIRE(events.tryHandleEvent(clickBox(back->box)));
      CHECK(library.activeViewId() != previous);
      CHECK(fixture.shell.overlay() == Overlay::None);
    }

    SECTION("Cancel closes without navigating and the next frame retires all chips")
    {
      REQUIRE_FALSE(hit.cancelBox.IsEmpty());
      REQUIRE(events.tryHandleEvent(clickBox(hit.cancelBox)));
      CHECK(library.activeViewId() == previous);
      REQUIRE(fixture.shell.overlay() == Overlay::None);
      renderElement(statusBar(library.textCatalog(),
                              {.terminalColumns = 80, .shell = &fixture.shell, .goToHitRegions = &hit},
                              defaultKeymapPlan()),
                    80,
                    1);
      CHECK(hit.rows.empty());
      CHECK(hit.cancelBox.IsEmpty());
    }

    SECTION("Changed rendered state cannot activate a stale chip")
    {
      hit.state.canGoBack = false;
      REQUIRE(events.tryHandleEvent(clickBox(back->box)));
      CHECK(library.activeViewId() == previous);
      CHECK(fixture.shell.overlay() == Overlay::GoTo);
    }
  }

  TEST_CASE("GoToMenu - painted menu targets share navigation with footer and keyboard")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto events = fixture.makeEvents(library);
    REQUIRE(library.navigateToArtist("Artist"));
    auto const previous = library.activeViewId();
    press(events, 'g');
    auto const state = events.goToMenuState();
    auto& menuHit = fixture.hitRegions.goToMenu;
    auto& footerHit = fixture.hitRegions.goToStatus;
    auto const footer = renderElement(goToHintBar(ao::test::englishMessageCatalog(), state, 80, &footerHit), 80, 1);
    auto const menu = renderElement(goToMenu(ao::test::englishMessageCatalog(), state, "z", 9, 60, &menuHit), 60, 20);
    INFO(menu.text);
    CHECK(menu.text.contains("Go to ─ z"));
    CHECK(menu.text.contains("reveal current track"));
    CHECK(menu.text.contains("Focused track · First"));
    CHECK(menu.text.contains("A  Artist · Artist"));
    CHECK(menu.text.contains("W – Work · Unknown Work"));
    REQUIRE(menuHit.rows.size() == 11);
    REQUIRE(footerHit.rows.size() == 11);

    for (auto const& row : menuHit.rows)
    {
      REQUIRE_FALSE(row.box.IsEmpty());
      CHECK(menu.screen.PixelAt(row.box.x_min, row.box.y_min).dim == !canActivateGoTo(state, row.action));
    }

    auto const back = std::ranges::find(menuHit.rows, CommandAction::Back, &GoToMenuRowHitRegion::action);
    REQUIRE(back != menuHit.rows.end());
    fixture.hitRegions.overlayPanel.box = {.x_min = 0, .x_max = 59, .y_min = 0, .y_max = 19};
    REQUIRE(events.tryHandleEvent(clickBox(back->box)));
    CHECK(library.activeViewId() != previous);
    CHECK(fixture.shell.overlay() == Overlay::None);
  }
} // namespace ao::tui::test
