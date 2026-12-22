// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "library/testing/TrackTestSupport.h"
#include "runtime/source/ListOrderSource.h"
#include "runtime/source/SmartListEvaluator.h"
#include "runtime/source/SmartListSource.h"
#include "runtime/test/source/ListOrderSourceTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/source/TrackSourceTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceDelta.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    std::vector<TrackId> orderTrackIdsOf(ListOrderSource const& source)
    {
      auto const trackIds = source.orderTrackIds();
      return {trackIds.begin(), trackIds.end()};
    }
  } // namespace

  TEST_CASE("ListOrderSource - parent hide and re-entry preserve stored rank and position")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{2}, TrackId{3}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    parentPtr->remove(TrackId{2});

    auto const hiddenEffective = std::vector{TrackId{1}, TrackId{3}};
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches[0]).edits.size() == 1);
    auto const& removal = std::get<delta::RemoveRange>(sourceEditScript(batches[0]).edits.front());
    CHECK(removal.start == 1);
    CHECK(removal.trackIds == std::vector{TrackId{2}});
    CHECK(sourceTrackIds(source) == hiddenEffective);

    parentPtr->insert(TrackId{2}, 0);

    auto const expectedStored = std::vector{TrackId{1}, TrackId{2}, TrackId{3}};
    REQUIRE(batches.size() == 2);
    REQUIRE(sourceEditScript(batches[1]).edits.size() == 1);
    auto const& insertion = std::get<delta::InsertRange>(sourceEditScript(batches[1]).edits.front());
    CHECK(insertion.start == 1);
    CHECK(insertion.trackIds == std::vector{TrackId{2}});
    CHECK(sourceTrackIds(source) == expectedStored);
    CHECK(orderTrackIdsOf(source) == expectedStored);
  }

  TEST_CASE("ListOrderSource - quick filter remains a stable subsequence of stored order")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack(library::test::makeTrackSpec("First", 2024));
    auto const hidden = libraryFixture.addTrack(library::test::makeTrackSpec("Hidden", 2010));
    auto const second = libraryFixture.addTrack(library::test::makeTrackSpec("Second", 2024));
    auto const third = libraryFixture.addTrack(library::test::makeTrackSpec("Third", 2024));
    auto const parentPtr = makeMutableTrackSource({third, hidden, first, second});
    auto const view = ListViewOwner{{second, hidden, third, first}};
    auto const orderPtr = std::make_shared<ListOrderSource>(view.view().orderTrackIds(), TrackSourceLease{parentPtr});
    auto evaluator = SmartListEvaluator{libraryFixture.library()};
    auto quickFilter = SmartListSource{TrackSourceLease{orderPtr}, evaluator};
    quickFilter.setExpression("$year >= 2020");
    quickFilter.reload();

    CHECK(sourceTrackIds(*orderPtr) == std::vector{second, hidden, third, first});
    CHECK(sourceTrackIds(quickFilter) == std::vector{second, third, first});
    auto quickFilterSpy = TrackSourceBatchSpy{quickFilter};

    orderPtr->applyOrderEditScript(delta::RegularTrackEditScript{
      .edits =
        {
          delta::RemoveRange{.start = 2, .trackIds = {third}},
          delta::InsertRange{.start = 0, .trackIds = {third}},
        },
    });

    CHECK(sourceTrackIds(*orderPtr) == std::vector{third, second, hidden, first});
    CHECK(sourceTrackIds(quickFilter) == std::vector{third, second, first});
    REQUIRE(quickFilterSpy.batches.size() == 1);
    REQUIRE(sourceEditScript(quickFilterSpy.batches.front()).edits.size() == 2);
    auto const& removal = std::get<delta::RemoveRange>(sourceEditScript(quickFilterSpy.batches.front()).edits[0]);
    auto const& insertion = std::get<delta::InsertRange>(sourceEditScript(quickFilterSpy.batches.front()).edits[1]);
    CHECK(removal.start == 1);
    CHECK(removal.trackIds == std::vector{third});
    CHECK(insertion.start == 0);
    CHECK(insertion.trackIds == std::vector{third});
  }

  TEST_CASE("ListOrderSource - ignores parent reorder when membership is unchanged")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{2}, TrackId{3}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    parentPtr->replaceWithBatch(std::vector{TrackId{3}, TrackId{1}, TrackId{2}},
                                delta::RegularTrackEditScript{
                                  .edits =
                                    {
                                      delta::RemoveRange{.start = 2, .trackIds = {TrackId{3}}},
                                      delta::InsertRange{.start = 0, .trackIds = {TrackId{3}}},
                                    },
                                });

    auto const expected = std::vector{TrackId{1}, TrackId{2}, TrackId{3}};
    CHECK(sourceTrackIds(source) == expected);
    CHECK(batches.empty());
  }

  TEST_CASE("ListOrderSource - empty stored order forwards the exact regular parent script")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}});
    auto const view = ListViewOwner{std::vector<TrackId>{}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });
    auto const parentScript = delta::RegularTrackEditScript{
      .edits =
        {
          delta::RemoveRange{.start = 0, .trackIds = {TrackId{1}}},
          delta::InsertRange{.start = 1, .trackIds = {TrackId{4}}},
          delta::UpdateRange{.start = 0, .trackIds = {TrackId{2}}},
        },
    };

    parentPtr->replaceWithBatch(std::vector{TrackId{2}, TrackId{4}, TrackId{3}}, parentScript);

    REQUIRE(batches.size() == 1);
    CHECK(sourceEditScript(batches.front()) == parentScript);
    CHECK(sourceTrackIds(source) == std::vector{TrackId{2}, TrackId{4}, TrackId{3}});
    CHECK(orderTrackIdsOf(source).empty());
  }

  TEST_CASE("ListOrderSource - translates one mixed parent batch into one child batch")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{2}, TrackId{3}, TrackId{4}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    parentPtr->replaceWithBatch(std::vector{TrackId{1}, TrackId{3}, TrackId{4}},
                                delta::RegularTrackEditScript{
                                  .edits =
                                    {
                                      delta::RemoveRange{.start = 1, .trackIds = {TrackId{2}}},
                                      delta::InsertRange{.start = 2, .trackIds = {TrackId{4}}},
                                    },
                                });

    auto const expected = std::vector{TrackId{1}, TrackId{3}, TrackId{4}};
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches.front()).edits.size() == 2);
    auto const& removal = std::get<delta::RemoveRange>(sourceEditScript(batches.front()).edits[0]);
    auto const& insertion = std::get<delta::InsertRange>(sourceEditScript(batches.front()).edits[1]);
    CHECK(removal.start == 1);
    CHECK(removal.trackIds == std::vector{TrackId{2}});
    CHECK(insertion.start == 2);
    CHECK(insertion.trackIds == std::vector{TrackId{4}});
    CHECK(sourceTrackIds(source) == expected);
  }

  TEST_CASE("ListOrderSource - coalesces parent updates in effective order coordinates")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}, TrackId{4}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{3}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    parentPtr->publishBatch(delta::RegularTrackEditScript{
      .edits =
        {
          delta::UpdateRange{
            .start = 0,
            .trackIds = {TrackId{1}, TrackId{2}, TrackId{3}},
          },
        },
    });

    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches.front()).edits.size() == 1);
    auto const& update = std::get<delta::UpdateRange>(sourceEditScript(batches.front()).edits.front());
    auto const expectedUpdated = std::vector{TrackId{1}, TrackId{3}, TrackId{2}};
    CHECK(update.start == 0);
    CHECK(update.trackIds == expectedUpdated);
  }

  TEST_CASE("ListOrderSource - unranked parent changes publish in tail coordinates")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{9}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{2}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    parentPtr->append(TrackId{8});
    parentPtr->update(TrackId{9});
    parentPtr->remove(TrackId{8});

    CHECK(sourceTrackIds(source) == std::vector{TrackId{1}, TrackId{9}});
    REQUIRE(batches.size() == 3);
    REQUIRE(sourceEditScript(batches[0]).edits.size() == 1);
    REQUIRE(sourceEditScript(batches[1]).edits.size() == 1);
    REQUIRE(sourceEditScript(batches[2]).edits.size() == 1);
    auto const& insertion = std::get<delta::InsertRange>(sourceEditScript(batches[0]).edits.front());
    auto const& update = std::get<delta::UpdateRange>(sourceEditScript(batches[1]).edits.front());
    auto const& removal = std::get<delta::RemoveRange>(sourceEditScript(batches[2]).edits.front());
    CHECK(insertion.start == 2);
    CHECK(insertion.trackIds == std::vector{TrackId{8}});
    CHECK(update.start == 1);
    CHECK(update.trackIds == std::vector{TrackId{9}});
    CHECK(removal.start == 2);
    CHECK(removal.trackIds == std::vector{TrackId{8}});
  }

  TEST_CASE("ListOrderSource - parent reset rebuilds effective state without discarding stored intent")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{2}, TrackId{3}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    parentPtr->reset(std::vector{TrackId{3}, TrackId{1}});

    auto const expectedStored = std::vector{TrackId{1}, TrackId{2}, TrackId{3}};
    auto const expectedEffective = std::vector{TrackId{1}, TrackId{3}};
    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceReset>(batches.front()));
    CHECK(sourceTrackIds(source) == expectedEffective);
    CHECK(orderTrackIdsOf(source) == expectedStored);
  }

  TEST_CASE("ListOrderSource - parent invalidation is terminal and emitted once")
  {
    auto const parentPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}});
    auto const view = ListViewOwner{{TrackId{1}, TrackId{2}}};
    auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      source.subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    TrackSourceAccess::invalidate(*parentPtr);
    TrackSourceAccess::invalidate(*parentPtr);

    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(batches.front()));
    CHECK(source.state() == TrackSourceState::Invalidated);
  }

  TEST_CASE("ListOrderSource - invalidation propagates through a leased order chain")
  {
    auto const rootPtr = makeMutableTrackSource({TrackId{1}, TrackId{2}, TrackId{3}});
    auto const innerView = ListViewOwner{{TrackId{1}, TrackId{2}}};
    auto const innerPtr =
      std::make_shared<ListOrderSource>(innerView.view().orderTrackIds(), TrackSourceLease{rootPtr});
    auto const outerView = ListViewOwner{{TrackId{2}}};
    auto const outer = ListOrderSource{outerView.view().orderTrackIds(), TrackSourceLease{innerPtr}};
    auto innerBatches = std::vector<TrackSourceDelta>{};
    auto outerBatches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const innerSubscription =
      innerPtr->subscribe([&innerBatches](TrackSourceDelta const& batch) noexcept { innerBatches.push_back(batch); });
    [[maybe_unused]] auto const outerSubscription =
      outer.subscribe([&outerBatches](TrackSourceDelta const& batch) noexcept { outerBatches.push_back(batch); });

    TrackSourceAccess::invalidate(*rootPtr);

    CHECK(innerPtr->state() == TrackSourceState::Invalidated);
    CHECK(outer.state() == TrackSourceState::Invalidated);
    REQUIRE(innerBatches.size() == 1);
    REQUIRE(outerBatches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(innerBatches.front()));
    CHECK(std::holds_alternative<SourceInvalidated>(outerBatches.front()));
  }

  TEST_CASE("ListOrderSource - lease pins its parent for the subscription lifetime")
  {
    auto parentPtr = makeMutableTrackSource({TrackId{1}});
    auto const weakParentPtr = std::weak_ptr<MutableTrackSource>{parentPtr};
    auto const view = ListViewOwner{{TrackId{1}}};

    {
      auto const source = ListOrderSource{view.view().orderTrackIds(), TrackSourceLease{parentPtr}};
      parentPtr = nullptr;

      CHECK_FALSE(weakParentPtr.expired());
      CHECK(sourceTrackIds(source) == std::vector{TrackId{1}});
    }

    CHECK(weakParentPtr.expired());
  }
} // namespace ao::rt::test
