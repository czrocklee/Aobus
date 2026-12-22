// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/RuntimeOperationProbe.h"
#include "runtime/test/projection/TrackListProjectionTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/source/TrackSourceTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/LibraryWrite.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    class QueryCountingTrackSource final : public TrackSource
    {
    public:
      explicit QueryCountingTrackSource(TrackId trackId)
        : _trackId{trackId}
      {
      }

      std::size_t size() const override
      {
        ++_queryCount;
        return 1;
      }

      TrackId trackIdAt(std::size_t /*index*/) const override
      {
        ++_queryCount;
        return _trackId;
      }

      std::optional<std::size_t> indexOf(TrackId trackId) const override
      {
        ++_queryCount;
        return trackId == _trackId ? std::optional<std::size_t>{0} : std::nullopt;
      }

      std::size_t queryCount() const noexcept { return _queryCount; }

    private:
      TrackId _trackId{};
      mutable std::size_t _queryCount = 0;
    };
  } // namespace

  TEST_CASE("TrackListProjection - initialized projection exposes source rows and view metadata")
  {
    auto env = TrackListProjectionFixture{};
    auto const id1 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Track A", 2020));
    auto const id2 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Track B", 2021));
    env.setupFiltered({{id1, id2}});

    auto const proj = env.createProjection(ViewId{1});

    SECTION("size matches source")
    {
      CHECK(proj.size() == 2);
    }

    SECTION("trackIdAt returns correct tracks in ID order")
    {
      CHECK(proj.trackIdAt(0) == id1);
      CHECK(proj.trackIdAt(1) == id2);
    }

    SECTION("viewId")
    {
      CHECK(proj.viewId() == ViewId{1});
    }

    SECTION("trackIdAt out of bounds returns invalid")
    {
      CHECK(proj.trackIdAt(999) == kInvalidTrackId);
    }

    SECTION("indexOf returns correct positions")
    {
      CHECK(proj.indexOf(id1) == 0);
      CHECK(proj.indexOf(id2) == 1);
      CHECK_FALSE(proj.indexOf(TrackId{999}).has_value());
    }
  }

  TEST_CASE("TrackListProjection - presentation constructor matches construct-then-setPresentation")
  {
    auto env = TrackListProjectionFixture{};
    auto const id1 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Bravo", 2020));
    auto const id2 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Alpha", 2020));
    auto const id3 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Charlie", 2019));
    env.setupFiltered({{id1, id2, id3}});

    auto presentation = TrackPresentationSpec{};
    presentation.sortBy = std::vector<TrackSortTerm>{
      {.field = TrackSortField::Year, .ascending = false},
      {.field = TrackSortField::Title, .ascending = true},
    };

    auto const direct =
      TrackListProjection{ViewId{1}, TrackSourceLease{env.filteredPtr}, env.libraryFixture.library(), presentation};
    auto stepped = env.createProjection(ViewId{2});
    stepped.setPresentation(presentation);

    CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(direct).fullProjectionRebuilds == 1);
    REQUIRE(direct.size() == stepped.size());
    REQUIRE(direct.size() == 3);

    for (std::size_t index = 0; index < direct.size(); ++index)
    {
      CHECK(direct.trackIdAt(index) == stepped.trackIdAt(index));
    }

    CHECK(direct.presentation() == stepped.presentation());
    // Year 2020 ties break by Title ascending (Alpha before Bravo), then 2019.
    CHECK(direct.trackIdAt(0) == id2);
    CHECK(direct.trackIdAt(1) == id1);
    CHECK(direct.trackIdAt(2) == id3);
  }

  TEST_CASE("TrackListProjection - presentation constructor honors a column sort (optColumnSort)")
  {
    auto env = TrackListProjectionFixture{};
    // Years disagree with title order: Year desc is [id1, id3, id2], while Title
    // asc is [id2, id1, id3], so ignoring optColumnSort cannot pass.
    auto const id1 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Bravo", 2021));
    auto const id2 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Alpha", 2019));
    auto const id3 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Charlie", 2020));
    env.setupFiltered({{id1, id2, id3}});

    auto presentation = TrackPresentationSpec{};
    presentation.sortBy = std::vector<TrackSortTerm>{{.field = TrackSortField::Year, .ascending = false}};
    // A header click on the title column must win over the preset's year sort.
    presentation.optColumnSort = TrackColumnSort{.column = TrackField::Title, .ascending = true};

    auto const direct =
      TrackListProjection{ViewId{1}, TrackSourceLease{env.filteredPtr}, env.libraryFixture.library(), presentation};
    auto stepped = env.createProjection(ViewId{2});
    stepped.setPresentation(presentation);

    CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(direct).fullProjectionRebuilds == 1);
    REQUIRE(direct.size() == 3);

    for (std::size_t index = 0; index < direct.size(); ++index)
    {
      CHECK(direct.trackIdAt(index) == stepped.trackIdAt(index));
    }

    CHECK(direct.trackIdAt(0) == id2);
    CHECK(direct.trackIdAt(1) == id1);
    CHECK(direct.trackIdAt(2) == id3);
  }

  TEST_CASE("TrackListProjection - unsorted flat projection reconciles tracks already deleted in LMDB")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const id1 = libraryFixture.addTrack(library::test::makeTrackSpec("First", 2020));
    auto const id3 = libraryFixture.addTrack(library::test::makeTrackSpec("Third", 2021));
    auto const deletedId = TrackId{99'999};

    auto const flatUnsorted = TrackPresentationSpec{.groupBy = TrackGroupKey::None, .sortBy = {}};

    SECTION("removal batch for the already-absent track reconciles without spurious deltas")
    {
      auto const sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(std::array{id1, deletedId, id3});
      auto const projection =
        TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, libraryFixture.library(), flatUnsorted};

      REQUIRE(projection.size() == 2);
      CHECK(projection.trackIdAt(0) == id1);
      CHECK(projection.trackIdAt(1) == id3);

      auto batches = std::vector<TrackListProjectionDeltaBatch>{};
      [[maybe_unused]] auto const subscription = projection.subscribe(
        [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
      batches.clear();

      sourcePtr->batchRemove(std::array{deletedId});

      CHECK(batches.empty());
      REQUIRE(projection.size() == 2);
      CHECK(projection.trackIdAt(0) == id1);
      CHECK(projection.trackIdAt(1) == id3);
    }

    SECTION("update arriving before the removal resets cleanly and later removal reconciles")
    {
      auto const sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(std::array{id1, deletedId, id3});
      auto const projection =
        TrackListProjection{ViewId{2}, TrackSourceLease{sourcePtr}, libraryFixture.library(), flatUnsorted};

      auto batches = std::vector<TrackListProjectionDeltaBatch>{};
      [[maybe_unused]] auto const subscription = projection.subscribe(
        [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
      batches.clear();

      sourcePtr->batchUpdate(std::array{id3});
      REQUIRE(batches.size() == 1);
      CHECK(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
      REQUIRE(projection.size() == 2);

      batches.clear();
      sourcePtr->batchRemove(std::array{deletedId});
      CHECK(batches.empty());
      REQUIRE(projection.size() == 2);
      CHECK(projection.trackIdAt(0) == id1);
      CHECK(projection.trackIdAt(1) == id3);
    }
  }

  TEST_CASE("TrackListProjection - unsorted flat projection survives a rebase rereading a deleted row")
  {
    auto libraryFixture = MusicLibraryFixture{};
    // 258 rows keep the rebase churn threshold at its 256-row floor, and two
    // rows can be deleted ahead of their removals while 256 churn ids remain.
    constexpr std::size_t kTrackCount = 258;
    auto trackIds = std::vector<TrackId>{};
    trackIds.reserve(kTrackCount);

    for (std::size_t index = 0; index < kTrackCount; ++index)
    {
      trackIds.push_back(libraryFixture.addTrack(library::test::makeTrackSpec("Track " + std::to_string(index), 2020)));
    }

    auto const flatUnsorted = TrackPresentationSpec{.groupBy = TrackGroupKey::None, .sortBy = {}};

    auto const sourcePtr = std::make_shared<MutableTrackSource>();
    sourcePtr->setInitial(trackIds);
    auto const projection =
      TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, libraryFixture.library(), flatUnsorted};
    REQUIRE(projection.size() == kTrackCount);

    auto batches = std::vector<TrackListProjectionDeltaBatch>{};
    [[maybe_unused]] auto const subscription = projection.subscribe(
      [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
    batches.clear();

    auto const removeBehindProjectionBack = [&libraryFixture](TrackId trackId)
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto const removeRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          auto const removedRes = write.tracks().remove(trackId);
          REQUIRE(removedRes);
          REQUIRE(*removedRes);
          return {};
        });
      REQUIRE(removeRes);
      REQUIRE(transaction.commit());
    };

    auto const churnIdsExcept = [&trackIds](std::span<TrackId const> excluded)
    {
      auto churnIds = std::vector<TrackId>{};

      for (auto const trackId : trackIds)
      {
        if (!std::ranges::contains(excluded, trackId))
        {
          churnIds.push_back(trackId);
        }
      }

      return churnIds;
    };

    SECTION("churn rebase reconciles a mid-list deletion and the later removal stays quiet")
    {
      auto const deletedId = trackIds[7];
      removeBehindProjectionBack(deletedId);

      auto const churnIds = churnIdsExcept(std::array{deletedId});
      REQUIRE(churnIds.size() == kTrackCount - 1);
      sourcePtr->batchUpdate(churnIds);

      // The rebase reread the store without the deleted row; the reconcile
      // branch publishes its effect instead of tripping the source-order
      // invariant. Rows after the deleted one shifted up, so the churn-updated
      // rows among them surface as preferred moves (remove + insert ranges);
      // the batch is still a valid transformation of the pre-batch rows.
      REQUIRE(batches.size() == 1);
      CHECK(isValidTrackListProjectionDeltaBatch(batches.front(), kTrackCount));

      for (auto const& delta : batches.front().deltas)
      {
        CHECK_FALSE(std::holds_alternative<ProjectionReset>(delta));
        CHECK_FALSE(std::holds_alternative<ProjectionSourceInvalidated>(delta));
      }

      auto const countsAfterChurn = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(countsAfterChurn.arenaRebases == 1);
      CHECK(countsAfterChurn.snapshotMismatchResets == 0);

      REQUIRE(projection.size() == churnIds.size());

      for (std::size_t index = 0; index < churnIds.size(); ++index)
      {
        CHECK(projection.trackIdAt(index) == churnIds[index]);
      }

      batches.clear();
      sourcePtr->batchRemove(std::array{deletedId});
      CHECK(batches.empty());
      REQUIRE(projection.size() == churnIds.size());
      auto const countsAfterRemoval = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(countsAfterRemoval.arenaRebases == 1);
      CHECK(countsAfterRemoval.snapshotMismatchResets == 0);
    }

    SECTION("churn rebase of a trailing deletion publishes the minimal removal")
    {
      auto const deletedId = trackIds.back();
      removeBehindProjectionBack(deletedId);

      auto const churnIds = churnIdsExcept(std::array{deletedId});
      REQUIRE(churnIds.size() == kTrackCount - 1);
      sourcePtr->batchUpdate(churnIds);

      // Nothing shifts when the last row is deleted, so the reconcile diff is
      // minimal: one removal of the deleted row plus one update range for the
      // churn.
      REQUIRE(batches.size() == 1);
      CHECK(isValidTrackListProjectionDeltaBatch(batches.front(), kTrackCount));
      std::size_t removeRanges = 0;
      std::size_t updateRanges = 0;

      for (auto const& delta : batches.front().deltas)
      {
        if (auto const* remove = std::get_if<ProjectionRemoveRange>(&delta); remove != nullptr)
        {
          ++removeRanges;
          CHECK(remove->range.start == kTrackCount - 1);
          CHECK(remove->range.count == 1);
        }
        else if (auto const* update = std::get_if<ProjectionUpdateRange>(&delta); update != nullptr)
        {
          ++updateRanges;
          CHECK(update->range.start == 0);
          CHECK(update->range.count == kTrackCount - 1);
        }
        else
        {
          FAIL("Unexpected delta kind in the reconciled batch");
        }
      }

      REQUIRE(removeRanges == 1);
      REQUIRE(updateRanges == 1);

      auto const countsAfterChurn = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(countsAfterChurn.arenaRebases == 1);
      CHECK(countsAfterChurn.snapshotMismatchResets == 0);
      REQUIRE(projection.size() == kTrackCount - 1);

      batches.clear();
      sourcePtr->batchRemove(std::array{deletedId});
      CHECK(batches.empty());
      REQUIRE(projection.size() == kTrackCount - 1);
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets == 0);
    }

    SECTION("healthy churn rebase keeps the source-order fast path")
    {
      sourcePtr->batchUpdate(trackIds);

      REQUIRE(batches.size() == 1);
      REQUIRE(batches.front().deltas.size() == 1);
      auto const* update = std::get_if<ProjectionUpdateRange>(&batches.front().deltas.front());
      REQUIRE(update != nullptr);
      CHECK(update->range.start == 0);
      CHECK(update->range.count == kTrackCount);
      CHECK(isValidTrackListProjectionDeltaBatch(batches.front(), kTrackCount));

      REQUIRE(projection.size() == kTrackCount);
      auto const counts = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(counts.arenaRebases == 1);
      CHECK(counts.snapshotMismatchResets == 0);
    }

    SECTION("churn that also names the deleted row reconciles the ghost update")
    {
      auto const deletedId = trackIds[7];
      removeBehindProjectionBack(deletedId);

      sourcePtr->batchUpdate(trackIds);

      // Flat updates never reread the store, so naming the deleted row is
      // harmless; the rebase drops it and the reconcile publishes the
      // shrunken order. Shifted churn rows surface as preferred moves, so the
      // batch is validated by shape and the projection by its row sequence.
      REQUIRE(batches.size() == 1);
      CHECK(isValidTrackListProjectionDeltaBatch(batches.front(), kTrackCount));

      for (auto const& delta : batches.front().deltas)
      {
        CHECK_FALSE(std::holds_alternative<ProjectionReset>(delta));
      }

      REQUIRE(projection.size() == kTrackCount - 1);
      auto const expectedIds = churnIdsExcept(std::array{deletedId});

      for (std::size_t index = 0; index < expectedIds.size(); ++index)
      {
        CHECK(projection.trackIdAt(index) == expectedIds[index]);
      }

      auto const counts = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(counts.arenaRebases == 1);
      CHECK(counts.snapshotMismatchResets == 0);
    }

    SECTION("two rows deleted ahead of their removals reconcile in one batch")
    {
      auto const firstDeletedId = trackIds[7];
      auto const secondDeletedId = trackIds[200];
      removeBehindProjectionBack(firstDeletedId);
      removeBehindProjectionBack(secondDeletedId);

      auto const churnIds = churnIdsExcept(std::array{firstDeletedId, secondDeletedId});
      REQUIRE(churnIds.size() == kTrackCount - 2);
      sourcePtr->batchUpdate(churnIds);

      REQUIRE(batches.size() == 1);
      CHECK(isValidTrackListProjectionDeltaBatch(batches.front(), kTrackCount));

      for (auto const& delta : batches.front().deltas)
      {
        CHECK_FALSE(std::holds_alternative<ProjectionReset>(delta));
      }

      REQUIRE(projection.size() == churnIds.size());

      for (std::size_t index = 0; index < churnIds.size(); ++index)
      {
        CHECK(projection.trackIdAt(index) == churnIds[index]);
      }

      auto const countsAfterChurn = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(countsAfterChurn.arenaRebases == 1);
      CHECK(countsAfterChurn.snapshotMismatchResets == 0);

      batches.clear();
      sourcePtr->batchRemove(std::array{firstDeletedId, secondDeletedId});
      CHECK(batches.empty());
      REQUIRE(projection.size() == churnIds.size());
      auto const countsAfterRemoval = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(countsAfterRemoval.arenaRebases == 1);
      CHECK(countsAfterRemoval.snapshotMismatchResets == 0);
    }
  }

  TEST_CASE("TrackListProjection - snapshot mismatch on a row deleted after construction resets instead of aborting")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const id1 = libraryFixture.addTrack(library::test::makeTrackSpec("Alpha", 2020));
    auto const id2 = libraryFixture.addTrack(library::test::makeTrackSpec("Bravo", 2021));
    auto const id3 = libraryFixture.addTrack(library::test::makeTrackSpec("Charlie", 2022));
    auto const id4 = libraryFixture.addTrack(library::test::makeTrackSpec("Delta", 2023));

    auto const sortedByTitle = TrackPresentationSpec{
      .groupBy = TrackGroupKey::None,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Title}},
    };

    auto const removeBehindProjectionBack = [&libraryFixture](TrackId trackId)
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto const removeRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          auto const removedRes = write.tracks().remove(trackId);
          REQUIRE(removedRes);
          REQUIRE(*removedRes);
          return {};
        });
      REQUIRE(removeRes);
      REQUIRE(transaction.commit());
    };

    SECTION("update naming the deleted row resets once, churns per batch, and heals on removal")
    {
      auto const sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(std::array{id1, id2, id3, id4});
      auto const projection =
        TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, libraryFixture.library(), sortedByTitle};
      REQUIRE(projection.size() == 4);
      REQUIRE(projection.trackIdAt(2) == id3);

      auto batches = std::vector<TrackListProjectionDeltaBatch>{};
      [[maybe_unused]] auto const subscription = projection.subscribe(
        [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
      batches.clear();
      auto const countsBefore = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);

      removeBehindProjectionBack(id3);

      // The update names a row the store no longer holds while the projection
      // was coherent at entry; the mismatch must reset, not abort.
      sourcePtr->batchUpdate(std::array{id3});
      REQUIRE(batches.size() == 1);
      REQUIRE(batches.front().deltas.size() == 1);
      CHECK(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
      auto const countsAfterReset = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);
      CHECK(countsAfterReset.snapshotMismatchResets == countsBefore.snapshotMismatchResets + 1);

      // The rebuilt projection matches a fresh sorted projection over the
      // surviving rows.
      auto const oracleSourcePtr = makeMutableTrackSource({id1, id2, id4});
      auto const oracle =
        TrackListProjection{kInvalidViewId, TrackSourceLease{oracleSourcePtr}, libraryFixture.library(), sortedByTitle};
      REQUIRE(oracle.size() == 3);
      REQUIRE(projection.size() == oracle.size());

      for (std::size_t index = 0; index < oracle.size(); ++index)
      {
        CHECK(projection.trackIdAt(index) == oracle.trackIdAt(index));
      }

      // While the removal is still in flight, every further batch keeps
      // resetting against the shrunken order index.
      batches.clear();
      sourcePtr->batchUpdate(std::array{id1});
      REQUIRE(batches.size() == 1);
      REQUIRE(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets ==
            countsBefore.snapshotMismatchResets + 2);

      // The removal delivery reconciles quietly and re-equalizes the sizes.
      batches.clear();
      sourcePtr->batchRemove(std::array{id3});
      CHECK(batches.empty());
      REQUIRE(projection.size() == 3);
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets ==
            countsBefore.snapshotMismatchResets + 2);

      // Back on the healthy path an update publishes an update range.
      batches.clear();
      sourcePtr->batchUpdate(std::array{id2});
      REQUIRE(batches.size() == 1);
      REQUIRE(batches.front().deltas.size() == 1);
      CHECK(std::holds_alternative<ProjectionUpdateRange>(batches.front().deltas.front()));
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets ==
            countsBefore.snapshotMismatchResets + 2);
    }

    SECTION("insert naming a row absent from the store resets once and heals on removal")
    {
      auto const sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(std::array{id1, id2, id4});
      auto const projection =
        TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, libraryFixture.library(), sortedByTitle};
      REQUIRE(projection.size() == 3);

      auto batches = std::vector<TrackListProjectionDeltaBatch>{};
      [[maybe_unused]] auto const subscription = projection.subscribe(
        [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
      batches.clear();
      auto const countsBefore = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);

      auto const foreignId = TrackId{99'999};
      sourcePtr->batchInsert(std::array{foreignId});
      REQUIRE(batches.size() == 1);
      REQUIRE(batches.front().deltas.size() == 1);
      CHECK(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets ==
            countsBefore.snapshotMismatchResets + 1);
      REQUIRE(projection.size() == 3);

      batches.clear();
      sourcePtr->batchRemove(std::array{foreignId});
      CHECK(batches.empty());
      REQUIRE(projection.size() == 3);
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets ==
            countsBefore.snapshotMismatchResets + 1);
    }

    SECTION("grouped projection resets on an update naming the deleted row")
    {
      auto const groupedByAlbum = TrackPresentationSpec{.groupBy = TrackGroupKey::Album, .sortBy = {}};

      auto const sourcePtr = std::make_shared<MutableTrackSource>();
      sourcePtr->setInitial(std::array{id1, id2, id3, id4});
      auto const projection =
        TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, libraryFixture.library(), groupedByAlbum};
      REQUIRE(projection.size() == 4);

      auto batches = std::vector<TrackListProjectionDeltaBatch>{};
      [[maybe_unused]] auto const subscription = projection.subscribe(
        [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
      batches.clear();
      auto const countsBefore = ::ao::rt::detail::RuntimeOperationProbe::counts(projection);

      removeBehindProjectionBack(id3);

      sourcePtr->batchUpdate(std::array{id3});
      REQUIRE(batches.size() == 1);
      REQUIRE(batches.front().deltas.size() == 1);
      CHECK(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
      CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(projection).snapshotMismatchResets ==
            countsBefore.snapshotMismatchResets + 1);

      auto const oracleSourcePtr = makeMutableTrackSource({id1, id2, id4});
      auto const oracle = TrackListProjection{
        kInvalidViewId, TrackSourceLease{oracleSourcePtr}, libraryFixture.library(), groupedByAlbum};
      REQUIRE(oracle.size() == 3);
      REQUIRE(projection.size() == oracle.size());
      CHECK(projection.groupCount() == oracle.groupCount());

      for (std::size_t index = 0; index < oracle.size(); ++index)
      {
        CHECK(projection.trackIdAt(index) == oracle.trackIdAt(index));
      }
    }
  }

  TEST_CASE("TrackListProjection - subscribe immediately publishes reset")
  {
    auto env = TrackListProjectionFixture{};
    auto const id1 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Track", 2020));
    env.setupFiltered({{id1}});

    auto const proj = env.createProjection(ViewId{1});
    bool receivedReset = false;
    auto batches = std::vector<TrackListProjectionDeltaBatch>{};
    auto const sub = proj.subscribe(
      [&](TrackListProjectionDeltaBatch const& batch) noexcept
      {
        receivedReset = true;
        batches.push_back(batch);
      });

    CHECK(receivedReset);
    REQUIRE(batches.size() == 1);
    REQUIRE(batches.front().deltas.size() == 1);
    CHECK(std::holds_alternative<ProjectionReset>(batches.front().deltas.front()));
  }

  TEST_CASE("TrackListProjection - subscribe replays reset to each subscriber")
  {
    auto env = TrackListProjectionFixture{};
    auto const id1 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Track", 2020));
    env.setupFiltered({{id1}});

    auto const proj = env.createProjection(ViewId{1});
    auto firstBatches = std::vector<TrackListProjectionDeltaBatch>{};
    auto secondBatches = std::vector<TrackListProjectionDeltaBatch>{};
    auto const sub1 = proj.subscribe([&firstBatches](TrackListProjectionDeltaBatch const& batch) noexcept
                                     { firstBatches.push_back(batch); });
    auto const sub2 = proj.subscribe([&secondBatches](TrackListProjectionDeltaBatch const& batch) noexcept
                                     { secondBatches.push_back(batch); });

    REQUIRE(firstBatches.size() == 1);
    REQUIRE(firstBatches.front().deltas.size() == 1);
    CHECK(std::holds_alternative<ProjectionReset>(firstBatches.front().deltas.front()));
    REQUIRE(secondBatches.size() == 1);
    REQUIRE(secondBatches.front().deltas.size() == 1);
    CHECK(std::holds_alternative<ProjectionReset>(secondBatches.front().deltas.front()));
  }

  TEST_CASE("TrackListProjection - subscription reset does not emit additional callbacks")
  {
    auto env = TrackListProjectionFixture{};
    auto const id1 = env.libraryFixture.addTrack(library::test::makeTrackSpec("Track", 2020));
    env.setupFiltered({{id1}});

    auto const proj = env.createProjection(ViewId{1});
    std::int32_t count = 0;
    auto sub = proj.subscribe([&](TrackListProjectionDeltaBatch const&) noexcept { ++count; });
    auto const initial = count;
    sub.reset();
    CHECK(count == initial);
  }

  TEST_CASE("TrackListProjection - empty source exposes no rows and invalid lookup fallback")
  {
    auto env = TrackListProjectionFixture{};
    env.setupFiltered({});

    auto const proj = env.createProjection(ViewId{1});
    CHECK(proj.size() == 0);
    CHECK(proj.trackIdAt(0) == kInvalidTrackId);
    CHECK(proj.trackIdAt(999) == kInvalidTrackId);
  }

  TEST_CASE("TrackListProjection - construction never queries an already invalidated source")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const sourcePtr = std::make_shared<QueryCountingTrackSource>(TrackId{99});
    TrackSourceAccess::invalidate(*sourcePtr);

    auto projection = TrackListProjection{ViewId{1}, TrackSourceLease{sourcePtr}, libraryFixture.library()};
    auto batches = std::vector<TrackListProjectionDeltaBatch>{};
    [[maybe_unused]] auto const subscription = projection.subscribe(
      [&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
    projection.setPresentation(TrackPresentationSpec{
      .groupBy = TrackGroupKey::None,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Title}},
    });

    CHECK(sourcePtr->queryCount() == 0);
    REQUIRE(batches.size() == 1);
    REQUIRE(batches.front().deltas.size() == 1);
    CHECK(std::holds_alternative<ProjectionSourceInvalidated>(batches.front().deltas.front()));
  }

  TEST_CASE("TrackListProjection - a terminal observer may release the last projection owner")
  {
    auto env = MusicLibraryFixture{};
    auto const sourcePtr = makeMutableTrackSource({});
    auto projectionPtr = std::make_unique<TrackListProjection>(ViewId{1}, TrackSourceLease{sourcePtr}, env.library());
    auto batches = std::vector<TrackListProjectionDeltaBatch>{};
    auto subscription = projectionPtr->subscribe(
      [&](TrackListProjectionDeltaBatch const& batch)
      {
        batches.push_back(batch);

        if (!batch.deltas.empty() && std::holds_alternative<ProjectionSourceInvalidated>(batch.deltas.front()))
        {
          projectionPtr.reset();
        }
      });

    TrackSourceAccess::invalidate(*sourcePtr);

    CHECK_FALSE(projectionPtr);
    REQUIRE(batches.size() == 2);
    REQUIRE_FALSE(batches[0].deltas.empty());
    REQUIRE_FALSE(batches[1].deltas.empty());
    CHECK(std::holds_alternative<ProjectionReset>(batches[0].deltas.front()));
    CHECK(std::holds_alternative<ProjectionSourceInvalidated>(batches[1].deltas.front()));
    subscription.reset();
  }

  TEST_CASE("TrackListProjection - source invalidation publishes one terminal batch and no reset afterward")
  {
    auto env = TrackListProjectionFixture{};
    auto const id = env.libraryFixture.addTrack(library::test::makeTrackSpec("Track", 2020));
    env.setupFiltered({{id}});
    auto proj = env.createProjection(ViewId{1});
    auto batches = std::vector<TrackListProjectionDeltaBatch>{};
    [[maybe_unused]] auto const subscription =
      proj.subscribe([&batches](TrackListProjectionDeltaBatch const& batch) noexcept { batches.push_back(batch); });
    batches.clear();

    TrackSourceAccess::invalidate(*env.filteredPtr);
    proj.setPresentation(TrackPresentationSpec{
      .groupBy = TrackGroupKey::None,
      .sortBy = {TrackSortTerm{.field = TrackSortField::Title}},
    });

    REQUIRE(batches.size() == 1);
    REQUIRE(batches.front().deltas.size() == 1);
    CHECK(std::holds_alternative<ProjectionSourceInvalidated>(batches.front().deltas.front()));
    CHECK(proj.size() == 0);
    CHECK(proj.trackIdAt(0) == kInvalidTrackId);
    CHECK_FALSE(proj.indexOf(id));

    auto lateBatches = std::vector<TrackListProjectionDeltaBatch>{};
    auto const lateSubscription = proj.subscribe([&lateBatches](TrackListProjectionDeltaBatch const& batch) noexcept
                                                 { lateBatches.push_back(batch); });
    REQUIRE(lateBatches.size() == 1);
    REQUIRE(lateBatches.front().deltas.size() == 1);
    CHECK(std::holds_alternative<ProjectionSourceInvalidated>(lateBatches.front().deltas.front()));
    CHECK_FALSE(static_cast<bool>(lateSubscription));
  }
} // namespace ao::rt::test
