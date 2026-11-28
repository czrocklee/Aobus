// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "track/TrackQuickFilter.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/linux-gtk/GtkApplicationTestSupport.h"
#include "test/linux-gtk/GtkRuntimeTestSupport.h"
#include "test/linux-gtk/GtkWidgetTestSupport.h"
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>

#include <catch2/catch_test_macros.hpp>
#include <gdk/gdkenums.h>
#include <gdk/gdkkeysyms.h>
#include <gdkmm/enums.h>
#include <giomm/listmodel.h>
#include <gtkmm/button.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontroller.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/label.h>
#include <gtkmm/popover.h>
#include <gtkmm/window.h>
#include <sigc++/connection.h>
#include <sigc++/functors/slot.h>

#include <chrono>
#include <string_view>
#include <utility>

namespace ao::gtk::test
{
  namespace
  {
    bool tryEmitCompletionKey(Gtk::Entry& entry, guint const keyval)
    {
      auto const keyControllerPtr = findControllerIf<Gtk::EventControllerKey>(
        entry,
        [](Gtk::EventControllerKey const& controller)
        { return controller.get_propagation_phase() == Gtk::PropagationPhase::CAPTURE; });
      REQUIRE(keyControllerPtr);

      gboolean handled = FALSE;
      ::g_signal_emit_by_name(keyControllerPtr->gobj(),
                              "key-pressed",
                              keyval,
                              0U,
                              static_cast<GdkModifierType>(Gdk::ModifierType{}),
                              &handled);
      return handled == TRUE;
    }
  } // namespace

  TEST_CASE("TrackQuickFilter - duplicate surfaces preserve drafts and create from the current commit")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    drainGtkEvents();
    auto submitFirst = sigc::slot<bool()>{};
    auto submitSecond = sigc::slot<bool()>{};
    auto first = TrackQuickFilter{runtime.completion(),
                                  runtime.views(),
                                  runtime.workspace(),
                                  ao::test::englishMessageCatalog(),
                                  [&submitFirst](auto, auto callback)
                                  {
                                    submitFirst = std::move(callback);
                                    return sigc::connection{};
                                  }};
    auto second = TrackQuickFilter{runtime.completion(),
                                   runtime.views(),
                                   runtime.workspace(),
                                   ao::test::englishMessageCatalog(),
                                   [&submitSecond](auto, auto callback)
                                   {
                                     submitSecond = std::move(callback);
                                     return sigc::connection{};
                                   }};
    auto* const create = findWidgetByClass<Gtk::Button>(second, "ao-quick-filter-create");
    REQUIRE(create != nullptr);
    first.setText("$artist = 'first'");
    REQUIRE(!submitFirst.empty());
    submitFirst();
    drainGtkEvents();
    CHECK(second.text() == first.text());
    CHECK(create->get_sensitive());

    second.setText("$artist = 'draft'");
    CHECK_FALSE(create->get_sensitive());
    first.setText("$artist = 'external'");
    submitFirst();
    drainGtkEvents();
    CHECK(second.text() == "$artist = 'draft'");
    CHECK_FALSE(create->get_sensitive());
    REQUIRE(!submitSecond.empty());
    submitSecond();
    drainGtkEvents();
    CHECK(first.text() == second.text());
    CHECK(create->get_sensitive());
    auto created = std::string{};
    auto connection = second.signalCreateSmartListRequested().connect([&created](std::string const& expression)
                                                                      { created = expression; });
    emitClicked(*create);
    CHECK(created == "$artist = 'draft'");
    connection.disconnect();
  }

  TEST_CASE("TrackQuickFilter - debounce only commits a draft for its focused view")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto const firstRes = runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks});
    REQUIRE(firstRes);
    drainGtkEvents();

    auto submit = sigc::slot<bool()>{};
    auto filter = TrackQuickFilter{runtime.completion(),
                                   runtime.views(),
                                   runtime.workspace(),
                                   ao::test::englishMessageCatalog(),
                                   [&submit](auto, auto callback)
                                   {
                                     submit = std::move(callback);
                                     return sigc::connection{};
                                   }};
    // Use the same spelling for the old draft and the new view's committed expression.
    filter.setText("true");
    REQUIRE(!submit.empty());
    auto const secondRes = runtime.workspace().navigate(
      {.target = rt::FilteredListTarget{.listId = rt::kAllTracksListId, .filterExpression = "true"}});
    REQUIRE(secondRes);
    REQUIRE(*firstRes != *secondRes);

    SECTION("Timeout before the focus notification")
    {
      CHECK_FALSE(submit());
      drainGtkEvents();
    }

    SECTION("Timeout after the focus notification")
    {
      drainGtkEvents();
      CHECK_FALSE(submit());
    }

    CHECK(runtime.views().trackListState(*firstRes).filterExpression.empty());
    CHECK(runtime.views().trackListState(*secondRes).filterExpression == "true");
    CHECK(filter.text() == "true");

    filter.setText("$year = 2020");
    REQUIRE(!submit.empty());
    CHECK(runtime.views().trackListState(*secondRes).filterExpression == "true");
    CHECK_FALSE(submit());
    CHECK(runtime.views().trackListState(*secondRes).filterExpression == "$year = 2020");
  }

  TEST_CASE("TrackQuickFilter - renders action buttons and follows focused view")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();

    auto filter =
      TrackQuickFilter{runtime.completion(), runtime.views(), runtime.workspace(), ao::test::englishMessageCatalog()};
    auto windowFixture = GtkWindowFixture{};
    windowFixture.mount(filter);
    windowFixture.present();
    CHECK(filter.has_css_class("ao-quick-filter"));
    CHECK(filter.entry().has_css_class("ao-quick-filter-entry"));
    auto* const clearButton = findWidgetByClass<Gtk::Button>(filter, "ao-quick-filter-clear");
    auto* const createButton = findWidgetByClass<Gtk::Button>(filter, "ao-quick-filter-create");
    REQUIRE(clearButton != nullptr);
    REQUIRE(createButton != nullptr);
    CHECK(hasAccessibleLabel(*clearButton, "Clear filter"));
    CHECK(hasAccessibleLabel(*createButton, "Create List from current filter"));

    REQUIRE_FALSE(filter.get_sensitive());
    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    drainGtkEvents();
    CHECK(filter.get_sensitive());
  }

  TEST_CASE("TrackQuickFilter - clear button clears current filter text")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    drainGtkEvents();

    auto filter =
      TrackQuickFilter{runtime.completion(), runtime.views(), runtime.workspace(), ao::test::englishMessageCatalog()};
    auto* const clearButton = findWidgetByClass<Gtk::Button>(filter, "ao-quick-filter-clear");
    REQUIRE(clearButton != nullptr);

    filter.setText("artist == 'Muse'");
    drainGtkEvents();
    CHECK(filter.text() == "artist == 'Muse'");
    CHECK(clearButton->get_visible());

    emitClicked(*clearButton);
    drainGtkEvents();

    CHECK(filter.text().empty());
    CHECK_FALSE(clearButton->get_visible());
  }

  TEST_CASE("TrackQuickFilter - active class follows focus within the compound control")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();

    auto filter =
      TrackQuickFilter{runtime.completion(), runtime.views(), runtime.workspace(), ao::test::englishMessageCatalog()};
    CHECK_FALSE(filter.has_css_class("ao-quick-filter-active"));

    CHECK(tryEmitFocusEnter(filter));
    CHECK(filter.has_css_class("ao-quick-filter-active"));

    CHECK(tryEmitFocusLeave(filter));
    CHECK_FALSE(filter.has_css_class("ao-quick-filter-active"));
  }

  TEST_CASE("TrackQuickFilter - completes a field trigger through the shared entry controller")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    drainGtkEvents();

    auto filter = TrackQuickFilter{runtime.completion(),
                                   runtime.views(),
                                   runtime.workspace(),
                                   ao::test::englishMessageCatalog(),
                                   [](auto, auto) { return sigc::connection{}; }};
    auto windowFixture = GtkWindowFixture{};
    windowFixture.mount(filter);
    windowFixture.present();
    auto* const popover = findWidget<Gtk::Popover>(filter.entry());
    REQUIRE(popover != nullptr);

    filter.setText("$al");
    filter.setPosition(3);
    ::g_signal_emit_by_name(filter.entry().gobj(), "changed");
    drainGtkEvents();

    CHECK(filter.text() == "$al");
    CHECK(filter.position() == 3);
    auto* const title = findWidgetByClass<Gtk::Label>(*popover, "ao-query-completion-row-title");
    REQUIRE(title != nullptr);
    CHECK(title->get_text() == "$album");
    CHECK(popover->get_visible());
    CHECK(tryEmitCompletionKey(filter.entry(), GDK_KEY_Return));
    CHECK(filter.text() == "$album");
    CHECK(filter.position() == 6);
    CHECK_FALSE(popover->get_visible());
  }

  TEST_CASE("TrackQuickFilter - retains shared value completion after filter debounce")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    addRuntimeTrack(fixture.owner(), library::test::TrackSpec{.title = "Completion Track", .artist = "Aimer"});
    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    drainGtkEvents();

    auto debounceCallback = sigc::slot<bool()>{};
    auto window = Gtk::Window{};
    auto filter = TrackQuickFilter{runtime.completion(),
                                   runtime.views(),
                                   runtime.workspace(),
                                   ao::test::englishMessageCatalog(),
                                   [&](std::chrono::milliseconds, sigc::slot<bool()> callback)
                                   {
                                     debounceCallback = std::move(callback);
                                     return sigc::connection{};
                                   }};
    window.set_child(filter);
    auto* const popover = findWidget<Gtk::Popover>(filter.entry());
    REQUIRE(popover != nullptr);

    filter.setText("Aim");
    filter.setPosition(3);
    ::g_signal_emit_by_name(filter.entry().gobj(), "changed");
    drainGtkEvents();

    REQUIRE_FALSE(debounceCallback.empty());
    CHECK_FALSE(debounceCallback());
    drainGtkEvents();
    CHECK(filter.text() == "Aim");
    CHECK(filter.get_sensitive());

    auto* const title = findWidgetByClass<Gtk::Label>(*popover, "ao-query-completion-row-title");
    REQUIRE(title != nullptr);
    CHECK(title->get_text() == "Aimer");

    CHECK(tryEmitCompletionKey(filter.entry(), GDK_KEY_Return));
    CHECK(filter.text() == "\"Aimer\"");
    CHECK_FALSE(popover->get_visible());
  }
} // namespace ao::gtk::test
