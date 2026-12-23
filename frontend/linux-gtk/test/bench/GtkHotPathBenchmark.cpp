// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

// Opt-in micro-benchmarks for the GTK frontend's hot paths (per-keystroke
// completion, per-commit model deltas, per-cell identity lookups). Built as the
// standalone ao_gtk_bench target and run through //frontend/linux-gtk:gtk_bench_test
// under the owned Xvfb display, so the numbers reflect the real gtkmm widget path
// rather than a headless approximation. Timings are printed as "BENCH <name> ..."
// lines and read from the test log.

#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "linux-gtk/app/GtkMainContextExecutor.h"
#include "linux-gtk/completion/EntryCompletionController.h"
#include "linux-gtk/image/ImageCache.h"
#include "linux-gtk/image/ResourceImageLoader.h"
#include "linux-gtk/test/GtkApplicationTestSupport.h"
#include "linux-gtk/test/GtkRuntimeTestSupport.h"
#include "linux-gtk/test/GtkWidgetTestSupport.h"
#include "linux-gtk/track/TrackListItem.h"
#include "linux-gtk/track/TrackListModel.h"
#include "linux-gtk/track/TrackQuickFilter.h"
#include "linux-gtk/track/TrackRowCache.h"
#include "linux-gtk/track/TrackRowObject.h"
#include "linux-gtk/track/TrackViewPage.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/library/LibraryChangesTestAccess.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackBuilder.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryDurability.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gdk/gdkenums.h>
#include <gdk/gdkkeysyms.h>
#include <gdkmm/frameclock.h>
#include <glibmm/main.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtk/gtk.h>
#include <gtkmm/entry.h>
#include <gtkmm/eventcontroller.h>
#include <gtkmm/eventcontrollerfocus.h>
#include <gtkmm/eventcontrollerkey.h>
#include <gtkmm/label.h>
#include <gtkmm/listview.h>
#include <gtkmm/popover.h>
#include <gtkmm/singleselection.h>
#include <gtkmm/window.h>
#include <sigc++/scoped_connection.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ao::gtk::bench
{
  using ao::gtk::test::drainGtkEvents;
  using ao::gtk::test::ensureGtkApplication;
  using ao::gtk::test::GtkRuntimeFixture;

  namespace
  {
    constexpr std::size_t kTrackCount = 50000;
    constexpr ::guint kWindowRows = 40;
    constexpr std::size_t kWindowColumns = 10;
    constexpr std::size_t kTimingRuns = 9;

    std::vector<TrackId> seedLibrary(library::MusicLibrary& library,
                                     std::size_t const count,
                                     bool const withHan = false)
    {
      auto transaction = library::test::writeTransaction(library);
      auto trackIds = std::vector<TrackId>{};
      trackIds.reserve(count);

      REQUIRE(transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          auto writer = write.tracks();

          for (std::size_t const index : std::views::iota(std::size_t{0}, count))
          {
            auto builder = library::TrackBuilder::makeEmpty();
            // Named spec: the builder stores non-owning views into it.
            auto spec = library::test::TrackSpec{
              .title = std::format("Track {:05}", index),
              .artist = std::format("Artist {:03}", index % 100),
              .album = std::format("Album {:04}", index % 1000),
              .albumArtist = std::format("Album Artist {:03}", index % 100),
              .genre = std::format("Genre {:02}", index % 40),
              .uri = std::format("music/track_{}.flac", index),
              .duration = std::chrono::minutes{3},
            };
            if (withHan)
            {
              spec.artist = index == 0 ? "周杰倫" : std::format("王菲{:04}", index % 5000);

              if (index == 0)
              {
                spec.title = "Zhou Live";
              }
            }

            library::test::applyTrackSpec(builder, spec);
            trackIds.push_back(
              ao::test::requireValue(writer.create(builder, library::FileManifestBuilder::makeEmpty())));
          }

          return {};
        }));

      REQUIRE(transaction.commit());
      return trackIds;
    }

    std::uint64_t libraryRevision(library::MusicLibrary const& library)
    {
      auto const transaction = library.readTransaction();
      return library.libraryRevision(transaction);
    }

    std::int64_t nowNs()
    {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
    }

    std::int64_t medianOf(std::vector<std::int64_t> samples)
    {
      std::ranges::sort(samples);
      return samples[samples.size() / 2];
    }

    void report(std::string_view name, std::vector<std::int64_t> samples, std::string_view detail = {})
    {
      std::ranges::sort(samples);
      std::println("BENCH {} median_ns={} min_ns={} max_ns={} runs={} {}",
                   name,
                   samples[samples.size() / 2],
                   samples.front(),
                   samples.back(),
                   samples.size(),
                   detail);
    }

    template<typename F>
    std::vector<std::int64_t> timeRuns(std::size_t const runs, F const& fn)
    {
      auto samples = std::vector<std::int64_t>{};
      samples.reserve(runs);

      for (std::size_t run = 0; run < runs; ++run)
      {
        auto const start = nowNs();
        fn();
        samples.push_back(nowNs() - start);
      }

      return samples;
    }
  } // namespace

  TEST_CASE("GTK bench - track list model window lookups and filter commit")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture =
      GtkRuntimeFixture{[](library::MusicLibrary& library) { std::ignore = seedLibrary(library, kTrackCount); }};
    auto& runtime = fixture.runtime();
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate(rt::NavigationRequest{
      .target = rt::GlobalViewKind::AllTracks,
    }));
    auto const projectionPtr = ao::test::requireValue(runtime.views().findTrackListProjection(viewId));
    auto const rowCache = TrackRowCache{runtime.library(), ao::test::englishMessageCatalog()};
    auto const modelPtr = TrackListModel::create(rowCache);
    modelPtr->bindProjection(projectionPtr);
    REQUIRE(modelPtr->get_n_items() == kTrackCount);

    // Warm the item pool and row cache for the top window, as a scrolled-in view would be.
    for (::guint row = 0; row < kWindowRows; ++row)
    {
      auto const itemPtr = std::dynamic_pointer_cast<TrackListItem>(modelPtr->get_object(row));
      REQUIRE(itemPtr);
      REQUIRE(modelPtr->trackRow(itemPtr->trackId()) != nullptr);
    }

    // Simulates one ColumnView relayout: every visible column asks the model for
    // the same row positions.
    auto const getItemSamples = timeRuns(kTimingRuns,
                                         [&]
                                         {
                                           for (::guint row = 0; row < kWindowRows; ++row)
                                           {
                                             for (std::size_t column = 0; column < kWindowColumns; ++column)
                                             {
                                               [[maybe_unused]] auto const itemPtr = modelPtr->get_object(row);
                                             }
                                           }
                                         });
    report(
      "model-get-item-window", getItemSamples, std::format("{} positions x {} columns", kWindowRows, kWindowColumns));

    auto const trackRowSamples =
      timeRuns(kTimingRuns,
               [&]
               {
                 for (::guint row = 0; row < kWindowRows; ++row)
                 {
                   auto const itemPtr = std::dynamic_pointer_cast<TrackListItem>(modelPtr->get_object(row));
                   [[maybe_unused]] auto const rowPtr = modelPtr->trackRow(itemPtr->trackId());
                 }
               });
    report("model-track-row-window", trackRowSamples, std::format("{} rows", kWindowRows));

    // Full filter commits: the real per-commit path the quick filter drives after
    // its debounce, including projection rebuild and the model's delta batch.
    auto const narrowFilter = std::string{R"($title contains "Track 0004")"};
    auto const commitSamples = timeRuns(kTimingRuns,
                                        [&]
                                        {
                                          REQUIRE(runtime.views().setFilter(viewId, narrowFilter));
                                          drainGtkEvents();
                                          REQUIRE(runtime.views().setFilter(viewId, ""));
                                          drainGtkEvents();
                                        });
    report("view-set-filter-commit", commitSamples, std::format("{} tracks", kTrackCount));
  }

  TEST_CASE("GTK bench - quick-filter completion per keystroke")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto storage = rt::test::MusicLibraryFixture{};
    std::ignore = seedLibrary(storage.library(), kTrackCount);

    auto changesExecutor = async::LoopExecutor{};
    auto changes = rt::LibraryChanges{changesExecutor, libraryRevision(storage.library()), "gtk-bench"};
    auto const aliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = rt::CompletionService{storage.library(), changes, nullptr, aliasPolicyPtr.get()};
    auto completer = uimodel::TrackFilterCompleter{service};

    auto window = Gtk::Window{};
    auto entry = Gtk::Entry{};
    window.set_child(entry);
    window.set_visible(true);

    // Only keystrokes count; clearing the entry between rounds also emits changed.
    bool countProviderCalls = false;
    std::size_t providerCalls = 0;
    std::int64_t providerNs = 0;
    auto optLastProviderInput = std::optional<std::pair<std::string, std::size_t>>{};
    auto const controller = EntryCompletionController{entry,
                                                      ao::test::englishMessageCatalog(),
                                                      [&](std::string_view text, std::size_t cursor)
                                                      {
                                                        auto const start = nowNs();
                                                        auto optResult = completer.complete(text, cursor);

                                                        if (countProviderCalls)
                                                        {
                                                          ++providerCalls;
                                                          providerNs += nowNs() - start;
                                                          optLastProviderInput.emplace(std::string{text}, cursor);
                                                        }

                                                        return optResult;
                                                      },
                                                      EntryCompletionControllerOptions{.acceptOnReturn = true}};

    auto const query = std::string{"Track 1234"};
    auto const firstKey = std::string_view{query}.substr(0, 1);

    // The first key of a fresh completer over an already materialized vocabulary.
    auto freshCompleterSamples = std::vector<std::int64_t>{};
    std::ignore = uimodel::TrackFilterCompleter{service}.complete(query, query.size());

    for (std::size_t run = 0; run < kTimingRuns; ++run)
    {
      auto freshCompleter = uimodel::TrackFilterCompleter{service};
      auto const start = nowNs();
      auto const optResult = freshCompleter.complete(firstKey, firstKey.size());
      freshCompleterSamples.push_back(nowNs() - start);
      REQUIRE(optResult);
    }

    report("completion-provider-first-key-fresh", freshCompleterSamples, std::format("over {} tracks", kTrackCount));

    // The first key of a service that has never materialized its vocabulary, as at startup.
    auto coldServiceSamples = std::vector<std::int64_t>{};

    for (std::size_t run = 0; run < kTimingRuns; ++run)
    {
      auto const freshChanges = rt::test::makeStateOnlyLibraryChanges(storage.library());
      auto freshService = rt::CompletionService{storage.library(), freshChanges, nullptr, aliasPolicyPtr.get()};
      auto freshCompleter = uimodel::TrackFilterCompleter{freshService};
      auto const start = nowNs();
      auto const optResult = freshCompleter.complete(firstKey, firstKey.size());
      coldServiceSamples.push_back(nowNs() - start);
      REQUIRE(optResult);
    }

    report(
      "completion-provider-first-key-cold-service", coldServiceSamples, std::format("over {} tracks", kTrackCount));

    // The first key after a published library change dirties the warm service's snapshot.
    auto libraryChangeSamples = std::vector<std::int64_t>{};

    for (std::size_t run = 0; run < kTimingRuns; ++run)
    {
      // Sorts before every seeded "Track NNNNN" title, so the timed first-key
      // result lists it among its frequency-1 matches.
      auto const addedTitle = std::format("Taken after change {}", run);
      auto const trackId = library::test::addTrackWithUniqueFixtureUri(
        storage.library(),
        library::test::TrackSpec{.title = addedTitle, .uri = std::format("music/added_{}.flac", run)});
      auto const revision = libraryRevision(storage.library());
      // Dispatch from the executor's own thread delivers inline.
      rt::test::LibraryChangesAccess::publish(
        changes, rt::LibraryChangeSet{.libraryRevision = revision, .tracksInserted = {trackId}});
      REQUIRE(changes.appliedRevision() == revision);

      auto const start = nowNs();
      auto const optResult = completer.complete(firstKey, firstKey.size());
      libraryChangeSamples.push_back(nowNs() - start);
      REQUIRE(optResult);
      REQUIRE(std::ranges::contains(optResult->items, addedTitle, &rt::CompletionItem::displayText));
    }

    report("completion-provider-first-key-after-library-change",
           libraryChangeSamples,
           std::format("over {} tracks", kTrackCount));

    REQUIRE(completer.complete(query, query.size()));
    drainGtkEvents();

    // Provider-only cost per keystroke (uimodel completer over the aggregated vocabulary).
    auto providerSamples = std::vector<std::int64_t>{};

    for (std::size_t len = 1; len <= query.size(); ++len)
    {
      auto const prefix = std::string_view{query}.substr(0, len);
      providerSamples.push_back(
        medianOf(timeRuns(3, [&] { std::ignore = completer.complete(prefix, prefix.size()); })));
    }

    report("completion-provider-per-keystroke",
           providerSamples,
           std::format("typing '{}' over {} tracks", query, kTrackCount));

    // Full GTK per-keystroke path. gtk_editable_insert_text() emits changed before
    // the cursor moves past the new text, so the provider would see cursor 0 and an
    // empty prefix; GtkText's insert-at-cursor keybinding signal moves the cursor
    // first, like a typed key. Each round types the whole query from an empty
    // entry; per-position samples are combined across rounds.
    auto* const textWidget = ::gtk_editable_get_delegate(GTK_EDITABLE(entry.gobj()));
    REQUIRE(GTK_IS_TEXT(textWidget));
    auto perPositionSamples = std::vector<std::vector<std::int64_t>>(query.size());
    constexpr std::size_t kKeystrokeRounds = 3;

    for (std::size_t round = 0; round < kKeystrokeRounds; ++round)
    {
      countProviderCalls = false;
      entry.set_text("");
      drainGtkEvents();
      countProviderCalls = true;

      for (std::size_t position = 0; position < query.size(); ++position)
      {
        auto const chunk = std::string{query[position]};
        optLastProviderInput.reset();
        perPositionSamples[position].push_back(timeRuns(1,
                                                        [&]
                                                        {
                                                          ::g_signal_emit_by_name(
                                                            textWidget, "insert-at-cursor", chunk.c_str());
                                                          drainGtkEvents();
                                                        })[0]);

        auto const typed = query.substr(0, position + 1);
        REQUIRE(optLastProviderInput == std::pair<std::string, std::size_t>{typed, typed.size()});
      }

      REQUIRE(entry.get_text().raw() == query);
    }

    countProviderCalls = false;

    auto keystrokeSamples = std::vector<std::int64_t>{};
    keystrokeSamples.reserve(query.size());

    for (auto const& samples : perPositionSamples)
    {
      keystrokeSamples.push_back(medianOf(samples));
    }

    report("completion-keystroke-total", keystrokeSamples, std::format("typing '{}'", query));
    std::println("BENCH completion-provider-calls={} of {} keystrokes provider_total_ns={}",
                 providerCalls,
                 query.size() * kKeystrokeRounds,
                 providerNs);
  }

  namespace
  {
    struct QuickFilterSamples final
    {
      std::vector<std::int64_t> model;
      std::vector<std::int64_t> editReturn;
      std::vector<std::int64_t> layout;

      void print(std::string_view state) const
      {
        auto const detail = std::format(
          "tracks={} prefix=single-digit-word alias-policy=none ordering-policy=none debounce=disabled", kTrackCount);
        report(std::format("quick-filter-{}-input-to-model", state), model, detail);
        report(std::format("quick-filter-{}-input-to-edit-return", state), editReturn, detail);
        std::println("BENCH quick-filter-{}-layout observed={} missing={} {}",
                     state,
                     layout.size(),
                     model.size() - layout.size(),
                     detail);

        if (!layout.empty())
        {
          report(std::format("quick-filter-{}-input-to-popup-layout-signal", state), layout, detail);
        }
      }
    };

    void presentFocused(test::GtkWindowFixture& window, TrackQuickFilter& filter)
    {
      window.mount(filter);
      window.present();
      auto const focusPtr = test::findController<Gtk::EventControllerFocus>(filter.entry());
      REQUIRE(focusPtr);
      REQUIRE(filter.entry().grab_focus());
      REQUIRE(test::tryPumpGtkEventsUntil([&] { return focusPtr->contains_focus(); }));
    }

    void measureQuickFilter(TrackQuickFilter& filter,
                            char const* prefix,
                            QuickFilterSamples& samples,
                            bool const expectPending)
    {
      auto& entry = filter.entry();
      auto* const textWidget = ::gtk_editable_get_delegate(GTK_EDITABLE(entry.gobj()));
      REQUIRE(GTK_IS_TEXT(textWidget));
      auto* const popover = test::findWidgetByClass<Gtk::Popover>(entry, "ao-query-completion-popover");
      REQUIRE(popover != nullptr);
      auto* const list = test::findWidget<Gtk::ListView>(*popover);
      REQUIRE(list != nullptr);
      auto const modelPtr = std::dynamic_pointer_cast<Gtk::SingleSelection>(list->get_model());
      REQUIRE(modelPtr);
      REQUIRE(modelPtr->get_n_items() == 0);
      REQUIRE_FALSE(popover->get_mapped());

      std::size_t modelChanges = 0;
      std::int64_t modelAt = 0;
      std::int64_t layoutAt = 0;
      auto const itemsConnection = sigc::scoped_connection{modelPtr->signal_items_changed().connect(
        [&](auto, auto, auto added)
        {
          ++modelChanges;

          if (modelChanges == 1 && added != 0)
          {
            modelAt = nowNs();
          }
        })};

      bool unmapped = false;
      auto const unmapConnection = sigc::scoped_connection{popover->signal_unmap().connect([&] { unmapped = true; })};

      // Subscribe before popup() can lay out synchronously. The first mapped paint phase ends
      // observation even if no layout was requested. Neither signal proves frame presentation.
      bool painted = false;
      auto layoutConnection = sigc::scoped_connection{};
      auto paintConnection = sigc::scoped_connection{};
      auto const watchSurface = [&]
      {
        auto const surfacePtr = popover->get_surface();
        layoutConnection = surfacePtr->signal_layout().connect(
          [&](auto, auto)
          {
            if (modelAt != 0 && !painted && layoutAt == 0 && popover->get_mapped())
            {
              layoutAt = nowNs();
            }
          });
        Glib::RefPtr<Gdk::FrameClock> const frameClockPtr = surfacePtr->get_frame_clock();
        paintConnection = frameClockPtr->signal_paint().connect(
          [&]
          {
            if (modelAt != 0 && popover->get_mapped())
            {
              painted = true;
            }
          });
      };
      auto realizeConnection = sigc::scoped_connection{popover->signal_realize().connect(watchSurface)};

      if (popover->get_realized())
      {
        watchSurface();
      }

      auto const start = nowNs();
      ::g_signal_emit_by_name(textWidget, "insert-at-cursor", prefix);
      auto const returnedAt = nowNs();
      bool const pending = modelAt == 0;

      auto const allocatedFirstRow = [&]
      {
        auto const* const row = test::findWidgetByClass<Gtk::Label>(*list, "ao-query-completion-row-title");
        return row != nullptr && row->get_mapped() && row->get_width() > 0 && row->get_height() > 0 ? row : nullptr;
      };
      REQUIRE(test::tryPumpGtkEventsUntil(
        [&]
        {
          if (unmapped || modelChanges > 1)
          {
            return true;
          }

          if (modelAt == 0)
          {
            return false;
          }

          // A pending build must not consume the observation window for the popup's own layout.
          auto const elapsed = std::chrono::nanoseconds{nowNs() - std::max(modelAt, returnedAt)};
          return (layoutAt != 0 || painted || elapsed >= std::chrono::milliseconds{100}) &&
                 allocatedFirstRow() != nullptr;
        }));
      realizeConnection.disconnect();
      paintConnection.disconnect();
      layoutConnection.disconnect();

      // A later replacement must not make an earlier, stale publication look correct.
      REQUIRE_FALSE(unmapped);
      REQUIRE(pending == expectPending);
      REQUIRE(modelAt != 0);
      REQUIRE(modelChanges == 1);
      REQUIRE(filter.text() == prefix);
      REQUIRE(filter.position() == 1);
      REQUIRE(popover->get_mapped());
      REQUIRE(modelPtr->get_n_items() == rt::kCompletionResultLimit);
      REQUIRE(modelPtr->get_selected() == 0);
      auto const* const first = allocatedFirstRow();
      REQUIRE(first != nullptr);
      REQUIRE(first->get_text() == std::format("Genre {}0", prefix));

      auto const keyPtr = test::findControllerIf<Gtk::EventControllerKey>(
        entry,
        [](auto const& controller) { return controller.get_propagation_phase() == Gtk::PropagationPhase::CAPTURE; });
      REQUIRE(keyPtr);

      for (auto const key : {GDK_KEY_Down, GDK_KEY_Return})
      {
        gboolean handled = FALSE;
        ::g_signal_emit_by_name(keyPtr->gobj(), "key-pressed", key, 0U, GdkModifierType{}, &handled);
        REQUIRE(handled == TRUE);
      }

      REQUIRE(filter.text() == std::format("\"Genre {}1\"", prefix));
      REQUIRE_FALSE(popover->get_visible());
      samples.model.push_back(modelAt - start);
      samples.editReturn.push_back(returnedAt - start);

      if (layoutAt != 0)
      {
        samples.layout.push_back(layoutAt - start);
      }
    }
  } // namespace

  TEST_CASE("GTK bench - Quick Filter entry to usable suggestions", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    bool const prepared = GENERATE(false, true);
    auto fixture =
      GtkRuntimeFixture{[](library::MusicLibrary& library) { std::ignore = seedLibrary(library, kTrackCount); }};
    auto& runtime = fixture.runtime();

    if (prepared)
    {
      runtime.completion().enableQuickPreparation(nullptr);
    }

    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    drainGtkEvents();

    auto first = QuickFilterSamples{};
    auto fresh = QuickFilterSamples{};
    auto warm = QuickFilterSamples{};

    for (std::size_t run = 0; run <= kTimingRuns; ++run)
    {
      auto filter = TrackQuickFilter{runtime.completion(),
                                     runtime.views(),
                                     runtime.workspace(),
                                     ao::test::englishMessageCatalog(),
                                     [](auto, auto) { return sigc::connection{}; }};
      auto window = test::GtkWindowFixture{};
      presentFocused(window, filter);

      // Fresh widgets reuse the service's prepared index or its synchronous aggregate.
      measureQuickFilter(filter, run % 2 == 0 ? "1" : "2", run == 0 ? first : fresh, prepared && run == 0);

      if (run != 0)
      {
        filter.setText("");
        drainGtkEvents();
        measureQuickFilter(filter, run % 2 == 0 ? "2" : "1", warm, false);
      }
    }

    first.print(prepared ? "prepared-first-service" : "first-service");
    fresh.print(prepared ? "prepared-fresh-widget" : "fresh-widget");
    warm.print(prepared ? "prepared-warm-widget" : "warm-widget");
  }

  TEST_CASE("GTK bench - Quick Filter ICU suggestions during typing", "[concurrency]")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    bool const miss = GENERATE(false, true);
    auto const temp = ao::test::TempDir{};
    auto const root = temp.path() / "music";
    auto const database = temp.path() / "db";
    std::filesystem::create_directories(root);
    std::filesystem::create_directories(database);
    {
      auto library = library::test::makeTestMusicLibrary(root, database);
      std::ignore = seedLibrary(library, kTrackCount, true);
    }

    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto owner = ao::test::requireValue(rt::AppRuntimeOwner::open(rt::AppRuntimeDependencies{
      .executorPtr = std::make_unique<GtkMainContextExecutor>(),
      .musicRoot = root,
      .databasePath = database,
      .musicLibraryPinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
      .musicLibraryDurability = rt::LibraryDurability::Unflushed,
      .workspaceConfigStorePtr = std::make_unique<rt::ConfigStore>(temp.path() / "config.yaml"),
      .completionAliasPolicy = policyPtr.get(),
    }));
    auto& runtime = owner.runtime();
    auto& completion = runtime.completion();
    completion.enableQuickPreparation(i18n::createIcuCompletionAliasPolicy());
    REQUIRE(runtime.workspace().navigate({.target = rt::GlobalViewKind::AllTracks}));
    auto filter = TrackQuickFilter{completion,
                                   runtime.views(),
                                   runtime.workspace(),
                                   ao::test::englishMessageCatalog(),
                                   [](auto, auto) { return sigc::connection{}; }};
    auto window = test::GtkWindowFixture{};
    presentFocused(window, filter);
    auto* const text = ::gtk_editable_get_delegate(GTK_EDITABLE(filter.entry().gobj()));
    REQUIRE(GTK_IS_TEXT(text));
    auto* const popover = test::findWidgetByClass<Gtk::Popover>(filter.entry(), "ao-query-completion-popover");
    REQUIRE(popover != nullptr);
    auto* const list = test::findWidget<Gtk::ListView>(*popover);
    REQUIRE(list != nullptr);
    auto const modelPtr = std::dynamic_pointer_cast<Gtk::SingleSelection>(list->get_model());
    REQUIRE(modelPtr);
    REQUIRE(modelPtr->get_n_items() == 0);

    // Both readiness notifications can run before the popup's first frame.
    auto publications = std::vector<std::int64_t>{};
    publications.reserve(2);
    bool appended = true;
    auto itemsConnection = sigc::scoped_connection{modelPtr->signal_items_changed().connect(
      [&](auto position, auto removed, auto added)
      {
        appended = appended && position == publications.size() && removed == 0 && added == 1;
        publications.push_back(nowNs());
      })};
    bool unmapped = false;
    auto const unmapConnection = sigc::scoped_connection{popover->signal_unmap().connect([&] { unmapped = true; })};
    std::size_t readyCount = 0;
    std::size_t literalPublications = 0;
    std::int64_t readyAt = 0;
    // Signal delivers in connection order, after the filter's synchronous refresh.
    auto const subscription = completion.onQuickReady(
      [&]
      {
        readyAt = nowNs();

        if (++readyCount == 1)
        {
          literalPublications = publications.size();
        }
      });

    auto const contextPtr = Glib::MainContext::get_default();
    std::int64_t ownerMax = 0;
    auto const typeBurst = [&](std::string_view keys)
    {
      std::int64_t editMax = 0;

      for (char const key : keys)
      {
        auto const chunk = std::string{key};
        auto const start = nowNs();
        ::g_signal_emit_by_name(text, "insert-at-cursor", chunk.c_str());
        editMax = std::max(editMax, nowNs() - start);
      }

      ownerMax = std::max(ownerMax, editMax);
      return editMax;
    };
    auto const prefix = std::string_view{miss ? "zhoujielum" : "zhou"};
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds{10};
    auto const start = nowNs();
    auto const coldEditMax = typeBurst(prefix);

    // Time nonblocking dispatches, not the wait for worker completion or a GTK frame.
    bool settled = false;

    while (!settled && std::chrono::steady_clock::now() < deadline)
    {
      auto const before = nowNs();

      if (!contextPtr->iteration(false))
      {
        std::this_thread::yield();
        continue;
      }

      ownerMax = std::max(ownerMax, nowNs() - before);

      if (readyCount >= 2)
      {
        auto const* const alias = test::findLabelByText(*list, "周杰倫");

        settled =
          miss || (alias != nullptr && alias->get_mapped() && alias->get_width() > 0 && alias->get_height() > 0);
      }
    }

    itemsConnection.disconnect();
    REQUIRE(settled);
    REQUIRE(readyCount == 2);
    REQUIRE(literalPublications == (miss ? 0U : 1U));
    REQUIRE(filter.text().raw() == prefix);
    REQUIRE_FALSE(unmapped);
    auto const detail = std::format("tracks={} numbered-han-artists=5000 debounce=disabled", kTrackCount);

    if (miss)
    {
      // A hidden popup alone cannot distinguish a miss from a pending lookup or an alias failure.
      auto probe = uimodel::TrackFilterCompleter{completion};
      auto const result = probe.query(prefix, prefix.size());
      REQUIRE(result.status.isDefinitive());
      REQUIRE_FALSE(result.optResult);
      REQUIRE(publications.empty());
      REQUIRE_FALSE(popover->get_visible());
      std::println("BENCH quick-filter-icu-near-miss prefix={} edit_max_ns={} final_ready_ns={} owner_max_ns={} {}",
                   prefix,
                   coldEditMax,
                   readyAt - start,
                   ownerMax,
                   detail);
      return;
    }

    REQUIRE(publications.size() == 2);
    REQUIRE(appended);
    REQUIRE(popover->get_mapped());
    REQUIRE(test::findLabelByText(*list, "Zhou Live") != nullptr);
    REQUIRE(test::findLabelByText(*list, "周杰倫") != nullptr);
    auto const warmEditMax = typeBurst("jielun");
    REQUIRE(filter.text() == "zhoujielun");
    REQUIRE(modelPtr->get_n_items() == 1);
    REQUIRE_FALSE(unmapped);
    REQUIRE(popover->get_mapped());
    auto const keyPtr = test::findControllerIf<Gtk::EventControllerKey>(
      filter.entry(),
      [](auto const& controller) { return controller.get_propagation_phase() == Gtk::PropagationPhase::CAPTURE; });
    REQUIRE(keyPtr);
    gboolean handled = FALSE;
    auto const beforeAccept = nowNs();
    ::g_signal_emit_by_name(keyPtr->gobj(), "key-pressed", GDK_KEY_Return, 0U, GdkModifierType{}, &handled);
    ownerMax = std::max(ownerMax, nowNs() - beforeAccept);
    REQUIRE(handled == TRUE);
    REQUIRE(filter.text() == "\"周杰倫\"");
    REQUIRE_FALSE(popover->get_visible());
    std::println("BENCH quick-filter-icu-hit prefix={} edit_max_ns={} literal_model_ns={} final_model_ns={} "
                 "suffix=jielun suffix_edit_max_ns={} owner_max_ns={} {}",
                 prefix,
                 coldEditMax,
                 publications[0] - start,
                 publications[1] - start,
                 warmEditMax,
                 ownerMax,
                 detail);
  }

  TEST_CASE("GTK bench - track page filter commit with a realized column view")
  {
    [[maybe_unused]] auto const appPtr = ensureGtkApplication();
    auto fixture =
      GtkRuntimeFixture{[](library::MusicLibrary& library) { std::ignore = seedLibrary(library, kTrackCount); }};
    auto& runtime = fixture.runtime();
    auto const viewId = ao::test::requireValue(runtime.workspace().navigate(rt::NavigationRequest{
      .target = rt::GlobalViewKind::AllTracks,
    }));
    auto const& textCatalog = ao::test::englishMessageCatalog();
    auto const cache = TrackRowCache{runtime.library(), textCatalog};
    auto imageCache = ImageCache{200};
    auto thumbnailLoader = ResourceImageLoader{runtime.resourceBytes(), imageCache, runtime.async()};
    auto window = Gtk::Window{};
    auto const modelPtr = TrackListModel::create(cache);
    auto columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto page = TrackViewPage{rt::kAllTracksListId,
                              modelPtr,
                              columnLayouts,
                              textCatalog,
                              runtime.async(),
                              fixture.editing(),
                              runtime.views(),
                              thumbnailLoader};
    window.set_child(page);
    window.set_default_size(1200, 800);
    window.set_visible(true);

    auto const projectionPtr = ao::test::requireValue(runtime.views().findTrackListProjection(viewId));
    modelPtr->bindProjection(projectionPtr);
    page.applyPresentation(projectionPtr->presentation());
    drainGtkEvents();
    REQUIRE(modelPtr->get_n_items() == kTrackCount);

    auto const narrowFilter = std::string{R"($title contains "Track 0004")"};
    auto const commitSamples = timeRuns(kTimingRuns,
                                        [&]
                                        {
                                          REQUIRE(runtime.views().setFilter(viewId, narrowFilter));
                                          drainGtkEvents();
                                          REQUIRE(runtime.views().setFilter(viewId, ""));
                                          drainGtkEvents();
                                        });
    report("page-filter-commit-realized", commitSamples, std::format("{} tracks", kTrackCount));
  }
} // namespace ao::gtk::bench
