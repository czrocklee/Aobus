// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "linux-gtk/track/TrackQuickFilter.h"

#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkNativeInputTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/CompletionStatus.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/rt/library/LibraryCommands.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gdk/gdk.h>
#include <gdk/gdkenums.h>
#include <gdk/gdkkeysyms.h>
#include <gdkmm/enums.h>
#include <giomm/listmodel.h>
#include <gtk/gtk.h>
#include <gtkmm/button.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontroller.h>
#include <gtkmm/eventcontrollerfocus.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/label.h>
#include <gtkmm/listview.h>
#include <gtkmm/popover.h>
#include <gtkmm/singleselection.h>
#include <sigc++/connection.h>
#include <sigc++/functors/slot.h>
#include <sigc++/scoped_connection.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::gtk::test
{
  namespace
  {
    void presentFocused(GtkWindowFixture& window, TrackQuickFilter& filter)
    {
      window.mount(filter);
      window.present();
      auto const focusPtr = findController<Gtk::EventControllerFocus>(filter.entry());
      REQUIRE(focusPtr);
      REQUIRE(filter.entry().grab_focus());
      REQUIRE(tryPumpGtkEventsUntil([&] { return focusPtr->contains_focus(); }));
    }

    void publishLiteralsAndAwaitLayout(rt::test::ManualExecutor& callbacks, Gtk::Popover& popover)
    {
      bool closed = false;
      bool laidOut = false;
      auto const closeConnection = sigc::scoped_connection{popover.signal_closed().connect([&] { closed = true; })};
      auto layoutConnection = sigc::scoped_connection{};
      auto const watch = [&]
      { layoutConnection = popover.get_surface()->signal_layout().connect([&](auto, auto) { laidOut = true; }); };
      auto const realizeConnection = sigc::scoped_connection{popover.signal_realize().connect(watch)};

      if (popover.get_realized())
      {
        watch();
      }

      REQUIRE(callbacks.tryDrainUntil([&] { return popover.get_visible(); }));
      REQUIRE(tryPumpGtkEventsUntil([&] { return laidOut || closed; }));
      REQUIRE_FALSE(closed);
      REQUIRE(popover.get_mapped());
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
    presentFocused(windowFixture, filter);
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

  TEST_CASE("TrackQuickFilter - prepared suggestions follow the current edit and retire with its owner",
            "[concurrency]")
  {
    class AliasPolicy final : public rt::CompletionAliasPolicy
    {
    public:
      bool canHaveAliases(std::string_view text) const noexcept override { return text == "周杰倫"; }

      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view /*text*/) const override
      {
        output = {"zhoujielun"};
        return {};
      }
    };

    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture = GtkRuntimeFixture{};
    auto& runtime = fixture.runtime();
    auto const firstRes = runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks});
    REQUIRE(firstRes);
    drainGtkEvents();

    auto storage = rt::test::MusicLibraryFixture{};
    auto const id = storage.addTrack(library::test::TrackSpec{
      .title = "Zhou Amber",
      .artist = "周杰倫",
      .album = "Zhou Violet",
      .genre = "True North",
    });
    auto publication = rt::test::ManualExecutor{};
    auto changes = rt::test::makeLibraryChanges(publication, storage.library());
    auto callbacks = rt::test::ManualExecutor{};
    auto preparation = async::Runtime{callbacks, 1};
    auto const policy = AliasPolicy{};
    auto completion = rt::CompletionService{storage.library(), changes, nullptr, &policy, &preparation};
    completion.enableQuickPreparation(std::make_unique<AliasPolicy>());
    auto probe = rt::QuickFilterMatcher{completion};
    bool ready = false;
    auto const subscription = completion.onQuickReady([&] { ready = !probe.query("zhou", 8).status.isPending(); });
    std::size_t schedules = 0;
    auto filterPtr = std::make_unique<TrackQuickFilter>(completion,
                                                        runtime.views(),
                                                        runtime.workspace(),
                                                        ao::test::englishMessageCatalog(),
                                                        [&](auto, auto)
                                                        {
                                                          ++schedules;
                                                          return sigc::connection{};
                                                        });
    auto window = GtkWindowFixture{};
    presentFocused(window, *filterPtr);
    auto* const popover = findWidgetByClass<Gtk::Popover>(filterPtr->entry(), "ao-query-completion-popover");
    REQUIRE(popover != nullptr);
    auto* const list = findWidget<Gtk::ListView>(*popover);
    REQUIRE(list != nullptr);
    auto const selectionPtr = std::dynamic_pointer_cast<Gtk::SingleSelection>(list->get_model());
    REQUIRE(selectionPtr);
    auto* const text = ::gtk_editable_get_delegate(GTK_EDITABLE(filterPtr->entry().gobj()));
    REQUIRE(GTK_IS_TEXT(text));
    auto const insert = [&](char const* chunk)
    {
      ::g_signal_emit_by_name(text, "insert-at-cursor", chunk);
      window.drain();
    };
    auto const finish = [&]
    {
      REQUIRE(callbacks.tryDrainUntil([&] { return ready; }));
      ready = false;
      window.drain();
    };

    insert("true");
    REQUIRE(callbacks.tryWaitUntilQueued());
    REQUIRE(selectionPtr->get_n_items() == 0);
    REQUIRE_FALSE(popover->get_visible());

    SECTION("Composition-only changes do not rearm the draft debounce")
    {
      auto const before = schedules;
      REQUIRE(before != 0);
      bool forwarded = false;
      auto const connection =
        sigc::scoped_connection{filterPtr->entry().signal_changed().connect([&] { forwarded = true; })};

      for (auto const* preedit : {"中", ""})
      {
        ::g_signal_emit_by_name(text, "preedit-changed", preedit);
        ::g_signal_emit_by_name(text, "changed");
      }

      finish();
      REQUIRE(forwarded);
      CHECK(filterPtr->text() == "true");
      CHECK(schedules == before);
      insert("s");
      CHECK(schedules > before);
    }

    SECTION("A new focused view with the same text cannot inherit a pending request")
    {
      auto const acceptBeforeRender = GENERATE(false, true);

      if (acceptBeforeRender)
      {
        publishLiteralsAndAwaitLayout(callbacks, *popover);
        REQUIRE(selectionPtr->get_n_items() == 1);
      }

      bool sawRows = false;
      auto const connection = sigc::scoped_connection{
        selectionPtr->signal_items_changed().connect([&](auto, auto, auto added) { sawRows = sawRows || added != 0; })};
      auto const secondRes = runtime.workspace().navigate(
        {.target = rt::FilteredListTarget{.listId = rt::kAllTracksListId, .filterExpression = "true"}});
      REQUIRE(secondRes);
      REQUIRE(*firstRes != *secondRes);

      if (acceptBeforeRender)
      {
        CHECK_FALSE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Return));
        CHECK(filterPtr->text() == "true");
        CHECK_FALSE(popover->get_visible());
      }
      else if (GENERATE(false, true))
      {
        window.drain();
      }

      finish();
      CHECK(filterPtr->text() == "true");
      CHECK_FALSE(sawRows);
      CHECK_FALSE(popover->get_visible());
    }

    SECTION("An edit before literal publication changes the term and its replacement span")
    {
      insert(" zhou");
      publishLiteralsAndAwaitLayout(callbacks, *popover);
      REQUIRE(selectionPtr->get_n_items() == 2);
      REQUIRE(findLabelByText(*list, "Zhou Amber") != nullptr);
      REQUIRE(callbacks.tryWaitUntilQueued());

      bool addedRows = false;
      auto const rowsConnection = sigc::scoped_connection{selectionPtr->signal_items_changed().connect(
        [&](auto, auto, auto added) { addedRows = addedRows || added != 0; })};

      SECTION("Accepting a literal retires the request before its aliases arrive")
      {
        auto const before = schedules;
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Return));
        REQUIRE(filterPtr->text() == "true \"Zhou Amber\"");
        REQUIRE_FALSE(popover->get_visible());
        auto const afterAccept = schedules;
        REQUIRE(afterAccept > before);
        finish();
        CHECK_FALSE(addedRows);
        CHECK_FALSE(popover->get_visible());
        CHECK(filterPtr->text() == "true \"Zhou Amber\"");
        CHECK(schedules == afterAccept);
      }

      SECTION("The selected literal survives the arrival of a matching alias")
      {
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Down));
        REQUIRE(selectionPtr->get_selected() == 1);
        finish();
        REQUIRE(selectionPtr->get_n_items() == 3);
        CHECK(selectionPtr->get_selected() == 1);
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Return));
        CHECK(filterPtr->text() == "true \"Zhou Violet\"");
        CHECK_FALSE(popover->get_visible());
      }

      SECTION("A selected alias survives a literal-only rebuild unless the user chooses another row")
      {
        auto const navigate = GENERATE(false, true);
        CAPTURE(navigate);
        finish();
        REQUIRE(selectionPtr->get_n_items() == 3);
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Up));
        REQUIRE(selectionPtr->get_selected() == 2);

        auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes, publication};
        commands.addTrack(library::test::TrackSpec{.title = "Unrelated"});
        REQUIRE(selectionPtr->get_n_items() == 0);
        REQUIRE(callbacks.tryDrainUntil([&] { return selectionPtr->get_n_items() != 0; }));
        REQUIRE_FALSE(ready);
        REQUIRE(selectionPtr->get_n_items() == 2);
        REQUIRE(tryPumpGtkEventsUntil([&] { return popover->get_mapped(); }));

        if (navigate)
        {
          REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Down));
          REQUIRE(selectionPtr->get_selected() == 1);
        }

        finish();
        REQUIRE(selectionPtr->get_n_items() == 3);
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Return));
        CHECK(filterPtr->text() == (navigate ? "true \"Zhou Violet\"" : "true \"周杰倫\""));
      }

      SECTION("A stationary pointer over a remapped literal cannot replace a keyboard-selected alias")
      {
        requireOwnedGtkDisplay();
        auto const aliasMapped = [&]
        {
          auto const* const alias = findLabelByText(*list, "周杰倫");
          return alias && alias->get_mapped() && alias->get_height() > 0;
        };
        auto* const display = ::gtk_widget_get_display(GTK_WIDGET(popover->gobj()));
        auto* const device = ::gdk_seat_get_pointer(::gdk_display_get_default_seat(display));
        auto const pointerOverLiteral = [&]
        {
          double x = 0;
          double y = 0;

          if (!popover->get_mapped() ||
              ::gdk_device_get_surface_at_position(device, &x, &y) != popover->get_surface()->gobj())
          {
            return false;
          }

          double offsetX = 0;
          double offsetY = 0;
          ::gtk_native_get_surface_transform(GTK_NATIVE(popover->gobj()), &offsetX, &offsetY);
          auto const* const label = dynamic_cast<Gtk::Label*>(popover->pick(x + offsetX, y + offsetY));
          return label && label->get_text() == "Zhou Violet";
        };
        auto const dispatchPointerCrossings = [display]
        {
          ::gdk_display_sync(display);
          drainGtkEvents();
        };

        finish();
        REQUIRE(tryPumpGtkEventsUntil(aliasMapped));
        {
          auto* const literal = findLabelByText(*list, "Zhou Violet");
          REQUIRE(literal != nullptr);
          auto pointer = GtkNativePointerFixture{*literal};
          pointer.movePointerTo(literal->get_width() / 2.0, literal->get_height() / 2.0);
          REQUIRE(tryPumpGtkEventsUntil([&] { return pointer.motionCount() > 0 && pointerOverLiteral(); }));
        }

        auto const key = selectionPtr->get_selected() == 1 ? GDK_KEY_Down : GDK_KEY_Up;
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), key));
        REQUIRE(selectionPtr->get_selected() == 2);

        auto const surfacePtr = popover->get_surface();
        auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes, publication};
        commands.addTrack(library::test::TrackSpec{.title = "Unrelated"});
        REQUIRE(selectionPtr->get_n_items() == 0);
        REQUIRE(tryPumpGtkEventsUntil(
          [&]
          {
            return !popover->get_mapped() &&
                   ::gdk_device_get_surface_at_position(device, nullptr, nullptr) != surfacePtr->gobj();
          }));
        publishLiteralsAndAwaitLayout(callbacks, *popover);
        REQUIRE(tryPumpGtkEventsUntil(pointerOverLiteral));
        dispatchPointerCrossings();
        REQUIRE_FALSE(ready);
        REQUIRE(selectionPtr->get_n_items() == 2);

        finish();
        REQUIRE(tryPumpGtkEventsUntil([&] { return aliasMapped() && pointerOverLiteral(); }));
        dispatchPointerCrossings();
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Return));
        CHECK(filterPtr->text() == "true \"周杰倫\"");
      }

      SECTION("Closing the popup retires the pending alias refresh")
      {
        popover->popdown();
        REQUIRE(tryPumpGtkEventsUntil([&] { return !popover->get_mapped(); }));
        finish();
        CHECK_FALSE(popover->get_visible());
        CHECK(selectionPtr->get_n_items() == 0);
        CHECK(filterPtr->text() == "true zhou");
      }

      SECTION("Only a track change clears stale rows and refreshes the current input")
      {
        if (GENERATE(false, true))
        {
          finish();
          REQUIRE(selectionPtr->get_n_items() == 3);
        }

        auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes, publication};
        bool invalidated = false;
        auto const invalidation = completion.onQuickInvalidated([&] { invalidated = true; });
        addedRows = false;
        REQUIRE(commands.runTask(commands.commands().createListAsync(rt::ListDraft{.name = "Favorites"})));
        window.drain();
        CHECK_FALSE(invalidated);
        CHECK_FALSE(addedRows);
        CHECK(popover->get_mapped());

        REQUIRE(commands.updateMetadata(std::array{id}, rt::MetadataPatch{.optTitle = "Sunrise"}));
        CHECK(invalidated);
        REQUIRE(selectionPtr->get_n_items() == 0);
        CHECK_FALSE(popover->get_visible());
        window.drain();
        finish();
        REQUIRE(selectionPtr->get_n_items() == 2);
        REQUIRE(tryEmitCompletionKey(filterPtr->entry(), GDK_KEY_Return));
        CHECK(filterPtr->text() == "true \"Zhou Violet\"");
      }

      SECTION("Queued aliases cannot repopulate the model after unmap or destruction")
      {
        window.detachWithoutDraining();
        REQUIRE(selectionPtr->get_n_items() == 0);

        if (GENERATE(false, true))
        {
          filterPtr.reset();
        }

        finish();
        CHECK(probe.query("zhoujie", 8).items.size() == 1);
        CHECK_FALSE(addedRows);
        CHECK(selectionPtr->get_n_items() == 0);
      }
    }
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
    auto filter = TrackQuickFilter{runtime.completion(),
                                   runtime.views(),
                                   runtime.workspace(),
                                   ao::test::englishMessageCatalog(),
                                   [&](std::chrono::milliseconds, sigc::slot<bool()> callback)
                                   {
                                     debounceCallback = std::move(callback);
                                     return sigc::connection{};
                                   }};
    auto window = GtkWindowFixture{};
    presentFocused(window, filter);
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
