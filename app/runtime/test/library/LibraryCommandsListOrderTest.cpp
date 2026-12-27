// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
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
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    struct ListOrderWriterFixture final
    {
      TrackId addTrack(std::string_view title) { return storage.addTrack(title); }

      ListId seedList(std::span<TrackId const> orderTrackIds = {},
                      std::string_view expression = {},
                      ListId parentId = kInvalidListId)
      {
        auto transaction = library::test::writeTransaction(storage.library());
        auto builder = library::ListBuilder::makeEmpty().name("Ordered").filter(expression).parentId(parentId);

        for (auto const trackId : orderTrackIds)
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

      BoundListOrder bind(ListId listId, std::span<TrackId const> effectiveTrackIds)
      {
        return ao::test::requireValue(library().bindListOrder(listId, effectiveTrackIds));
      }

      std::vector<TrackId> storedOrder(ListId listId)
      {
        auto const transaction = storage.library().readTransaction();
        auto const optView = storage.library().lists().reader(transaction).get(listId);
        REQUIRE(optView);
        return {optView->orderTrackIds().begin(), optView->orderTrackIds().end()};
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

    ListOrderChange const& onlyOrderChange(ListOrderWriterFixture const& fixture, ListId const listId)
    {
      REQUIRE(fixture.events.size() == 1);
      auto const& event = fixture.events.front();
      CHECK_FALSE(event.libraryReset);
      CHECK(event.tracksInserted.empty());
      CHECK(event.tracksDeleted.empty());
      CHECK(event.tracksMutated.empty());
      CHECK(event.listsUpserted == std::vector{listId});
      CHECK(event.listsDeleted.empty());
      REQUIRE(event.listOrderChanges.size() == 1);
      CHECK(event.listOrderChanges.front().listId == listId);
      return event.listOrderChanges.front();
    }

    delta::RegularTrackEditScript const& onlyOrderScript(ListOrderWriterFixture const& fixture, ListId const listId)
    {
      auto const& change = onlyOrderChange(fixture, listId);
      auto const* script = std::get_if<delta::RegularTrackEditScript>(&change.operation);
      REQUIRE(script != nullptr);
      return *script;
    }
  } // namespace

  TEST_CASE("LibraryCommands List order - valid move lazily materializes visible members and retains hidden ranks")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const third = fixture.addTrack("Third");
    auto const hidden = fixture.addTrack("Hidden");
    auto const listId = fixture.seedList(std::array{first, hidden});
    auto const binding = fixture.bind(listId, std::array{first, second, third});
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, std::vector{third}, first));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.selectedTrackIds == std::vector{third});
    CHECK(res->reply.optBeforeTrackId == std::optional{first});
    CHECK(fixture.storedOrder(listId) == std::vector{third, first, hidden, second});
    auto const& script = onlyOrderScript(fixture, listId);
    CHECK(script == delta::RegularTrackEditScript{
                      .edits = {delta::InsertRange{.start = 0, .trackIds = {third}},
                                delta::InsertRange{.start = 3, .trackIds = {second}}},
                    });
  }

  TEST_CASE("LibraryCommands List order - semantic no-op does not materialize an unranked tail")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const listId = fixture.seedList();
    auto const binding = fixture.bind(listId, std::array{first, second});
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, std::vector{first}, second));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::NoOp);
    CHECK(fixture.storedOrder(listId).empty());
    CHECK(fixture.events.empty());
  }

  TEST_CASE("LibraryCommands List order - a normalized no-op preserves the binding for a ranked move")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const third = fixture.addTrack("Third");
    auto const ranked = std::array{first, second, third};
    auto const listId = fixture.seedList(ranked);
    auto const binding = fixture.bind(listId, ranked);
    auto const revision = fixture.changesPtr->appliedRevision();

    auto const unchanged = ao::test::requireValue(
      fixture.run(fixture.commands().moveListOrderAsync(binding, {second, first, second}, third)));
    CHECK(unchanged.status == AuthoringStatus::NoOp);
    CHECK(unchanged.reply == MoveListOrderReply{.selectedTrackIds = {first, second}, .optBeforeTrackId = third});
    CHECK(fixture.events.empty());
    CHECK(fixture.changesPtr->appliedRevision() == revision);
    auto const& storage = fixture.storage.library();
    CHECK(storage.libraryRevision(storage.readTransaction()) == revision);

    auto const move =
      ao::test::requireValue(fixture.run(fixture.commands().moveListOrderAsync(binding, {second, second}, first)));
    REQUIRE(move.status == AuthoringStatus::Applied);
    CHECK(move.reply == MoveListOrderReply{.selectedTrackIds = {second}, .optBeforeTrackId = first});
    CHECK(fixture.storedOrder(listId) == std::vector{second, first, third});
    CHECK(onlyOrderScript(fixture, listId) == delta::RegularTrackEditScript{
                                                .edits = {delta::RemoveRange{.start = 1, .trackIds = {second}},
                                                          delta::InsertRange{.start = 0, .trackIds = {second}}},
                                              });
  }

  TEST_CASE("LibraryCommands List order - null anchor moves the selection to the raw order tail")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const third = fixture.addTrack("Third");
    auto const listId = fixture.seedList(std::array{first, second, third});
    auto const binding = fixture.bind(listId, std::array{first, second, third});
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, std::vector{second}, std::nullopt));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.optBeforeTrackId == std::nullopt);
    CHECK(fixture.storedOrder(listId) == std::vector{first, third, second});
    auto const& script = onlyOrderScript(fixture, listId);
    CHECK(script == delta::RegularTrackEditScript{
                      .edits = {delta::RemoveRange{.start = 1, .trackIds = {second}},
                                delta::InsertRange{.start = 2, .trackIds = {second}}},
                    });
  }

  TEST_CASE("LibraryCommands List order - empty selection is a non-materializing no-op")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const listId = fixture.seedList();
    auto const binding = fixture.bind(listId, std::array{first, second});
    fixture.clearEvents();

    for (auto const optAnchor : {std::optional<TrackId>{}, std::optional{TrackId{9999}}})
    {
      auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, {}, optAnchor));
      REQUIRE(res);
      CHECK(res->status == AuthoringStatus::NoOp);
      CHECK(res->reply.selectedTrackIds.empty());
      CHECK(res->reply.optBeforeTrackId == optAnchor);
    }

    CHECK(fixture.storedOrder(listId).empty());
    CHECK(fixture.events.empty());
  }

  TEST_CASE("LibraryCommands List order - multi-selection uses bound effective order rather than request order")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const third = fixture.addTrack("Third");
    auto const fourth = fixture.addTrack("Fourth");
    auto const effective = std::array{first, second, third, fourth};
    auto const listId = fixture.seedList();
    auto const binding = fixture.bind(listId, effective);
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, std::vector{fourth, second}, first));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.selectedTrackIds == std::vector{second, fourth});
    CHECK(fixture.storedOrder(listId) == std::vector{second, fourth, first, third});
    auto const& script = onlyOrderScript(fixture, listId);
    CHECK(script == delta::RegularTrackEditScript{
                      .edits = {delta::InsertRange{.start = 0, .trackIds = {second, fourth, first, third}}},
                    });
  }

  TEST_CASE("LibraryCommands List order - reset forgets visible and hidden positions")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const visible = fixture.addTrack("Visible");
    auto const hidden = fixture.addTrack("Hidden");
    auto const listId = fixture.seedList(std::array{hidden, visible});
    auto const binding = fixture.bind(listId, std::array{visible});
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().resetListOrderAsync(binding));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.forgottenPositionCount == 2);
    CHECK(fixture.storedOrder(listId).empty());
    auto const& change = onlyOrderChange(fixture, listId);
    CHECK(std::holds_alternative<ListOrderReset>(change.operation));
  }

  TEST_CASE("LibraryCommands List order - forget hidden prunes only absent members")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const hidden = fixture.addTrack("Hidden");
    auto const listId = fixture.seedList(std::array{second, hidden, first});
    auto const binding = fixture.bind(listId, std::array{second, first});
    fixture.clearEvents();

    auto const res = fixture.run(fixture.commands().forgetHiddenListOrderAsync(binding));

    REQUIRE(res);
    CHECK(res->status == AuthoringStatus::Applied);
    CHECK(res->reply.forgottenPositionCount == 1);
    CHECK(fixture.storedOrder(listId) == std::vector{second, first});
    auto const& script = onlyOrderScript(fixture, listId);
    CHECK(script == delta::RegularTrackEditScript{
                      .edits = {delta::RemoveRange{.start = 1, .trackIds = {hidden}}},
                    });
  }

  TEST_CASE("LibraryCommands List order - stale bindings cannot overwrite a newer revision")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const listId = fixture.seedList();
    auto const binding = fixture.bind(listId, std::array{first, second});
    REQUIRE(fixture.run(fixture.commands().createListAsync(ListDraft{.name = "Unrelated"})));
    fixture.clearEvents();

    for (auto const selected : {second, TrackId{9999}})
    {
      auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, {selected}, first));
      REQUIRE(res);
      CHECK(res->status == AuthoringStatus::Stale);
    }

    CHECK(fixture.storedOrder(listId).empty());
    CHECK(fixture.events.empty());
  }

  TEST_CASE("LibraryCommands List order - a busy lane takes precedence over invalid selection", "[concurrency]")
  {
    auto storage = MusicLibraryFixture{};
    auto const first = storage.addTrack("First");
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, storage.library());
    auto fixture = LibraryCommandsFixture{storage.library(), changes, executor};
    auto& commands = fixture.commands();
    auto const listId = ao::test::requireValue(fixture.runTask(commands.createListAsync(ListDraft{.name = "Ordered"})));
    auto const binding = ao::test::requireValue(fixture.library().bindListOrder(listId, std::array{first}));
    auto const writeDonePtr = std::make_shared<std::atomic_bool>(false);
    auto const moveDonePtr = std::make_shared<std::atomic_bool>(false);
    auto write =
      fixture.runtime().spawn(flagCompletionAsync(writeDonePtr, commands.createListAsync(ListDraft{.name = "Other"})));
    REQUIRE(executor.tryWaitUntilQueued());
    REQUIRE(storage.library().libraryRevision(storage.library().readTransaction()) == changes.appliedRevision() + 1);

    auto move = fixture.runtime().spawn(
      flagCompletionAsync(moveDonePtr, commands.moveListOrderAsync(binding, {TrackId{9999}}, first)));
    REQUIRE(executor.tryWaitUntilQueuedCount(2));
    REQUIRE(executor.tryDrainUntil([&] { return writeDonePtr->load() && moveDonePtr->load(); }));
    REQUIRE(write.get());
    CHECK(ao::test::requireValue(move.get()).status == AuthoringStatus::Busy);
  }

  TEST_CASE("LibraryCommands List order - invalid selection and anchor are rejected atomically")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const second = fixture.addTrack("Second");
    auto const listId = fixture.seedList();

    SECTION("selection outside the bound source")
    {
      auto const binding = fixture.bind(listId, std::array{first, second});
      auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, std::vector{TrackId{9999}}, first));

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("anchor outside the bound source")
    {
      auto const binding = fixture.bind(listId, std::array{first, second});
      auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, {first}, TrackId{9999}));

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("selected anchor")
    {
      auto const binding = fixture.bind(listId, std::array{first, second});
      auto const res = fixture.run(fixture.commands().moveListOrderAsync(binding, std::vector{first}, first));

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    CHECK(fixture.storedOrder(listId).empty());
    CHECK(fixture.events.empty());
  }

  TEST_CASE("LibraryWriteLane - List order binding rejects invalid identities and effective sequences")
  {
    auto fixture = ListOrderWriterFixture{};
    auto const first = fixture.addTrack("First");
    auto const listId = fixture.seedList();

    SECTION("virtual List")
    {
      auto const res = fixture.library().bindListOrder(kInvalidListId, std::array{first});

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("missing saved List")
    {
      auto const res = fixture.library().bindListOrder(ListId{9999}, std::array{first});

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::NotFound);
    }

    SECTION("invalid track identity")
    {
      auto const res = fixture.library().bindListOrder(listId, std::array{kInvalidTrackId});

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("duplicate track identity")
    {
      auto const res = fixture.library().bindListOrder(listId, std::array{first, first});

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    SECTION("missing track")
    {
      auto const res = fixture.library().bindListOrder(listId, std::array{TrackId{9999}});

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::InvalidInput);
    }

    CHECK(fixture.storedOrder(listId).empty());
    CHECK(fixture.events.empty());
  }
} // namespace ao::rt::test
