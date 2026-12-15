// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "completion/EntryCompletionController.h"

#include "test/MessageCatalogTestSupport.h"
#include "test/linux-gtk/GtkApplicationTestSupport.h"
#include "test/linux-gtk/GtkWidgetTestSupport.h"
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gdk/gdkenums.h>
#include <gdk/gdkkeysyms.h>
#include <gdkmm/enums.h>
#include <giomm/listmodel.h>
#include <glib-object.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtk/gtk.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontroller.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/label.h>
#include <gtkmm/listview.h>
#include <gtkmm/popover.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/singleselection.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <sigc++/scoped_connection.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    std::int32_t charCount(char const* text)
    {
      return static_cast<std::int32_t>(Glib::ustring{text}.length());
    }

    Gtk::Popover* findCompletionPopover(Gtk::Entry& entry)
    {
      return findWidget<Gtk::Popover>(entry);
    }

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

    rt::CompletionResult keyboardCompletionResult()
    {
      return rt::CompletionResult{
        .replaceBegin = 0,
        .replaceEnd = 2,
        .items =
          {
            rt::CompletionItem{.displayText = "$artist", .insertText = "$artist", .detail = {}, .rank = 0},
            rt::CompletionItem{.displayText = "$album", .insertText = "$album", .detail = {}, .rank = 1},
          },
      };
    }

    rt::CompletionResult pageCompletionResult()
    {
      auto items = std::vector<rt::CompletionItem>{};

      for (std::size_t index = 0; index < 12; ++index)
      {
        auto text = std::string{"$item"} + std::to_string(index);
        items.push_back(rt::CompletionItem{.displayText = text, .insertText = std::move(text)});
      }

      return rt::CompletionResult{.replaceBegin = 0, .replaceEnd = 2, .items = std::move(items)};
    }
  } // namespace

  TEST_CASE("EntryCompletionController - uses UTF-8 byte spans with GTK character cursors")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("你 $al");
    entry.set_position(charCount("你 $al"));

    bool providerCalled = false;
    auto controller = EntryCompletionController{
      entry,
      ao::test::englishMessageCatalog(),
      [&providerCalled](std::string_view text, std::size_t cursor) -> std::optional<rt::CompletionResult>
      {
        providerCalled = true;
        CHECK(text == std::string_view{"你 $al"});
        CHECK(cursor == std::string_view{"你 $al"}.size());

        auto items = std::vector<rt::CompletionItem>{};
        items.push_back(rt::CompletionItem{
          .displayText = "$album",
          .insertText = "$album",
          .detail = {},
          .rank = 0,
        });
        return rt::CompletionResult{
          .replaceBegin = std::string_view{"你 "}.size(),
          .replaceEnd = std::string_view{"你 $al"}.size(),
          .items = std::move(items),
        };
      }};

    controller.update();
    controller.applySelected();

    CHECK(providerCalled);
    CHECK(entry.get_text() == "你 $album");
    CHECK(entry.get_position() == charCount("你 $album"));
  }

  TEST_CASE("EntryCompletionController - programmatic text changes do not call provider")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$al");
    entry.set_position(charCount("$al"));

    std::int32_t providerCalls = 0;
    auto controller =
      EntryCompletionController{entry,
                                ao::test::englishMessageCatalog(),
                                [&providerCalls](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                {
                                  ++providerCalls;

                                  auto items = std::vector<rt::CompletionItem>{};
                                  items.push_back(rt::CompletionItem{
                                    .displayText = "$album",
                                    .insertText = "$album",
                                    .detail = {},
                                    .rank = 0,
                                  });
                                  return rt::CompletionResult{
                                    .replaceBegin = 0,
                                    .replaceEnd = std::string_view{"$al"}.size(),
                                    .items = std::move(items),
                                  };
                                }};

    controller.update();
    REQUIRE(providerCalls == 1);

    controller.setTextProgrammatically("$artist");

    CHECK(providerCalls == 1);
    controller.applySelected();
    CHECK(entry.get_text() == "$artist");
  }

  TEST_CASE("EntryCompletionController - shows completion popup without modal keyboard grab")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$al");
    entry.set_position(charCount("$al"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                {
                                                  auto items = std::vector<rt::CompletionItem>{};
                                                  items.push_back(rt::CompletionItem{
                                                    .displayText = "$album",
                                                    .insertText = "$album",
                                                    .detail = {},
                                                    .rank = 0,
                                                  });
                                                  return rt::CompletionResult{
                                                    .replaceBegin = 0,
                                                    .replaceEnd = std::string_view{"$al"}.size(),
                                                    .items = std::move(items),
                                                  };
                                                }};

    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);
    CHECK_FALSE(popover->get_autohide());

    auto* const scrolledWindow = dynamic_cast<Gtk::ScrolledWindow*>(popover->get_child());
    REQUIRE(scrolledWindow != nullptr);
    CHECK_FALSE(scrolledWindow->get_can_focus());
    CHECK_FALSE(scrolledWindow->get_focusable());

    auto* const listView = dynamic_cast<Gtk::ListView*>(scrolledWindow->get_child());
    REQUIRE(listView != nullptr);
    CHECK_FALSE(listView->get_can_focus());
    CHECK_FALSE(listView->get_focusable());

    controller.update();
    CHECK(popover->get_visible());
  }

  TEST_CASE("EntryCompletionController - renders completion item detail")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$al");
    entry.set_position(charCount("$al"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                {
                                                  auto items = std::vector<rt::CompletionItem>{};
                                                  items.push_back(rt::CompletionItem{
                                                    .displayText = "$album",
                                                    .insertText = "$album",
                                                    .detail = {.kind = rt::CompletionDetailKind::Field},
                                                    .rank = 0,
                                                  });
                                                  return rt::CompletionResult{
                                                    .replaceBegin = 0,
                                                    .replaceEnd = std::string_view{"$al"}.size(),
                                                    .items = std::move(items),
                                                  };
                                                }};

    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);

    controller.update();

    auto* const title = findWidgetByClass<Gtk::Label>(*popover, "ao-query-completion-row-title");
    REQUIRE(title != nullptr);
    CHECK(title->get_text() == "$album");

    auto* const detail = findWidgetByClass<Gtk::Label>(*popover, "ao-query-completion-row-detail");
    REQUIRE(detail != nullptr);
    CHECK(detail->get_visible());
    CHECK(detail->get_text() == "field");
  }

  TEST_CASE("EntryCompletionController - applies refreshed completion rows")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$");
    entry.set_position(charCount("$"));

    std::int32_t providerCalls = 0;
    auto controller = EntryCompletionController{
      entry,
      ao::test::englishMessageCatalog(),
      [&providerCalls](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
      {
        ++providerCalls;

        auto items = std::vector<rt::CompletionItem>{};

        if (providerCalls == 1)
        {
          items.push_back(
            rt::CompletionItem{.displayText = "$artist", .insertText = "$artist", .detail = {}, .rank = 0});
          items.push_back(rt::CompletionItem{.displayText = "$album", .insertText = "$album", .detail = {}, .rank = 0});
        }
        else
        {
          items.push_back(
            rt::CompletionItem{.displayText = "$composer", .insertText = "$composer", .detail = {}, .rank = 0});
        }

        return rt::CompletionResult{
          .replaceBegin = 0,
          .replaceEnd = std::string_view{"$"}.size(),
          .items = std::move(items),
        };
      }};

    controller.update();
    REQUIRE(controller.tryMoveSelection(1));

    controller.update();
    controller.applySelected();

    CHECK(providerCalls == 2);
    CHECK(entry.get_text() == "$composer");
  }

  TEST_CASE("EntryCompletionController - readiness refreshes only a live staged request")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto entry = Gtk::Entry{};
    auto window = GtkWindowFixture{};
    window.mount(entry);
    entry.set_text("$a");

    auto queries = std::vector<std::pair<std::string, std::size_t>>{};
    auto response = rt::CompletionResponse{.optResult = std::nullopt, .isFinal = false};
    std::uint64_t generation = 1;
    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                StagedCompletionProvider{
                                                  .query =
                                                    [&](std::string_view text, std::size_t cursor)
                                                  {
                                                    queries.emplace_back(text, cursor);
                                                    return response;
                                                  },
                                                  .generation = [&] { return generation; },
                                                }};
    window.present();
    REQUIRE(entry.grab_focus());
    entry.set_position(2);
    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);
    controller.update();
    REQUIRE(queries.size() == 1);
    REQUIRE_FALSE(popover->get_visible());
    response.optResult = keyboardCompletionResult();

    SECTION("Dismissal before the first rows arrive")
    {
      SECTION("Dismissal keys remain available to the entry")
      {
        auto const key = GENERATE(guint{GDK_KEY_Escape}, guint{GDK_KEY_Tab}, guint{GDK_KEY_Return});
        CAPTURE(key);
        CHECK_FALSE(tryEmitCompletionKey(entry, key));
      }

      SECTION("Focus leaves the entry")
      {
        REQUIRE(tryEmitFocusLeave(entry));
      }

      SECTION("Outside press")
      {
        REQUIRE(tryEmitGesturePressed(window.window(), 1, -100.0, -100.0, Gtk::PropagationPhase::CAPTURE));
      }

      controller.refreshPending();
      window.drain();
      CHECK(queries.size() == 1);
      CHECK_FALSE(popover->get_visible());
    }

    SECTION("Partial rows arrive")
    {
      controller.refreshPending();
      REQUIRE(queries.size() == 2);
      REQUIRE(popover->get_visible());
      auto* const list = findWidget<Gtk::ListView>(*popover);
      REQUIRE(list != nullptr);
      auto const selectionPtr = std::dynamic_pointer_cast<Gtk::SingleSelection>(list->get_model());
      REQUIRE(selectionPtr);
      REQUIRE(selectionPtr->get_n_items() == 2);
      auto* const text = ::gtk_editable_get_delegate(GTK_EDITABLE(entry.gobj()));
      REQUIRE(GTK_IS_TEXT(text));
      response.isFinal = true;

      SECTION("The selected insertion survives an empty pending result and a new label and rank")
      {
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Down));
        response = {.optResult = std::nullopt, .isFinal = false};
        controller.invalidate();
        REQUIRE(selectionPtr->get_n_items() == 0);
        REQUIRE_FALSE(popover->get_visible());

        response = {.optResult = keyboardCompletionResult()};
        auto& items = response.optResult->items;
        items.insert(items.begin(), rt::CompletionItem{.displayText = "$arranger", .insertText = "$arranger"});
        items[1].rank = 1;
        items[2].displayText = "Album field";
        items[2].rank = 2;
        controller.refreshPending();
        REQUIRE(selectionPtr->get_n_items() == 3);
        CHECK(selectionPtr->get_selected() == 2);
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == "$album");
        CHECK_FALSE(popover->get_visible());
      }

      SECTION("Final alias publication leaves existing rows in place")
      {
        auto const append = GENERATE(false, true);
        CAPTURE(append);
        auto deltas = std::vector<std::array<guint, 3>>{};
        auto const connection = sigc::scoped_connection{selectionPtr->signal_items_changed().connect(
          [&](guint start, guint removed, guint added) { deltas.push_back({start, removed, added}); })};

        if (append)
        {
          response.optResult->items.push_back({.displayText = "阿", .insertText = "阿", .rank = 2});
        }

        controller.refreshPending();
        REQUIRE(queries.size() == 3);
        CHECK(list->get_model() == selectionPtr);

        if (append)
        {
          CHECK(deltas == std::vector<std::array<guint, 3>>{{2, 0, 1}});
        }
        else
        {
          CHECK(deltas.empty());
        }
      }

      SECTION("Typing consecutive characters keeps the popup mapped while matches remain")
      {
        REQUIRE(tryPumpGtkEventsUntil([&] { return popover->get_mapped(); }));
        bool unmapped = false;
        auto const connection = sigc::scoped_connection{popover->signal_unmap().connect([&] { unmapped = true; })};
        response.optResult->items.erase(response.optResult->items.begin());

        for (auto const* chunk : {"l", "b"})
        {
          ++response.optResult->replaceEnd;
          ::g_signal_emit_by_name(text, "insert-at-cursor", chunk);
          window.drain();
          CHECK_FALSE(unmapped);
          REQUIRE(popover->get_mapped());
        }

        CHECK(queries.back() == std::pair<std::string, std::size_t>{"$alb", 4});
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == "$album");
      }

      SECTION("Preedit cancels the request until text is committed")
      {
        ::g_signal_emit_by_name(text, "preedit-changed", "l");
        ::g_signal_emit_by_name(text, "changed");
        REQUIRE(tryEmitGestureReleased(entry));
        CHECK_FALSE(popover->get_visible());
        controller.refreshPending();
        CHECK(queries.size() == 2);

        response.optResult->replaceEnd = 3;
        response.optResult->items.erase(response.optResult->items.begin());
        auto const endPreedit = [&]
        {
          ::g_signal_emit_by_name(text, "preedit-changed", "");
          ::g_signal_emit_by_name(text, "changed");
          controller.refreshPending();
          window.drain();
        };
        auto const checkCommit = [&]
        {
          REQUIRE(queries.size() == 3);
          REQUIRE(queries.back() == std::pair<std::string, std::size_t>{"$al", 3});
          REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
          CHECK(entry.get_text() == "$album");
        };

        SECTION("Commit follows the empty preedit")
        {
          endPreedit();
          CHECK_FALSE(popover->get_visible());
          CHECK(queries.size() == 2);
          ::g_signal_emit_by_name(text, "insert-at-cursor", "l");
          window.drain();
          checkCommit();
        }

        SECTION("Commit precedes the empty preedit")
        {
          ::g_signal_emit_by_name(text, "insert-at-cursor", "l");
          REQUIRE(entry.get_text() == "$al");
          CHECK(queries.size() == 2);
          CHECK_FALSE(popover->get_visible());

          SECTION("The trailing changed signal does not repeat the query")
          {
            endPreedit();
            checkCommit();
          }

          SECTION("A superseded commit cannot reopen the popup")
          {
            SECTION("A second preedit starts without an intervening empty preedit and is cancelled")
            {
              ::g_signal_emit_by_name(text, "preedit-changed", "b");
              ::g_signal_emit_by_name(text, "changed");
            }

            SECTION("The view changes before preedit ends")
            {
              ++generation;
            }

            endPreedit();
            CHECK(queries.size() == 2);
            CHECK_FALSE(popover->get_visible());
          }
        }
      }

      SECTION("Stale partial rows cannot be refreshed or accepted")
      {
        SECTION("Caret moved without a text change")
        {
          entry.set_position(1);
        }

        SECTION("Only the selection bound changes")
        {
          std::int32_t start = 0;
          std::int32_t end = 0;
          REQUIRE_FALSE(entry.get_selection_bounds(start, end));
          REQUIRE(entry.get_position() == 2);
          entry.select_region(0, 2);
          REQUIRE(entry.get_selection_bounds(start, end));
          REQUIRE(start == 0);
          REQUIRE(end == 2);
          REQUIRE(entry.get_position() == 2);
        }

        SECTION("Acceptance races a generation change before dismissal")
        {
          ++generation;

          SECTION("Direct acceptance")
          {
            controller.applySelected();
          }

          SECTION("Row activation")
          {
            ::g_signal_emit_by_name(list->gobj(), "activate", 1U);
          }

          CHECK(entry.get_text() == "$a");
          CHECK_FALSE(popover->get_visible());
        }

        SECTION("The provider generation changed")
        {
          controller.dismissIfStale();
          REQUIRE(popover->get_visible());
          ++generation;
          controller.dismissIfStale();
          CHECK_FALSE(popover->get_visible());
        }

        controller.refreshPending();
        window.drain();
        CHECK(queries.size() == 2);
        CHECK_FALSE(popover->get_visible());
        controller.applySelected();
        CHECK(entry.get_text() == "$a");
      }
    }
  }

  TEST_CASE("EntryCompletionController - keyboard navigation cycles and only Tab accepts a selection")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$a");
    entry.set_position(charCount("$a"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                { return keyboardCompletionResult(); }};
    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);

    controller.update();
    REQUIRE(popover->get_visible());

    SECTION("Down after the final item returns to the first item")
    {
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Down));
      CHECK(popover->get_visible());
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Down));
      CHECK(popover->get_visible());

      controller.applySelected();
      CHECK(entry.get_text() == "$artist");
    }

    SECTION("Up before the first item returns to the final item")
    {
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Up));
      CHECK(popover->get_visible());

      controller.applySelected();
      CHECK(entry.get_text() == "$album");
    }

    SECTION("Page Down moves forward and stops at the final item")
    {
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Page_Down));
      CHECK(popover->get_visible());
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Page_Down));
      CHECK(popover->get_visible());

      controller.applySelected();
      CHECK(entry.get_text() == "$album");
    }

    SECTION("Page Up stops at the first item")
    {
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Down));
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Page_Up));
      CHECK(popover->get_visible());

      controller.applySelected();
      CHECK(entry.get_text() == "$artist");
    }

    SECTION("Tab accepts the selected item")
    {
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_Tab));
      CHECK(entry.get_text() == "$artist");
      CHECK_FALSE(popover->get_visible());
    }

    SECTION("Keypad Tab accepts the selected item")
    {
      CHECK(tryEmitCompletionKey(entry, GDK_KEY_KP_Tab));
      CHECK(entry.get_text() == "$artist");
      CHECK_FALSE(popover->get_visible());
    }

    SECTION("Return dismisses without accepting the selected item")
    {
      CHECK_FALSE(tryEmitCompletionKey(entry, GDK_KEY_Return));
      CHECK(entry.get_text() == "$a");
      CHECK_FALSE(popover->get_visible());

      controller.applySelected();
      CHECK(entry.get_text() == "$a");
    }

    SECTION("Keypad Enter dismisses without accepting the selected item")
    {
      CHECK_FALSE(tryEmitCompletionKey(entry, GDK_KEY_KP_Enter));
      CHECK(entry.get_text() == "$a");
      CHECK_FALSE(popover->get_visible());

      controller.applySelected();
      CHECK(entry.get_text() == "$a");
    }
  }

  TEST_CASE("EntryCompletionController - page navigation uses the visible viewport")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$a");
    entry.set_position(charCount("$a"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                { return pageCompletionResult(); }};
    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);
    auto* const scrolledWindow = dynamic_cast<Gtk::ScrolledWindow*>(popover->get_child());
    REQUIRE(scrolledWindow != nullptr);

    controller.update();
    REQUIRE(popover->get_visible());

    auto const adjustmentPtr = scrolledWindow->get_vadjustment();
    REQUIRE(adjustmentPtr);
    adjustmentPtr->set_upper(120.0);
    adjustmentPtr->set_page_size(30.0);

    CHECK(tryEmitCompletionKey(entry, GDK_KEY_Page_Down));
    CHECK(tryEmitCompletionKey(entry, GDK_KEY_Page_Down));
    CHECK(tryEmitCompletionKey(entry, GDK_KEY_Page_Up));
    CHECK(popover->get_visible());

    controller.applySelected();
    CHECK(entry.get_text() == "$item3");
  }

  TEST_CASE("EntryCompletionController - clears completion state when entry focus leaves")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$al");
    entry.set_position(charCount("$al"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                {
                                                  auto items = std::vector<rt::CompletionItem>{};
                                                  items.push_back(rt::CompletionItem{
                                                    .displayText = "$album",
                                                    .insertText = "$album",
                                                    .detail = {},
                                                    .rank = 0,
                                                  });
                                                  return rt::CompletionResult{
                                                    .replaceBegin = 0,
                                                    .replaceEnd = std::string_view{"$al"}.size(),
                                                    .items = std::move(items),
                                                  };
                                                }};

    controller.update();
    REQUIRE(tryEmitFocusLeave(entry));
    controller.applySelected();

    CHECK(entry.get_text() == "$al");
  }

  TEST_CASE("EntryCompletionController - dismisses popup on outside press without modal autohide")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$al");
    entry.set_position(charCount("$al"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                {
                                                  auto items = std::vector<rt::CompletionItem>{};
                                                  items.push_back(rt::CompletionItem{
                                                    .displayText = "$album",
                                                    .insertText = "$album",
                                                    .detail = {},
                                                    .rank = 0,
                                                  });
                                                  return rt::CompletionResult{
                                                    .replaceBegin = 0,
                                                    .replaceEnd = std::string_view{"$al"}.size(),
                                                    .items = std::move(items),
                                                  };
                                                }};

    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);
    CHECK_FALSE(popover->get_autohide());

    controller.update();
    REQUIRE(popover->get_visible());

    REQUIRE(tryEmitGesturePressed(window, 1, -100.0, -100.0, Gtk::PropagationPhase::CAPTURE));

    CHECK_FALSE(popover->get_visible());
    controller.applySelected();
    CHECK(entry.get_text() == "$al");
  }

  TEST_CASE("EntryCompletionController - clears completion state when popover closes")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    entry.set_text("$al");
    entry.set_position(charCount("$al"));

    auto controller = EntryCompletionController{entry,
                                                ao::test::englishMessageCatalog(),
                                                [](std::string_view, std::size_t) -> std::optional<rt::CompletionResult>
                                                {
                                                  auto items = std::vector<rt::CompletionItem>{};
                                                  items.push_back(rt::CompletionItem{
                                                    .displayText = "$album",
                                                    .insertText = "$album",
                                                    .detail = {},
                                                    .rank = 0,
                                                  });
                                                  return rt::CompletionResult{
                                                    .replaceBegin = 0,
                                                    .replaceEnd = std::string_view{"$al"}.size(),
                                                    .items = std::move(items),
                                                  };
                                                }};

    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);
    CHECK_FALSE(popover->get_autohide());

    controller.update();
    emitClosed(*popover);
    controller.applySelected();

    CHECK(entry.get_text() == "$al");
  }
} // namespace ao::gtk::test
