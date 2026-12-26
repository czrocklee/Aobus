// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/LoopExecutor.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/TrackBuilder.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    struct ListMembershipFixture final
    {
      TrackId addTrack(std::string_view const title) { return storage.addTrack(title); }

      ListId seedList(std::string_view const name,
                      std::string_view const expression,
                      ListId const parentId = kInvalidListId,
                      std::span<TrackId const> const order = {},
                      std::string_view const description = {})
      {
        auto transaction = library::test::writeTransaction(storage.library());
        auto builder = library::ListBuilder::makeEmpty();
        builder.name(name).filter(expression).parentId(parentId).description(description);

        for (auto const trackId : order)
        {
          builder.orderTrackIds().add(trackId);
        }

        auto res =
          transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); });
        REQUIRE(res);
        REQUIRE(transaction.commit());
        return *res;
      }

      Library const& library()
      {
        ensureRuntime();
        return writerFixturePtr->library();
      }

      LibraryCommands& commands()
      {
        ensureRuntime();
        return writerFixturePtr->commands();
      }

      template<typename T>
      T run(async::Task<T> task)
      {
        ensureRuntime();
        return writerFixturePtr->runTask(std::move(task));
      }

      BoundTrackTargets bind(std::span<TrackId const> const trackIds)
      {
        return ao::test::requireValue(library().bindTrackTargets(trackIds));
      }

      void editTags(std::span<TrackId const> const trackIds,
                    std::span<std::string const> const tagsToAdd,
                    std::span<std::string const> const tagsToRemove)
      {
        ensureRuntime();
        REQUIRE(writerFixturePtr->editTags(trackIds, tagsToAdd, tagsToRemove));
      }

      bool hasTag(TrackId const trackId, std::string_view const tag) const
      {
        auto const transaction = storage.library().readTransaction();
        auto const optView =
          storage.library().tracks().reader(transaction).get(trackId, library::TrackStore::Reader::LoadMode::Hot);
        REQUIRE(optView);
        auto const builder =
          ao::test::requireValue(library::TrackBuilder::fromCommittedHotView(*optView, storage.library().dictionary()));
        return std::ranges::contains(builder.tags().names(), tag);
      }

      std::vector<TrackId> storedOrder(ListId const listId) const
      {
        auto const transaction = storage.library().readTransaction();
        auto const optView = storage.library().lists().reader(transaction).get(listId);
        REQUIRE(optView);
        return {optView->orderTrackIds().begin(), optView->orderTrackIds().end()};
      }

      bool hasList(ListId const listId) const
      {
        auto const transaction = storage.library().readTransaction();
        return storage.library().lists().reader(transaction).get(listId).has_value();
      }

      std::uint64_t revision() const
      {
        auto const transaction = storage.library().readTransaction();
        return storage.library().libraryRevision(transaction);
      }

      void clearEvents() { events.clear(); }

      MusicLibraryFixture storage;
      async::LoopExecutor executor;
      std::unique_ptr<LibraryChanges> changesPtr;
      std::unique_ptr<LibraryCommandsFixture> writerFixturePtr;
      std::vector<LibraryChangeSet> events;
      async::Subscription changeSubscription;

    private:
      void ensureRuntime()
      {
        if (writerFixturePtr)
        {
          return;
        }

        auto const transaction = storage.library().readTransaction();
        changesPtr =
          std::make_unique<LibraryChanges>(executor, storage.library().libraryRevision(transaction), "test-library");
        writerFixturePtr = std::make_unique<LibraryCommandsFixture>(storage.library(), *changesPtr, executor);
        changeSubscription =
          changesPtr->onChanged([this](LibraryChangeSet const& event) noexcept { events.push_back(event); });
      }
    };
  } // namespace

  TEST_CASE("LibraryCommands List membership - Add writes the visible tag without materializing order")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Road Song");
    auto const listId = fixture.seedList("Road Trip", R"(#"road-trip")");
    auto const targets = fixture.bind(std::array{trackId});
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().addTracksToListAsync(listId, targets));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.listId == listId);
    CHECK(res->reply.listName == "Road Trip");
    CHECK(res->reply.tag == "road-trip");
    REQUIRE(res->reply.tagEdit.changes.size() == 1);
    CHECK(fixture.hasTag(trackId, "road-trip"));
    CHECK(fixture.storedOrder(listId).empty());
    REQUIRE(fixture.events.size() == 1);
    CHECK(fixture.events.front().tracksMutated == std::vector{trackId});
    CHECK(fixture.events.front().listsUpserted.empty());
    CHECK(fixture.events.front().listOrderChanges.empty());
  }

  TEST_CASE("LibraryCommands List membership - Add is idempotent")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Road Song");
    auto const listId = fixture.seedList("Road Trip", R"(#"road-trip")");
    auto const targets = fixture.bind(std::array{trackId});
    auto firstRes = fixture.run(fixture.commands().addTracksToListAsync(listId, targets));
    REQUIRE(firstRes);
    REQUIRE(firstRes->optNextTargets);
    fixture.clearEvents();
    auto const revision = fixture.revision();

    auto const secondRes = fixture.run(fixture.commands().addTracksToListAsync(listId, *firstRes->optNextTargets));

    REQUIRE(secondRes);
    CHECK(secondRes->status == AuthoringStatus::NoOp);
    CHECK(secondRes->reply.tagEdit.changes.empty());
    CHECK(fixture.revision() == revision);
    CHECK(fixture.events.empty());
    CHECK(fixture.storedOrder(listId).empty());
  }

  TEST_CASE("LibraryCommands List membership - a repeated Track is named once in the reply")
  {
    auto fixture = ListMembershipFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const listId = fixture.seedList("Road Trip", R"(#"road-trip")", kInvalidListId, std::array{first, second});
    auto const repeated = std::array{first, second, first};

    auto const addRes = fixture.run(fixture.commands().addTracksToListAsync(listId, fixture.bind(repeated)));

    REQUIRE(addRes);
    CHECK(addRes->reply.targetTrackIds == std::vector{first, second});
    CHECK(addRes->reply.tagEdit.changes.size() == 2);

    auto const removeRes = fixture.run(fixture.commands().removeTracksFromListAsync(listId, fixture.bind(repeated)));

    REQUIRE(removeRes);
    CHECK(removeRes->reply.targetTrackIds == std::vector{first, second});
    CHECK(removeRes->reply.forgottenPositionTrackIds == std::vector{first, second});
    CHECK(removeRes->reply.tagEdit.changes.size() == 2);

    // Ids are handed out in creation order, so the request above cannot tell
    // first-seen order from a sort. Ask again with the ids reversed.
    auto const reversed = std::array{second, first, second};

    auto const reversedRes = fixture.run(fixture.commands().addTracksToListAsync(listId, fixture.bind(reversed)));

    REQUIRE(reversedRes);
    CHECK(reversedRes->reply.targetTrackIds == std::vector{second, first});
  }

  TEST_CASE("LibraryCommands List membership - nested Add rejects the whole selection outside the parent")
  {
    auto fixture = ListMembershipFixture{};
    auto const eligible = fixture.addTrack("Eligible");
    auto const outside = fixture.addTrack("Outside");
    auto const parentId = fixture.seedList("Eligible", "#eligible");
    auto const childId = fixture.seedList("Playlist", "#playlist", parentId);
    auto const eligibleTag = std::array{std::string{"eligible"}};
    fixture.editTags(std::array{eligible}, eligibleTag, {});
    auto const targets = fixture.bind(std::array{eligible, outside});
    fixture.clearEvents();

    auto const rejectedRes = fixture.run(fixture.commands().addTracksToListAsync(childId, targets));

    REQUIRE_FALSE(rejectedRes);
    CHECK(rejectedRes.error().code == Error::Code::InvalidInput);
    CHECK(rejectedRes.error().message.contains("outside parent List"));
    CHECK_FALSE(fixture.hasTag(eligible, "playlist"));
    CHECK_FALSE(fixture.hasTag(outside, "playlist"));
    CHECK(fixture.events.empty());

    auto const eligibleTargets = fixture.bind(std::array{eligible});
    auto const acceptedRes = fixture.run(fixture.commands().addTracksToListAsync(childId, eligibleTargets));
    REQUIRE(acceptedRes);
    CHECK(acceptedRes->status == AuthoringStatus::Applied);
    CHECK(fixture.hasTag(eligible, "playlist"));
  }

  TEST_CASE("LibraryCommands List membership - invalid stored parent filter rejects before mutation")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Unchanged");
    auto const parentId = fixture.seedList("Invalid parent", "(");
    auto const childId = fixture.seedList("Playlist", "#playlist", parentId);
    auto const targets = fixture.bind(std::array{trackId});
    fixture.clearEvents();
    auto const beforeRevision = fixture.revision();

    auto const res = fixture.run(fixture.commands().addTracksToListAsync(childId, targets));

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::FormatRejected);
    CHECK(res.error().message.contains("parent List " + std::to_string(parentId.raw())));
    CHECK_FALSE(fixture.hasTag(trackId, "playlist"));
    CHECK(fixture.revision() == beforeRevision);
    CHECK(fixture.events.empty());
  }

  TEST_CASE("LibraryCommands List membership - explicit Remove forgets rank and tag in one revision")
  {
    auto fixture = ListMembershipFixture{};
    auto const selected = fixture.addTrack("Selected");
    auto const hidden = fixture.addTrack("Hidden");
    auto const parentId = fixture.seedList("Travel", "");
    auto const listId =
      fixture.seedList("Road Trip", R"(#"road-trip")", parentId, std::array{hidden, selected}, "Driving music");
    auto const roadTrip = std::array{std::string{"road-trip"}};
    fixture.editTags(std::array{selected}, roadTrip, {});
    auto const targets = fixture.bind(std::array{selected});
    fixture.clearEvents();
    auto const beforeRevision = fixture.revision();

    auto const res = fixture.run(fixture.commands().removeTracksFromListAsync(listId, targets));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.tag == "road-trip");
    CHECK(res->reply.forgottenPositionTrackIds == std::vector{selected});
    CHECK_FALSE(fixture.hasTag(selected, "road-trip"));
    auto const read = fixture.storage.library().readTransaction();
    CHECK(fixture.storage.library().libraryRevision(read) == beforeRevision + 1);
    auto const optList = fixture.storage.library().lists().reader(read).get(listId);
    REQUIRE(optList);
    CHECK(std::ranges::equal(optList->orderTrackIds(), std::array{hidden}));
    CHECK(optList->parentId() == parentId);
    CHECK(optList->name() == "Road Trip");
    CHECK(optList->description() == "Driving music");
    CHECK(optList->filter() == R"(#"road-trip")");
    REQUIRE(fixture.events.size() == 1);
    CHECK(fixture.events.front().tracksMutated == std::vector{selected});
    CHECK(fixture.events.front().listsUpserted == std::vector{listId});
    REQUIRE(fixture.events.front().listOrderChanges.size() == 1);
    CHECK(fixture.events.front().listOrderChanges.front().listId == listId);
  }

  TEST_CASE("LibraryCommands List membership - generic tag edits retain hidden rank")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Remember Me");
    auto const listId = fixture.seedList("Road Trip", R"(#"road-trip")", kInvalidListId, std::array{trackId});
    auto const roadTrip = std::array{std::string{"road-trip"}};

    fixture.editTags(std::array{trackId}, roadTrip, {});
    fixture.editTags(std::array{trackId}, {}, roadTrip);
    CHECK(fixture.storedOrder(listId) == std::vector{trackId});
    fixture.editTags(std::array{trackId}, roadTrip, {});
    CHECK(fixture.storedOrder(listId) == std::vector{trackId});
  }

  TEST_CASE("LibraryCommands List membership - Add and Remove use the exact empty or hex-escaped tag")
  {
    auto expression = std::string_view{};
    auto tag = std::string{};

    SECTION("Quoted empty name")
    {
      expression = R"(#"")";
    }

    SECTION("Hex-escaped name")
    {
      expression = R"(#"a\x00b")";
      tag = std::string{"a\0b", 3};
    }

    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Member");
    auto const selected = std::array{trackId};
    auto const listId = fixture.seedList("Playlist", expression, kInvalidListId, selected);

    auto const addRes = fixture.run(fixture.commands().addTracksToListAsync(listId, fixture.bind(selected)));
    REQUIRE(addRes);
    CHECK(addRes->status == AuthoringStatus::Applied);
    CHECK(addRes->reply.tag == tag);
    CHECK(addRes->reply.tagEdit.changes ==
          std::vector{TrackTagsChange{.trackId = trackId, .addedTags = {tag}, .removedTags = {}}});
    CHECK(fixture.hasTag(trackId, tag));

    auto const otherTags = std::array{std::string{"Keep"}};
    fixture.editTags(selected, otherTags, {});
    CHECK(fixture.hasTag(trackId, tag));
    CHECK(fixture.storedOrder(listId) == std::vector{trackId});

    auto const removeRes = fixture.run(fixture.commands().removeTracksFromListAsync(listId, fixture.bind(selected)));
    REQUIRE(removeRes);
    CHECK(removeRes->status == AuthoringStatus::Applied);
    CHECK(removeRes->reply.tag == tag);
    CHECK(removeRes->reply.tagEdit.changes ==
          std::vector{TrackTagsChange{.trackId = trackId, .addedTags = {}, .removedTags = {tag}}});
    CHECK(removeRes->reply.forgottenPositionTrackIds == std::vector{trackId});
    CHECK_FALSE(fixture.hasTag(trackId, tag));
    CHECK(fixture.hasTag(trackId, "Keep"));
    CHECK(fixture.storedOrder(listId).empty());
  }

  TEST_CASE("LibraryCommands List membership - computed expressions reject direct membership edits")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Computed");
    auto const* const expression = GENERATE(R"(#"road-trip" and $year >= 2020)", R"(#"road-trip"?)");
    auto const listId = fixture.seedList("Computed", expression);
    auto const targets = fixture.bind(std::array{trackId});

    auto const res = fixture.run(fixture.commands().addTracksToListAsync(listId, targets));

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
    CHECK(res.error().message.contains("membership is computed"));
  }

  TEST_CASE("LibraryCommands List membership - preview validates without committing")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Preview");
    auto const listId = fixture.seedList("Road Trip", R"(#"road-trip")");
    std::ignore = fixture.library();
    fixture.clearEvents();
    auto const revision = fixture.revision();

    auto const res = fixture.run(fixture.commands().previewAddTracksToListAsync(listId, std::vector{trackId}));

    REQUIRE(res);
    REQUIRE(res->tagEdit.changes.size() == 1);
    CHECK_FALSE(fixture.hasTag(trackId, "road-trip"));
    CHECK(fixture.revision() == revision);
    CHECK(fixture.events.empty());
  }

  TEST_CASE("LibraryCommands List deletion - cleanup previews and removes the tag by canonical identity")
  {
    auto fixture = ListMembershipFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const listId = fixture.seedList("Playlist", "#\"re\u0301sume\u0301\"");
    auto const survivingFilter = std::string{"#instrumental or #\"résume\u0301\""};
    auto const referencingListId = fixture.seedList("Mix", survivingFilter);
    auto const tags = std::array{std::string{"résumé"}, std::string{"Résumé"}};
    fixture.editTags(std::array{first, second}, tags, {});
    fixture.clearEvents();

    auto const options = DeleteListOptions{.removeWritableTagFromTracks = true};
    auto const previewRes = fixture.run(fixture.commands().previewDeleteListAsync(listId, options));

    REQUIRE(previewRes);
    REQUIRE(previewRes->optTagImpact);
    CHECK(previewRes->optTagImpact->tag == "résumé");
    CHECK(previewRes->optTagImpact->taggedTrackCount == 2);
    CHECK(previewRes->optTagImpact->removedFromTrackCount == 2);
    REQUIRE(previewRes->optTagImpact->otherListReferences.size() == 1);
    CHECK(previewRes->optTagImpact->otherListReferences.front().listId == referencingListId);
    CHECK(fixture.hasList(listId));
    CHECK(fixture.hasTag(first, "résumé"));
    CHECK(fixture.events.empty());

    auto const committedRes = fixture.run(fixture.commands().deleteListAsync(listId, options));

    REQUIRE(committedRes);
    CHECK(*committedRes == *previewRes);
    CHECK_FALSE(fixture.hasList(listId));
    auto const optSurvivor = fixture.library().snapshot().listNode(referencingListId);
    REQUIRE(optSurvivor);
    CHECK(optSurvivor->expression == survivingFilter);
    CHECK_FALSE(fixture.hasTag(first, "résumé"));
    CHECK_FALSE(fixture.hasTag(second, "résumé"));
    CHECK(fixture.hasTag(first, "Résumé"));
    REQUIRE(fixture.events.size() == 1);
    CHECK(fixture.events.front().tracksMutated == std::vector{first, second});
    CHECK(fixture.events.front().listsDeleted == std::vector{listId});
  }

  TEST_CASE("LibraryCommands - List subtree deletion cleans only the root writable tag")
  {
    auto fixture = ListMembershipFixture{};
    auto const trackId = fixture.addTrack("Nested");
    auto const rootId = fixture.seedList("Root Playlist", R"(#root)");
    auto const childId = fixture.seedList("Nested Playlist", R"(#child)", rootId);
    auto const tags = std::array{std::string{"root"}, std::string{"child"}};
    fixture.editTags(std::array{trackId}, tags, {});
    fixture.clearEvents();
    auto const options = DeleteListOptions{.removeWritableTagFromTracks = true};

    auto const previewRes = fixture.run(fixture.commands().previewDeleteListAndDescendantsAsync(rootId, options));

    REQUIRE(previewRes);
    REQUIRE(previewRes->deletedLists.size() == 2);
    REQUIRE(previewRes->deletedLists.front().optTagImpact);
    CHECK(previewRes->deletedLists.front().optTagImpact->tag == "root");
    CHECK(previewRes->deletedLists.front().optTagImpact->removedFromTrackCount == 1);
    CHECK(fixture.hasList(rootId));
    CHECK(fixture.hasList(childId));
    CHECK(fixture.hasTag(trackId, "root"));
    CHECK(fixture.hasTag(trackId, "child"));
    CHECK(fixture.events.empty());

    auto const committedRes = fixture.run(fixture.commands().deleteListAndDescendantsAsync(rootId, options));

    REQUIRE(committedRes);
    CHECK(*committedRes == *previewRes);
    CHECK_FALSE(fixture.hasList(rootId));
    CHECK_FALSE(fixture.hasList(childId));
    CHECK_FALSE(fixture.hasTag(trackId, "root"));
    CHECK(fixture.hasTag(trackId, "child"));
    REQUIRE(fixture.events.size() == 1);
    CHECK(fixture.events.front().tracksMutated == std::vector{trackId});
    CHECK(fixture.events.front().listsDeleted == std::vector{rootId, childId});
  }
} // namespace ao::rt::test
