// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/preference/Preferences.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/NotificationCenterPanel.h"
#include "tui/test/support/EventControllerTestSupport.h"
#include "tui/test/support/RenderTestSupport.h"
#include <ao/async/Runtime.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/uimodel/input/KeymapModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <catch2/catch_test_macros.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <format>
#include <string>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    RenderedElement renderNotifications(EventControllerFixture& fixture, EventController& controller)
    {
      auto panelPtr = controller.notificationCenter().render(
        ao::test::englishMessageCatalog(), fixture.activityStatusViewModel.viewState(), 64);
      return renderElement(mousePanel(std::move(panelPtr), fixture.hitRegions.overlayPanel), 64, 12);
    }
  } // namespace

  TEST_CASE("EventController - notification x remains protocol-owned when there is nothing to dismiss")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto keymap = uimodel::KeymapModel{defaultKeymap()};
    keymap.applyOverrides({{"tui.shell.toggleNotifications", {"X"}}});
    auto const keymapPlan = KeymapPlan{keymap};
    auto controller = fixture.makeEvents(library, keymapPlan);
    fixture.shell.openOverlay(Overlay::Notifications);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
  }

  TEST_CASE("EventController - notification shortcut opens available activity details")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const& activityStatusViewModel = fixture.activityStatusViewModel;
    auto controller = fixture.makeEvents(library);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("n")));
    CHECK(fixture.shell.overlay() == Overlay::None);

    fixture.runtime.notifications().post(
      rt::NotificationSeverity::Warning, "Partial import", rt::NotificationLifetime::pinned());

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("n")));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
    REQUIRE(activityStatusViewModel.viewState().compact.dismissible);
    renderNotifications(fixture, controller);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(activityStatusViewModel.viewState().compact.kind == uimodel::ActivityStatusKind::Idle);
    CHECK(fixture.shell.overlay() == Overlay::Notifications);
    auto const pinned = renderNotifications(fixture, controller);
    CHECK_FALSE(pinned.text.contains("x hide"));
    CHECK(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(activityStatusViewModel.viewState().detail.items.size() == 1);

    CHECK(controller.tryHandleEvent(ftxui::Event::Character("n")));
    CHECK(fixture.shell.overlay() == Overlay::None);
  }

  TEST_CASE("NotificationCenterPanel - unchanged summary text cannot dismiss a replacement before repaint")
  {
    auto executor = rt::test::InlineExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto notifications = rt::NotificationService{runtime, rt::NotificationFeedLimits{.maxEntries = 2}};
    auto const& catalog = ao::test::englishMessageCatalog();
    auto model = uimodel::ActivityStatusViewModel{notifications, catalog, [](auto const&) {}};
    auto panel = NotificationCenterPanel{};
    auto const post = [&](std::string message)
    { notifications.post(rt::NotificationSeverity::Warning, std::move(message), rt::NotificationLifetime::history()); };
    auto const paint = [&] { return renderElement(panel.render(catalog, model.viewState(), 64), 64, 12); };

    post("A");
    post("B");
    REQUIRE(paint().text.contains("2 warnings"));

    post("C");
    auto const& current = model.viewState();
    REQUIRE(current.detail.items.size() == 2);
    CHECK(current.detail.items[0].message == "C");
    CHECK(current.detail.items[1].message == "B");
    REQUIRE(current.compact.text == "2 warnings");

    panel.dismissFocused(model);
    CHECK(current.compact.text == "2 warnings");

    REQUIRE(paint().text.contains("2 warnings"));
    panel.dismissFocused(model);
    CHECK(current.compact.kind == uimodel::ActivityStatusKind::Idle);
    REQUIRE(current.detail.items.size() == 2);
    CHECK(current.detail.items[0].message == "C");
    CHECK(current.detail.items[1].message == "B");
  }

  TEST_CASE("EventController - notification focus follows the selected ID through insertions and skips pinned rows")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& notifications = fixture.runtime.notifications();
    auto const& view = fixture.activityStatusViewModel.viewState();
    notifications.post(rt::NotificationSeverity::Warning, "First", rt::NotificationLifetime::history());
    notifications.post(rt::NotificationSeverity::Warning, "Pinned", rt::NotificationLifetime::pinned());
    notifications.post(rt::NotificationSeverity::Warning, "Second", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowDown));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
    renderNotifications(fixture, controller);
    notifications.post(rt::NotificationSeverity::Error, "New", rt::NotificationLifetime::history());
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.detail.items.size() == 3);
    CHECK(view.detail.items[0].message == "New");
    CHECK(view.detail.items[1].message == "Second");
    CHECK(view.detail.items[2].message == "Pinned");
    CHECK(view.compact.text == "New");

    auto const painted = renderNotifications(fixture, controller);
    auto const optNeighbor = findTextCells(painted.screen, "Second");
    REQUIRE(optNeighbor);
    checkInteractiveSurface(painted.screen.PixelAt(optNeighbor->x_min, optNeighbor->y_min));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("k")));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::ArrowUp));
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(view.compact.kind == uimodel::ActivityStatusKind::Idle);
    CHECK(view.detail.items.size() == 3);
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.detail.items.size() == 2);
    CHECK(view.detail.items.front().message == "Second");
    CHECK(notifications.feed().entries.size() == 4);
  }

  TEST_CASE("EventController - scrolling notifications preserves focus and only permits visible dismissal")
  {
    auto fixture = EventControllerFixture{};
    fixture.preferences.wheelStep = 1;
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto const& view = fixture.activityStatusViewModel.viewState();

    for (std::int32_t index = 1; index <= 16; ++index)
    {
      fixture.runtime.notifications().post(
        rt::NotificationSeverity::Warning, std::format("Notice {}", index), rt::NotificationLifetime::history());
    }

    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    auto const initial = renderNotifications(fixture, controller);
    REQUIRE(initial.text.contains("x hide summary"));
    REQUIRE(view.compact.text == "16 warnings");
    REQUIRE(view.detail.items.size() == 16);

    SECTION("x waits until the newly focused notification is highlighted")
    {
      REQUIRE(initial.text.contains("Notice 16"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      CHECK(view.compact.text == "16 warnings");
      REQUIRE(view.detail.items.size() == 16);

      auto const focused = renderNotifications(fixture, controller);
      auto const optRow = findTextCells(focused.screen, "Notice 16");
      REQUIRE(optRow);
      checkInteractiveSurface(focused.screen.PixelAt(optRow->x_min, optRow->y_min));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      REQUIRE(view.detail.items.size() == 15);
      CHECK(view.detail.items.front().message == "Notice 15");
    }

    SECTION("PageDown disables dismissal until Home reveals the focused compact status")
    {
      REQUIRE(controller.tryHandleEvent(ftxui::Event::PageDown));
      auto const scrolled = renderNotifications(fixture, controller);
      CHECK_FALSE(scrolled.text.contains("Notice 16"));
      CHECK(scrolled.text.contains("j/k"));
      CHECK_FALSE(scrolled.text.contains("x hide"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      CHECK(view.compact.text == "16 warnings");
      CHECK(view.detail.items.size() == 16);

      REQUIRE(controller.tryHandleEvent(ftxui::Event::Home));
      auto const restored = renderNotifications(fixture, controller);
      CHECK(restored.text.contains("x hide summary"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      CHECK(view.compact.kind == uimodel::ActivityStatusKind::Idle);
      CHECK(view.detail.items.size() == 16);
    }

    SECTION("one wheel step moves the focused detail on screen without changing the dismissal target")
    {
      for (std::int32_t step = 0; step < 4; ++step)
      {
        REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("j")));
      }

      auto const focused = renderNotifications(fixture, controller);
      auto const optBefore = findTextCells(focused.screen, "Notice 13");
      REQUIRE(optBefore);
      auto const wheel = ftxui::Mouse{
        .button = ftxui::Mouse::WheelDown,
        .motion = ftxui::Mouse::Pressed,
        .x = optBefore->x_min,
        .y = optBefore->y_min,
      };
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Mouse("", wheel)));
      auto const scrolled = renderNotifications(fixture, controller);
      auto const optAfter = findTextCells(scrolled.screen, "Notice 13");
      REQUIRE(optAfter);
      CHECK(optAfter->y_min == optBefore->y_min - 1);
      CHECK(scrolled.text.contains("x hide row"));
      REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
      REQUIRE(view.detail.items.size() == 15);
      CHECK(view.detail.items[2].message == "Notice 14");
      CHECK(view.detail.items[3].message == "Notice 12");
      CHECK(view.compact.text == "15 warnings");
    }
  }

  TEST_CASE("EventController - notification dismissal cannot hide an unpainted update to the same report")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& notifications = fixture.runtime.notifications();
    auto const& view = fixture.activityStatusViewModel.viewState();
    auto const report = rt::NotificationReportKey{"playback.skipped"};
    auto request = rt::NotificationRequest{
      .severity = rt::NotificationSeverity::Warning,
      .message = "Skipped one track",
      .lifetime = rt::NotificationLifetime::history(),
    };
    notifications.createOrUpdate(report, request);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    renderNotifications(fixture, controller);
    notifications.post(rt::NotificationSeverity::Info, "Unrelated", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.compact.kind == uimodel::ActivityStatusKind::Idle);
    auto const painted = renderNotifications(fixture, controller);
    auto const optRow = findTextCells(painted.screen, "Skipped one track");
    REQUIRE(optRow);

    request.message = "Skipped two tracks";
    notifications.createOrUpdate(report, request);
    REQUIRE(controller.tryHandleEvent(clickBox(*optRow)));
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    REQUIRE(view.detail.items.size() == 1);
    CHECK(view.detail.items.front().message == "Skipped two tracks");
    renderNotifications(fixture, controller);
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(view.detail.items.empty());
  }

  TEST_CASE("EventController - notification dismissal waits for a replacement compact status to be displayed")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto controller = fixture.makeEvents(library);
    auto& notifications = fixture.runtime.notifications();
    auto const& view = fixture.activityStatusViewModel.viewState();
    notifications.post(rt::NotificationSeverity::Info, "Ready", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("n")));
    renderNotifications(fixture, controller);
    notifications.post(rt::NotificationSeverity::Info, "Ready", rt::NotificationLifetime::history());
    REQUIRE(controller.tryHandleEvent(ftxui::Event::Character("x")));
    CHECK(view.compact.text == "Ready");
    auto const painted = renderNotifications(fixture, controller);
    auto const optCompact = findTextCells(painted.screen, "Ready");
    REQUIRE(optCompact);
    REQUIRE(controller.tryHandleEvent(clickBox(*optCompact)));
    CHECK(view.compact.kind == uimodel::ActivityStatusKind::Idle);
  }

  TEST_CASE("EventController - notification mouse targets hide only activity presentation")
  {
    auto fixture = EventControllerFixture{};
    auto library = fixture.makeLibrary();
    auto const& activityStatusViewModel = fixture.activityStatusViewModel;
    auto& notifications = fixture.runtime.notifications();
    notifications.post(rt::NotificationSeverity::Warning, "Other warning", rt::NotificationLifetime::history());
    notifications.post(rt::NotificationSeverity::Warning,
                       "Partial import: " + std::string(48, 'a') + " missing file",
                       rt::NotificationLifetime::history());
    auto const original = notifications.feed().entries;
    auto& hitRegions = fixture.hitRegions;
    hitRegions.activityStatusBox = ftxui::Box{.x_min = 0, .x_max = 24, .y_min = 23, .y_max = 23};
    auto controller = fixture.makeEvents(library);

    auto const clickActivity =
      ftxui::Mouse{.button = ftxui::Mouse::Left, .motion = ftxui::Mouse::Pressed, .x = 8, .y = 23};
    CHECK(controller.tryHandleEvent(ftxui::Event::Mouse("", clickActivity)));
    CHECK(fixture.shell.overlay() == Overlay::Notifications);

    auto const painted = renderNotifications(fixture, controller);
    auto const optContinuation = findTextCells(painted.screen, "missing file");
    REQUIRE(optContinuation);
    CHECK(controller.tryHandleEvent(clickBox(*optContinuation)));
    auto const& remaining = activityStatusViewModel.viewState().detail.items;
    REQUIRE(remaining.size() == 1);
    CHECK(remaining.front().message == "Other warning");
    CHECK(notifications.feed().entries == original);
  }
} // namespace ao::tui::test
