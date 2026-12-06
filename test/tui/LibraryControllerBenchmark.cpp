// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

// Library view materialization micro-benchmarks, part of the standalone
// ao_tui_bench target (manual, mimalloc-linked like aobus-tui). The reload case
// measures an explicit reload: it empties the row cache and reinstalls the
// current projection's order and sections without rebuilding the projection or
// reading row data. A publication-driven refresh installs the same way but
// keeps the rows its change set does not name; it is not measured here. The
// window case prices the row data one frame reads when none of its rows are
// cached.
//
// The awaiting-publication cases price installing a view while a commit's
// publication is pending, when installation also checks every track against
// the newer snapshot. The paging case times whole track-table frames, from
// reading rows and trimming the row cache to building and laying out the
// table, while paging through a grouped view far past the cache bound, and
// reports their percentiles, since a frame that trims the cache costs more
// than one that does not.

#include "test/MessageCatalogTestSupport.h"
#include "test/TestFixtureSupport.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/runtime/AppRuntimeTestSupport.h"
#include "test/runtime/ExecutorTestSupport.h"
#include "tui/LibraryController.h"
#include "tui/LibraryTrackRows.h"
#include "tui/TrackTable.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationCatalog.h>

#include <catch2/benchmark/catch_benchmark.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/screen.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <ratio>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui::bench
{
  namespace
  {
    void populateLibrary(ao::test::TempDir const& tempDir, std::size_t const trackCount)
    {
      auto storage = ao::test::requireValue(
        library::MusicLibrary::open(tempDir.path(),
                                    rt::LibraryPaths{tempDir.path()}.databasePath(),
                                    library::MusicLibrary::Options{
                                      .pinnedMapBytes = std::uint64_t{2} * 1024 * 1024 * 1024, .flushCommits = false}));
      auto transaction = library::test::writeTransaction(storage);
      auto const populateRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          for (std::size_t index = 0; index < trackCount; ++index)
          {
            library::test::addTrack(storage,
                                    write,
                                    library::test::TrackSpec{
                                      .title = std::format("Track {:06d}", index),
                                      .artist = std::format("Artist {:04d}", index % ((trackCount / 50) + 1)),
                                      .album = std::format("Album {:04d}", index % ((trackCount / 12) + 1)),
                                      .genre = std::format("Genre {:02d}", index % 20),
                                      .uri = std::format("materialize-{:06d}.flac", index),
                                    });
          }

          return {};
        });
      REQUIRE(populateRes);
      REQUIRE(transaction.commit());
    }
  } // namespace

  TEST_CASE("bench: library view materialization - reload and one window of rows")
  {
    // Rows one frame of a 60-row terminal reads: the viewport plus overscan on
    // both sides of the selection.
    constexpr std::size_t kWindowRows = 137;

    for (std::size_t const trackCount : {std::size_t{4'096}, std::size_t{16'384}, std::size_t{100'000}})
    {
      auto const tempDir = ao::test::TempDir{};
      populateLibrary(tempDir, trackCount);
      auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
      auto& runtime = runtimeOwnerPtr->runtime();
      auto presentationCatalog =
        uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
      auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
      auto columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
      auto controller = LibraryController{runtime.library(),
                                          runtime.views(),
                                          runtime.workspace(),
                                          ao::test::englishMessageCatalog(),
                                          listPresentations,
                                          columnLayouts};
      REQUIRE(controller.tracks().size() == trackCount);
      // The figures price the grouped Albums view; a different default preset
      // would measure something else.
      REQUIRE(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
      auto const label = std::to_string(trackCount);
      auto const windowBegin = (trackCount - kWindowRows) / 2;

      BENCHMARK("reload             N=" + label)
      {
        controller.reloadActiveList();
        return controller.tracks().size();
      };

      auto rows = LibraryTrackRows{runtime.library()};
      rows.assign(std::vector<TrackId>{controller.tracks().ids().begin(), controller.tracks().ids().end()},
                  rt::TrackRowPathMode::IfUntitled);

      BENCHMARK("cold window rows   N=" + label)
      {
        rows.evictAll();
        rows.prepareRows(windowBegin, windowBegin + kWindowRows);
        return rows.cachedRowCount();
      };
    }
  }

  TEST_CASE("bench: library view materialization - while a commit awaits publication")
  {
    constexpr std::size_t kTrackCount = 100'000;
    auto const tempDir = ao::test::TempDir{};
    populateLibrary(tempDir, kTrackCount);
    // A queued owner executor holds each commit's publication until drained.
    auto executorPtr = std::make_unique<rt::test::QueuedExecutor>();
    auto& executor = *executorPtr;
    auto runtimeOwnerPtr = rt::test::makeRuntime(tempDir, std::move(executorPtr));
    auto& runtime = runtimeOwnerPtr->runtime();
    auto presentationCatalog =
      uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
    auto columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto const makeController = [&]
    {
      return LibraryController{runtime.library(),
                               runtime.views(),
                               runtime.workspace(),
                               ao::test::englishMessageCatalog(),
                               listPresentations,
                               columnLayouts};
    };
    auto controller = makeController();
    executor.drain();
    REQUIRE(controller.tracks().size() == kTrackCount);
    REQUIRE(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    auto const label = std::to_string(kTrackCount);

    BENCHMARK("attach                                N=" + label)
    {
      return makeController().tracks().size();
    };

    // An edit removes no track, but installation still checks every track
    // against the snapshot the projection has not caught up with.
    auto const edited = controller.tracks().idAt(kTrackCount / 2);
    auto const bindingRes = runtime.library().bindTrackTargets(std::span{&edited, std::size_t{1}});
    REQUIRE(bindingRes);
    rt::test::inspectBeforePublication(
      runtime,
      executor,
      runtimeOwnerPtr->libraryCommands().updateMetadataAsync(*bindingRes, rt::MetadataPatch{.optTitle = "Edited"}),
      [&]
      {
        REQUIRE(runtime.library().snapshot().revision() > runtime.library().changes().appliedRevision());

        BENCHMARK("reload behind an unpublished edit     N=" + label)
        {
          controller.reloadActiveList();
          return controller.tracks().size();
        };
      });

    auto const deleted = controller.tracks().idAt(kTrackCount / 2);
    rt::test::inspectBeforePublication(runtime,
                                       executor,
                                       runtimeOwnerPtr->libraryCommands().deleteTrackAsync(deleted),
                                       [&]
                                       {
                                         REQUIRE(makeController().tracks().size() == kTrackCount - 1);

                                         BENCHMARK("attach behind an unpublished deletion N=" + label)
                                         {
                                           return makeController().tracks().size();
                                         };
                                       });
  }

  TEST_CASE("bench: library view frames - paging through a grouped view past the row cache")
  {
    constexpr std::size_t kTrackCount = 100'000;
    constexpr std::int32_t kColumns = 160;
    constexpr std::int32_t kViewportRows = 60;
    constexpr std::int32_t kFrames = 1'500;
    auto const tempDir = ao::test::TempDir{};
    populateLibrary(tempDir, kTrackCount);
    auto runtimeOwnerPtr = rt::test::makeStateOnlyRuntime(tempDir);
    auto& runtime = runtimeOwnerPtr->runtime();
    auto presentationCatalog =
      uimodel::TrackPresentationCatalog{runtime.workspace(), ao::test::englishMessageCatalog()};
    auto listPresentations = uimodel::ListPresentations{presentationCatalog, runtime.library().changes()};
    auto columnLayouts = uimodel::TrackColumnLayouts{runtime.library().changes()};
    auto controller = LibraryController{runtime.library(),
                                        runtime.views(),
                                        runtime.workspace(),
                                        ao::test::englishMessageCatalog(),
                                        listPresentations,
                                        columnLayouts};
    REQUIRE(controller.tracks().size() == kTrackCount);
    REQUIRE(controller.activePresentation().isPreset(rt::BuiltinPreset::Albums));
    auto rowTextCache = TrackTableRowTextCache{};
    auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(kColumns), ftxui::Dimension::Fixed(kViewportRows));
    auto frameMicros = std::vector<double>{};
    frameMicros.reserve(kFrames);

    for (std::int32_t frame = 0; frame < kFrames; ++frame)
    {
      // A page-down keypress between frames moves the focus one viewport on.
      controller.moveTrackSelection(kViewportRows);
      auto const start = std::chrono::steady_clock::now();
      auto const elementPtr = trackTableView(ao::test::englishMessageCatalog(),
                                             controller.tracks(),
                                             controller.sections(),
                                             controller.selectedTrack(),
                                             kInvalidTrackId,
                                             controller.activePresentation(),
                                             TrackTableViewOptions{.availableColumns = kColumns - 2,
                                                                   .viewportRows = kViewportRows,
                                                                   .optRowTextCache = TrackTableRowCacheBinding{
                                                                     rowTextCache, controller.trackRowsRevision()}});
      ftxui::Render(screen, elementPtr);
      frameMicros.push_back(
        std::chrono::duration<double, std::micro>{std::chrono::steady_clock::now() - start}.count());
    }

    REQUIRE(controller.selectedTrack() == kFrames * kViewportRows);
    REQUIRE(controller.tracks().cachedRowCount() <= LibraryTrackRows::kDefaultMaxCachedRows);
    std::ranges::sort(frameMicros);
    auto const percentile = [&frameMicros](std::size_t const percent)
    { return frameMicros[(frameMicros.size() - 1) * percent / 100]; };
    WARN(std::format("{} page-down frames through N={}: p50 {:.0f} us, p95 {:.0f} us, p99 {:.0f} us, max {:.0f} us",
                     kFrames,
                     kTrackCount,
                     percentile(50),
                     percentile(95),
                     percentile(99),
                     frameMicros.back()));
  }
} // namespace ao::tui::bench
