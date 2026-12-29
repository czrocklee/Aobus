// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "cli/CliRuntime.h"

#include "library/testing/MusicLibraryTestSupport.h"
#include "testing/TestFixtureSupport.h"
#include <ao/async/Executor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/CoreRuntime.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibraryDurability.h>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace ao::cli::test
{
  namespace
  {
    void initialize(CliRuntime& cli, ao::test::TempDir const& temp)
    {
      cli.options().root = temp.path();
      REQUIRE(cli.initializeLibrary(library::InitializationMode::Apply) == library::InitializationStatus::Initialized);
    }

    struct ThreadHopResult final
    {
      std::thread::id workerThread;
      std::thread::id callbackThread;
    };

    async::Task<ThreadHopResult> workerRoundTripAsync(async::Runtime* runtime)
    {
      co_await runtime->resumeOnWorkerAsync();
      auto const workerThread = std::this_thread::get_id();
      co_await runtime->resumeOnCallbackExecutorAsync();
      co_return ThreadHopResult{.workerThread = workerThread, .callbackThread = std::this_thread::get_id()};
    }

    async::Task<void> failOnWorkerAsync(async::Runtime* runtime)
    {
      co_await runtime->resumeOnWorkerAsync();
      throw std::runtime_error{"worker task failed"};
    }

    async::Task<void> markTaskStartedAsync(std::shared_ptr<std::atomic_bool> startedPtr)
    {
      startedPtr->store(true);
      co_return;
    }
  } // namespace

  TEST_CASE("CliRuntime - committedRevision reports the latest of two commits in one invocation")
  {
    auto const temp = ao::test::TempDir{};
    auto out = std::ostringstream{};
    auto err = std::ostringstream{};
    auto cli = CliRuntime{
      out, err, library::test::kTestMusicLibraryMapBytes, rt::LibraryDurability::Durable, temp.path() / "cache"};
    initialize(cli, temp);
    CHECK_FALSE(cli.committedRevision());
    REQUIRE(cli.initializeLibrary(library::InitializationMode::Preview) ==
            library::InitializationStatus::AlreadyInitialized);
    auto const& ml = cli.musicLibrary();
    auto const opening = ml.libraryRevision(ml.readTransaction());
    CHECK_FALSE(cli.committedRevision());

    auto& commands = cli.core().libraryCommands();
    REQUIRE(cli.runTask(commands.createListAsync(rt::ListDraft{.name = "First"})));
    REQUIRE(cli.runTask(commands.createListAsync(rt::ListDraft{.name = "Second"})));

    auto const latest = ml.libraryRevision(ml.readTransaction());
    REQUIRE(latest == opening + 2);
    CHECK(cli.committedRevision() == latest);
  }

  TEST_CASE("CliRuntime - runTask returns worker completion on the CLI owner thread", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto out = std::ostringstream{};
    auto err = std::ostringstream{};
    auto cli = CliRuntime{out, err, library::test::kTestMusicLibraryMapBytes};
    initialize(cli, temp);
    auto const ownerThread = std::this_thread::get_id();
    auto& asyncRuntime = cli.core().async();

    auto const result = cli.runTask(workerRoundTripAsync(&asyncRuntime));

    CHECK(result.workerThread != ownerThread);
    CHECK(result.callbackThread == ownerThread);
  }

  TEST_CASE("CliRuntime - runTask rethrows worker failure on the CLI owner thread", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto out = std::ostringstream{};
    auto err = std::ostringstream{};
    auto cli = CliRuntime{out, err, library::test::kTestMusicLibraryMapBytes};
    initialize(cli, temp);
    auto& asyncRuntime = cli.core().async();

    CHECK_THROWS_AS(cli.runTask(failOnWorkerAsync(&asyncRuntime)), std::runtime_error);
  }

  TEST_CASE("CliRuntime - runTask throws cancellation after an explicit stop")
  {
    auto const temp = ao::test::TempDir{};
    auto out = std::ostringstream{};
    auto err = std::ostringstream{};
    auto const startedPtr = std::make_shared<std::atomic_bool>(false);
    auto cli = CliRuntime{
      out, err, library::test::kTestMusicLibraryMapBytes, rt::LibraryDurability::Durable, temp.path() / "cache"};
    initialize(cli, temp);
    cli.core().async().requestStop();

    CHECK_THROWS_AS(cli.runTask(markTaskStartedAsync(startedPtr)), async::OperationCancelled);
    CHECK_FALSE(startedPtr->load());
  }

  TEST_CASE("CliRuntime - teardown drains callbacks queued by a foreign producer", "[concurrency]")
  {
    auto const temp = ao::test::TempDir{};
    auto out = std::ostringstream{};
    auto err = std::ostringstream{};
    bool callbackRan = false;

    {
      auto cli = CliRuntime{out, err, library::test::kTestMusicLibraryMapBytes};
      initialize(cli, temp);
      auto& callbackExecutor = cli.core().async().callbackExecutor();
      auto producer = std::jthread{[&] { callbackExecutor.dispatch([&] { callbackRan = true; }); }};
      producer.join();

      CHECK_FALSE(callbackRan);
    }

    CHECK(callbackRan);
  }
} // namespace ao::cli::test
