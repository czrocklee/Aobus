// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/source/TrackSourceCache.h>

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/RuntimeOperationProbe.h"
#include "runtime/source/SmartListEvaluator.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/source/TrackSourceTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceDelta.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  using namespace ao::library;

  namespace
  {
    ListId createRankedList(MusicLibrary& storage,
                            std::string_view const name,
                            std::initializer_list<TrackId> const order,
                            std::string_view const expression = {})
    {
      auto transaction = library::test::writeTransaction(storage);
      auto builder = ListBuilder::makeEmpty();
      builder.name(name).filter(expression);

      for (auto const id : order)
      {
        builder.orderTrackIds().add(id);
      }

      auto const listId = ao::test::requireValue(
        transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
      return listId;
    }
  } // namespace

  TEST_CASE("TrackSourceCache - acquire resolves only the explicit All Tracks virtual id")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const allTracksRes = cache.acquire(kAllTracksListId);
    REQUIRE(allTracksRes);
    auto const secondAllTracksRes = cache.acquire(kAllTracksListId);
    REQUIRE(secondAllTracksRes);
    CHECK(&allTracksRes->source() == &secondAllTracksRes->source());

    auto const invalidRes = cache.acquire(kInvalidListId);
    REQUIRE_FALSE(invalidRes);
    CHECK(invalidRes.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("TrackSourceCache - acquire creates and reuses one saved List identity")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto listId = ListId{0};
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = ListBuilder::makeEmpty();
      builder.name("Saved List");
      listId = ao::test::requireValue(
        transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
    }

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const firstLease = ao::test::requireValue(cache.acquire(listId));
    auto const& source = firstLease.source();
    CHECK(source.state() == TrackSourceState::Live);

    auto const secondLease = ao::test::requireValue(cache.acquire(listId));
    CHECK(&source == &secondLease.source());
  }

  TEST_CASE("TrackSourceCache - cold ancestry can exceed the reader budget and warm acquisition needs no reader")
  {
    auto const temp = ao::test::TempDir{};
    // One reader for List definitions and one for the serial membership scan.
    auto const options = MusicLibrary::Options{
      .maxReaders = 2,
      .pinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
      .flushCommits = false,
    };
    auto storage = ao::test::requireValue(MusicLibrary::open(temp.path(), temp.path(), options));
    auto const included = library::test::addTrack(storage, {.uri = "included.flac", .tags = {"live", "mix"}});
    library::test::addTrack(storage, {.uri = "outside.flac", .tags = {"mix"}});
    library::test::addTrack(storage, {.uri = "untagged.flac", .tags = {"live"}});
    auto listId = kInvalidListId;
    {
      auto transaction = library::test::writeTransaction(storage);

      for (auto const* expression : {"#live", "", "#mix"})
      {
        auto builder = ListBuilder::makeEmpty().name("Nested").parentId(listId).filter(expression);
        listId = ao::test::requireValue(
          transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      }

      REQUIRE(transaction.commit());
    }

    auto const changes = makeStateOnlyLibraryChanges(storage);
    auto cache = TrackSourceCache{storage, changes};
    cache.reloadAllTracks();
    auto const cold = ao::test::requireValue(cache.acquire(listId));
    CHECK(sourceTrackIds(cold.source()) == std::vector{included});

    auto const firstReader = storage.readTransaction();
    auto const secondReader = storage.readTransaction();
    auto const warm = ao::test::requireValue(cache.acquire(listId));
    CHECK(&warm.source() == &cold.source());
  }

  TEST_CASE("TrackSourceCache - acquire creates a live filtered smart list")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const matchingId = libraryFixture.addTrack("foo");
    libraryFixture.addTrack("bar");
    auto listId = ListId{0};
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = ListBuilder::makeEmpty();
      builder.name("SmartList");
      builder.filter("$title = \"foo\"");
      listId = ao::test::requireValue(
        transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
    }

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    CHECK(lease->state() == TrackSourceState::Live);
    CHECK_FALSE(cache.sourceError(lease));
    CHECK(sourceTrackIds(lease.source()) == std::vector{matchingId});
  }

  TEST_CASE("TrackSourceCache - acquire rejects a missing list without an All Tracks fallback")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const res = cache.acquire(ListId{999});
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotFound);
  }

  TEST_CASE("TrackSourceCache - reloadAllTracks updates allTracks source")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const firstId = libraryFixture.addTrack("Track 1");
    auto const secondId = libraryFixture.addTrack("Track 2");

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const allTracks = ao::test::requireValue(cache.acquire(kAllTracksListId));
    REQUIRE(allTracks->size() == 0);
    cache.reloadAllTracks();
    CHECK(sourceTrackIds(allTracks.source()) == std::vector{firstId, secondId});
  }

  TEST_CASE("TrackSourceCache - track delete notifications remove allTracks membership")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Track 1");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const allTracks = ao::test::requireValue(cache.acquire(kAllTracksListId));
    cache.reloadAllTracks();
    REQUIRE(allTracks->size() == 1);
    auto spy = TrackSourceBatchSpy{allTracks.source()};
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();

    REQUIRE(commandsFixture.runTask(commands.deleteTrackAsync(trackId)).has_value());
    CHECK(allTracks->size() == 0);
    REQUIRE(spy.batches.size() == 1);
    REQUIRE(sourceEditScript(spy.batches.front()).edits.size() == 1);
    auto const& removal = std::get<delta::RemoveRange>(sourceEditScript(spy.batches.front()).edits.front());
    CHECK(removal.start == 0);
    CHECK(removal.trackIds == std::vector{trackId});
  }

  TEST_CASE("TrackSourceCache - deleting a saved list invalidates its lease and rejects reacquisition")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto listId = ListId{0};
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = ListBuilder::makeEmpty();
      builder.name("ToErase");
      listId = ao::test::requireValue(
        transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
    }

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(listId)));

    CHECK(lease->state() == TrackSourceState::Invalidated);
    auto const res = cache.acquire(listId);
    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::NotFound);
  }

  TEST_CASE("TrackSourceCache - headless metadata mutation updates all-tracks and smart membership once")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Before");
    auto smartListId = kInvalidListId;

    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = ListBuilder::makeEmpty();
      builder.name("Matching title");
      builder.filter("$title = \"After\"");
      smartListId = ao::test::requireValue(
        transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
    }

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const allTracksLease = ao::test::requireValue(cache.acquire(kAllTracksListId));
    auto const smartLease = ao::test::requireValue(cache.acquire(smartListId));
    auto const& smartSource = smartLease.source();
    REQUIRE(smartSource.size() == 0);

    auto allTracksBatches = std::vector<TrackSourceDelta>{};
    auto smartBatches = std::vector<TrackSourceDelta>{};
    auto const allTracksSubscription =
      allTracksLease->subscribe([&](TrackSourceDelta const& batch) noexcept { allTracksBatches.push_back(batch); });
    auto const smartSubscription =
      smartSource.subscribe([&](TrackSourceDelta const& batch) noexcept { smartBatches.push_back(batch); });

    auto const res = commandsFixture.updateMetadata(std::array{trackId}, MetadataPatch{.optTitle = "After"});

    REQUIRE(res);
    REQUIRE(smartSource.size() == 1);
    CHECK(smartSource.trackIdAt(0) == trackId);
    REQUIRE(allTracksBatches.size() == 1);
    REQUIRE(sourceEditScript(allTracksBatches[0]).edits.size() == 1);
    auto const& update = std::get<delta::UpdateRange>(sourceEditScript(allTracksBatches[0]).edits[0]);
    CHECK(update.start == 0);
    CHECK(update.trackIds == std::vector{trackId});

    REQUIRE(smartBatches.size() == 1);
    REQUIRE(sourceEditScript(smartBatches[0]).edits.size() == 1);
    auto const& insert = std::get<delta::InsertRange>(sourceEditScript(smartBatches[0]).edits[0]);
    CHECK(insert.start == 0);
    CHECK(insert.trackIds == std::vector{trackId});
  }

  TEST_CASE("TrackSourceCache - invalid stored filter is empty and propagates through child sources")
  {
    auto libraryFixture = MusicLibraryFixture{};
    libraryFixture.addTrack("Present only in All Tracks");
    auto parentId = kInvalidListId;
    auto childId = kInvalidListId;

    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto parentBuilder = ListBuilder::makeEmpty().name("Invalid parent").filter("(");
      parentId = ao::test::requireValue(
        transaction.apply([&parentBuilder](LibraryWrite& write) { return write.lists().create(parentBuilder); }));
      auto childBuilder = ListBuilder::makeEmpty().name("Child").parentId(parentId);
      childId = ao::test::requireValue(
        transaction.apply([&childBuilder](LibraryWrite& write) { return write.lists().create(childBuilder); }));
      REQUIRE(transaction.commit());
    }

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const parentLease = ao::test::requireValue(cache.acquire(parentId));
    auto const childLease = ao::test::requireValue(cache.acquire(childId));
    auto const filteredChildLease =
      ao::test::requireValue(cache.acquire(SourceSpec{.baseListId = childId, .filterExpression = "$title ~ child"}));

    CHECK(parentLease->size() == 0);
    CHECK(childLease->size() == 0);
    CHECK(filteredChildLease->size() == 0);

    auto const optParentError = cache.sourceError(parentLease);
    REQUIRE(optParentError);
    CHECK(optParentError->code == Error::Code::FormatRejected);
    CHECK(optParentError->message.contains("List " + std::to_string(parentId.raw()) + " stored filter"));

    auto const optChildError = cache.sourceError(childLease);
    REQUIRE(optChildError);
    CHECK(optChildError->code == Error::Code::FormatRejected);
    CHECK(optChildError->message == optParentError->message);

    auto const optFilteredChildError = cache.sourceError(filteredChildLease);
    REQUIRE(optFilteredChildError);
    CHECK(optFilteredChildError->code == Error::Code::FormatRejected);
    CHECK(optFilteredChildError->message == optParentError->message);
  }

  TEST_CASE("TrackSourceCache - orderable track ids require a live source whose stored filter evaluates")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const firstId = libraryFixture.addTrack("First");
    auto const secondId = libraryFixture.addTrack("Second");
    auto validId = kInvalidListId;
    auto emptyId = kInvalidListId;
    auto invalidParentId = kInvalidListId;
    auto invalidChildId = kInvalidListId;

    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto validBuilder = ListBuilder::makeEmpty().name("Valid");
      validId = ao::test::requireValue(
        transaction.apply([&validBuilder](LibraryWrite& write) { return write.lists().create(validBuilder); }));
      auto emptyBuilder = ListBuilder::makeEmpty().name("Empty").filter("false");
      emptyId = ao::test::requireValue(
        transaction.apply([&emptyBuilder](LibraryWrite& write) { return write.lists().create(emptyBuilder); }));
      auto invalidParentBuilder = ListBuilder::makeEmpty().name("Invalid parent").filter("(");
      invalidParentId = ao::test::requireValue(transaction.apply(
        [&invalidParentBuilder](LibraryWrite& write) { return write.lists().create(invalidParentBuilder); }));
      auto invalidChildBuilder = ListBuilder::makeEmpty().name("Child").parentId(invalidParentId);
      invalidChildId = ao::test::requireValue(transaction.apply([&invalidChildBuilder](LibraryWrite& write)
                                                                { return write.lists().create(invalidChildBuilder); }));
      REQUIRE(transaction.commit());
    }

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();

    auto const validLease = ao::test::requireValue(cache.acquire(validId));
    CHECK(ao::test::requireValue(cache.orderableTrackIds(validLease)) == std::vector{firstId, secondId});

    // A valid filter that matches nothing is an empty membership, not a failure.
    auto const emptyLease = ao::test::requireValue(cache.acquire(emptyId));
    CHECK(ao::test::requireValue(cache.orderableTrackIds(emptyLease)).empty());

    // An unevaluable definition shows no members; forgetting hidden positions
    // against that empty membership would forget every saved position.
    for (auto const listId : std::array{invalidParentId, invalidChildId})
    {
      auto const lease = ao::test::requireValue(cache.acquire(listId));
      auto const optError = cache.sourceError(lease);
      REQUIRE(optError);
      auto const res = cache.orderableTrackIds(lease);
      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidState);
      CHECK(std::string_view{res.error().location.file_name()} == optError->location.file_name());
      CHECK(res.error().location.line() == optError->location.line());
      CHECK(res.error().message.contains("List " + std::to_string(invalidParentId.raw()) + " stored filter"));
    }

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    REQUIRE(commandsFixture.runTask(commandsFixture.commands().deleteListAsync(validId)));
    REQUIRE(validLease->state() == TrackSourceState::Invalidated);
    auto const deletedRes = cache.orderableTrackIds(validLease);
    REQUIRE_FALSE(deletedRes);
    CHECK(deletedRes.error().code == Error::Code::InvalidState);
  }

  TEST_CASE("TrackSourceCache - shutdown does not semantically invalidate a leased All Tracks source")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Pinned across cache shutdown");
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto optLease = std::optional<TrackSourceLease>{};
    auto batches = std::vector<TrackSourceDelta>{};
    auto subscription = async::Subscription{};

    {
      auto cache = TrackSourceCache{libraryFixture.library(), changes};
      cache.reloadAllTracks();
      optLease.emplace(ao::test::requireValue(cache.acquire(kAllTracksListId)));
      subscription =
        (*optLease)->subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

      REQUIRE((*optLease)->size() == 1);
      CHECK((*optLease)->trackIdAt(0) == trackId);
      CHECK((*optLease)->state() == TrackSourceState::Live);
    }

    REQUIRE(optLease);
    CHECK((*optLease)->state() == TrackSourceState::Live);
    REQUIRE((*optLease)->size() == 1);
    CHECK((*optLease)->trackIdAt(0) == trackId);
    CHECK(batches.empty());
    subscription.reset();
  }

  TEST_CASE("TrackSourceCache - a filtered saved-list lease survives cache shutdown")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const matchingId = libraryFixture.addTrack("Pinned");
    libraryFixture.addTrack("Other");
    auto listId = kInvalidListId;

    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto builder = ListBuilder::makeEmpty().name("Saved").filter("$title = \"Pinned\"");
      listId = ao::test::requireValue(
        transaction.apply([&builder](LibraryWrite& write) { return write.lists().create(builder); }));
      REQUIRE(transaction.commit());
    }

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto optLease = std::optional<TrackSourceLease>{};
    auto batches = std::vector<TrackSourceDelta>{};
    auto subscription = async::Subscription{};

    {
      auto cache = TrackSourceCache{libraryFixture.library(), changes};
      cache.reloadAllTracks();
      optLease.emplace(ao::test::requireValue(cache.acquire(listId)));
      REQUIRE_FALSE(cache.sourceError(*optLease));
      REQUIRE(sourceTrackIds(optLease->source()) == std::vector{matchingId});
      subscription = (*optLease)->subscribe([&](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });
    }

    CHECK((*optLease)->state() == TrackSourceState::Live);
    CHECK(sourceTrackIds(optLease->source()) == std::vector{matchingId});
    CHECK(batches.empty());
    subscription.reset();
  }

  TEST_CASE("TrackSourceCache - cached sources preserve mutation delivery, identity, and deletion invalidation")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = libraryFixture.addTrack("Inserted after acquisition");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Leased",
      .expression = "false",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto const* const identity = &lease.source();

    auto const reacquired = ao::test::requireValue(cache.acquire(listId));
    CHECK(&reacquired.source() == identity);

    auto batches = std::vector<TrackSourceDelta>{};
    auto const subscription =
      lease->subscribe([&](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    REQUIRE(commandsFixture.runTask(commands.updateListAsync(ListDraft{
      .listId = listId,
      .name = "Leased",
      .expression = "true",
    })));

    REQUIRE(lease->size() == 1);
    CHECK(lease->trackIdAt(0) == trackId);
    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceReset>(batches[0]));
    batches.clear();

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(listId)));

    CHECK(lease->state() == TrackSourceState::Invalidated);
    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(batches[0]));
    auto const missingRes = cache.acquire(listId);
    REQUIRE_FALSE(missingRes);
    CHECK(missingRes.error().code == Error::Code::NotFound);
  }

  TEST_CASE("TrackSourceCache - a List created after a deletion leaves the invalidated lease dead")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Original",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const oldLease = ao::test::requireValue(cache.acquire(listId));
    auto oldBatches = std::vector<TrackSourceDelta>{};
    auto const oldSubscription =
      oldLease->subscribe([&](TrackSourceDelta const& batch) noexcept { oldBatches.push_back(batch); });

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(listId)));
    REQUIRE(oldLease->state() == TrackSourceState::Invalidated);
    REQUIRE(oldBatches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(oldBatches[0]));

    auto const recreatedId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Recreated",
    })));
    // A deleted id is never allocated again, so nothing can revive the old lease.
    REQUIRE(recreatedId != listId);
    auto const newLease = ao::test::requireValue(cache.acquire(recreatedId));

    CHECK(newLease->state() == TrackSourceState::Live);
    CHECK(oldLease->state() == TrackSourceState::Invalidated);
    CHECK(oldBatches.size() == 1);
    CHECK_FALSE(cache.acquire(listId));
  }

  TEST_CASE("TrackSourceCache - rejected parent deletion leaves its cached dependency graph live")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const parentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Parent",
    })));
    auto const childId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .parentId = parentId,
      .name = "Child",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const parentLease = ao::test::requireValue(cache.acquire(parentId));
    auto const childLease = ao::test::requireValue(cache.acquire(childId));
    auto const parentAgain = ao::test::requireValue(cache.acquire(parentId));
    CHECK(&parentAgain.source() == &parentLease.source());

    auto parentBatches = std::vector<TrackSourceDelta>{};
    auto childBatches = std::vector<TrackSourceDelta>{};
    auto const parentSubscription =
      parentAgain->subscribe([&](TrackSourceDelta const& batch) noexcept { parentBatches.push_back(batch); });
    auto const childSubscription =
      childLease->subscribe([&](TrackSourceDelta const& batch) noexcept { childBatches.push_back(batch); });

    auto const rejectedRes = commandsFixture.runTask(commands.deleteListAsync(parentId));
    REQUIRE_FALSE(rejectedRes);
    CHECK(rejectedRes.error().code == Error::Code::Conflict);

    CHECK(parentAgain->state() == TrackSourceState::Live);
    CHECK(childLease->state() == TrackSourceState::Live);
    CHECK(parentBatches.empty());
    CHECK(childBatches.empty());

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(childId)));
    CHECK(parentAgain->state() == TrackSourceState::Live);
    CHECK(childLease->state() == TrackSourceState::Invalidated);
    CHECK(parentBatches.empty());
    REQUIRE(childBatches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(childBatches[0]));

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(parentId)));
    CHECK(parentAgain->state() == TrackSourceState::Invalidated);
    REQUIRE(parentBatches.size() == 1);
    CHECK(std::holds_alternative<SourceInvalidated>(parentBatches[0]));
  }

  TEST_CASE("TrackSourceCache - reparent rewires deletion propagation to the new parent")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const oldParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Old parent",
    })));
    auto const newParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "New parent",
    })));
    auto const childId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .parentId = oldParentId,
      .name = "Child",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const childLease = ao::test::requireValue(cache.acquire(childId));
    auto const* const childIdentity = &childLease.source();
    auto childBatches = std::vector<TrackSourceDelta>{};
    auto const childSubscription =
      childLease->subscribe([&](TrackSourceDelta const& batch) noexcept { childBatches.push_back(batch); });

    REQUIRE(commandsFixture.runTask(commands.updateListAsync(ListDraft{
      .parentId = newParentId,
      .listId = childId,
      .name = "Child",
    })));

    CHECK(&childLease.source() == childIdentity);
    CHECK(childLease->state() == TrackSourceState::Live);
    REQUIRE(childBatches.size() == 1);
    CHECK(std::holds_alternative<SourceReset>(childBatches[0]));

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(oldParentId)));
    CHECK(childLease->state() == TrackSourceState::Live);
    CHECK(childBatches.size() == 1);

    auto const rejectedRes = commandsFixture.runTask(commands.deleteListAsync(newParentId));
    REQUIRE_FALSE(rejectedRes);
    CHECK(rejectedRes.error().code == Error::Code::Conflict);
    CHECK(childLease->state() == TrackSourceState::Live);
    CHECK(childBatches.size() == 1);

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(childId)));
    CHECK(childLease->state() == TrackSourceState::Invalidated);
    REQUIRE(childBatches.size() == 2);
    CHECK(std::holds_alternative<SourceInvalidated>(childBatches[1]));
    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(newParentId)));
  }

  TEST_CASE("TrackSourceCache - definition rebind keeps identity and metadata-only updates emit nothing")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto draft = ListDraft{
      .name = "Before",
    };
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(draft)));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto const* const identity = &lease.source();
    auto batches = std::vector<TrackSourceDelta>{};
    auto const subscription =
      lease->subscribe([&](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    draft.listId = listId;
    draft.name = "Metadata only";
    REQUIRE(commandsFixture.runTask(commands.updateListAsync(draft)));
    CHECK(batches.empty());

    draft.expression = "true";
    REQUIRE(commandsFixture.runTask(commands.updateListAsync(draft)));

    CHECK(&lease.source() == identity);
    CHECK(lease->state() == TrackSourceState::Live);
    REQUIRE(batches.size() == 1);
    CHECK(std::holds_alternative<SourceReset>(batches[0]));
  }

  TEST_CASE("TrackSourceCache - refreshing a filtered List distinguishes stored ranks from visible order")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const second = libraryFixture.addTrack("Second");
    auto const hidden = libraryFixture.addTrack("Hidden");
    auto& storage = libraryFixture.library();
    auto const expression = std::string{R"($title != "Hidden")"};
    auto const listId = createRankedList(storage, "Ranked", {first, hidden, second}, expression);
    auto changes = makeStateOnlyLibraryChanges(storage);
    auto commandsFixture = LibraryCommandsFixture{storage, changes};
    auto& commands = commandsFixture.commands();
    auto cache = TrackSourceCache{storage, changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto const visible = sourceTrackIds(lease.source());
    REQUIRE(visible == std::vector{first, second});
    auto const binding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, visible));
    auto spy = TrackSourceBatchSpy{lease.source()};

    SECTION("a rename after a ranked move preserves the lease and publishes no further batch")
    {
      auto const move =
        ao::test::requireValue(commandsFixture.runTask(commands.moveListOrderAsync(binding, {second}, first)));
      REQUIRE(move.status == AuthoringStatus::Applied);
      REQUIRE(spy.batches.size() == 1);
      auto const expectedMove = delta::RegularTrackEditScript{
        .edits =
          {
            delta::RemoveRange{.start = 1, .trackIds = {second}},
            delta::InsertRange{.start = 0, .trackIds = {second}},
          },
      };
      CHECK(sourceEditScript(spy.batches.front()) == expectedMove);
      spy.clear();

      auto const rename = ao::test::requireValue(commandsFixture.runTask(commands.updateListAsync(ListDraft{
        .listId = listId,
        .name = "Renamed",
        .expression = expression,
      })));
      REQUIRE(rename.changed);
      auto const reacquired = ao::test::requireValue(cache.acquire(listId));
      CHECK(&reacquired.source() == &lease.source());
      CHECK(sourceTrackIds(reacquired.source()) == std::vector{second, first});
      CHECK(spy.batches.empty());
    }

    SECTION("an explicit reset clears hidden ranks even when visible order is unchanged")
    {
      auto const reset = ao::test::requireValue(commandsFixture.runTask(commands.resetListOrderAsync(binding)));
      REQUIRE(reset.status == AuthoringStatus::Applied);
      REQUIRE(spy.batches.size() == 1);
      CHECK(std::holds_alternative<SourceReset>(spy.batches.front()));
      CHECK(sourceTrackIds(lease.source()) == visible);

      REQUIRE(commandsFixture.updateMetadata(std::array{hidden}, MetadataPatch{.optTitle = "Now visible"}));
      CHECK(sourceTrackIds(lease.source()) == std::vector{first, second, hidden});
    }
  }

  TEST_CASE("TrackSourceCache - detailed List order moves publish exact batches and reset explicitly")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const second = libraryFixture.addTrack("Second");
    auto const third = libraryFixture.addTrack("Third");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Detailed",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      lease->subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    auto effectiveTrackIds = sourceTrackIds(lease.source());
    auto binding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, effectiveTrackIds));
    auto const moveRes = commandsFixture.runTask(commands.moveListOrderAsync(binding, {second}, first));
    REQUIRE(moveRes);
    REQUIRE(moveRes->status == AuthoringStatus::Applied);
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches[0]).edits.size() == 2);
    CHECK(std::holds_alternative<delta::RemoveRange>(sourceEditScript(batches[0]).edits[0]));
    CHECK(std::holds_alternative<delta::InsertRange>(sourceEditScript(batches[0]).edits[1]));
    CHECK(sourceTrackIds(lease.source()) == std::vector{second, first, third});

    effectiveTrackIds = sourceTrackIds(lease.source());
    binding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, effectiveTrackIds));
    auto const resetRes = commandsFixture.runTask(commands.resetListOrderAsync(binding));
    REQUIRE(resetRes);
    REQUIRE(resetRes->status == AuthoringStatus::Applied);
    REQUIRE(batches.size() == 2);
    CHECK(std::holds_alternative<SourceReset>(batches[1]));
    CHECK(sourceTrackIds(lease.source()) == std::vector{first, second, third});
  }

  TEST_CASE("TrackSourceCache - reentrant metadata mutation is rejected during detailed publication")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const inserted = libraryFixture.addTrack("Inserted");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Before",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto const* const identity = &lease.source();
    auto batches = std::vector<TrackSourceDelta>{};
    bool handledMove = false;
    auto nestedError = Error::Code::Generic;
    auto optNestedTask = std::optional<async::Task<Result<UpdateListReply>>>{};
    [[maybe_unused]] auto const subscription = lease->subscribe(
      [&](TrackSourceDelta const& batch) noexcept
      {
        batches.push_back(batch);

        if (handledMove)
        {
          return;
        }

        handledMove = true;
        optNestedTask.emplace(commandsFixture.commands().updateListAsync(ListDraft{
          .listId = listId,
          .name = "Renamed while publishing",
        }));
      });

    auto const effectiveTrackIds = sourceTrackIds(lease.source());
    auto const binding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, effectiveTrackIds));
    auto const res = commandsFixture.runTask(commands.moveListOrderAsync(binding, {inserted}, first));

    REQUIRE(res);
    REQUIRE(res->status == AuthoringStatus::Applied);
    REQUIRE(optNestedTask);
    auto const nestedRes = commandsFixture.runTask(std::move(*optNestedTask));

    if (!nestedRes)
    {
      nestedError = nestedRes.error().code;
    }

    CHECK(nestedError == Error::Code::InvalidState);
    CHECK(&lease.source() == identity);
    CHECK(lease->state() == TrackSourceState::Live);
    CHECK(sourceTrackIds(lease.source()) == std::vector{inserted, first});
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches.front()).edits.size() == 2);
    CHECK(std::holds_alternative<delta::RemoveRange>(sourceEditScript(batches.front()).edits[0]));
    CHECK(std::holds_alternative<delta::InsertRange>(sourceEditScript(batches.front()).edits[1]));

    auto const transaction = libraryFixture.library().readTransaction();
    auto const optView = libraryFixture.library().lists().reader(transaction).get(listId);
    REQUIRE(optView);
    CHECK(optView->name() == "Before");
  }

  TEST_CASE("TrackSourceCache - reentrant reparent is rejected during detailed publication")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const inserted = libraryFixture.addTrack("Inserted");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const oldParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Old parent",
    })));
    auto const newParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "New parent",
    })));
    auto const childId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .parentId = oldParentId,
      .name = "Child",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto childLease = ao::test::requireValue(cache.acquire(childId));
    auto const* const identity = &childLease.source();
    auto batches = std::vector<TrackSourceDelta>{};
    auto trailingBatches = std::vector<TrackSourceDelta>{};
    auto snapshotAfterNestedUpdate = std::vector<TrackId>{};
    bool handledMove = false;
    auto nestedError = Error::Code::Generic;
    auto optNestedTask = std::optional<async::Task<Result<UpdateListReply>>>{};
    [[maybe_unused]] auto const subscription = childLease->subscribe(
      [&](TrackSourceDelta const& batch) noexcept
      {
        batches.push_back(batch);

        if (handledMove)
        {
          return;
        }

        handledMove = true;
        optNestedTask.emplace(commandsFixture.commands().updateListAsync(ListDraft{
          .parentId = newParentId,
          .listId = childId,
          .name = "Child",
        }));

        snapshotAfterNestedUpdate = sourceTrackIds(childLease.source());
      });
    [[maybe_unused]] auto const trailingSubscription =
      childLease->subscribe([&](TrackSourceDelta const& batch) noexcept { trailingBatches.push_back(batch); });

    auto const effectiveTrackIds = sourceTrackIds(childLease.source());
    auto const binding = ao::test::requireValue(commandsFixture.library().bindListOrder(childId, effectiveTrackIds));
    auto const res = commandsFixture.runTask(commands.moveListOrderAsync(binding, {inserted}, first));

    REQUIRE(res);
    REQUIRE(res->status == AuthoringStatus::Applied);
    REQUIRE(optNestedTask);
    auto const nestedRes = commandsFixture.runTask(std::move(*optNestedTask));

    if (!nestedRes)
    {
      nestedError = nestedRes.error().code;
    }

    CHECK(nestedError == Error::Code::InvalidState);
    CHECK(snapshotAfterNestedUpdate == std::vector{inserted, first});
    CHECK(&childLease.source() == identity);
    CHECK(childLease->state() == TrackSourceState::Live);
    CHECK(sourceTrackIds(childLease.source()) == std::vector{inserted, first});
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches[0]).edits.size() == 2);
    CHECK(std::holds_alternative<delta::RemoveRange>(sourceEditScript(batches[0]).edits[0]));
    CHECK(std::holds_alternative<delta::InsertRange>(sourceEditScript(batches[0]).edits[1]));
    REQUIRE(trailingBatches.size() == 1);
    REQUIRE_FALSE(sourceEditScript(trailingBatches[0]).edits.empty());
    CHECK(std::holds_alternative<delta::RemoveRange>(sourceEditScript(trailingBatches[0]).edits.front()));

    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView = libraryFixture.library().lists().reader(transaction).get(childId);
      REQUIRE(optView);
      CHECK(optView->parentId() == oldParentId);
    }

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(newParentId)));
    CHECK(childLease->state() == TrackSourceState::Live);
    CHECK(batches.size() == 1);

    auto const parentDeleteRes = commandsFixture.runTask(commands.deleteListAsync(oldParentId));
    REQUIRE_FALSE(parentDeleteRes);
    CHECK(parentDeleteRes.error().code == Error::Code::Conflict);

    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(childId)));
    CHECK(childLease->state() == TrackSourceState::Invalidated);
    REQUIRE(batches.size() == 2);
    CHECK(std::holds_alternative<SourceInvalidated>(batches[1]));
    REQUIRE(commandsFixture.runTask(commands.deleteListAsync(oldParentId)));
  }

  TEST_CASE("TrackSourceCache - mutations reentered from a delta observer are rejected")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const second = libraryFixture.addTrack("Second");
    auto const third = libraryFixture.addTrack("Third");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const oldParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Old parent",
    })));
    auto const intermediateParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Intermediate parent",
    })));
    auto const finalParentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Final parent",
    })));
    auto const childId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .parentId = oldParentId,
      .name = "Child",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const childLease = ao::test::requireValue(cache.acquire(childId));
    auto const* const identity = &childLease.source();
    auto batches = std::vector<TrackSourceDelta>{};
    bool callbackInvoked = false;
    auto intermediateReparentError = Error::Code::Generic;
    auto finalReparentError = Error::Code::Generic;
    auto optNestedMoveTask = std::optional<async::Task<Result<AuthoringResult<MoveListOrderReply>>>>{};
    auto optIntermediateTask = std::optional<async::Task<Result<UpdateListReply>>>{};
    auto optFinalTask = std::optional<async::Task<Result<UpdateListReply>>>{};
    auto const initialTrackIds = sourceTrackIds(childLease.source());
    auto const outerBinding = ao::test::requireValue(commandsFixture.library().bindListOrder(childId, initialTrackIds));
    auto nestedBinding = outerBinding;
    [[maybe_unused]] auto const subscription = childLease->subscribe(
      [&](TrackSourceDelta const& batch) noexcept
      {
        batches.push_back(batch);

        if (callbackInvoked)
        {
          return;
        }

        callbackInvoked = true;
        optNestedMoveTask.emplace(
          commandsFixture.commands().moveListOrderAsync(nestedBinding, std::vector{third}, first));
        optIntermediateTask.emplace(commandsFixture.commands().updateListAsync(ListDraft{
          .parentId = intermediateParentId,
          .listId = childId,
          .name = "Child",
        }));
        optFinalTask.emplace(commandsFixture.commands().updateListAsync(ListDraft{
          .parentId = finalParentId,
          .listId = childId,
          .name = "Child",
        }));
      });

    auto const outerMoveRes = commandsFixture.runTask(commands.moveListOrderAsync(outerBinding, {second}, first));
    REQUIRE(outerMoveRes);
    REQUIRE(outerMoveRes->status == AuthoringStatus::Applied);
    REQUIRE(optNestedMoveTask);
    REQUIRE(optIntermediateTask);
    REQUIRE(optFinalTask);

    auto const nestedMoveRes = commandsFixture.runTask(std::move(*optNestedMoveTask));

    REQUIRE(nestedMoveRes);
    CHECK(nestedMoveRes->status == AuthoringStatus::Unavailable);

    auto const intermediateRes = commandsFixture.runTask(std::move(*optIntermediateTask));

    if (!intermediateRes)
    {
      intermediateReparentError = intermediateRes.error().code;
    }

    auto const finalRes = commandsFixture.runTask(std::move(*optFinalTask));

    if (!finalRes)
    {
      finalReparentError = finalRes.error().code;
    }

    CHECK(intermediateReparentError == Error::Code::InvalidState);
    CHECK(finalReparentError == Error::Code::InvalidState);
    CHECK(&childLease.source() == identity);
    CHECK(childLease->state() == TrackSourceState::Live);
    CHECK(sourceTrackIds(childLease.source()) == std::vector{second, first, third});
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches[0]).edits.size() == 2);
    CHECK(std::holds_alternative<delta::RemoveRange>(sourceEditScript(batches[0]).edits[0]));
    CHECK(std::holds_alternative<delta::InsertRange>(sourceEditScript(batches[0]).edits[1]));

    {
      auto const transaction = libraryFixture.library().readTransaction();
      auto const optView = libraryFixture.library().lists().reader(transaction).get(childId);
      REQUIRE(optView);
      CHECK(optView->parentId() == oldParentId);
    }

    // Rejecting the reentrant attempts is not a fault: authoring stays open.
    CHECK(commandsFixture.runTask(commands.deleteListAsync(finalParentId)));
  }

  TEST_CASE("TrackSourceCache - hidden rank re-enters at its stored position")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const visible = libraryFixture.addTrack("Visible");
    auto const hidden = libraryFixture.addTrack("Parent hidden");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const membershipTag = std::array{std::string{"parentmember"}};
    REQUIRE(commandsFixture.editTags(std::array{visible, hidden}, membershipTag, {}));
    auto const parentId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Parent",
      .expression = "#parentmember",
    })));
    auto const childId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .parentId = parentId,
      .name = "Child",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const childLease = ao::test::requireValue(cache.acquire(childId));
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      childLease->subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    auto effectiveTrackIds = sourceTrackIds(childLease.source());
    auto binding = ao::test::requireValue(commandsFixture.library().bindListOrder(childId, effectiveTrackIds));
    auto firstMoveRes = commandsFixture.runTask(commands.moveListOrderAsync(binding, {hidden}, visible));
    REQUIRE(firstMoveRes);
    REQUIRE(firstMoveRes->status == AuthoringStatus::Applied);

    effectiveTrackIds = sourceTrackIds(childLease.source());
    binding = ao::test::requireValue(commandsFixture.library().bindListOrder(childId, effectiveTrackIds));
    auto secondMoveRes = commandsFixture.runTask(commands.moveListOrderAsync(binding, {visible}, hidden));
    REQUIRE(secondMoveRes);
    REQUIRE(secondMoveRes->status == AuthoringStatus::Applied);
    CHECK(sourceTrackIds(childLease.source()) == std::vector{visible, hidden});

    REQUIRE(commandsFixture.editTags(std::array{hidden}, {}, membershipTag));
    CHECK(sourceTrackIds(childLease.source()) == std::vector{visible});
    batches.clear();

    REQUIRE(commandsFixture.editTags(std::array{hidden}, membershipTag, {}));

    auto const expected = std::vector{visible, hidden};
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches.front()).edits.size() == 1);
    auto const& insertion = std::get<delta::InsertRange>(sourceEditScript(batches.front()).edits.front());
    CHECK(insertion.start == 1);
    CHECK(insertion.trackIds == std::vector{hidden});
    CHECK(sourceTrackIds(childLease.source()) == expected);
  }

  TEST_CASE("TrackSourceCache - track deletion does not duplicate order removal via parent")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const deleted = libraryFixture.addTrack("Deleted");
    auto const third = libraryFixture.addTrack("Third");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Delete target",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      lease->subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    auto effectiveTrackIds = sourceTrackIds(lease.source());
    auto const binding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, effectiveTrackIds));
    auto moveRes = commandsFixture.runTask(commands.moveListOrderAsync(binding, {deleted}, first));
    REQUIRE(moveRes);
    REQUIRE(moveRes->status == AuthoringStatus::Applied);
    batches.clear();

    auto const res = commandsFixture.runTask(commands.deleteTrackAsync(deleted));

    REQUIRE(res);
    auto const expected = std::vector{first, third};
    REQUIRE(batches.size() == 1);
    REQUIRE(sourceEditScript(batches.front()).edits.size() == 1);
    auto const& removal = std::get<delta::RemoveRange>(sourceEditScript(batches.front()).edits.front());
    CHECK(removal.start == 0);
    CHECK(removal.trackIds == std::vector{deleted});
    CHECK(sourceTrackIds(lease.source()) == expected);

    auto const nextBinding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, expected));
    auto const nextMove =
      ao::test::requireValue(commandsFixture.runTask(commands.moveListOrderAsync(nextBinding, {third}, first)));
    REQUIRE(nextMove.status == AuthoringStatus::Applied);
    CHECK(sourceTrackIds(lease.source()) == std::vector{third, first});
  }

  TEST_CASE("TrackSourceCache - first acquisition from All Tracks sees the deletion of the only saved rank")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const deleted = libraryFixture.addTrack("Deleted");
    auto& storage = libraryFixture.library();
    auto const listId = createRankedList(storage, "Ranked", {deleted});
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto commandsFixture = LibraryCommandsFixture{storage, changes, executor};
    auto cache = TrackSourceCache{storage, changes};
    cache.reloadAllTracks();
    auto const allTracks = ao::test::requireValue(cache.acquire(kAllTracksListId));
    auto optLease = std::optional<TrackSourceLease>{};
    auto optSpy = std::optional<TrackSourceBatchSpy>{};
    std::size_t sizeAtAcquisition = 0;
    auto const subscription = allTracks->subscribe(
      [&](TrackSourceDelta const&)
      {
        if (auto leaseRes = cache.acquire(listId); leaseRes)
        {
          sizeAtAcquisition = (*leaseRes)->size();
          optLease = std::move(*leaseRes);
          optSpy.emplace(optLease->source());
        }
      });

    REQUIRE(commandsFixture.runTask(commandsFixture.commands().deleteTrackAsync(deleted)));

    REQUIRE(optLease);
    CHECK(sizeAtAcquisition == 0);
    CHECK((*optLease)->state() == TrackSourceState::Live);
    CHECK((*optLease)->size() == 0);
    REQUIRE(optSpy);
    CHECK(optSpy->batches.empty());
    auto const reacquired = ao::test::requireValue(cache.acquire(listId));
    CHECK(&reacquired.source() == &optLease->source());
  }

  TEST_CASE(
    "TrackSourceCache - first acquisition between commit and publication skips rank edits only for the new List",
    "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const deleted = libraryFixture.addTrack("Deleted");
    auto const last = libraryFixture.addTrack("Last");
    auto& storage = libraryFixture.library();
    auto const coldId = createRankedList(storage, "Cold", {deleted, last});
    auto const warmId = createRankedList(storage, "Warm", {deleted, last});
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, storage);
    auto commandsFixture = LibraryCommandsFixture{storage, changes, executor};
    auto& commands = commandsFixture.commands();
    auto cache = TrackSourceCache{storage, changes};
    cache.reloadAllTracks();
    auto const allTracks = ao::test::requireValue(cache.acquire(kAllTracksListId));
    auto const warmLease = ao::test::requireValue(cache.acquire(warmId));
    REQUIRE(sourceTrackIds(warmLease.source()) == std::vector{deleted, last, first});
    auto warmSpy = TrackSourceBatchSpy{warmLease.source()};
    auto const completedPtr = std::make_shared<std::atomic_bool>(false);
    auto deletion =
      commandsFixture.runtime().spawn(flagCompletionAsync(completedPtr, commands.deleteTrackAsync(deleted)));
    REQUIRE(executor.tryWaitUntilQueued());
    auto const committed = storage.libraryRevision(storage.readTransaction());
    REQUIRE(committed == changes.appliedRevision() + 1);
    REQUIRE(allTracks->indexOf(deleted));

    auto const coldLease = ao::test::requireValue(cache.acquire(coldId));
    auto const expected = std::vector{last, first};
    CHECK(sourceTrackIds(coldLease.source()) == expected);
    auto coldSpy = TrackSourceBatchSpy{coldLease.source()};
    REQUIRE(executor.tryDrainUntil([&] { return completedPtr->load(); }));
    REQUIRE(deletion.get());

    CHECK(changes.appliedRevision() == committed);
    CHECK(coldLease->state() == TrackSourceState::Live);
    CHECK(sourceTrackIds(coldLease.source()) == expected);
    CHECK(coldSpy.batches.empty());
    CHECK(sourceTrackIds(warmLease.source()) == expected);
    REQUIRE(warmSpy.batches.size() == 1);
    CHECK(sourceEditScript(warmSpy.batches.front()) ==
          delta::RegularTrackEditScript{.edits = {delta::RemoveRange{.start = 0, .trackIds = {deleted}}}});

    warmSpy.clear();

    // Moving the unranked first track instead would only insert a rank, masking a missed removal.
    for (auto const listId : {warmId, coldId})
    {
      auto const binding = ao::test::requireValue(commandsFixture.library().bindListOrder(listId, expected));
      auto const move =
        ao::test::requireValue(commandsFixture.runTask(commands.moveListOrderAsync(binding, {last}, std::nullopt)));
      REQUIRE(move.status == AuthoringStatus::Applied);
    }

    CHECK(sourceTrackIds(warmLease.source()) == std::vector{first, last});
    CHECK(sourceTrackIds(coldLease.source()) == std::vector{first, last});

    for (auto const* spy : {&warmSpy, &coldSpy})
    {
      REQUIRE(spy->batches.size() == 1);
      CHECK(std::holds_alternative<delta::RegularTrackEditScript>(spy->batches.front()));
    }
  }

  TEST_CASE("TrackSourceCache - explicit List removal publishes one final visible removal")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const first = libraryFixture.addTrack("First");
    auto const removed = libraryFixture.addTrack("Removed");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto& commands = commandsFixture.commands();
    auto const membershipTag = std::array{std::string{"roadtrip"}};
    REQUIRE(commandsFixture.editTags(std::array{first, removed}, membershipTag, {}));
    auto const listId = ao::test::requireValue(commandsFixture.runTask(commands.createListAsync(ListDraft{
      .name = "Road Trip",
      .expression = "#roadtrip",
    })));
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    auto batches = std::vector<TrackSourceDelta>{};
    [[maybe_unused]] auto const subscription =
      lease->subscribe([&batches](TrackSourceDelta const& batch) noexcept { batches.push_back(batch); });

    auto effectiveTrackIds = sourceTrackIds(lease.source());
    auto const orderBinding =
      ao::test::requireValue(commandsFixture.library().bindListOrder(listId, effectiveTrackIds));
    auto const moveRes = commandsFixture.runTask(commands.moveListOrderAsync(orderBinding, {removed}, first));
    REQUIRE(moveRes);
    REQUIRE(moveRes->status == AuthoringStatus::Applied);
    CHECK(sourceTrackIds(lease.source()) == std::vector{removed, first});
    batches.clear();

    auto const targets = ao::test::requireValue(commandsFixture.library().bindTrackTargets(std::array{removed}));
    auto const res = commandsFixture.runTask(commands.removeTracksFromListAsync(listId, targets));

    REQUIRE(res);
    REQUIRE(res->status == AuthoringStatus::Applied);
    REQUIRE(res->reply.forgottenPositionTrackIds == std::vector{removed});
    REQUIRE(batches.size() == 1);
    auto const& script = sourceEditScript(batches.front());
    REQUIRE(script.edits.size() == 1);
    auto const& removal = std::get<delta::RemoveRange>(script.edits.front());
    CHECK(removal.start == 0);
    CHECK(removal.trackIds == std::vector{removed});
    CHECK(sourceTrackIds(lease.source()) == std::vector{first});
  }

  TEST_CASE("TrackSourceCache - identical source specs share one ad-hoc source")
  {
    auto libraryFixture = MusicLibraryFixture{};
    libraryFixture.addTrack("First");
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();
    auto const spec = SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "true"};

    auto const first = ao::test::requireValue(cache.acquire(spec));
    auto const second = ao::test::requireValue(cache.acquire(spec));
    auto const different =
      ao::test::requireValue(cache.acquire(SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "false"}));

    CHECK(&first.source() == &second.source());
    CHECK(&first.source() != &different.source());
  }

  TEST_CASE("TrackSourceCache - an invalid ad-hoc source reports its error without affecting a valid spec")
  {
    auto libraryFixture = MusicLibraryFixture{};
    libraryFixture.addTrack("First");
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();

    {
      auto const invalid =
        ao::test::requireValue(cache.acquire(SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "("}));
      auto const optError = cache.sourceError(invalid);
      REQUIRE(optError);
      CHECK(optError->code == Error::Code::FormatRejected);
      CHECK(invalid->size() == 0);
    }

    auto const valid =
      ao::test::requireValue(cache.acquire(SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "true"}));
    CHECK_FALSE(cache.sourceError(valid));
    CHECK(valid->size() == 1);
  }

  TEST_CASE("TrackSourceCache - acquiring a new ad-hoc source prunes expired unrelated specs")
  {
    auto libraryFixture = MusicLibraryFixture{};
    libraryFixture.addTrack("First");
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();

    {
      [[maybe_unused]] auto const expired = ao::test::requireValue(
        cache.acquire(SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "$year = 1999"}));
    }

    auto const before = ::ao::rt::detail::RuntimeOperationProbe::counts(cache);
    auto const live = ao::test::requireValue(
      cache.acquire(SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "$year >= 2000"}));
    auto const sameLive = ao::test::requireValue(
      cache.acquire(SourceSpec{.baseListId = kAllTracksListId, .filterExpression = "$year >= 2000"}));

    CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(cache).expiredAdHocSourcesPruned ==
          before.expiredAdHocSourcesPruned + 1);
    CHECK(&live.source() == &sameLive.source());
  }

  TEST_CASE("TrackSourceCache - a list stored at the root derives from All Tracks")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const kept = libraryFixture.addTrack("Keep");
    libraryFixture.addTrack("Drop");
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const listId =
      ao::test::requireValue(commandsFixture.runTask(commandsFixture.commands().createListAsync(ListDraft{
        .parentId = kInvalidListId,
        .name = "Root smart list",
        .expression = "$title = \"Keep\"",
      })));

    auto cache = TrackSourceCache{libraryFixture.library(), changes};
    cache.reloadAllTracks();

    // A root list stores parentId kInvalidListId, which acquire() rejects on its
    // own. The cache must resolve it to the All Tracks root before recursing.
    auto const lease = ao::test::requireValue(cache.acquire(listId));
    CHECK(lease->state() == TrackSourceState::Live);
    CHECK(sourceTrackIds(lease.source()) == std::vector{kept});
  }

  namespace
  {
    // Adds the tracks indexed [firstIndex, firstIndex + count) and returns their
    // IDs in index order. Every third track shares an artist, and every
    // fiftieth carries a non-ASCII title, spread across every scan chunk so
    // each worker exercises both the ASCII and ICU caseless-folding paths.
    std::vector<TrackId> addPartitionedScanTracks(library::MusicLibrary& library,
                                                  std::int32_t const firstIndex,
                                                  std::int32_t const count)
    {
      auto trackIds = std::vector<TrackId>{};
      auto transaction = library::test::writeTransaction(library);
      auto const populateRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          for (std::int32_t index = firstIndex; index < firstIndex + count; ++index)
          {
            auto const title =
              index % 50 == 0 ? std::format("Track {:03} 无双 ARTIST", index) : std::format("Track {:03}", index);
            auto const spec = library::test::TrackSpec{
              .title = title,
              .artist = index % 3 == 0 ? "Shared Artist" : std::format("Artist {}", index % 7),
              .uri = std::format("partitioned-scan-{:03}.flac", index),
            };
            trackIds.push_back(library::test::addTrack(library, write, spec));
          }

          return {};
        });
      REQUIRE(populateRes);
      REQUIRE(transaction.commit());
      return trackIds;
    }
  } // namespace

  TEST_CASE("TrackSourceCache - partitioned membership scan matches the serial scan", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    std::ignore = addPartitionedScanTracks(libraryFixture.library(), 0, 300);

    // Each cache binds its own LibraryChanges replica, so give each its own.
    auto const serialChanges = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto const parallelChanges = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto serialCache = TrackSourceCache{libraryFixture.library(), serialChanges};
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto parallelCache =
      TrackSourceCache{libraryFixture.library(), parallelChanges, scanRuntime.chunkRunnerWithThreadBudget(4)};
    serialCache.reloadAllTracks();
    parallelCache.reloadAllTracks();

    auto const expressions = std::array<std::string, 6>{
      R"($title ~ "track")",
      R"($title ~ "artist")",
      R"($artist ~ "shared artist")",
      R"($title ~ "无双" or $artist ~ "artist")",
      R"($title ~ "track 01" and $artist ~ "artist 2")",
      "true",
    };

    for (auto const& expression : expressions)
    {
      auto const spec = SourceSpec{.baseListId = kAllTracksListId, .filterExpression = expression};
      auto const serialLease = ao::test::requireValue(serialCache.acquire(spec));
      auto const parallelLease = ao::test::requireValue(parallelCache.acquire(spec));
      REQUIRE(serialLease->state() == TrackSourceState::Live);
      REQUIRE(parallelLease->state() == TrackSourceState::Live);
      auto const serialIds = sourceTrackIds(serialLease.source());
      auto const parallelIds = sourceTrackIds(parallelLease.source());
      CHECK_FALSE(serialIds.empty());
      CHECK(serialIds == parallelIds);
    }

    CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(serialCache).partitionedMembershipScans == 0);
    CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(parallelCache).partitionedMembershipScans ==
          expressions.size());

    // A broken expression must surface the same error through both paths.
    auto const broken = SourceSpec{.baseListId = kAllTracksListId, .filterExpression = R"($title ~)"};
    auto const serialLease = ao::test::requireValue(serialCache.acquire(broken));
    auto const parallelLease = ao::test::requireValue(parallelCache.acquire(broken));
    auto const optSerialError = serialCache.sourceError(serialLease);
    auto const optParallelError = parallelCache.sourceError(parallelLease);
    REQUIRE(optSerialError);
    REQUIRE(optParallelError);
    CHECK(optSerialError->code == optParallelError->code);
    CHECK(optSerialError->message == optParallelError->message);
  }

  TEST_CASE("TrackSourceCache - one partitioned rescan rebuilds every filter sharing an upstream", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const initialIds = addPartitionedScanTracks(libraryFixture.library(), 0, 300);

    auto const serialChanges = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto const parallelChanges = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto serialCache = TrackSourceCache{libraryFixture.library(), serialChanges};
    auto scanRuntime = async::Runtime{stateOnlyLibraryExecutor(), 4};
    auto parallelCache =
      TrackSourceCache{libraryFixture.library(), parallelChanges, scanRuntime.chunkRunnerWithThreadBudget(4)};
    serialCache.reloadAllTracks();
    parallelCache.reloadAllTracks();

    // Every filter over All Tracks shares one upstream, so its leases stay
    // alive together. The broken filter sits between live ones: the shared
    // scan must route each live filter's matches back to its own list.
    auto const expressions = std::array<std::string, 4>{
      R"($artist ~ "shared artist")",
      R"($title ~)",
      R"($title ~ "无双")",
      "true",
    };
    auto serialLeases = std::vector<TrackSourceLease>{};
    auto parallelLeases = std::vector<TrackSourceLease>{};

    for (auto const& expression : expressions)
    {
      auto const spec = SourceSpec{.baseListId = kAllTracksListId, .filterExpression = expression};
      serialLeases.push_back(ao::test::requireValue(serialCache.acquire(spec)));
      parallelLeases.push_back(ao::test::requireValue(parallelCache.acquire(spec)));
    }

    REQUIRE(parallelCache.sourceError(parallelLeases[1]));

    // Change the library behind both caches, so only the shared rescan, not the
    // scans at acquisition, can produce the expected memberships.
    {
      auto transaction = library::test::writeTransaction(libraryFixture.library());
      auto const removeRes = transaction.apply(
        [&](library::LibraryWrite& write) -> Result<>
        {
          for (std::size_t index = 0; index < initialIds.size(); index += 6)
          {
            auto const removedRes = write.tracks().remove(initialIds[index]);
            REQUIRE(removedRes);
            REQUIRE(*removedRes);
          }

          return {};
        });
      REQUIRE(removeRes);
      REQUIRE(transaction.commit());
    }

    auto const addedIds = addPartitionedScanTracks(libraryFixture.library(), 300, 30);
    auto const scansBefore = ::ao::rt::detail::RuntimeOperationProbe::counts(parallelCache).partitionedMembershipScans;
    serialCache.reloadAllTracks();
    parallelCache.reloadAllTracks();

    CHECK(::ao::rt::detail::RuntimeOperationProbe::counts(parallelCache).partitionedMembershipScans == scansBefore + 1);

    auto const expectedIds = [&](auto const matches)
    {
      auto ids = std::vector<TrackId>{};

      for (std::int32_t index = 0; index < 330; ++index)
      {
        if ((index >= 300 || index % 6 != 0) && matches(index))
        {
          ids.push_back(index < 300 ? initialIds[static_cast<std::size_t>(index)]
                                    : addedIds[static_cast<std::size_t>(index - 300)]);
        }
      }

      // Filters keep the All Tracks order, which ascends by track ID.
      std::ranges::sort(ids);
      return ids;
    };

    auto const sharedArtistIds = expectedIds([](std::int32_t const index) { return index % 3 == 0; });
    auto const nonAsciiTitleIds = expectedIds([](std::int32_t const index) { return index % 50 == 0; });
    auto const allIds = expectedIds([](std::int32_t) { return true; });
    REQUIRE(nonAsciiTitleIds.size() == 5);

    CHECK(sourceTrackIds(parallelLeases[0].source()) == sharedArtistIds);
    CHECK(sourceTrackIds(parallelLeases[2].source()) == nonAsciiTitleIds);
    CHECK(sourceTrackIds(parallelLeases[3].source()) == allIds);
    CHECK(parallelCache.sourceError(parallelLeases[1]));

    for (std::size_t index = 0; index < expressions.size(); ++index)
    {
      CHECK(sourceTrackIds(parallelLeases[index].source()) == sourceTrackIds(serialLeases[index].source()));
    }
  }
} // namespace ao::rt::test
