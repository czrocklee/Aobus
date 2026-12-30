// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/command/CommandCompletion.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/KeymapTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include "tui/track/PresentationPanel.h"
#include "tui/track/PresentationRowHitRegion.h"
#include "tui/track/TrackPresentationNavigation.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

namespace ao::tui::test
{
  namespace
  {
    void highlightPresentation(EventController& controller,
                               LibraryController const& library,
                               rt::TrackPresetId const& presentationId)
    {
      auto const target = presentationIndex(library, presentationId);
      REQUIRE(target >= 0);
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));

      for (std::int32_t index = 0; index < target; ++index)
      {
        REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      }

      REQUIRE(library.selectedPresentation() == target);
    }
  } // namespace

  TEST_CASE("EventController - presentation shortcut toggles the views overlay closed")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("EventController - presentation shortcut selects track views")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);

    auto const albumsIndex = presentationIndex(library, rt::BuiltinPreset::Albums);
    REQUIRE(albumsIndex >= 0);
    CHECK(controller.tryHandleEvent(ftxui::Event::Home));

    for (std::int32_t index = 0; index < albumsIndex; ++index)
    {
      CHECK(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    }

    CHECK(library.selectedPresentation() == albumsIndex);

    CHECK(controller.tryHandleEvent(ftxui::Event::Return));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(
      fixture.runtime.views().trackListState(library.activeViewId()).presentation.isPreset(rt::BuiltinPreset::Albums));
  }

  TEST_CASE("EventController - a custom view named Auto requires accepting its key")
  {
    auto fixture = EventControllerFixture{};
    auto& workspace = fixture.runtime.workspace();
    auto const id = rt::CustomPresetId{0xab};
    REQUIRE(workspace.addCustomPreset({.label = "Auto", .spec = {.presetId = id}}));
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    auto library = fixture.makeLibrary();
    REQUIRE(library.activePresentation().isPreset(rt::BuiltinPreset::Songs));
    auto const complete = [&library, &workspace](std::string_view draft, std::size_t cursor, bool /*deferQuick*/)
    {
      return completeCommandDraft(
        library.textCatalog(), draft, cursor, {.customPresentations = workspace.customPresets()});
    };
    auto controller = fixture.makeEvents(library, defaultKeymapPlan(), complete);
    typeCommand(controller, "view auto");
    REQUIRE(fixture.shell.commandCompletion());

    SECTION("Return applies the recommendation and clears the pin")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
      CHECK_FALSE(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId));
      CHECK(notificationCount(fixture) == 0);
    }

    SECTION("selecting the custom row inserts the canonical key before Return pins the preset")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Tab));
      CHECK(fixture.shell.inputDraft() == "view 00000000000000ab");
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(library.activePresentation().isPreset(id));
      CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) == rt::TrackPresetId{id});
    }
  }

  TEST_CASE("EventController - rejected presentation choices preserve the All Tracks view and pin")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const textCatalog = ao::test::messageCatalog("zh-Hans");
    fixture.presentationCatalog.setTextCatalog(textCatalog);
    fixture.activityStatusViewModel.setTextCatalog(textCatalog);
    library.setTextCatalog(textCatalog);
    auto controller = fixture.makeEvents(library);
    REQUIRE(library.currentListId() == rt::kAllTracksListId);

    // Replaying back leaves an exact active view different from its pin, and
    // exposes any rejected choice that accidentally truncates forward history.
    auto& workspace = fixture.runtime.workspace();
    fixture.listPresentations.setPresentationIdForList(rt::kAllTracksListId, rt::BuiltinPreset::Songs);
    auto const forwardPresentation = ao::test::requireValue(workspace.setActivePresentation(rt::BuiltinPreset::Songs));
    REQUIRE(library.navigateHistory(false));
    fixture.executor->drain();
    REQUIRE(library.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    REQUIRE_FALSE(workspace.canGoBack());
    REQUIRE(workspace.canGoForward());
    auto const workspaceBefore = workspace.snapshot();
    auto const presentationBefore = library.activePresentation();
    auto const reason =
      i18n::requiredText(textCatalog, i18n::SharedMessageId::TrackPresentationAllTracksManualOrderUnavailable);
    auto expectedMessage = std::string{reason};
    auto const renderPicker = [&]
    {
      constexpr std::int32_t kPanelColumns = 120;
      auto& hitRegions = fixture.hitRegions;
      return renderText(mousePanel(presentationPanel(textCatalog,
                                                     library.presentationEntries(),
                                                     library.activePresentation().presetId,
                                                     library.selectedPresentation(),
                                                     defaultKeymapPlan(),
                                                     &hitRegions.presentationRows,
                                                     kPanelColumns,
                                                     &fixture.shell.listSearch(),
                                                     &hitRegions.overlayPanel.navigationBox),
                                   hitRegions.overlayPanel),
                        kPanelColumns);
    };

    SECTION("the command reports the reason in activity status")
    {
      enterCommand(controller, "view list-order");
      CHECK_FALSE(fixture.shell.isInputActive());
    }

    SECTION("the keyboard picker shows the reason and stays open on confirmation")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
      REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);
      highlightPresentation(controller, library, rt::BuiltinPreset::ListOrder);
      auto const selectedIndex = library.selectedPresentation();
      CHECK(renderPicker().contains(reason));

      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
      CHECK(library.selectedPresentation() == selectedIndex);
    }

    SECTION("clicking the rendered unavailable row leaves the picker open")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
      REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);
      std::ignore = renderPicker();
      auto const& rows = fixture.hitRegions.presentationRows;
      auto const row = std::ranges::find(
        rows, rt::TrackPresetId{rt::BuiltinPreset::ListOrder}, &PresentationRowHitRegion::presentationId);
      REQUIRE(row != rows.end());

      CHECK(controller.tryHandleEvent(clickBox(row->box)));
      CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
    }

    SECTION("the command rejects a malformed presentation key")
    {
      enterCommand(controller, "view missing-presentation");
      expectedMessage =
        i18n::requiredFormat(textCatalog, i18n::SharedMessageId::LibraryUnknownView, {{"id", "missing-presentation"}});
    }

    SECTION("the command reports an unregistered custom preset")
    {
      enterCommand(controller, "view fedcba9876543210");
      expectedMessage =
        i18n::requiredFormat(textCatalog, i18n::SharedMessageId::LibraryUnknownView, {{"id", "fedcba9876543210"}});
    }

    CHECK(fixture.activityStatusViewModel.viewState().compact.text == expectedMessage);
    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    CHECK(feed.entries.back().severity == rt::NotificationSeverity::Info);
    CHECK(feed.entries.back().lifetime.kind() == rt::NotificationLifetimeKind::Transient);

    CHECK(library.activeViewId() == workspaceBefore.activeViewId);
    CHECK(library.activePresentation() == presentationBefore);
    CHECK(workspace.snapshot() == workspaceBefore);
    CHECK(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId) ==
          rt::TrackPresetId{rt::BuiltinPreset::Songs});
    CHECK_FALSE(workspace.canGoBack());
    REQUIRE(workspace.canGoForward());
    REQUIRE(library.navigateHistory(true));
    CHECK(library.activePresentation() == forwardPresentation);
  }

  TEST_CASE("EventController - a presentation command for a closed view reports how to recover")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& workspace = fixture.runtime.workspace();
    REQUIRE(workspace.closeView(library.activeViewId()));
    auto const closed = workspace.snapshot();
    REQUIRE(closed.openViews.empty());

    enterCommand(controller, "view list-order");

    auto const feed = fixture.runtime.notifications().feed();
    REQUIRE_FALSE(feed.entries.empty());
    auto const& warning = feed.entries.back();
    CHECK(warning.severity == rt::NotificationSeverity::Warning);
    CHECK(warning.lifetime.kind() == rt::NotificationLifetimeKind::History);
    CHECK(std::get<std::string>(warning.message) ==
          i18n::requiredText(library.textCatalog(), i18n::SharedMessageId::LibraryPresentationViewChanged));
    CHECK(workspace.snapshot() == closed);
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(rt::kAllTracksListId));
  }

  TEST_CASE("EventController - a saved List can select and pin Manual Order")
  {
    auto fixture = EventControllerFixture{};
    auto const listId = fixture.addList("Saved");
    auto library = fixture.makeLibrary();
    auto const checkManualOrderEnabled = [&library](bool const enabled)
    {
      auto const& entries = library.presentationEntries();
      auto const entry =
        std::ranges::find(entries, rt::TrackPresetId{rt::BuiltinPreset::ListOrder}, &TrackPresentationNavEntry::id);
      REQUIRE(entry != entries.end());
      CHECK(entry->enabled == enabled);
    };
    REQUIRE(library.currentListId() == rt::kAllTracksListId);
    checkManualOrderEnabled(false);
    openList(library, listId);
    checkManualOrderEnabled(true);
    auto controller = fixture.makeEvents(library);
    REQUIRE_FALSE(library.activePresentation().isPreset(rt::BuiltinPreset::ListOrder));
    REQUIRE_FALSE(fixture.listPresentations.presentationIdForList(listId));

    SECTION("by command")
    {
      enterCommand(controller, "preset list-order");
      CHECK_FALSE(fixture.shell.isInputActive());
    }

    SECTION("by keyboard picker")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
      REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);
      highlightPresentation(controller, library, rt::BuiltinPreset::ListOrder);
      CHECK(controller.tryHandleEvent(ftxui::Event::Return));
      CHECK(fixture.shell.overlay() == Overlay::None);
    }

    CHECK(library.currentListId() == listId);
    CHECK(library.activePresentation().isPreset(rt::BuiltinPreset::ListOrder));
    CHECK(fixture.listPresentations.presentationIdForList(listId) == rt::TrackPresetId{rt::BuiltinPreset::ListOrder});
  }

  TEST_CASE("EventController - presentation navigation keys move within views")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("p")));
    CHECK(controller.tryHandleEvent(ftxui::Event::End));
    CHECK(library.selectedPresentation() == static_cast<std::int32_t>(library.presentationEntries().size()) - 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Home));
    CHECK(library.selectedPresentation() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::PageDown));
    CHECK(library.selectedPresentation() == 10);

    CHECK(controller.tryHandleEvent(ftxui::Event::PageUp));
    CHECK(library.selectedPresentation() == 0);

    CHECK(controller.tryHandleEvent(ftxui::Event::ArrowUp));
    CHECK(library.selectedPresentation() == 0);
  }

  TEST_CASE("EventController - presentation mouse clicks open and select views")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto& hitRegions = fixture.hitRegions;
    auto const albumsIndex = presentationIndex(library, rt::BuiltinPreset::Albums);
    REQUIRE(albumsIndex >= 0);
    hitRegions.presentationButtonBox = ftxui::Box{.x_min = 20, .x_max = 29, .y_min = 23, .y_max = 23};
    hitRegions.presentationRows = {
      PresentationRowHitRegion{
        .rowIndex = albumsIndex,
        .box = ftxui::Box{.x_min = 2, .x_max = 40, .y_min = 12, .y_max = 12},
        .presentationId = rt::BuiltinPreset::Albums,
      },
    };
    auto controller = fixture.makeEvents(library);

    auto const clickView =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 24, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickView)));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);

    auto const clickRow = ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 10, .y = 12};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickRow)));
    CHECK(fixture.shell.overlay() == Overlay::None);
    CHECK(
      fixture.runtime.views().trackListState(library.activeViewId()).presentation.isPreset(rt::BuiltinPreset::Albums));
  }

  TEST_CASE("EventController - a stale presentation click does not select a replacement with the same label")
  {
    auto fixture = EventControllerFixture{};
    auto& workspace = fixture.runtime.workspace();
    auto const removedId = rt::CustomPresetId{1};
    auto const remainingId = rt::CustomPresetId{2};
    REQUIRE(workspace.addCustomPreset({.label = "Custom", .spec = {.presetId = removedId}}));
    REQUIRE(workspace.addCustomPreset({.label = "Custom", .spec = {.presetId = remainingId}}));
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("p")));
    REQUIRE(fixture.shell.overlay() == Overlay::PresentationPanel);

    auto const rowIndex = presentationIndex(library, removedId);
    REQUIRE(rowIndex >= 0);
    auto const box = ftxui::Box{.x_min = 2, .x_max = 40, .y_min = 12, .y_max = 12};
    fixture.hitRegions.presentationRows = {{.rowIndex = rowIndex, .box = box, .presentationId = removedId}};

    REQUIRE(workspace.removeCustomPreset(removedId));
    fixture.executor->drain();
    REQUIRE(presentationIndex(library, remainingId) == rowIndex);
    auto const before = library.activePresentation();
    auto const selectedIndex = library.selectedPresentation();

    CHECK(controller.tryHandleEvent(clickBox(box)));
    CHECK(fixture.shell.overlay() == Overlay::PresentationPanel);
    CHECK(library.selectedPresentation() == selectedIndex);
    CHECK(library.activePresentation() == before);
    CHECK_FALSE(fixture.listPresentations.presentationIdForList(library.currentListId()));
  }
} // namespace ao::tui::test
