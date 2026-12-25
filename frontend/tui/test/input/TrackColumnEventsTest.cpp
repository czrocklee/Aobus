// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/PresentationPanel.h"
#include "tui/track/TerminalTrackColumnLayout.h"
#include "tui/track/TerminalTrackColumnProjection.h"
#include "tui/track/TrackTable.h"
#include "tui/track/TrackTableHitRegions.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace ao::tui::test
{
  TEST_CASE("EventController - Return resolves sort arguments against eligible completions")
  {
    using enum rt::TrackField;
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third", .year = 1990});
    auto library = fixture.makeLibrary();
    auto const presetId = rt::CustomPresetId{1};
    REQUIRE(fixture.runtime.workspace().addCustomPreset({
      .label = "Sort columns",
      .spec = {.presetId = presetId,
               .sortBy = {{.field = rt::TrackSortField::Title}},
               .visibleFields = {MovementNumber, Movement, Title, Year}},
    }));
    REQUIRE(library.setPresentation(presetId));
    auto const complete = [&library](std::string_view const draft, std::size_t const cursor, bool /*deferQuick*/)
    {
      auto const columns = library.sortableTrackColumns();
      return completeCommandDraft(library.textCatalog(), draft, cursor, {.sortableColumns = columns});
    };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);
    REQUIRE(trackTitles(library) == std::vector<std::string>{"First", "Second", "Third"});

    SECTION("an incomplete ID uses the highlighted eligible column")
    {
      typeCommand(controller, "sort yea");
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "year");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK_FALSE(fixture.shell.isInputActive());
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = Year});
      CHECK(trackTitles(library) == std::vector<std::string>{"Third", "First", "Second"});
    }

    SECTION("an exact ID wins over a different implicit candidate")
    {
      typeCommand(controller, "sort MOVEMENT");
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "movement-number");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = Movement});
    }

    SECTION("explicit navigation can override the exact typed ID")
    {
      typeCommand(controller, "sort MOVEMENT");
      REQUIRE(fixture.shell.commandCompletion());
      REQUIRE(fixture.shell.commandCompletion()->items.front().completion.insertText == "movement-number");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = MovementNumber});
    }

    SECTION("a nonexistent column without candidates still warns")
    {
      auto const before = notificationCount(fixture);
      typeCommand(controller, "sort nonexistent");
      REQUIRE_FALSE(fixture.shell.commandCompletion());
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK_FALSE(fixture.shell.isInputActive());
      CHECK_FALSE(library.activePresentation().optColumnSort);
      REQUIRE(notificationCount(fixture) == before + 1);
      auto const warning = i18n::requiredFormat(
        library.textCatalog(), i18n::SharedMessageId::TrackSortColumnUnavailable, {{"column", "nonexistent"}});
      CHECK(lastNotification(fixture) == warning);
    }

    SECTION("bare sort opens argument choices without sorting")
    {
      enterCommand(controller, "sort");
      CHECK(fixture.shell.isInputActive());
      CHECK(fixture.shell.inputDraft() == "sort ");
      REQUIRE(fixture.shell.commandCompletion());
      CHECK(fixture.shell.commandCompletion()->items.front().completion.insertText == "movement-number");
      CHECK_FALSE(library.activePresentation().optColumnSort);
    }
  }

  TEST_CASE("EventController - the sort command and a header click reverse the same column sort")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    REQUIRE(library.setPresentation(rt::BuiltinPreset::Songs));
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackTableBox = ftxui::Box{.x_min = 0, .x_max = 90, .y_min = 2, .y_max = 18};
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto controller = fixture.makeEvents(library);

    enterCommand(controller, "sort TITLE");
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Title});
    REQUIRE(library.tracks().size() == 2);
    CHECK(library.tracks().front().title == "First");
    CHECK(library.tracks().back().title == "Second");

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 2};
    // Rows did not change, but this hit target still represents a header without the arrow.
    REQUIRE(hitRegions.trackTableRevision == library.trackRowsRevision());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(library.tracks().front().title == "First");
    std::ignore = renderElement(trackTableView(library.textCatalog(),
                                               library.tracks(),
                                               library.selectedTrack(),
                                               kInvalidTrackId,
                                               library.activePresentation(),
                                               {
                                                 .resizeHandles = &hitRegions.trackColumnResizeHandles,
                                                 .tableBox = &hitRegions.trackTableBox,
                                                 .availableColumns = 90,
                                               }),
                                90,
                                8);
    auto const title =
      std::ranges::find(hitRegions.trackColumnResizeHandles, rt::TrackField::Title, &TrackColumnResizeHandle::field);
    REQUIRE(title != hitRegions.trackColumnResizeHandles.end());
    REQUIRE(controller.tryHandleEvent(clickBox(title->box)));
    REQUIRE(library.tracks().size() == 2);
    CHECK(library.tracks().front().title == "Second");
    CHECK(library.tracks().back().title == "First");
    CHECK(fixture.trackColumnResizePreview.layout.empty());

    auto const picker = renderText(presentationPanel(library.textCatalog(),
                                                     library.presentationEntries(),
                                                     library.activePresentation().presetId,
                                                     library.selectedPresentation(),
                                                     defaultKeymapPlan()),
                                   80);
    CHECK(lineIndexContaining(picker, "Songs") == 0);
    CHECK(picker.contains("* Songs"));
  }

  TEST_CASE("EventController - columns with the same sort key keep independent header directions")
  {
    using enum rt::TrackField;
    auto const columns =
      GENERATE((std::array{Movement, MovementNumber}), (std::array{TrackNumber, DisplayTrackNumber}));
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const presetId = rt::CustomPresetId{1};
    REQUIRE(fixture.runtime.workspace().addCustomPreset({
      .label = "Paired columns",
      .spec = {.presetId = presetId, .visibleFields = {columns[0], columns[1]}},
    }));
    REQUIRE(library.setPresentation(presetId));
    auto& hitRegions = fixture.hitRegions;
    auto controller = fixture.makeEvents(library);

    auto const headerBox = [&hitRegions](rt::TrackField const field)
    {
      auto const it = std::ranges::find(hitRegions.trackColumnResizeHandles, field, &TrackColumnResizeHandle::field);
      REQUIRE(it != hitRegions.trackColumnResizeHandles.end());
      return it->box;
    };
    auto const renderTable = [&]
    {
      hitRegions.trackTableRevision = library.trackRowsRevision();
      return renderElement(trackTableView(library.textCatalog(),
                                          library.tracks(),
                                          library.selectedTrack(),
                                          kInvalidTrackId,
                                          library.activePresentation(),
                                          {
                                            .resizeHandles = &hitRegions.trackColumnResizeHandles,
                                            .tableBox = &hitRegions.trackTableBox,
                                            .availableColumns = 80,
                                          }),
                           80,
                           8);
    };
    auto const checkSort = [&](rt::TrackField const column, bool const ascending)
    {
      CHECK(library.activePresentation().optColumnSort ==
            rt::TrackColumnSort{.column = column, .ascending = ascending});
      auto const rendered = renderTable();
      auto const arrow = std::string_view{ascending ? "↑" : "↓"};
      auto const optArrow = findTextCells(rendered.screen, arrow);
      REQUIRE(optArrow);
      CHECK(headerBox(column).Contain(optArrow->x_min, optArrow->y_min));
      CHECK(rendered.text.find(arrow) == rendered.text.rfind(arrow));
      CHECK_FALSE(rendered.text.contains(ascending ? "↓" : "↑"));
    };

    CHECK_FALSE(renderTable().text.contains("↑"));
    REQUIRE(controller.tryHandleEvent(clickBox(headerBox(columns[1]))));
    checkSort(columns[1], true);
    REQUIRE(controller.tryHandleEvent(clickBox(headerBox(columns[1]))));
    checkSort(columns[1], false);

    enterCommand(controller, columns[0] == Movement ? "sort movement" : "sort track-number");
    checkSort(columns[0], true);
    REQUIRE(controller.tryHandleEvent(clickBox(headerBox(columns[1]))));
    checkSort(columns[1], true);
  }

  TEST_CASE("EventController - the painted Japanese Year header sorts on click and resizes on drag")
  {
    using ftxui::Mouse;
    auto fixture = EventControllerFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Third", .year = 1990});
    auto library = fixture.makeLibrary();
    auto const presetId = rt::CustomPresetId{1};
    REQUIRE(fixture.runtime.workspace().addCustomPreset({
      .label = "Year and Title",
      .spec = {.presetId = presetId,
               .sortBy = {{.field = rt::TrackSortField::Title}},
               .visibleFields = {rt::TrackField::Year, rt::TrackField::Title}},
    }));
    REQUIRE(library.setPresentation(presetId));
    auto controller = fixture.makeEvents(library);
    auto& hit = fixture.hitRegions;
    auto const catalog = ao::test::messageCatalog("ja");
    auto const renderTable = [&]
    {
      auto const layout = projectTerminalTrackColumnLayout(
        library.activePresentation(), fixture.trackColumnLayouts.layoutForList(library.currentListId()), 80);
      hit.trackTableRevision = library.trackRowsRevision();
      return renderElement(
        trackTableView(
          catalog,
          library.tracks(),
          library.selectedTrack(),
          kInvalidTrackId,
          library.activePresentation(),
          {.columnLayout = &layout, .resizeHandles = &hit.trackColumnResizeHandles, .tableBox = &hit.trackTableBox}),
        80,
        8);
    };
    auto const rendered = renderTable();
    auto const optLabel = findTextCells(rendered.screen, "年");
    auto const optRule = findTextCells(rendered.screen, "|");
    REQUIRE(optLabel);
    REQUIRE(optRule);
    REQUIRE_FALSE(hit.trackColumnResizeHandles.empty());
    auto const yearHeader = hit.trackColumnResizeHandles.front();
    REQUIRE(yearHeader.field == rt::TrackField::Year);
    CHECK(optLabel->x_min + 1 == yearHeader.box.x_max);
    CHECK(optRule->y_min == optLabel->y_min);
    auto const pointer = [&](Mouse::Motion const motion, std::int32_t const x)
    {
      return controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = motion, .x = x, .y = optLabel->y_min}));
    };

    SECTION("either cell of the wide glyph accepts a stationary sort click")
    {
      auto const x = optLabel->x_min + GENERATE(0, 1);
      REQUIRE(pointer(Mouse::Pressed, x));
      CHECK_FALSE(library.activePresentation().optColumnSort);
      REQUIRE(pointer(Mouse::Released, x));
      CHECK(library.activePresentation().optColumnSort == rt::TrackColumnSort{.column = rt::TrackField::Year});
      CHECK(trackTitles(library) == std::vector<std::string>{"Third", "First", "Second"});
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
    }

    SECTION("both the label and separator can start a resize without sorting")
    {
      auto const fromRule = GENERATE(false, true);
      auto const x = fromRule ? optRule->x_min : optLabel->x_min;

      if (fromRule)
      {
        REQUIRE(pointer(Mouse::Pressed, x));
        REQUIRE(pointer(Mouse::Released, x));
        CHECK_FALSE(library.activePresentation().optColumnSort);
        CHECK(fixture.trackColumnLayouts.snapshot().empty());
      }

      REQUIRE(pointer(Mouse::Pressed, x));
      REQUIRE(pointer(Mouse::Moved, x + 5));
      CHECK_FALSE(fixture.trackColumnResizePreview.layout.empty());
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
      REQUIRE(pointer(Mouse::Released, x + 5));
      CHECK(fixture.trackColumnResizePreview.layout.empty());
      CHECK_FALSE(library.activePresentation().optColumnSort);
      CHECK(trackTitles(library) == std::vector<std::string>{"First", "Second", "Third"});
      renderTable();
      REQUIRE_FALSE(hit.trackColumnResizeHandles.empty());
      CHECK(hit.trackColumnResizeHandles.front().columns == yearHeader.columns + 5);
    }

    SECTION("returning to the label after dragging does not sort")
    {
      auto const x = optLabel->x_min + 1;
      REQUIRE(pointer(Mouse::Pressed, x));
      REQUIRE(pointer(Mouse::Moved, x + 5));
      REQUIRE(pointer(Mouse::Released, x));
      CHECK_FALSE(library.activePresentation().optColumnSort);
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
    }
  }

  TEST_CASE("EventController - column resize previews then commits once on release")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto& columnLayouts = fixture.trackColumnLayouts;
    auto& resizePreview = fixture.trackColumnResizePreview;
    auto changedLists = std::vector<ListId>{};
    auto const changedSub =
      columnLayouts.signalChanged().connect([&](ListId const listId) noexcept { changedLists.push_back(listId); });
    auto controller = fixture.makeEvents(library);

    auto const pressEdge = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", pressEdge)));

    auto const moveRight = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 25, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", moveRight)));
    CHECK(resizePreview.target.listId == rt::kAllTracksListId);
    REQUIRE_FALSE(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());
    CHECK(changedLists.empty());

    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 25, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    CHECK(resizePreview.layout.empty());
    REQUIRE(columnLayouts.snapshot().contains(rt::kAllTracksListId));
    REQUIRE(changedLists.size() == 1);
    CHECK(changedLists[0] == rt::kAllTracksListId);
    auto const committed = projectTerminalTrackColumnLayout(
      library.activePresentation(), columnLayouts.layoutForList(rt::kAllTracksListId), 100);
    auto const title = std::ranges::find(committed.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(title != committed.columns.end());
    CHECK(title->columns == 25);

    auto const moveAfterRelease =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", moveAfterRelease)));
    CHECK(changedLists.size() == 1);
  }

  TEST_CASE("EventController - a same-list refresh hides the old column preview before more input")
  {
    using ftxui::Mouse;
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    fixture.hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const listId = library.currentListId();
    auto const rowsRevision = library.trackRowsRevision();
    auto const displayedLayout = [&]
    {
      auto const& layout = fixture.trackColumnResizePreview.layoutFor(library, fixture.trackColumnLayouts);
      return projectTerminalTrackColumnLayout(
        library.activePresentation(), layout, kTitleResizeHandle.availableColumns);
    };
    auto const original = displayedLayout();

    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Pressed, .x = 20, .y = 2})));
    REQUIRE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Moved, .x = 25, .y = 2})));
    REQUIRE(displayedLayout() != original);

    library.setFilterDraft({.text = "First"});
    REQUIRE(library.applyFilter());
    REQUIRE(library.currentListId() == listId);
    REQUIRE(library.trackRowsRevision() != rowsRevision);
    CHECK(displayedLayout() == original);

    CHECK_FALSE(controller.tryHandleEvent(
      ftxui::Event::Mouse("", {.button = Mouse::Left, .motion = Mouse::Released, .x = 25, .y = 2})));
    CHECK(fixture.trackColumnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - column resize follows a terminal resize during the drag")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);

    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));

    hitRegions.trackColumnResizeHandles = {
      TrackColumnResizeHandle{
        .field = rt::TrackField::Title,
        .box = ftxui::Box{.x_min = 8, .x_max = 26, .y_min = 2, .y_max = 2},
        .columns = 26,
        .availableColumns = 130,
      },
    };
    auto const move = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 25, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", move)));
    auto const preview = projectTerminalTrackColumnLayout(
      library.activePresentation(), resizePreview.layout, hitRegions.trackColumnResizeHandles.front().availableColumns);
    auto const previewTitle = std::ranges::find(preview.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(previewTitle != preview.columns.end());
    CHECK(previewTitle->columns == 25);

    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 25, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    auto const committed = projectTerminalTrackColumnLayout(
      library.activePresentation(), columnLayouts.layoutForList(rt::kAllTracksListId), 130);
    auto const committedTitle =
      std::ranges::find(committed.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(committedTitle != committed.columns.end());
    CHECK(committedTitle->columns == 25);
  }

  TEST_CASE("EventController - interrupted column drag does not swallow the next press")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);

    auto const pressEdge = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", pressEdge)));
    auto const firstMove = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 30, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", firstMove)));
    REQUIRE_FALSE(resizePreview.layout.empty());

    auto const secondPress =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 2, .y = 8};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", secondPress)));
    CHECK(resizePreview.layout.empty());

    auto const staleMove = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 40, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", staleMove)));
    CHECK(columnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - list navigation rolls back an in-flight column preview")
  {
    auto fixture = EventControllerFixture{};
    auto const otherListId = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    auto const move = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 28, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", move)));
    REQUIRE_FALSE(resizePreview.layout.empty());

    openList(library, otherListId);
    auto const release = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 28, .y = 2};
    CHECK_FALSE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));

    CHECK(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - committed column layouts remain scoped to their list")
  {
    auto fixture = EventControllerFixture{};
    auto const otherListId = fixture.addList("Other");
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto controller = fixture.makeEvents(library);
    auto const resizeCurrentList = [&](std::int32_t const releaseX)
    {
      hitRegions.trackTableRevision = library.trackRowsRevision();
      auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
      auto const release =
        ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = releaseX, .y = 2};
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", release)));
    };

    auto const allTracksPresentation = library.activePresentation();
    resizeCurrentList(25);
    openList(library, otherListId);
    CHECK(columnLayouts.layoutForList(otherListId).empty());
    resizeCurrentList(30);

    REQUIRE(columnLayouts.snapshot().size() == 2);
    auto const allTracks =
      projectTerminalTrackColumnLayout(allTracksPresentation, columnLayouts.layoutForList(rt::kAllTracksListId), 100);
    auto const other =
      projectTerminalTrackColumnLayout(library.activePresentation(), columnLayouts.layoutForList(otherListId), 100);
    auto const allTracksTitle =
      std::ranges::find(allTracks.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    auto const otherTitle = std::ranges::find(other.columns, rt::TrackField::Title, &TerminalTrackColumn::field);
    REQUIRE(allTracksTitle != allTracks.columns.end());
    REQUIRE(otherTitle != other.columns.end());
    CHECK(allTracksTitle->columns == 25);
    CHECK(otherTitle->columns == 30);
  }

  TEST_CASE("EventController - teardown rolls back an in-flight column preview")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};
    auto const& columnLayouts = fixture.trackColumnLayouts;
    auto const& resizePreview = fixture.trackColumnResizePreview;
    auto controller = fixture.makeEvents(library);
    auto const press = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2};
    auto const move = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Moved, .x = 28, .y = 2};
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", press)));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", move)));
    REQUIRE_FALSE(resizePreview.layout.empty());

    controller.cancelTransientInteractions();

    CHECK(resizePreview.layout.empty());
    CHECK(columnLayouts.snapshot().empty());
  }

  TEST_CASE("EventController - refreshed presentation rejects stale column resize gestures")
  {
    for (bool const refreshBeforePress : {true, false})
    {
      auto fixture = EventControllerFixture{};
      auto library = fixture.makeLibrary();
      auto controller = fixture.makeEvents(library);
      fixture.hitRegions.trackColumnResizeHandles = {kTitleResizeHandle};

      if (refreshBeforePress)
      {
        REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
      }

      controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 20, .y = 2}));

      if (!refreshBeforePress)
      {
        REQUIRE(library.setPresentation(rt::BuiltinPreset::Albums) == "View: albums");
      }

      controller.tryHandleEvent(
        ftxui::Event::Mouse("", {.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Released, .x = 30, .y = 2}));
      CHECK(fixture.trackColumnLayouts.snapshot().empty());
      CHECK(fixture.trackColumnResizePreview.target.listId == kInvalidListId);
    }
  }
} // namespace ao::tui::test
