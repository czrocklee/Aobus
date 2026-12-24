// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/library/LibraryScanController.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "audio/testing/AudioFixtureSupport.h"
#include "i18n/testing/MessageCatalogTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include "tui/app/LibraryStartup.h"
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/AudioIdentityIndex.h>
#include <ao/rt/library/LibraryJobs.h>
#include <ao/uimodel/library/task/LibraryScanOutcome.h>
#include <ao/uimodel/status/activity/ActivityPresentationText.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui::test
{
  namespace
  {
    std::unique_ptr<async::Executor> makeQueuedExecutor(rt::test::QueuedExecutor*& executor)
    {
      auto ownerPtr = std::make_unique<rt::test::QueuedExecutor>();
      executor = ownerPtr.get();
      return ownerPtr;
    }

    std::string lastMessage(rt::NotificationService const& notifications)
    {
      auto const feed = notifications.feed();
      REQUIRE_FALSE(feed.entries.empty());
      return std::get<std::string>(feed.entries.back().message);
    }

    async::Task<uimodel::LibraryScanOutcome> waitThenOutcomeAsync(async::Runtime* const runtime,
                                                                  uimodel::LibraryScanOutcome outcome,
                                                                  std::stop_token const stopToken)
    {
      co_await runtime->sleepForAsync(std::chrono::seconds{30}, stopToken);
      co_return outcome;
    }

    struct ScanFixture final
    {
      ao::test::TempDir tempDir{};
      std::unique_ptr<rt::test::ControlledSleeper> sleeperPtr = std::make_unique<rt::test::ControlledSleeper>();
      rt::test::QueuedExecutor* executor = nullptr;
      std::unique_ptr<rt::AppRuntimeOwner> runtimeOwnerPtr{
        rt::test::makeRuntime(tempDir, makeQueuedExecutor(executor), nullptr, sleeperPtr.get()),
      };
      rt::AppRuntime& runtime = runtimeOwnerPtr->runtime();

      LibraryScanController makeController(LibraryScanController::ScanTask scan) const
      {
        return LibraryScanController{
          runtime.async(), runtime.notifications(), ao::test::englishMessageCatalog(), std::move(scan)};
      }
    };
  } // namespace

  TEST_CASE("LibraryStartup - only an accepted initial scan starts the controller")
  {
    auto const fixture = ScanFixture{};
    auto controller = fixture.makeController([](std::stop_token const) -> async::Task<uimodel::LibraryScanOutcome>
                                             { co_return uimodel::LibraryScanOutcome{}; });

    dispatchInitialScan(InitialScan::Skip, controller);
    REQUIRE(controller.phase() == LibraryScanController::Phase::Idle);
    dispatchInitialScan(InitialScan::Start, controller);
    CHECK(controller.phase() == LibraryScanController::Phase::Running);
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));
  }

  TEST_CASE("LibraryScanController - a finished scan presents its real outcome")
  {
    auto fixture = ScanFixture{};
    auto controller = fixture.makeController(
      [](std::stop_token const) -> async::Task<uimodel::LibraryScanOutcome>
      {
        co_return uimodel::LibraryScanOutcome{
          .verdict = uimodel::LibraryScanVerdict::Complete,
          .summary = {.newCount = 2},
        };
      });

    controller.start();
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));

    CHECK(controller.phase() == LibraryScanController::Phase::Idle);
    CHECK(lastMessage(fixture.runtime.notifications()) ==
          uimodel::formatLibraryScanMessage(
            ao::test::englishMessageCatalog(),
            {.verdict = uimodel::LibraryScanVerdict::Complete, .summary = {.newCount = 2}}));
  }

  TEST_CASE("LibraryScanController - start while running posts a transient already-running notice", "[concurrency]")
  {
    auto fixture = ScanFixture{};
    auto* const runtime = &fixture.runtime.async();
    auto controller = fixture.makeController([runtime](std::stop_token const stopToken)
                                             { return waitThenOutcomeAsync(runtime, {}, stopToken); });

    controller.start();
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    CHECK(controller.phase() == LibraryScanController::Phase::Running);

    controller.start();
    CHECK(lastMessage(fixture.runtime.notifications()) == "A library scan is already running");
    CHECK(fixture.runtime.notifications().feed().entries.back().lifetime.kind() ==
          rt::NotificationLifetimeKind::Transient);

    controller.retire();
    REQUIRE(fixture.sleeperPtr->tryWaitForCancellation(0));
    fixture.executor->drain();
    CHECK(controller.phase() == LibraryScanController::Phase::Retired);
  }

  TEST_CASE("LibraryScanController - start while cancelling posts a cancellation-in-progress notice", "[concurrency]")
  {
    auto fixture = ScanFixture{};
    auto* const runtime = &fixture.runtime.async();
    auto controller = fixture.makeController([runtime](std::stop_token const stopToken)
                                             { return waitThenOutcomeAsync(runtime, {}, stopToken); });

    controller.start();
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    controller.cancel();
    CHECK(controller.phase() == LibraryScanController::Phase::Cancelling);

    controller.start();
    CHECK(lastMessage(fixture.runtime.notifications()) == "Scan cancellation is already in progress");

    REQUIRE(fixture.sleeperPtr->tryWaitForCancellation(0));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));
  }

  TEST_CASE("LibraryScanController - cancellation is silent and returns to Idle", "[concurrency]")
  {
    auto fixture = ScanFixture{};
    auto* const runtime = &fixture.runtime.async();
    auto controller = fixture.makeController(
      [runtime](std::stop_token const stopToken)
      { return waitThenOutcomeAsync(runtime, {.verdict = uimodel::LibraryScanVerdict::Complete}, stopToken); });

    controller.start();
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    controller.cancel();
    REQUIRE(fixture.sleeperPtr->tryWaitForCancellation(0));
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));

    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("LibraryScanController - a real outcome that wins the cancel race is still presented", "[concurrency]")
  {
    auto fixture = ScanFixture{};
    auto controller = fixture.makeController(
      [](std::stop_token const) -> async::Task<uimodel::LibraryScanOutcome>
      { co_return uimodel::LibraryScanOutcome{.verdict = uimodel::LibraryScanVerdict::Failed}; });

    controller.start();
    controller.cancel();
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));

    CHECK(lastMessage(fixture.runtime.notifications()) ==
          uimodel::formatLibraryScanMessage(
            ao::test::englishMessageCatalog(), {.verdict = uimodel::LibraryScanVerdict::Failed}));
  }

  TEST_CASE("LibraryScanController - retire suppresses late presentation", "[concurrency]")
  {
    auto fixture = ScanFixture{};
    auto* const runtime = &fixture.runtime.async();
    auto controller = fixture.makeController(
      [runtime](std::stop_token const stopToken)
      { return waitThenOutcomeAsync(runtime, {.verdict = uimodel::LibraryScanVerdict::Complete}, stopToken); });

    controller.start();
    REQUIRE(fixture.sleeperPtr->tryWaitForCallCount(1));
    controller.retire();
    REQUIRE(fixture.sleeperPtr->tryWaitForCancellation(0));
    fixture.executor->drain();

    CHECK(controller.phase() == LibraryScanController::Phase::Retired);
    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("LibraryScanController - cancel and start are no-ops after retire", "[concurrency]")
  {
    auto fixture = ScanFixture{};
    auto controller = fixture.makeController([](std::stop_token const) -> async::Task<uimodel::LibraryScanOutcome>
                                             { co_return uimodel::LibraryScanOutcome{}; });

    controller.retire();
    controller.start();
    controller.cancel();
    fixture.executor->drain();

    CHECK(controller.phase() == LibraryScanController::Phase::Retired);
    CHECK(fixture.runtime.notifications().feed().entries.empty());
  }

  TEST_CASE("LibraryScanController - production scan applies eagerly and leaves no identity backfill")
  {
    auto fixture = ScanFixture{};
    std::filesystem::copy_file(
      audio::test::requireAudioFixture("basic_metadata.flac"), fixture.runtime.musicRoot() / "song.flac");
    auto& jobs = fixture.runtimeOwnerPtr->libraryJobs();
    auto const& progress = fixture.runtime.jobProgress();
    auto& notifications = fixture.runtime.notifications();
    auto const& catalog = ao::test::englishMessageCatalog();
    auto const activity = uimodel::ActivityStatusViewModel{notifications, catalog, {}, {.libraryJobs = &progress}};
    auto controller = LibraryScanController{fixture.runtime.async(), jobs, notifications, catalog};
    std::int32_t finishedCount = 0;
    auto const progressFinishedSub = progress.onProgressFinished([&finishedCount](auto const&) { ++finishedCount; });

    controller.start();
    // No planning progress can arrive until the callback executor is driven.
    controller.start();
    CHECK(activity.viewState().compact.text == "A library scan is already running");
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));
    fixture.executor->drain();
    REQUIRE(controller.phase() == LibraryScanController::Phase::Idle);
    CHECK(finishedCount == 2); // One plan and one apply.
    CHECK(lastMessage(notifications) ==
          uimodel::formatLibraryScanMessage(
            catalog, {.verdict = uimodel::LibraryScanVerdict::Complete, .summary = {.newCount = 1}}));

    controller.start();
    REQUIRE(fixture.executor->tryDrainUntil([&] { return controller.phase() == LibraryScanController::Phase::Idle; }));
    CHECK(finishedCount == 3); // Only the explicitly requested up-to-date plan was added.
    CHECK(lastMessage(notifications) ==
          uimodel::formatLibraryScanMessage(catalog, {.verdict = uimodel::LibraryScanVerdict::UpToDate}));

    auto const backfillRes = rt::test::runRuntimeTask(fixture.runtime, jobs.backfillAudioIdentityAsync());
    REQUIRE(backfillRes);
    CHECK(backfillRes->completedCount == 0);
    CHECK(backfillRes->skippedCount == 0);
    CHECK(backfillRes->failureCount == 0);
  }
} // namespace ao::tui::test
