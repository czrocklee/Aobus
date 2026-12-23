// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/completion/EntryCompletionController.h"

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "linux-gtk/app/GtkStyleRuntime.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkNativeInputTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include <ao/Error.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionStatus.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gdk/gdk.h>
#include <gdk/gdkenums.h>
#include <gdk/gdkkeysyms.h>
#include <gdkmm/enums.h>
#include <gdkmm/frameclock.h>
#include <giomm/listmodel.h>
#include <glib-object.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gsl-lite/gsl-lite.hpp>
#include <gtk/gtk.h>
#include <gtkmm/box.h>
#include <gtkmm/button.h>
#include <gtkmm/cssprovider.h>
#include <gtkmm/entry.h>
#include <gtkmm/enums.h>
#include <gtkmm/eventcontroller.h>
#include <gtkmm/eventcontrollerfocus.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/label.h>
#include <gtkmm/listview.h>
#include <gtkmm/popover.h>
#include <gtkmm/scrolledwindow.h>
#include <gtkmm/settings.h>
#include <gtkmm/singleselection.h>
#include <gtkmm/widget.h>
#include <gtkmm/window.h>
#include <sigc++/scoped_connection.h>

#include <array>
#include <chrono>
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

    bool isSuggestionInView(Gtk::ListView& list, std::string const& title)
    {
      auto* const label = findLabelByText(list, title);
      double x = 0;
      double y = 0;
      return label != nullptr && label->get_mapped() && label->get_height() > 0 &&
             label->translate_coordinates(list, 0, 0, x, y) && y >= 0 && y + label->get_height() <= list.get_height();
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
    auto outside = Gtk::Button{"Outside"};
    outside.set_focus_on_click(false);
    auto host = Gtk::Box{Gtk::Orientation::HORIZONTAL};
    host.append(entry);
    host.append(outside);
    auto window = GtkWindowFixture{};
    window.mount(host);
    entry.set_text("$a");

    auto queries = std::vector<std::pair<std::string, std::size_t>>{};
    auto response = rt::CompletionResponse{.optResult = std::nullopt, .status = rt::CompletionStatus::pending()};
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
    auto const focusPtr = findController<Gtk::EventControllerFocus>(entry);
    REQUIRE(focusPtr);
    REQUIRE(entry.grab_focus());
    REQUIRE(tryPumpGtkEventsUntil([&] { return entry.get_mapped() && focusPtr->contains_focus(); }));
    entry.set_position(2);
    auto* const popover = findCompletionPopover(entry);
    REQUIRE(popover != nullptr);
    controller.update();
    REQUIRE(queries.size() == 1);
    REQUIRE_FALSE(popover->get_visible());
    response.optResult = keyboardCompletionResult();

    SECTION("A mapped entry starts a new query only when focused and sensitive")
    {
      SECTION("Text changes while another widget has focus")
      {
        REQUIRE(outside.grab_focus());
        REQUIRE_FALSE(focusPtr->contains_focus());
        entry.set_text("$A");
      }

      SECTION("The parent disables the entry")
      {
        host.set_sensitive(false);
        REQUIRE_FALSE(entry.is_sensitive());
        controller.update();
        host.set_sensitive(true);
      }

      CHECK(queries.size() == 1);
      CHECK_FALSE(popover->get_visible());
      REQUIRE(entry.grab_focus());
      entry.set_position(2);
      controller.update();
      CHECK(queries.size() == 2);
      CHECK(popover->get_visible());
    }

    SECTION("An unmapped entry cannot start another request before a fresh edit")
    {
      REQUIRE(controller.hasActiveRequest());
      entry.set_visible(false);
      REQUIRE_FALSE(entry.get_mapped());
      CHECK_FALSE(controller.hasActiveRequest());
      response.optResult.reset();
      entry.set_text("$");
      entry.set_position(1);
      controller.update();
      CHECK_FALSE(controller.hasActiveRequest());
      CHECK(queries.size() == 1);

      entry.set_visible(true);
      REQUIRE(entry.grab_focus());
      REQUIRE(tryPumpGtkEventsUntil([&] { return entry.get_mapped() && focusPtr->contains_focus(); }));
      response = {.optResult = keyboardCompletionResult()};
      controller.refreshPending();
      CHECK(queries.size() == 1);
      CHECK_FALSE(popover->get_visible());

      entry.set_position(1);
      auto* const text = ::gtk_editable_get_delegate(GTK_EDITABLE(entry.gobj()));
      REQUIRE(GTK_IS_TEXT(text));
      ::g_signal_emit_by_name(text, "insert-at-cursor", "a");
      REQUIRE(queries.size() == 2);
      CHECK(queries.back() == std::pair<std::string, std::size_t>{"$a", 2});
      CHECK(popover->get_visible());
    }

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

      SECTION("A native secondary press outside dismisses without moving focus")
      {
        requireOwnedGtkDisplay();
        bool lostFocus = false;
        auto const leave = sigc::scoped_connection{focusPtr->signal_leave().connect([&] { lostFocus = true; })};
        auto& root = window.window();
        double x = 0;
        double y = 0;
        REQUIRE(tryPumpGtkEventsUntil(
          [&]
          {
            return outside.get_mapped() && outside.get_width() > 0 && outside.get_height() > 0 &&
                   outside.translate_coordinates(root, outside.get_width() / 2.0, outside.get_height() / 2.0, x, y);
          }));
        auto* const target = root.pick(x, y);
        REQUIRE(target != nullptr);
        REQUIRE((target == &outside || target->is_ancestor(outside)));

        // A press handled in window capture need not reach the button's own event controllers.
        auto pointer = GtkNativePointerFixture{root, GDK_BUTTON_SECONDARY};
        pointer.movePointerTo(x, y);
        REQUIRE(controller.hasActiveRequest());
        pointer.press();
        CHECK_FALSE(controller.hasActiveRequest());
        pointer.release();
        REQUIRE_FALSE(lostFocus);
        REQUIRE(focusPtr->contains_focus());
      }

      controller.refreshPending();
      window.drain();
      CHECK(queries.size() == 1);
      CHECK_FALSE(popover->get_visible());
    }

    SECTION("An alias-only selection survives an empty failed rebuild until dismissal")
    {
      controller.setTextProgrammatically("zhou");
      entry.set_position(4);
      auto const aliases = rt::CompletionResult{
        .replaceEnd = 4,
        .items =
          {
            {.displayText = "周杰倫", .insertText = "\"周杰倫\""},
            {.displayText = "周迅", .insertText = "\"周迅\"", .rank = 1},
          },
      };
      response = {.optResult = aliases};
      controller.update();
      REQUIRE(tryPumpGtkEventsUntil([&] { return popover->get_mapped(); }));
      REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Down));

      response = {.optResult = std::nullopt, .status = rt::CompletionStatus::pending()};
      controller.invalidate();
      REQUIRE(tryPumpGtkEventsUntil([&] { return !popover->get_mapped(); }));

      auto const failed = GENERATE(false, true);
      response.status = failed ? rt::CompletionStatus::aliasFailed(Error::Code::InitFailed) : rt::CompletionStatus{};

      controller.refreshPending();
      auto const settled = queries.size();
      response = {.optResult = std::nullopt, .status = rt::CompletionStatus::pending()};
      controller.refreshPending();
      CHECK(queries.size() == settled);
      CHECK_FALSE(popover->get_visible());

      auto const dismissed = failed && GENERATE(false, true);
      auto const emptyResult = failed && !dismissed && GENERATE(false, true);
      CAPTURE(failed, dismissed, emptyResult);

      if (dismissed)
      {
        CHECK_FALSE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == "zhou");
      }

      if (emptyResult)
      {
        response.optResult.emplace();
      }

      controller.invalidate();
      response = {.optResult = aliases};
      controller.refreshPending();

      if (failed && !dismissed)
      {
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == "\"周迅\"");
        CHECK_FALSE(popover->get_visible());
      }
      else
      {
        CHECK(queries.size() == settled);
        CHECK_FALSE(popover->get_visible());
      }
    }

    SECTION("Replacing a single match keeps the popup open through the overlay scrollbar transition")
    {
      Glib::RefPtr<Gtk::Settings> const settingsPtr = entry.get_settings();
      auto const animations = settingsPtr->property_gtk_enable_animations().get_value();
      auto const overlay = settingsPtr->property_gtk_overlay_scrolling().get_value();
      auto const restoreSettings = gsl_lite::finally(
        [&]
        {
          settingsPtr->property_gtk_enable_animations() = animations;
          settingsPtr->property_gtk_overlay_scrolling() = overlay;
        });
      settingsPtr->property_gtk_enable_animations() = true;
      settingsPtr->property_gtk_overlay_scrolling() = true;

      auto* const list = findWidget<Gtk::ListView>(*popover);
      REQUIRE(list != nullptr);
      auto& items = response.optResult->items;
      auto next = std::move(items.back());
      items.pop_back();
      controller.refreshPending();
      REQUIRE(popover->get_mapped());
      auto const surfacePtr = popover->get_surface();
      Glib::RefPtr<Gdk::FrameClock> const clockPtr = surfacePtr->get_frame_clock();
      bool unmapped = false;
      auto const unmap = sigc::scoped_connection{popover->signal_unmap().connect([&] { unmapped = true; })};
      bool laidOut = false;
      auto const layout =
        sigc::scoped_connection{surfacePtr->signal_layout().connect([&](auto, auto) { laidOut = true; })};
      auto const requireVisibleMatch = [&]
      {
        REQUIRE(tryPumpGtkEventsUntil([&] { return laidOut || unmapped; }));
        REQUIRE_FALSE(unmapped);
        REQUIRE(isSuggestionInView(*list, items.front().displayText));
        laidOut = false;
      };
      requireVisibleMatch();

      // GTK's default slider animates for 300 ms. A refresh can fit its first layout and close on a later one.
      auto const start = clockPtr->get_frame_time();
      auto elapsed = std::chrono::microseconds::zero();

      while (elapsed <= std::chrono::milliseconds{300})
      {
        std::swap(items.front(), next);
        controller.refreshPending();
        requireVisibleMatch();
        elapsed = std::chrono::microseconds{clockPtr->get_frame_time() - start};
      }

      REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
      CHECK(entry.get_text() == items.front().insertText);
    }

    SECTION("Appending matches without changing selection preserves manual scrolling")
    {
      response.optResult = pageCompletionResult();
      controller.refreshPending();
      auto* const list = findWidget<Gtk::ListView>(*popover);
      REQUIRE(list != nullptr);
      auto const adjustmentPtr = list->get_vadjustment();
      REQUIRE(tryPumpGtkEventsUntil(
        [&]
        { return adjustmentPtr->get_page_size() > 0 && adjustmentPtr->get_upper() > adjustmentPtr->get_page_size(); }));
      auto const height = adjustmentPtr->get_upper();
      adjustmentPtr->set_value(height - adjustmentPtr->get_page_size());
      REQUIRE(tryPumpGtkEventsUntil([&] { return isSuggestionInView(*list, "$item11"); }));

      response.optResult->items.push_back({.displayText = "Album", .insertText = "$album", .rank = 12});
      response.status = {};
      controller.refreshPending();
      REQUIRE(tryPumpGtkEventsUntil([&] { return adjustmentPtr->get_upper() > height; }));
      CHECK(isSuggestionInView(*list, "$item11"));
      REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
      CHECK(entry.get_text() == "$item0");
    }

    SECTION("A shorter list still reveals a selection that moved from last to first")
    {
      response.optResult = pageCompletionResult();
      controller.refreshPending();
      auto* const list = findWidget<Gtk::ListView>(*popover);
      REQUIRE(list != nullptr);
      REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Up));
      REQUIRE(tryPumpGtkEventsUntil([&] { return isSuggestionInView(*list, "$item11"); }));
      auto const adjustmentPtr = list->get_vadjustment();
      REQUIRE(adjustmentPtr->get_value() > 0);
      auto const height = adjustmentPtr->get_upper();

      auto& items = response.optResult->items;
      items.front() = std::move(items.back());
      items.pop_back();
      response.status = {};
      controller.refreshPending();
      REQUIRE(tryPumpGtkEventsUntil(
        [&] { return adjustmentPtr->get_upper() < height && isSuggestionInView(*list, "$item11"); }));
      REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
      CHECK(entry.get_text() == "$item11");
    }

    SECTION("Partial rows arrive")
    {
      response.optResult->items[1].detail = rt::CompletionDetail::makeUsageFrequency(12);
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
      response.status = {};

      SECTION("The latest scroll or navigation controls the viewport after suggestions are appended")
      {
        auto const restore = GENERATE(false, true);
        auto const wider = GENERATE(false, true);
        CAPTURE(restore, wider);

        auto& styles = GtkStyleRuntime::instance();
        auto const providerPtr = Gtk::CssProvider::create();
        providerPtr->load_from_resource("/org/aobus/app.css");
        auto const removeStyles = gsl_lite::finally([&] { styles.removeProviderForDisplayOf(entry, providerPtr); });
        styles.addProviderForDisplayOf(entry, providerPtr, GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        window.window().add_css_class("ao-theme-modern");

        if (restore)
        {
          REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Down));
        }

        response = {.optResult = pageCompletionResult(), .status = rt::CompletionStatus::pending()};
        controller.invalidate();
        auto const adjustmentPtr = list->get_vadjustment();
        REQUIRE(tryPumpGtkEventsUntil(
          [&]
          {
            return list->get_mapped() && adjustmentPtr->get_page_size() > 0 &&
                   adjustmentPtr->get_upper() > adjustmentPtr->get_page_size();
          }));

        auto const initialWidth = popover->get_width();
        auto const initialHeight = adjustmentPtr->get_upper();
        auto const title = wider ? std::string(300, 'W') : "Album";
        response.optResult->items.push_back({.displayText = title, .insertText = "$album", .rank = 12});
        response.status = {};
        controller.refreshPending();

        if (!restore)
        {
          REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Up));
        }

        REQUIRE(selectionPtr->get_selected() == 12);

        SECTION("The selected suggestion stays visible and wide titles are ellipsized")
        {
          REQUIRE(tryPumpGtkEventsUntil([&] { return !popover->get_visible() || isSuggestionInView(*list, title); }));

          if (wider)
          {
            auto* const label = findLabelByText(*list, title);
            REQUIRE(label != nullptr);
            CHECK(label->get_layout()->is_ellipsized());
          }
        }

        SECTION("Manual scrolling before layout does not change the selection")
        {
          auto const offset = static_cast<std::int32_t>((initialHeight - adjustmentPtr->get_page_size()) / 2);
          adjustmentPtr->set_value(offset);

          SECTION("The viewport stays where the user scrolled")
          {
            REQUIRE(tryPumpGtkEventsUntil([&] { return adjustmentPtr->get_upper() > initialHeight; }));
            auto const surfacePtr = popover->get_surface();
            REQUIRE(surfacePtr);
            bool laidOut = false;
            auto const layoutConnection =
              sigc::scoped_connection{surfacePtr->signal_layout().connect([&](auto, auto) { laidOut = true; })};
            surfacePtr->request_layout();
            REQUIRE(tryPumpGtkEventsUntil([&] { return laidOut; }));
            CHECK(adjustmentPtr->get_value() == offset);
            CHECK_FALSE(isSuggestionInView(*list, title));
          }

          if (restore && wider)
          {
            SECTION("Page Down reveals the last row again even though its index did not change")
            {
              REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Page_Down));
              REQUIRE(tryPumpGtkEventsUntil([&] { return isSuggestionInView(*list, title); }));
            }
          }
        }

        REQUIRE(popover->get_mapped());

        if (wider)
        {
          CHECK(popover->get_width() > initialWidth);
        }

        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == "$album");
      }

      SECTION("The selected insertion is visible at its new rank after an empty pending result")
      {
        REQUIRE(tryPumpGtkEventsUntil([&] { return isSuggestionInView(*list, "$album"); }));
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Down));
        response = {.optResult = std::nullopt, .status = rt::CompletionStatus::pending()};
        controller.invalidate();
        REQUIRE(selectionPtr->get_n_items() == 0);
        REQUIRE_FALSE(popover->get_visible());

        response = {.optResult = pageCompletionResult()};
        response.optResult->items.push_back({.displayText = "Album field", .insertText = "$album", .rank = 12});
        controller.refreshPending();
        REQUIRE(selectionPtr->get_n_items() == 13);
        CHECK(selectionPtr->get_selected() == 12);
        REQUIRE(tryPumpGtkEventsUntil([&] { return isSuggestionInView(*list, "Album field"); }));
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == "$album");
        CHECK_FALSE(popover->get_visible());
      }

      SECTION("Entering a row preserves the keyboard selection but a single click accepts the row")
      {
        requireOwnedGtkDisplay();
        response.optResult->items.push_back({.displayText = "阿", .insertText = "阿", .rank = 2});
        controller.refreshPending();

        auto const pointAt = [&](std::string const& title)
        {
          Gtk::Label* label = nullptr;
          REQUIRE(tryPumpGtkEventsUntil(
            [&]
            {
              label = findLabelByText(*list, title);
              return label != nullptr && label->get_mapped() && label->get_width() > 0 && label->get_height() > 0;
            }));
          auto pointer = GtkNativePointerFixture{*label};
          pointer.movePointerTo(label->get_width() / 2.0, label->get_height() / 2.0);
          REQUIRE(tryPumpGtkEventsUntil([&] { return pointer.motionCount() > 0; }));
        };

        pointAt("$artist");
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Up));
        REQUIRE(selectionPtr->get_selected() == 2);
        pointAt("$album");
        CHECK(selectionPtr->get_selected() == 2);

        SECTION("Tab accepts the keyboard selection")
        {
          REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
          CHECK(entry.get_text() == "阿");
        }

        SECTION("A click accepts the pointed row")
        {
          auto pointer = GtkNativePointerFixture{*list};
          pointer.press();
          pointer.release();
          CHECK(entry.get_text() == "$album");
        }

        CHECK_FALSE(popover->get_visible());
      }

      SECTION("Final publication reuses the model and unchanged rows")
      {
        auto deltas = std::vector<std::array<guint, 3>>{};
        auto const connection = sigc::scoped_connection{selectionPtr->signal_items_changed().connect(
          [&](guint start, guint removed, guint added) { deltas.push_back({start, removed, added}); })};

        SECTION("The rows are unchanged")
        {
          controller.refreshPending();
          CHECK(deltas.empty());
        }

        SECTION("An alias is appended")
        {
          response.optResult->items.push_back({.displayText = "阿", .insertText = "阿", .rank = 2});
          controller.refreshPending();
          CHECK(deltas == std::vector<std::array<guint, 3>>{{2, 0, 1}});
        }

        SECTION("Only the second row's frequency changes")
        {
          ++response.optResult->items[1].detail.frequency;
          controller.refreshPending();
          CHECK(deltas == std::vector<std::array<guint, 3>>{{1, 1, 1}});
        }

        REQUIRE(queries.size() == 3);
        CHECK(list->get_model() == selectionPtr);
      }

      SECTION("An alias error preserves the selected alias but a definitive miss retires it")
      {
        auto const failed = GENERATE(false, true);
        CAPTURE(failed);
        auto const alias = rt::CompletionItem{.displayText = "阿", .insertText = "阿", .rank = 2};
        response.optResult->items.push_back(alias);
        controller.refreshPending();
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Up));
        REQUIRE(selectionPtr->get_selected() == 2);

        response.optResult->items.pop_back();

        if (failed)
        {
          response.status = rt::CompletionStatus::aliasFailed(Error::Code::InitFailed);
        }

        controller.invalidate();
        REQUIRE(selectionPtr->get_n_items() == 2);
        response.status = {};
        response.optResult->items.push_back(alias);
        controller.invalidate();
        REQUIRE(selectionPtr->get_n_items() == 3);
        REQUIRE(tryEmitCompletionKey(entry, GDK_KEY_Tab));
        CHECK(entry.get_text() == (failed ? "阿" : "$artist"));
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

        SECTION("Dismissal during preedit suppresses changes until the next edit")
        {
          SECTION("Regaining focus does not reactivate the dismissed preedit")
          {
            REQUIRE(outside.grab_focus());
            REQUIRE_FALSE(focusPtr->contains_focus());
            REQUIRE(entry.grab_focus());
            REQUIRE(focusPtr->contains_focus());
            entry.set_text("$");
          }

          SECTION("A programmatic replacement dismisses the composition")
          {
            controller.setTextProgrammatically("$");
            ::g_signal_emit_by_name(text, "changed");
          }

          entry.set_position(1);
          endPreedit();
          CHECK(queries.size() == 2);
          CHECK_FALSE(popover->get_visible());
          ::g_signal_emit_by_name(text, "insert-at-cursor", "al");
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
