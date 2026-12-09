// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

// Opt-in micro-benchmarks for the GTK frontend's hot paths (per-keystroke
// completion, per-commit model deltas, per-cell identity lookups). Built as the
// standalone ao_gtk_bench target and run through //test:gtk_bench_test under the
// owned Xvfb display, so the numbers reflect the real gtkmm widget path rather
// than a headless approximation. Timings are printed as "BENCH <name> ..." lines
// and read from the test log.

#include "completion/EntryCompletionController.h"
#include "image/ImageCache.h"
#include "image/ResourceImageLoader.h"
#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/linux-gtk/GtkApplicationTestSupport.h"
#include "test/linux-gtk/GtkRuntimeTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/runtime/library/LibraryChangesTestAccess.h"
#include "track/TrackListItem.h"
#include "track/TrackListModel.h"
#include "track/TrackRowCache.h"
#include "track/TrackRowObject.h"
#include "track/TrackViewPage.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/library/FileManifestBuilder.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackBuilder.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <catch2/catch_test_macros.hpp>
#include <glibmm/main.h>
#include <glibmm/refptr.h>
#include <glibmm/ustring.h>
#include <gtk/gtk.h>
#include <gtkmm/entry.h>
#include <gtkmm/window.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <string_view>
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

    std::vector<TrackId> seedLibrary(library::MusicLibrary& library, std::size_t const count)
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
            auto const spec = library::test::TrackSpec{
              .title = std::format("Track {:05}", index),
              .artist = std::format("Artist {:03}", index % 100),
              .album = std::format("Album {:04}", index % 1000),
              .albumArtist = std::format("Album Artist {:03}", index % 100),
              .genre = std::format("Genre {:02}", index % 40),
              .uri = std::format("music/track_{}.flac", index),
              .duration = std::chrono::minutes{3},
            };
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
