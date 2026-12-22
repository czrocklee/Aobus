// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/source/AllTracksSource.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/source/TrackSourceTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceDelta.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  TEST_CASE("TrackSource - live subscription publishes exact deltas without a synthetic batch")
  {
    auto source = MutableTrackSource{};
    source.addInitial(TrackId{10});
    auto batches = std::vector<TrackSourceDelta>{};
    auto const subscription =
      source.subscribe([&](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    CHECK(batches.empty());

    source.insert(TrackId{20}, 1);
    source.update(TrackId{10});
    source.remove(TrackId{20});

    REQUIRE(batches.size() == 3);

    auto const& inserted = std::get<delta::InsertRange>(sourceEditScript(batches[0]).edits[0]);
    CHECK(inserted.start == 1);
    CHECK(inserted.trackIds == std::vector{TrackId{20}});

    auto const& updated = std::get<delta::UpdateRange>(sourceEditScript(batches[1]).edits[0]);
    CHECK(updated.start == 0);
    CHECK(updated.trackIds == std::vector{TrackId{10}});

    auto const& removed = std::get<delta::RemoveRange>(sourceEditScript(batches[2]).edits[0]);
    CHECK(removed.start == 1);
    CHECK(removed.trackIds == std::vector{TrackId{20}});
  }

  TEST_CASE("TrackSource - one mixed operation publishes after the complete source state is visible")
  {
    auto source = MutableTrackSource{};
    source.setInitial(std::to_array<TrackId>({TrackId{10}, TrackId{20}, TrackId{30}}));
    auto observedIds = std::vector<TrackId>{};
    auto observedBatches = std::vector<TrackSourceDelta>{};
    auto const subscription = source.subscribe(
      [&](TrackSourceDelta const& batch) noexcept
      {
        for (std::size_t index = 0; index < source.size(); ++index)
        {
          observedIds.push_back(source.trackIdAt(index));
        }

        observedBatches.push_back(batch);
      });

    auto const finalIds = std::to_array<TrackId>({TrackId{10}, TrackId{30}, TrackId{40}, TrackId{50}});
    source.replaceWithBatch(finalIds,
                            delta::RegularTrackEditScript{
                              .edits =
                                {
                                  delta::RemoveRange{.start = 1, .trackIds = {TrackId{20}}},
                                  delta::InsertRange{
                                    .start = 2,
                                    .trackIds = {TrackId{40}, TrackId{50}},
                                  },
                                },
                            });

    REQUIRE(observedBatches.size() == 1);
    REQUIRE(sourceEditScript(observedBatches[0]).edits.size() == 2);
    CHECK(sourceEditScript(observedBatches[0]) ==
          delta::RegularTrackEditScript{
            .edits = {delta::RemoveRange{.start = 1, .trackIds = {TrackId{20}}},
                      delta::InsertRange{.start = 2, .trackIds = {TrackId{40}, TrackId{50}}}},
          });
    CHECK(observedIds == std::vector<TrackId>(finalIds.begin(), finalIds.end()));
  }

  TEST_CASE("TrackSource - invalidation is terminal and idempotent")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("first");
    auto const second = libraryFixture.addTrack("second");
    auto source = AllTracksSource{libraryFixture.library().tracks()};
    {
      auto const transaction = libraryFixture.library().readTransaction();
      source.reloadFromStore(transaction);
    }
    REQUIRE(sourceTrackIds(source) == std::vector{first, second});

    auto batches = std::vector<TrackSourceDelta>{};
    auto callbackSizes = std::vector<std::size_t>{};
    auto const subscription = source.subscribe(
      [&](TrackSourceDelta const& batch) noexcept
      {
        callbackSizes.push_back(source.size());
        batches.push_back(batch);
      });

    TrackSourceAccess::invalidate(source);
    TrackSourceAccess::invalidate(source);
    {
      auto const transaction = libraryFixture.library().readTransaction();
      source.reloadFromStore(transaction);
    }

    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(batches[0]));
    CHECK(callbackSizes == std::vector<std::size_t>{0});
    CHECK(source.state() == TrackSourceState::Invalidated);
    CHECK(source.size() == 0);

    auto lateBatches = std::vector<TrackSourceDelta>{};
    auto const lateSubscription =
      source.subscribe([&](TrackSourceDelta const& batch) noexcept { lateBatches.push_back(batch); });

    REQUIRE(lateBatches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(lateBatches[0]));
  }

  TEST_CASE("TrackSource - terminal delivery may release the publishing source's last lease")
  {
    auto sourcePtr = makeMutableTrackSource({TrackId{10}});
    auto& source = *sourcePtr;
    auto const weakSourcePtr = std::weak_ptr{sourcePtr};
    auto optLease = std::optional{TrackSourceLease{std::move(sourcePtr)}};
    auto batches = std::vector<TrackSourceDelta>{};
    auto subscription = async::Subscription{};

    SECTION("the callback releases the last lease")
    {
      subscription = source.subscribe(
        [&](TrackSourceDelta const& batch)
        {
          batches.push_back(batch);
          optLease.reset();
        });
    }

    SECTION("terminal disconnection destroys the last lease held by the observer")
    {
      subscription = source.subscribe(
        [lease = std::move(*optLease), &batches](TrackSourceDelta const& batch)
        {
          if (lease->state() == TrackSourceState::Invalidated)
          {
            batches.push_back(batch);
          }
        });
    }

    TrackSourceAccess::invalidate(source);

    CHECK(weakSourcePtr.expired());
    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(batches.front()));
    subscription.reset();
  }

  TEST_CASE("TrackSource - destruction disconnects subscribers without semantic invalidation")
  {
    auto batches = std::vector<TrackSourceDelta>{};
    auto subscription = async::Subscription{};

    {
      auto sourcePtr = std::make_unique<MutableTrackSource>();
      subscription = sourcePtr->subscribe([&](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });
    }

    CHECK(batches.empty());
    subscription.reset();
  }

  TEST_CASE("TrackSource - releasing a subscription stops later delivery")
  {
    auto source = MutableTrackSource{};
    std::uint32_t batchCount = 0;
    std::uint32_t retainedBatchCount = 0;
    auto subscription = source.subscribe([&](TrackSourceDelta const&) noexcept { ++batchCount; });
    auto const retainedSubscription = source.subscribe([&](TrackSourceDelta const&) noexcept { ++retainedBatchCount; });

    subscription.reset();
    source.emitReset();

    CHECK(batchCount == 0);
    CHECK(retainedBatchCount == 1);
  }

  TEST_CASE("TrackSourceLease - shared ownership pins source identity")
  {
    auto sourcePtr = std::make_shared<MutableTrackSource>();
    auto const weakSourcePtr = std::weak_ptr<TrackSource>{sourcePtr};

    {
      auto const lease = TrackSourceLease{sourcePtr};
      auto const secondLease = TrackSourceLease{lease};
      sourcePtr = nullptr;

      REQUIRE_FALSE(weakSourcePtr.expired());
      CHECK(&lease.source() == weakSourcePtr.lock().get());
      CHECK(&secondLease.source() == weakSourcePtr.lock().get());
    }

    CHECK(weakSourcePtr.expired());
  }
} // namespace ao::rt::test
