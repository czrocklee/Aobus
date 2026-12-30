// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ListBuilder.h>
#include <ao/library/ListStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  TEST_CASE("ListMembershipAuthoringSession - discovers only direct tag targets")
  {
    auto const lists = std::array{
      rt::ListNode{.id = ListId{1}, .name = "Zulu", .expression = "#zulu"},
      rt::ListNode{.id = ListId{2}, .name = "Computed", .expression = "#road and $year >= 2020"},
      rt::ListNode{.id = ListId{3}, .name = "Road Trip", .expression = R"(#"road-trip")"},
      rt::ListNode{.id = ListId{4}, .name = "Empty"},
    };

    auto const result = writableTagListTargets(lists);

    REQUIRE(result.size() == 2);
    CHECK(result[0] == WritableTagListTarget{.listId = ListId{3}, .name = "Road Trip", .tag = "road-trip"});
    CHECK(result[1] == WritableTagListTarget{.listId = ListId{1}, .name = "Zulu", .tag = "zulu"});
  }

  TEST_CASE("ListMembershipAuthoringSession - writable targets use locale order and List identity fallback")
  {
    auto policyRes = i18n::createIcuTextOrderingPolicy("de-DE");
    REQUIRE(policyRes);

    SECTION("Locale order")
    {
      auto const lists = std::array{
        rt::ListNode{.id = ListId{2}, .name = "Zulu", .expression = "#zulu"},
        rt::ListNode{.id = ListId{1}, .name = "Äther", .expression = "#aether"},
      };

      auto const result = writableTagListTargets(lists, policyRes->get());
      REQUIRE(result.size() == 2);
      CHECK(result[0].listId == ListId{1});
      CHECK(result[1].listId == ListId{2});
    }

    SECTION("Equal locale keys")
    {
      auto const lists = std::array{
        rt::ListNode{.id = ListId{9}, .name = "ABC", .expression = "#ascii"},
        rt::ListNode{.id = ListId{3}, .name = "ＡＢＣ", .expression = "#wide"},
      };

      auto const result = writableTagListTargets(lists, policyRes->get());
      REQUIRE(result.size() == 2);
      CHECK(result[0].listId == ListId{3});
      CHECK(result[1].listId == ListId{9});
    }
  }

  TEST_CASE("List membership menu - keeps other writable targets in order and separates the current one")
  {
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const lists = std::array{
      rt::ListNode{.id = ListId{1}, .name = "Replay", .expression = R"(#"雪\"Mix\\1")"},
      rt::ListNode{.id = ListId{2}, .name = "Recent", .expression = "$year > 2020"},
      rt::ListNode{.id = ListId{3}, .name = "Archive", .expression = "#old"},
    };
    auto const targets = writableTagListTargets(lists);
    auto const menu = listMembershipMenu(catalog, targets, ListId{3});
    REQUIRE(menu.addTargets.size() == 1);
    CHECK(menu.addTargets.front().listId == ListId{1});
    CHECK(menu.addTargets.front().label == R"label(Replay (#"雪\"Mix\\1"))label");
    REQUIRE(menu.optRemoveFromCurrent);
    CHECK(menu.optRemoveFromCurrent->listId == ListId{3});
    CHECK(menu.optRemoveFromCurrent->label == "Remove from Archive (#old)");
    auto const german = listMembershipMenu(ao::test::messageCatalog("de-DE"), targets, ListId{3});
    REQUIRE(german.optRemoveFromCurrent);
    CHECK(german.optRemoveFromCurrent->label == "Aus Archive (#old) entfernen");

    auto const computed = listMembershipMenu(catalog, targets, ListId{2});
    REQUIRE(computed.addTargets.size() == 2);
    CHECK(computed.addTargets[0].listId == ListId{3});
    CHECK(computed.addTargets[1].listId == ListId{1});
    CHECK_FALSE(computed.optRemoveFromCurrent);
    auto const currentOnly = listMembershipMenu(catalog, std::span{targets}.first(1), ListId{3});
    CHECK(currentOnly.addTargets.empty());
    REQUIRE(currentOnly.optRemoveFromCurrent);
    CHECK(currentOnly.optRemoveFromCurrent->listId == ListId{3});
    auto const empty = listMembershipMenu(catalog, {}, ListId{2});
    CHECK(empty.addTargets.empty());
    CHECK_FALSE(empty.optRemoveFromCurrent);
  }

  TEST_CASE("ListMembershipAuthoringSession - formats edit notifications")
  {
    auto const& catalog = ao::test::messageCatalog("en-US");

    CHECK(formatListMembershipEditNotification(catalog,
                                               ListMembershipEditResult{.status = rt::AuthoringStatus::Applied,
                                                                        .operation = ListMembershipOperation::Add,
                                                                        .listName = "Road",
                                                                        .tag = "road",
                                                                        .changedTrackCount = 2}) ==
          "Added #road to 2 tracks in Road.");
    CHECK(formatListMembershipEditNotification(catalog,
                                               ListMembershipEditResult{.status = rt::AuthoringStatus::Busy,
                                                                        .operation = ListMembershipOperation::Add,
                                                                        .listName = "Road",
                                                                        .tag = "road"}) ==
          "Library is busy. Try again.");
    CHECK(formatListMembershipEditNotification(catalog,
                                               ListMembershipEditResult{.status = rt::AuthoringStatus::NoOp,
                                                                        .operation = ListMembershipOperation::Remove,
                                                                        .listName = "Road",
                                                                        .tag = "road"}) ==
          "No #road membership or saved position remained in Road.");
    CHECK(formatListMembershipEditNotification(catalog,
                                               ListMembershipEditResult{.status = rt::AuthoringStatus::Applied,
                                                                        .operation = ListMembershipOperation::Remove,
                                                                        .listName = "Road",
                                                                        .tag = "road",
                                                                        .changedTrackCount = 2,
                                                                        .forgottenPositionCount = 1}) ==
          "Removed #road from 2 tracks and forgot 1 saved position in Road.");

    auto const& german = ao::test::messageCatalog("de-DE");
    CHECK(formatListMembershipEditNotification(german,
                                               ListMembershipEditResult{.status = rt::AuthoringStatus::Applied,
                                                                        .operation = ListMembershipOperation::Remove,
                                                                        .listName = "Road Trip",
                                                                        .tag = "road-trip",
                                                                        .changedTrackCount = 1,
                                                                        .forgottenPositionCount = 1}) ==
          R"(#"road-trip" wurde von 1 Titel entfernt und 1 gespeicherte Position wurde in Road Trip verworfen.)");
    CHECK(formatListMembershipEditNotification(german,
                                               ListMembershipEditResult{.status = rt::AuthoringStatus::Applied,
                                                                        .operation = ListMembershipOperation::Add,
                                                                        .listName = "Road Trip",
                                                                        .tag = "road-trip",
                                                                        .changedTrackCount = 1}) ==
          R"(#"road-trip" wurde für 1 Titel in Road Trip hinzugefügt.)");
  }

  TEST_CASE("ListMembershipAuthoringSession - maps edit results to feed notifications")
  {
    auto const& catalog = ao::test::messageCatalog("en-US");
    auto const notificationFor = [&catalog](rt::AuthoringStatus const status)
    {
      return listMembershipEditNotification(catalog,
                                            ListMembershipEditResult{
                                              .status = status,
                                              .operation = ListMembershipOperation::Add,
                                              .listName = "Road",
                                              .tag = "road",
                                            });
    };

    SECTION("an applied or no-op edit informs briefly")
    {
      for (auto const status : std::array{rt::AuthoringStatus::Applied, rt::AuthoringStatus::NoOp})
      {
        auto const notification = notificationFor(status);
        CHECK(notification.severity == rt::NotificationSeverity::Info);
        CHECK(notification.lifetime == rt::NotificationLifetime::transient());
      }
    }

    SECTION("a busy library warns briefly with the shared summary")
    {
      CHECK(notificationFor(rt::AuthoringStatus::Busy) ==
            ListMembershipEditNotification{.severity = rt::NotificationSeverity::Warning,
                                           .lifetime = rt::NotificationLifetime::transient(),
                                           .text = "Library is busy. Try again."});
    }

    SECTION("a rejected edit stays in history as an error")
    {
      for (auto const status : std::array{rt::AuthoringStatus::Stale, rt::AuthoringStatus::Unavailable})
      {
        auto const notification = notificationFor(status);
        CHECK(notification.severity == rt::NotificationSeverity::Error);
        CHECK(notification.lifetime == rt::NotificationLifetime::history());
        CHECK_FALSE(notification.text.empty());
      }
    }
  }

  TEST_CASE("ListMembershipAuthoringSession - rejects an empty selection without opening a reader")
  {
    auto const temp = ao::test::TempDir{};
    auto const options = library::MusicLibrary::Options{
      .maxReaders = 1,
      .pinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
      .flushCommits = false,
    };
    auto storage = ao::test::requireValue(library::MusicLibrary::open(temp.path(), temp.path(), options));
    auto changes = rt::test::makeStateOnlyLibraryChanges(storage);
    auto commands = rt::test::LibraryCommandsFixture{storage, changes};
    auto const onlyReader = commands.library().snapshot();

    auto const res = ListMembershipAuthoringSession::begin(LibraryEditing{commands.commands()}, {});

    REQUIRE_FALSE(res);
    CHECK(res.error().code == Error::Code::InvalidInput);
  }

  TEST_CASE("ListMembershipAuthoringSession - Remove maps the reply and removes tags and saved positions")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const trackId = storage.addTrack("Road Song");
    auto transaction = library::test::writeTransaction(storage.library());
    auto builder = library::ListBuilder::makeEmpty().name("Road Trip").filter(R"(#"road-trip")");
    builder.orderTrackIds().add(trackId);
    auto createRes =
      transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); });
    REQUIRE(createRes);
    auto const listId = *createRes;
    REQUIRE(transaction.commit());

    auto executor = rt::test::ManualExecutor{};
    auto changes = rt::test::makeLibraryChanges(executor, storage.library());
    auto commandsFixture = rt::test::LibraryCommandsFixture{storage.library(), changes, executor};
    auto const tag = std::array{std::string{"road-trip"}};
    REQUIRE(commandsFixture.editTags(std::array{trackId}, tag, {}));
    auto sessionRes =
      ListMembershipAuthoringSession::begin(LibraryEditing{commandsFixture.commands()}, std::array{trackId});
    REQUIRE(sessionRes);

    auto const res = commandsFixture.runTask(sessionRes->removeFromListAsync(listId));

    REQUIRE(res);
    CHECK(res->status == rt::AuthoringStatus::Applied);
    CHECK(res->operation == ListMembershipOperation::Remove);
    CHECK(res->listId == listId);
    CHECK(res->listName == "Road Trip");
    CHECK(res->tag == "road-trip");
    CHECK(res->targetTrackCount == 1);
    CHECK(res->changedTrackCount == 1);
    CHECK(res->forgottenPositionCount == 1);
    CHECK(commandsFixture.library().snapshot().selectionTags(std::array{trackId}).empty());
    auto const read = storage.library().readTransaction();
    auto const optList = storage.library().lists().reader(read).get(listId);
    REQUIRE(optList);
    CHECK(optList->orderTrackIds().empty());
  }

  TEST_CASE("ListMembershipAuthoringSession - Add maps the reply and updates membership")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto const trackId = storage.addTrack("Road Song");
    auto transaction = library::test::writeTransaction(storage.library());
    auto builder = library::ListBuilder::makeEmpty().name("Road Trip").filter(R"(#"road-trip")");
    auto createRes =
      transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); });
    REQUIRE(createRes);
    auto const listId = *createRes;
    REQUIRE(transaction.commit());

    auto executor = rt::test::ManualExecutor{};
    auto changes = rt::test::makeLibraryChanges(executor, storage.library());
    auto commandsFixture = rt::test::LibraryCommandsFixture{storage.library(), changes, executor};
    auto sessionRes =
      ListMembershipAuthoringSession::begin(LibraryEditing{commandsFixture.commands()}, std::array{trackId});
    REQUIRE(sessionRes);

    auto const res = commandsFixture.runTask(sessionRes->addToListAsync(listId));

    REQUIRE(res);
    CHECK(res->status == rt::AuthoringStatus::Applied);
    CHECK(res->targetTrackCount == 1);
    CHECK(res->changedTrackCount == 1);
    CHECK(res->operation == ListMembershipOperation::Add);
    CHECK(res->listId == listId);
    CHECK(res->listName == "Road Trip");
    CHECK(res->tag == "road-trip");
    CHECK(res->forgottenPositionCount == 0);

    auto const scope = commandsFixture.library().snapshot();
    CHECK(scope.selectionTags(std::array{trackId}) == std::vector<std::string>{"road-trip"});
  }

  TEST_CASE("ListMembershipAuthoringSession - pending edit outlives moved and destroyed facades", "[concurrency]")
  {
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<ListMembershipAuthoringSession>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<ListMembershipAuthoringSession>);
    STATIC_REQUIRE_FALSE(std::is_move_assignable_v<ListMembershipAuthoringSession>);

    auto storage = rt::test::MusicLibraryFixture{};
    auto const trackId = storage.addTrack("Road Song");
    auto transaction = library::test::writeTransaction(storage.library());
    auto builder = library::ListBuilder::makeEmpty().name("Road Trip").filter(R"(#"road-trip")");
    auto createRes =
      transaction.apply([&builder](library::LibraryWrite& write) { return write.lists().create(builder); });
    REQUIRE(createRes);
    auto const listId = *createRes;
    REQUIRE(transaction.commit());

    auto executor = rt::test::ManualExecutor{};
    auto changes = rt::test::makeLibraryChanges(executor, storage.library());
    auto commandsFixture = rt::test::LibraryCommandsFixture{storage.library(), changes, executor};
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = [&]
    {
      auto source = ao::test::requireValue(
        ListMembershipAuthoringSession::begin(LibraryEditing{commandsFixture.commands()}, std::array{trackId}));
      auto moved = std::move(source);
      auto task = moved.addToListAsync(listId);
      auto pending = commandsFixture.runtime().spawn(rt::test::flagCompletionAsync(completedPtr, std::move(task)));
      REQUIRE(executor.tryWaitUntilQueued());
      return pending;
    }();

    REQUIRE(executor.tryDrainUntil([&completedPtr] { return completedPtr->load(); }));
    auto const res = future.get();
    REQUIRE(res);
    CHECK(res->status == rt::AuthoringStatus::Applied);
    CHECK(res->changedTrackCount == 1);
    CHECK(commandsFixture.library().snapshot().selectionTags(std::array{trackId}) ==
          std::vector<std::string>{"road-trip"});

    auto cleanupSession = ao::test::requireValue(
      ListMembershipAuthoringSession::begin(LibraryEditing{commandsFixture.commands()}, std::array{trackId}));
    auto const cleanupRes = commandsFixture.runTask(cleanupSession.removeFromListAsync(listId));
    REQUIRE(cleanupRes);
    CHECK(cleanupRes->status == rt::AuthoringStatus::Applied);
    CHECK(commandsFixture.library().snapshot().selectionTags(std::array{trackId}).empty());
  }
} // namespace ao::uimodel::test
