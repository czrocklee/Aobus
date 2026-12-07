// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "runtime/RuntimeOperationProbe.h"
#include "test/library/TrackTestSupport.h"
#include "test/library/WritableLibraryTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/runtime/projection/TrackListProjectionTestSupport.h"
#include "test/runtime/source/TrackSourceTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Runtime.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    // Enough rows for four uneven rebuild chunks, the most a rebuild takes.
    constexpr std::int32_t kParallelTrackCount = 9'003;

    std::vector<TrackId> addParallelTracks(library::MusicLibrary& library,
                                           std::string_view const uriPrefix = "parallel",
                                           std::int32_t const count = kParallelTrackCount)
    {
      auto transaction = library::test::writeTransaction(library);
      auto trackIds = std::vector<TrackId>{};
      trackIds.reserve(static_cast<std::size_t>(count));

      REQUIRE(transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          for (std::int32_t const index : std::views::iota(std::int32_t{0}, count))
          {
            // Mix plain, article-prefixed, non-ASCII, and missing-artist rows so
            // identity/ordering keys and group headings all get exercised.
            auto const title = [&]() -> std::string
            {
              switch (index % 7)
              {
                case 0: return std::format("The {:05d} Song", index);
                case 1: return std::format("曲目 {:05d}", index);
                case 2: return std::format("A {:05d}", index);
                default: return std::format("Track {:05d}", index);
              }
            }();
            auto const spec = library::test::TrackSpec{
              .title = title,
              .artist = index % 11 == 0 ? std::string{} : std::format("Artist {:03d}", index % 97),
              .album = std::format("Album {:03d}", index % 401),
              .genre = std::format("Genre {:02d}", index % 5),
              .uri = std::format("{}-{:05d}.flac", uriPrefix, index),
              .duration = std::chrono::seconds{60 + (index % 300)},
            };
            trackIds.push_back(library::test::addTrack(library, write, spec));
          }

          return {};
        }));

      REQUIRE(transaction.commit());
      return trackIds;
    }

    // The parallel tests only mean something when the runner-backed rebuild
    // actually partitioned its work, so assert it instead of trusting sizes.
    void requireRebuiltInParallel(TrackListProjection const& projection, async::ChunkRunner const runner)
    {
      auto const counts = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      REQUIRE(counts.fullProjectionRebuilds >= 1);

      if (runner.isParallel())
      {
        REQUIRE(counts.parallelProjectionRebuilds >= 1);
      }
      else
      {
        REQUIRE(counts.parallelProjectionRebuilds == 0);
      }
    }

    // Runner budgets for two, three, and four rebuild chunks: a two-chunk
    // re-sort merges its halves in place, and three chunks leave a run without
    // a merge partner.
    constexpr auto kRebuildThreadBudgets = std::to_array<std::size_t>({2, 3, 4});

    // Compares every group section, headings included, with the oracle's.
    void requireSameSections(TrackListProjection const& actual, TrackListProjection const& expected)
    {
      REQUIRE(actual.groupCount() == expected.groupCount());

      for (std::size_t group = 0; group < expected.groupCount(); ++group)
      {
        auto const expectedSection = expected.groupAt(group);
        auto const actualSection = actual.groupAt(group);
        CHECK(actualSection.rows.start == expectedSection.rows.start);
        CHECK(actualSection.rows.count == expectedSection.rows.count);
        CHECK(actualSection.imageId == expectedSection.imageId);
        CHECK(trackGroupHeadingText(actualSection.heading.primary) ==
              trackGroupHeadingText(expectedSection.heading.primary));
        CHECK(trackGroupHeadingText(actualSection.heading.secondary) ==
              trackGroupHeadingText(expectedSection.heading.secondary));
        CHECK(trackGroupHeadingText(actualSection.heading.tertiary) ==
              trackGroupHeadingText(expectedSection.heading.tertiary));
        CHECK(trackGroupHeadingYear(actualSection.heading.primary) ==
              trackGroupHeadingYear(expectedSection.heading.primary));
        CHECK(trackGroupHeadingYear(actualSection.heading.tertiary) ==
              trackGroupHeadingYear(expectedSection.heading.tertiary));
        CHECK(trackGroupHeadingMissingKind(actualSection.heading.secondary) ==
              trackGroupHeadingMissingKind(expectedSection.heading.secondary));
      }
    }

    TrackPresentationSpec parallelTestPresentation()
    {
      return TrackPresentationSpec{
        .groupBy = TrackGroupKey::Album,
        .sortBy = {TrackSortTerm{.field = TrackSortField::Title}},
      };
    }
  } // namespace

  TEST_CASE("TrackListProjection - parallel rebuild matches serial rebuild exactly", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackIds = addParallelTracks(libraryFixture.library());
    REQUIRE(trackIds.size() == static_cast<std::size_t>(kParallelTrackCount));

    auto sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);

    auto serialProjection = TrackListProjection{
      kInvalidViewId,
      TrackSourceLease{sourcePtr},
      libraryFixture.library(),
      parallelTestPresentation(),
      nullptr,
      {},
    };
    requireRebuiltInParallel(serialProjection, {});
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};

    for (auto const threadBudget : kRebuildThreadBudgets)
    {
      CAPTURE(threadBudget);
      auto const runner = scanRuntime.chunkRunnerWithThreadBudget(threadBudget);
      auto parallelProjection = TrackListProjection{
        kInvalidViewId,
        TrackSourceLease{sourcePtr},
        libraryFixture.library(),
        parallelTestPresentation(),
        nullptr,
        runner,
      };

      requireRebuiltInParallel(parallelProjection, runner);
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(parallelProjection).mergedSortRuns == threadBudget);
      REQUIRE(parallelProjection.size() == serialProjection.size());
      REQUIRE(parallelProjection.size() == trackIds.size());

      for (std::size_t index = 0; index < serialProjection.size(); ++index)
      {
        REQUIRE(parallelProjection.trackIdAt(index) == serialProjection.trackIdAt(index));
      }

      for (std::size_t const index :
           {std::size_t{0}, std::size_t{1}, serialProjection.size() / 2, serialProjection.size() - 1})
      {
        auto const id = serialProjection.trackIdAt(index);
        CHECK(parallelProjection.indexOf(id) == serialProjection.indexOf(id));
        CHECK(parallelProjection.indexOf(id) == index);
      }

      requireSameSections(parallelProjection, serialProjection);

      for (std::size_t const row : {std::size_t{0}, serialProjection.size() / 3, serialProjection.size() - 1})
      {
        CHECK(parallelProjection.groupIndexAt(row) == serialProjection.groupIndexAt(row));
      }

      // Without a comparator the chunks join in source order.
      auto unsortedProjection = TrackListProjection{kInvalidViewId,
                                                    TrackSourceLease{sourcePtr},
                                                    libraryFixture.library(),
                                                    TrackPresentationSpec{},
                                                    nullptr,
                                                    runner};
      requireRebuiltInParallel(unsortedProjection, runner);
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(unsortedProjection).mergedSortRuns == 0);
      REQUIRE(unsortedProjection.size() == trackIds.size());

      for (std::size_t index = 0; index < trackIds.size(); ++index)
      {
        REQUIRE(unsortedProjection.trackIdAt(index) == trackIds[index]);
      }
    }
  }

  TEST_CASE("TrackListProjection - a parallel runner rebuilds serially below two chunks of rows", "[concurrency]")
  {
    // A sorted or grouped rebuild takes at most one chunk per 2,048 rows, so
    // 4,096 rows are the fewest that split. Rows that need no sort keys or
    // headings take 4,096 rows per chunk.
    constexpr std::int32_t kTwoChunkRows = 4'096;
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackIds = addParallelTracks(libraryFixture.library(), "threshold", kTwoChunkRows);
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto const runner = scanRuntime.chunkRunnerWithThreadBudget(4);

    auto const parallelRebuildsOver = [&](std::size_t const rowCount, TrackPresentationSpec const& presentation)
    {
      auto sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(std::span{trackIds}.first(rowCount));
      auto const projection = TrackListProjection{
        kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), presentation, nullptr, runner};
      REQUIRE(projection.size() == rowCount);
      return ::ao::rt::detail::RuntimeOperationProbe::counts(projection).parallelProjectionRebuilds;
    };

    CHECK(parallelRebuildsOver(trackIds.size() - 1, parallelTestPresentation()) == 0);
    CHECK(parallelRebuildsOver(trackIds.size(), parallelTestPresentation()) == 1);
    CHECK(parallelRebuildsOver(trackIds.size(), TrackPresentationSpec{}) == 0);
  }

  TEST_CASE("TrackListProjection - incremental insert and update after a parallel rebuild match a serial oracle",
            "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackIds = addParallelTracks(libraryFixture.library());
    auto sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);

    auto const spec = parallelTestPresentation();
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto const runner = scanRuntime.chunkRunnerWithThreadBudget(4);
    auto parallelProjection =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, nullptr, runner};
    auto oracle =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, nullptr, {}};

    requireRebuiltInParallel(parallelProjection, runner);
    REQUIRE(parallelProjection.size() == oracle.size());

    // Keep the inserted batch well below the 25% churn rebase threshold so
    // both batchInsert and batchUpdate stay incremental on top of parallelArenas.
    auto const insertedIds = addParallelTracks(libraryFixture.library(), "inserted", 50);
    sourcePtr->batchInsert(insertedIds);

    auto updated = std::vector<TrackId>{};
    updated.reserve(25);

    for (std::size_t i = 0; i < 25; ++i)
    {
      auto const trackId = trackIds[i * 37];
      libraryFixture.updateTrack(
        trackId, [i](library::test::TrackSpec& trackSpec) { trackSpec.title = std::format("Aaa {:03d}", i); });
      updated.push_back(trackId);
    }

    sourcePtr->batchUpdate(updated);

    auto const counts = ::ao::rt::detail::RuntimeOperationProbe::counts(parallelProjection);
    CHECK(counts.fullProjectionRebuilds == 1);
    CHECK(counts.parallelProjectionRebuilds == 1);
    CHECK(counts.incrementalProjectionUpdates == 2);
    CHECK(counts.arenaRebases == 0);
    REQUIRE(parallelProjection.size() == oracle.size());
    REQUIRE(parallelProjection.size() == trackIds.size() + insertedIds.size());

    for (std::size_t index = 0; index < oracle.size(); ++index)
    {
      REQUIRE(parallelProjection.trackIdAt(index) == oracle.trackIdAt(index));
    }

    for (std::size_t const index : {std::size_t{0}, oracle.size() / 2, oracle.size() - 1})
    {
      auto const id = oracle.trackIdAt(index);
      CHECK(parallelProjection.indexOf(id) == oracle.indexOf(id));
    }

    CHECK(parallelProjection.groupCount() == oracle.groupCount());
  }

  TEST_CASE("TrackListProjection - a key-reusing presentation change re-sorts in parallel into the serial order",
            "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackIds = addParallelTracks(libraryFixture.library());
    auto sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);

    auto const initial = TrackPresentationSpec{
      .groupBy = TrackGroupKey::Album,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Title}, TrackSortTerm{.field = TrackSortField::Duration}},
    };
    // The same sort fields under the same grouping, in a new precedence and
    // direction: the projection keeps its derived keys and only re-sorts rows.
    auto const updated = TrackPresentationSpec{
      .groupBy = TrackGroupKey::Album,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Duration, .ascending = false},
                 TrackSortTerm{.field = TrackSortField::Title}},
    };

    // A serial projection built directly in the new order is the oracle.
    auto serialProjection =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), updated, nullptr, {}};
    REQUIRE(serialProjection.size() == trackIds.size());
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};

    for (auto const threadBudget : kRebuildThreadBudgets)
    {
      CAPTURE(threadBudget);
      auto const runner = scanRuntime.chunkRunnerWithThreadBudget(threadBudget);
      auto parallelProjection = TrackListProjection{
        kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), initial, nullptr, runner};
      requireRebuiltInParallel(parallelProjection, runner);
      auto const countsBefore = ::ao::rt::detail::RuntimeOperationProbe::counts(parallelProjection);

      auto batches = std::vector<TrackListProjectionDeltaBatch>{};
      auto const subscription = parallelProjection.subscribe([&batches](TrackListProjectionDeltaBatch const& batch)
                                                             { batches.push_back(batch); });
      batches.clear();
      parallelProjection.setPresentation(updated);

      auto const countsAfter = ::ao::rt::detail::RuntimeOperationProbe::counts(parallelProjection);
      CHECK(countsAfter.fullProjectionRebuilds == countsBefore.fullProjectionRebuilds);
      CHECK(countsAfter.parallelProjectionRebuilds == countsBefore.parallelProjectionRebuilds);
      // The re-sort itself took the two-, three-, or four-run merge.
      CHECK(countsAfter.mergedSortRuns - countsBefore.mergedSortRuns == threadBudget);
      REQUIRE(batches.size() == 1);
      REQUIRE(batches.front().deltas.size() == 1);
      CHECK(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
      REQUIRE(parallelProjection.size() == serialProjection.size());

      for (std::size_t index = 0; index < serialProjection.size(); ++index)
      {
        REQUIRE(parallelProjection.trackIdAt(index) == serialProjection.trackIdAt(index));
      }

      for (std::size_t const index : {std::size_t{0}, serialProjection.size() / 2, serialProjection.size() - 1})
      {
        auto const id = serialProjection.trackIdAt(index);
        CHECK(parallelProjection.indexOf(id) == index);
      }

      requireSameSections(parallelProjection, serialProjection);
    }
  }

  TEST_CASE("TrackListProjection - parallel rebuild with a locale ordering policy matches serial rebuild",
            "[concurrency]")
  {
    // Every chunk derives collation keys through the one shared ICU policy
    // concurrently; the order must still equal a single-threaded rebuild.
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackIds = addParallelTracks(libraryFixture.library());
    auto sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);

    auto policyRes = i18n::createIcuTextOrderingPolicy("en-US");
    REQUIRE(policyRes);
    auto const policyPtr = std::move(*policyRes);
    auto const spec = TrackPresentationSpec{
      .groupBy = TrackGroupKey::Artist,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Title}},
    };

    auto serialProjection = TrackListProjection{
      kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, policyPtr.get(), {}};
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto const runner = scanRuntime.chunkRunnerWithThreadBudget(4);
    auto parallelProjection = TrackListProjection{
      kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, policyPtr.get(), runner};

    requireRebuiltInParallel(parallelProjection, runner);
    REQUIRE(parallelProjection.size() == serialProjection.size());
    REQUIRE(parallelProjection.groupCount() == serialProjection.groupCount());

    for (std::size_t index = 0; index < serialProjection.size(); ++index)
    {
      REQUIRE(parallelProjection.trackIdAt(index) == serialProjection.trackIdAt(index));
    }
  }

  TEST_CASE("TrackListProjection - parallel rebuild preserves sourceRank tie-breaking on high-collision keys",
            "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackIds = addParallelTracks(libraryFixture.library());
    auto sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);

    auto const spec = TrackPresentationSpec{
      .groupBy = TrackGroupKey::None,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Genre}},
    };

    auto serialProjection =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, nullptr, {}};
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto const runner = scanRuntime.chunkRunnerWithThreadBudget(4);
    auto parallelProjection =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, nullptr, runner};

    requireRebuiltInParallel(parallelProjection, runner);
    REQUIRE(parallelProjection.size() == serialProjection.size());

    for (std::size_t index = 0; index < serialProjection.size(); ++index)
    {
      REQUIRE(parallelProjection.trackIdAt(index) == serialProjection.trackIdAt(index));
    }

    CHECK(parallelProjection.groupCount() == 0);
  }

  TEST_CASE("TrackListProjection - parallel Cold-mode rebuild with missing track ids matches serial rebuild",
            "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto trackIds = addParallelTracks(libraryFixture.library());
    // Missing ids fall inside every chunk while the total stays above the
    // 4-chunk parallel threshold.
    constexpr std::size_t kMissingStride = 750;

    SECTION("removed tracks keep each chunk's request ascending for the seeking cursor scan")
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto const removeRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          for (std::size_t offset = 0; offset < trackIds.size(); offset += kMissingStride)
          {
            auto const removedRes = write.tracks().remove(trackIds[offset]);
            REQUIRE(removedRes);
            REQUIRE(*removedRes);
          }

          return {};
        });
      REQUIRE(removeRes);
      REQUIRE(transaction.commit());
    }

    SECTION("foreign ids make each chunk's request non-ascending for point lookups")
    {
      for (std::size_t offset = 0; offset < trackIds.size(); offset += kMissingStride)
      {
        trackIds[offset] = TrackId{static_cast<std::uint32_t>(900'000'000 + offset)};
      }
    }

    auto sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);

    auto const spec = TrackPresentationSpec{
      .groupBy = TrackGroupKey::None,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Duration}},
    };

    auto serialProjection =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, nullptr, {}};
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto const runner = scanRuntime.chunkRunnerWithThreadBudget(4);
    auto parallelProjection =
      TrackListProjection{kInvalidViewId, TrackSourceLease{sourcePtr}, libraryFixture.library(), spec, nullptr, runner};

    requireRebuiltInParallel(parallelProjection, runner);
    REQUIRE(parallelProjection.size() == serialProjection.size());
    REQUIRE(parallelProjection.size() < trackIds.size());

    for (std::size_t index = 0; index < serialProjection.size(); ++index)
    {
      REQUIRE(parallelProjection.trackIdAt(index) == serialProjection.trackIdAt(index));
    }

    CHECK(parallelProjection.groupCount() == 0);
  }
} // namespace ao::rt::test
