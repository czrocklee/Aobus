// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/AsyncTestSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/ViewServiceTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/ListStore.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/list/ListOrderSession.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::uimodel::test
{
  namespace
  {
    std::vector<TrackId> readStoredOrder(library::MusicLibrary const& storage, ListId const listId)
    {
      auto const transaction = storage.readTransaction();
      auto const optList = storage.lists().reader(transaction).get(listId);
      REQUIRE(optList);
      return {optList->orderTrackIds().begin(), optList->orderTrackIds().end()};
    }

    struct SessionFixture final
    {
      SessionFixture()
        : first{runtime.addTrack(library::test::TrackSpec{.title = "First"})}
        , second{runtime.addTrack(library::test::TrackSpec{.title = "Second"})}
        , third{runtime.addTrack(library::test::TrackSpec{.title = "Third"})}
        , listId{
            ao::test::requireValue(runtime.commandsFixture.runTask(runtime.commands().createListAsync(rt::ListDraft{
              .name = "Ordered",
            }))),
          }
      {
      }

      rt::ViewId open(std::string filterExpression = {})
      {
        auto const& manual = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::ListOrder);
        return runtime.requireView(rt::TrackListViewConfig{
          .listId = listId,
          .filterExpression = std::move(filterExpression),
          .optPresentation = manual.spec,
        });
      }

      LibraryEditing editing() { return LibraryEditing{runtime.commands()}; }
      std::vector<TrackId> storedOrder() const { return readStoredOrder(runtime.libraryFixture.library(), listId); }

      rt::test::ViewServiceFixture runtime;
      TrackId first;
      TrackId second;
      TrackId third;
      ListId listId;
    };

    struct PendingSessionFixture final
    {
      PendingSessionFixture()
        : changes{executor, 0, "test-library"}
        , commandsFixture{libraryFixture.library(), changes, executor}
        , cachePtr{std::make_unique<rt::TrackSourceCache>(libraryFixture.library(), changes)}
        , service{executor, libraryFixture.library(), *cachePtr, changes}
        , workspace{executor, service, libraryFixture.library(), changes}
      {
        first = commandsFixture.addTrack(library::test::TrackSpec{.title = "First"});
        second = commandsFixture.addTrack(library::test::TrackSpec{.title = "Second"});
        listId = ao::test::requireValue(
          commandsFixture.runTask(commandsFixture.commands().createListAsync(rt::ListDraft{.name = "Ordered"})));
      }

      rt::ViewId open()
      {
        auto const& manual = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::ListOrder);
        auto const viewId = ao::test::requireValue(workspace.navigate(rt::NavigationRequest{
          .target = rt::FilteredListTarget{.listId = listId, .filterExpression = {}},
          .optPresentation = rt::NavigationPresentation{.spec = manual.spec},
        }));
        executor.runUntilIdle();
        return viewId;
      }

      LibraryEditing editing() { return LibraryEditing{commandsFixture.commands()}; }
      std::vector<TrackId> storedOrder() const { return readStoredOrder(libraryFixture.library(), listId); }

      rt::test::MusicLibraryFixture libraryFixture;
      rt::test::ManualExecutor executor;
      rt::LibraryChanges changes;
      rt::test::LibraryCommandsFixture commandsFixture;
      std::unique_ptr<rt::TrackSourceCache> cachePtr;
      rt::ViewService service;
      rt::WorkspaceService workspace;
      TrackId first = kInvalidTrackId;
      TrackId second = kInvalidTrackId;
      ListId listId = kInvalidListId;
    };
  } // namespace

  TEST_CASE("ListOrderAuthoringSession - relative move commits the complete source order")
  {
    auto fixture = SessionFixture{};
    auto const viewId = fixture.open();
    auto sessionRes = ListOrderAuthoringSession::begin(
      fixture.editing(), fixture.runtime.service, viewId, ao::test::englishMessageCatalog());
    REQUIRE(sessionRes);
    auto& session = *sessionRes;

    CHECK(std::vector<TrackId>{session.effectiveTrackIds().begin(), session.effectiveTrackIds().end()} ==
          std::vector{fixture.first, fixture.second, fixture.third});
    auto const res = fixture.runtime.commandsFixture.runTask(session.moveDownAsync({fixture.first}));

    REQUIRE(res);
    CHECK(res->status == rt::AuthoringStatus::Applied);
    CHECK(fixture.storedOrder() == std::vector{fixture.second, fixture.first, fixture.third});
    CHECK_FALSE(session.isCurrent());
  }

  TEST_CASE("ListOrderAuthoringSession - quick filter permits absolute but not relative moves")
  {
    auto fixture = SessionFixture{};
    auto const viewId = fixture.open("true");
    auto sessionRes = ListOrderAuthoringSession::begin(
      fixture.editing(), fixture.runtime.service, viewId, ao::test::englishMessageCatalog());
    REQUIRE(sessionRes);
    auto& session = *sessionRes;

    CHECK(session.capabilities().canAbsoluteMove);
    CHECK_FALSE(session.capabilities().canGapMove);
    CHECK_FALSE(session.capabilities().canRelativeMove);

    auto const relativeRes = fixture.runtime.commandsFixture.runTask(session.moveUpAsync({fixture.second}));
    REQUIRE_FALSE(relativeRes);
    CHECK(relativeRes.error().code == Error::Code::InvalidState);

    auto const absoluteRes = fixture.runtime.commandsFixture.runTask(session.moveToTopAsync({fixture.third}));
    REQUIRE(absoluteRes);
    CHECK(absoluteRes->status == rt::AuthoringStatus::Applied);
    CHECK(fixture.storedOrder() == std::vector{fixture.third, fixture.first, fixture.second});
  }

  TEST_CASE("ListOrderAuthoringSession - presentation, filter, and view lifecycle invalidate the binding")
  {
    auto fixture = SessionFixture{};

    SECTION("presentation")
    {
      auto const viewId = fixture.open();
      auto const session = ao::test::requireValue(ListOrderAuthoringSession::begin(
        fixture.editing(), fixture.runtime.service, viewId, ao::test::englishMessageCatalog()));
      REQUIRE(
        fixture.runtime.workspace.setActivePresentation(rt::defaultTrackPresentationSpec(), {.recordHistory = false}));
      fixture.runtime.drainCallbacks();
      CHECK_FALSE(session.isCurrent());
    }

    SECTION("quick filter")
    {
      auto const viewId = fixture.open();
      auto const session = ao::test::requireValue(ListOrderAuthoringSession::begin(
        fixture.editing(), fixture.runtime.service, viewId, ao::test::englishMessageCatalog()));
      REQUIRE(fixture.runtime.service.setFilter(viewId, "true"));
      fixture.runtime.drainCallbacks();
      CHECK_FALSE(session.isCurrent());
    }

    SECTION("view close")
    {
      auto const viewId = fixture.open();
      auto const session = ao::test::requireValue(ListOrderAuthoringSession::begin(
        fixture.editing(), fixture.runtime.service, viewId, ao::test::englishMessageCatalog()));
      REQUIRE(fixture.runtime.workspace.closeView(viewId));
      fixture.runtime.drainCallbacks();
      CHECK_FALSE(session.isCurrent());
    }
  }

  TEST_CASE("ListOrderAuthoringSession - a closed view preserves the runtime lookup error")
  {
    auto fixture = SessionFixture{};
    auto const viewId = fixture.open();
    REQUIRE(fixture.runtime.workspace.closeView(viewId));
    auto const missingViewRes = fixture.runtime.service.findTrackListState(viewId);
    REQUIRE_FALSE(missingViewRes);

    auto const sessionRes = ListOrderAuthoringSession::begin(
      fixture.editing(), fixture.runtime.service, viewId, ao::test::englishMessageCatalog());

    REQUIRE_FALSE(sessionRes);
    CHECK(sessionRes.error().code == Error::Code::NotFound);
    CHECK(sessionRes.error().message == missingViewRes.error().message);
  }

  TEST_CASE("ListOrderAuthoringSession - a write not yet announced refuses binding with the localized reason",
            "[concurrency]")
  {
    auto fixture = PendingSessionFixture{};
    auto const viewId = fixture.open();
    REQUIRE(fixture.commandsFixture.library().authoringAvailability().state == rt::LibraryAuthoringState::Available);

    // Another write is admitted while the availability it will publish still
    // waits on the callback executor, so the snapshot the capabilities read
    // says Available and only the writer knows otherwise. The window rests on
    // the write lane's order: it refuses new bindings from admission on and
    // announces only on the callback executor, which this test has not run.
    // Were that order to change, the binding below would succeed and the test
    // would fail loudly rather than pass on the capability path.
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = fixture.commandsFixture.runtime().spawn(rt::test::flagCompletionAsync(
      completedPtr, fixture.commandsFixture.commands().createListAsync(rt::ListDraft{.name = "Concurrent"})));
    REQUIRE(fixture.executor.tryWaitUntilQueued());
    REQUIRE(fixture.commandsFixture.library().authoringAvailability().state == rt::LibraryAuthoringState::Available);

    auto const sessionRes =
      ListOrderAuthoringSession::begin(fixture.editing(), fixture.service, viewId, ao::test::englishMessageCatalog());

    REQUIRE_FALSE(sessionRes);
    CHECK(sessionRes.error().code == Error::Code::InvalidState);
    CHECK(sessionRes.error().message == "Library authoring is unavailable.");
    CHECK(std::string_view{sessionRes.error().location.file_name()}.ends_with("LibraryWriteLane.cpp"));

    REQUIRE(fixture.executor.tryDrainUntil([&completedPtr] { return completedPtr->load(); }));
    REQUIRE(future.get());
    CHECK(
      ListOrderAuthoringSession::begin(fixture.editing(), fixture.service, viewId, ao::test::englishMessageCatalog()));
  }

  TEST_CASE("ListOrderAuthoringSession - NoOp replays invalidation observed while submission is pending",
            "[concurrency]")
  {
    auto fixture = PendingSessionFixture{};
    auto const viewId = fixture.open();
    auto const revision = fixture.commandsFixture.library().authoringAvailability().libraryRevision;
    REQUIRE(fixture.storedOrder().empty());
    auto sessionRes =
      ListOrderAuthoringSession::begin(fixture.editing(), fixture.service, viewId, ao::test::englishMessageCatalog());
    REQUIRE(sessionRes);
    auto session = std::move(*sessionRes);
    std::size_t invalidatedCount = 0;
    auto const subscription = session.onInvalidated([&invalidatedCount] noexcept { ++invalidatedCount; });
    auto const submit = [&](auto task)
    {
      auto const completedPtr = std::make_shared<std::atomic_bool>(false);
      auto future =
        fixture.commandsFixture.runtime().spawn(rt::test::flagCompletionAsync(completedPtr, std::move(task)));
      REQUIRE(fixture.executor.tryWaitUntilQueued());

      REQUIRE(fixture.workspace.setActivePresentation(rt::defaultTrackPresentationSpec(), {.recordHistory = false}));
      CHECK(session.isCurrent());
      CHECK(invalidatedCount == 0);
      REQUIRE(fixture.executor.tryDrainUntil([&] { return completedPtr->load(); }));
      auto const res = future.get();
      REQUIRE(res);
      CHECK(res->status == rt::AuthoringStatus::NoOp);
    };

    SECTION("Reset")
    {
      submit(session.resetOrderAsync());
    }

    SECTION("Move")
    {
      auto const noOp = ao::test::requireValue(
        fixture.commandsFixture.runTask(session.moveBeforeAsync({fixture.first}, fixture.second)));
      REQUIRE(noOp.status == rt::AuthoringStatus::NoOp);
      REQUIRE(session.isCurrent());
      CHECK(invalidatedCount == 0);
      submit(session.moveBeforeAsync({fixture.first}, fixture.second));
    }

    CHECK_FALSE(session.isCurrent());
    CHECK(invalidatedCount == 1);
    CHECK(fixture.storedOrder().empty());
    CHECK(fixture.commandsFixture.library().authoringAvailability().libraryRevision == revision);
  }

  TEST_CASE("ListOrderAuthoringSession - pending submission outlives moved and destroyed facades", "[concurrency]")
  {
    STATIC_REQUIRE(std::is_nothrow_move_constructible_v<ListOrderAuthoringSession>);
    STATIC_REQUIRE_FALSE(std::is_copy_constructible_v<ListOrderAuthoringSession>);
    STATIC_REQUIRE_FALSE(std::is_move_assignable_v<ListOrderAuthoringSession>);

    auto fixture = PendingSessionFixture{};
    auto const viewId = fixture.open();
    auto const revision = fixture.commandsFixture.library().authoringAvailability().libraryRevision;
    REQUIRE(fixture.storedOrder().empty());
    std::size_t invalidatedCount = 0;
    auto invalidatedSubscription = async::Subscription{};
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = [&]
    {
      auto source = ao::test::requireValue(ListOrderAuthoringSession::begin(
        fixture.editing(), fixture.service, viewId, ao::test::englishMessageCatalog()));
      auto moved = std::move(source);
      invalidatedSubscription = moved.onInvalidated([&invalidatedCount] noexcept { ++invalidatedCount; });
      auto pending =
        fixture.commandsFixture.runtime().spawn(rt::test::flagCompletionAsync(completedPtr, moved.resetOrderAsync()));
      REQUIRE(fixture.executor.tryWaitUntilQueued());
      return pending;
    }();

    REQUIRE(fixture.workspace.setActivePresentation(rt::defaultTrackPresentationSpec(), {.recordHistory = false}));
    REQUIRE(fixture.executor.tryDrainUntil([&completedPtr] { return completedPtr->load(); }));
    auto const res = future.get();
    REQUIRE(res);
    CHECK(res->status == rt::AuthoringStatus::NoOp);
    CHECK(invalidatedCount == 1);
    CHECK(fixture.storedOrder().empty());
    CHECK(fixture.commandsFixture.library().authoringAvailability().libraryRevision == revision);

    REQUIRE(fixture.commandsFixture.runTask(
      fixture.commandsFixture.commands().createListAsync(rt::ListDraft{.name = "After cleanup"})));
    CHECK(invalidatedCount == 1);
  }
} // namespace ao::uimodel::test
