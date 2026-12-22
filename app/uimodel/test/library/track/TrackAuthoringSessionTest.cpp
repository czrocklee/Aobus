// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "uimodel/test/library/track/TrackAuthoringTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/list/ListAuthoring.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    template<typename Grant>
    concept CanBeginTrackEdit =
      requires(Grant& grant, std::span<TrackId const> ids) { TrackAuthoringSession::begin(grant, ids); };

    template<typename Grant>
    concept CanSaveList = requires(Grant& grant) { saveListAsync(grant, rt::ListDraft{}); };

    template<typename Grant>
    concept ExposesCommands =
      requires(Grant& grant) { grant.commands(); } || requires(Grant& grant) { grant.libraryCommands(); };
  } // namespace

  TEST_CASE("LibraryEditing - read access alone cannot start a track edit or save a List")
  {
    STATIC_REQUIRE_FALSE(ExposesCommands<LibraryEditing>);
    STATIC_REQUIRE(std::is_constructible_v<LibraryEditing, rt::LibraryCommands&>);
    STATIC_REQUIRE_FALSE(std::is_constructible_v<LibraryEditing, rt::Library&>);
    STATIC_REQUIRE(CanBeginTrackEdit<LibraryEditing>);
    STATIC_REQUIRE_FALSE(CanBeginTrackEdit<rt::Library>);
    STATIC_REQUIRE(CanSaveList<LibraryEditing>);
    STATIC_REQUIRE_FALSE(CanSaveList<rt::Library>);
  }

  TEST_CASE("TrackAuthoringSession - owns stable targets and becomes stale after another commit")
  {
    auto fixture = TrackAuthoringFixture{2};
    auto const targetIds = std::array{fixture.trackIds()[1], fixture.trackIds()[0]};
    auto sessionRes = TrackAuthoringSession::begin(fixture.editing(), targetIds);
    REQUIRE(sessionRes);
    auto session = std::move(*sessionRes);

    CHECK(std::ranges::equal(session.targetIds(), targetIds));
    CHECK(session.isCurrent());
    auto const openedRevision = session.boundRevision();
    CHECK(openedRevision == fixture.library().authoringAvailability().libraryRevision);

    std::size_t invalidatedCount = 0;
    auto const subscription = session.onInvalidated([&invalidatedCount] noexcept { ++invalidatedCount; });
    auto patch = rt::MetadataPatch{.optTitle = "Applied"};
    auto submitRes = fixture.runTask(session.submitMetadataAsync(patch));

    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Applied);
    CHECK(session.isCurrent());
    CHECK(session.boundRevision() == fixture.library().authoringAvailability().libraryRevision);
    CHECK(session.boundRevision() != openedRevision);
    CHECK(invalidatedCount == 0);
    CHECK(fixture.title(targetIds[0]) == "Applied");
    CHECK(fixture.title(targetIds[1]) == "Applied");

    REQUIRE(fixture.runTask(fixture.libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
    CHECK_FALSE(session.isCurrent());
    CHECK(invalidatedCount == 1);

    patch.optTitle = "Must not apply";
    submitRes = fixture.runTask(session.submitMetadataAsync(patch));
    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Stale);
    CHECK(fixture.title(targetIds[0]) == "Applied");
    CHECK(fixture.title(targetIds[1]) == "Applied");
  }

  TEST_CASE("TrackAuthoringSession - preserves duplicate targets and their captured order")
  {
    auto const fixture = TrackAuthoringFixture{2};
    auto const targetIds = std::array{fixture.trackIds()[1], fixture.trackIds()[0], fixture.trackIds()[1]};
    auto sessionRes = TrackAuthoringSession::begin(fixture.editing(), targetIds);

    REQUIRE(sessionRes);
    CHECK(std::ranges::equal(sessionRes->targetIds(), targetIds));
    CHECK(sessionRes->isCurrent());
  }

  TEST_CASE("Track Properties save - only a Busy refusal depends on whether the binding is still current")
  {
    using Status = rt::AuthoringStatus;
    using State = TrackPropertiesCommitState;

    for (bool const current : {true, false})
    {
      CHECK(projectTrackPropertiesCommitState(Status::Applied, current) == State::Accepted);
      CHECK(projectTrackPropertiesCommitState(Status::NoOp, current) == State::Accepted);
      CHECK(projectTrackPropertiesCommitState(Status::Stale, current) == State::Stale);
      CHECK(projectTrackPropertiesCommitState(Status::Unavailable, current) == State::Unavailable);
    }

    CHECK(projectTrackPropertiesCommitState(Status::Busy, true) == State::Busy);
    CHECK(projectTrackPropertiesCommitState(Status::Busy, false) == State::Stale);
  }

  TEST_CASE("TrackAuthoringSession - semantic no-op keeps the binding usable")
  {
    auto fixture = TrackAuthoringFixture{1};
    auto sessionRes = TrackAuthoringSession::begin(fixture.editing(), fixture.trackIds());
    REQUIRE(sessionRes);
    auto session = std::move(*sessionRes);
    auto const revision = session.boundRevision();

    auto submitRes = fixture.runTask(session.submitMetadataAsync(rt::MetadataPatch{.optTitle = "Old Title"}));
    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::NoOp);
    CHECK(session.isCurrent());
    CHECK(session.boundRevision() == revision);
    CHECK(fixture.library().authoringAvailability().libraryRevision == revision);
    CHECK(fixture.title(fixture.trackIds().front()) == "Old Title");

    submitRes = fixture.runTask(session.submitMetadataAsync(rt::MetadataPatch{.optTitle = "Now changed"}));
    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Applied);
    CHECK(fixture.title(fixture.trackIds().front()) == "Now changed");
  }

  TEST_CASE("TrackAuthoringSession - Properties submission advances one binding for metadata and tags")
  {
    auto fixture = TrackAuthoringFixture{1};
    auto sessionRes = TrackAuthoringSession::begin(fixture.editing(), fixture.trackIds());
    REQUIRE(sessionRes);
    auto session = std::move(*sessionRes);

    auto const submitRes = fixture.runTask(session.submitPropertiesAsync(rt::TrackPropertiesPatch{
      .metadata = rt::MetadataPatch{.optTitle = "Together"},
      .tagsToAdd = {"Favorite"},
    }));

    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Applied);
    CHECK(session.isCurrent());
    CHECK(fixture.title(fixture.trackIds().front()) == "Together");
    CHECK(fixture.tags(fixture.trackIds().front()) == std::vector<std::string>{"Favorite"});
  }

  TEST_CASE("TrackAuthoringSession - a tag commit stales other sessions bound to the old revision")
  {
    auto fixture = TrackAuthoringFixture{1};
    auto firstRes = TrackAuthoringSession::begin(fixture.editing(), fixture.trackIds());
    auto secondRes = TrackAuthoringSession::begin(fixture.editing(), fixture.trackIds());
    REQUIRE(firstRes);
    REQUIRE(secondRes);
    auto first = std::move(*firstRes);
    auto second = std::move(*secondRes);

    auto submitRes = fixture.runTask(first.submitTagsAsync({"First"}, {}));

    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Applied);
    CHECK(first.isCurrent());
    CHECK_FALSE(second.isCurrent());
    CHECK(fixture.tags(fixture.trackIds().front()) == std::vector<std::string>{"First"});

    submitRes = fixture.runTask(second.submitTagsAsync({"Second"}, {}));
    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Stale);
    CHECK(fixture.tags(fixture.trackIds().front()) == std::vector<std::string>{"First"});
  }

  TEST_CASE("TrackAuthoringSession - Busy reconciles a revision delivered while submission is pending", "[concurrency]")
  {
    auto const fixture = TrackAuthoringFixture{1};
    auto sessionRes = TrackAuthoringSession::begin(fixture.editing(), fixture.trackIds());
    REQUIRE(sessionRes);
    auto session = std::move(*sessionRes);
    std::size_t invalidatedCount = 0;
    auto const subscription = session.onInvalidated([&invalidatedCount] noexcept { ++invalidatedCount; });

    auto createCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto createFuture = fixture.runtime().spawn(rt::test::flagCompletionAsync(
      createCompletedPtr, fixture.libraryCommands().createListAsync(rt::ListDraft{.name = "Unrelated"})));
    REQUIRE(fixture.executor().tryWaitUntilQueued());

    auto submitCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto submitFuture = fixture.runtime().spawn(rt::test::flagCompletionAsync(
      submitCompletedPtr, session.submitMetadataAsync(rt::MetadataPatch{.optTitle = "Must not apply"})));
    REQUIRE(fixture.executor().tryWaitUntilQueuedCount(2));

    REQUIRE(fixture.executor().tryRunOne());
    CHECK(session.isCurrent());
    REQUIRE(fixture.executor().tryDrainUntil([&] { return createCompletedPtr->load() && submitCompletedPtr->load(); }));

    auto createRes = createFuture.get();
    auto submitRes = submitFuture.get();
    REQUIRE(createRes);
    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Busy);
    CHECK_FALSE(session.isCurrent());
    CHECK(invalidatedCount == 1);
    CHECK(fixture.title(fixture.trackIds().front()) == "Old Title");
  }

  TEST_CASE("TrackAuthoringSession - pending submission outlives moved and destroyed facades", "[concurrency]")
  {
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<TrackAuthoringSession>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<TrackAuthoringSession>);
    STATIC_REQUIRE_FALSE(std::is_move_assignable_v<TrackAuthoringSession>);

    auto fixture = TrackAuthoringFixture{1};
    std::size_t invalidatedCount = 0;
    auto invalidatedSubscription = async::Subscription{};
    auto createCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto submitCompletedPtr = std::make_shared<std::atomic_bool>(false);
    auto futures = [&]
    {
      auto source = ao::test::requireValue(TrackAuthoringSession::begin(fixture.editing(), fixture.trackIds()));
      auto moved = std::move(source);
      invalidatedSubscription = moved.onInvalidated([&invalidatedCount] noexcept { ++invalidatedCount; });
      auto createFuture = fixture.runtime().spawn(rt::test::flagCompletionAsync(
        createCompletedPtr, fixture.libraryCommands().createListAsync(rt::ListDraft{.name = "Invalidate binding"})));
      REQUIRE(fixture.executor().tryWaitUntilQueued());
      auto submitFuture = fixture.runtime().spawn(rt::test::flagCompletionAsync(
        submitCompletedPtr, moved.submitMetadataAsync(rt::MetadataPatch{.optTitle = "Must not apply"})));
      REQUIRE(fixture.executor().tryWaitUntilQueuedCount(2));
      return std::pair{std::move(createFuture), std::move(submitFuture)};
    }();

    REQUIRE(fixture.executor().tryDrainUntil([&] { return createCompletedPtr->load() && submitCompletedPtr->load(); }));
    REQUIRE(futures.first.get());
    auto const submitRes = futures.second.get();
    REQUIRE(submitRes);
    CHECK(submitRes->status == rt::AuthoringStatus::Busy);
    CHECK(invalidatedCount == 1);
    CHECK(fixture.title(fixture.trackIds().front()) == "Old Title");

    REQUIRE(fixture.runTask(fixture.libraryCommands().createListAsync(rt::ListDraft{.name = "After cleanup"})));
    CHECK(invalidatedCount == 1);
  }
} // namespace ao::uimodel::test
