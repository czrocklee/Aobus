// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/resource/ResourceByteReader.h"

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/ResourceStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/resource/ResourceByteDiskCache.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/async/TaskFuture.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ResourceStore.h>
#include <ao/utility/Sha256.h>

#include <catch2/catch_test_macros.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    template<typename Library>
    concept CanBorrowForRead =
      std::constructible_from<ResourceByteReader, async::Runtime&, Library, std::filesystem::path const&>;

    static_assert(CanBorrowForRead<library::MusicLibrary&>);
    static_assert(!CanBorrowForRead<library::MusicLibrary&&>);
    static_assert(!CanBorrowForRead<library::MusicLibrary const&&>);

    constexpr auto kLargeResourceCompletionTimeout = std::chrono::seconds{10};

    auto guardReaderWork(async::Runtime& runtime, QueuedExecutor& executor)
    {
      return gsl_lite::finally(
        [&runtime, &executor]
        {
          runtime.requestStop();
          runtime.join();
          executor.drain();
        });
    }

    ResourceId writeResource(library::MusicLibrary& library, std::span<std::byte const> bytes)
    {
      auto transaction = library::test::writeTransaction(library);
      auto res = library::test::physicalWriter(library.resources(), transaction).create(bytes);
      REQUIRE(res);
      REQUIRE(transaction.commit());
      return *res;
    }

    /** Installs bytes through the same derived-cache tier a real session fills. */
    void installCacheEntry(std::filesystem::path const& cacheRoot, std::span<std::byte const> bytes)
    {
      auto const cache = ResourceByteDiskCache{ResourceByteDiskCache::Config{
        .directory = coverCacheDirectory(cacheRoot),
        .maximumEntryBytes = kMaximumInteractiveResourceBytes,
      }};
      cache.store(utility::computeSha256(bytes), bytes);
    }

    template<typename T>
    auto spawnFuture(async::Runtime& runtime,
                     async::Task<T> task,
                     std::shared_ptr<std::atomic_bool> const& completedPtr)
    {
      return runtime.spawn(flagCompletionAsync(completedPtr, std::move(task)));
    }

    bool isReady(std::shared_ptr<std::atomic_bool> const& completedPtr)
    {
      return completedPtr->load();
    }

    struct ReadObservation final
    {
      Result<std::optional<std::vector<std::byte>>> res;
      bool completedOnExecutor = false;
    };

    async::Task<ReadObservation> readResourceAndObserveExecutorAsync(ResourceByteReader* reader,
                                                                     async::Executor* executor,
                                                                     ResourceId const resourceId)
    {
      auto res = co_await reader->readInteractiveAsync(resourceId);
      co_return ReadObservation{.res = std::move(res), .completedOnExecutor = executor->isCurrent()};
    }

    template<typename T>
    async::Task<T> countCompletionAsync(std::shared_ptr<std::atomic<std::size_t>> counterPtr, async::Task<T> task)
    {
      auto valueRes = co_await std::move(task);
      counterPtr->fetch_add(1);
      co_return valueRes;
    }
  } // namespace

  TEST_CASE("ResourceByteReader - interactive reads return owned bytes on the callback executor", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const bytes = std::array{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}};
    auto const resourceId = writeResource(libraryFixture.library(), bytes);
    auto const cacheRoot = libraryFixture.root() / "cache";
    installCacheEntry(cacheRoot, bytes);
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor};
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), cacheRoot};
    auto const retireWork = guardReaderWork(runtime, executor);
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future =
      spawnFuture(runtime, readResourceAndObserveExecutorAsync(&reader, &executor, resourceId), completedPtr);

    REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
    auto observation = future.get();
    REQUIRE(observation.res);
    REQUIRE(*observation.res);
    CHECK(observation.completedOnExecutor);
    CHECK(**observation.res == std::vector<std::byte>{bytes.begin(), bytes.end()});
  }

  TEST_CASE("ResourceByteReader - absent resource identities yield no image")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const bytes = std::array{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}};
    auto const knownId = writeResource(libraryFixture.library(), bytes);
    auto const cacheRoot = libraryFixture.root() / "cache";
    installCacheEntry(cacheRoot, bytes);
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor};
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), cacheRoot};
    auto const retireWork = guardReaderWork(runtime, executor);
    auto knownRes = runQueuedTask(runtime, executor, reader.readInteractiveAsync(knownId));
    REQUIRE(knownRes);
    REQUIRE(*knownRes);
    CHECK(**knownRes == std::vector<std::byte>{bytes.begin(), bytes.end()});

    auto resourceId = kInvalidResourceId;

    SECTION("unknown valid id")
    {
      resourceId = ResourceId{987654};
      REQUIRE(resourceId != knownId);
    }

    SECTION("invalid sentinel")
    {
      resourceId = kInvalidResourceId;
    }

    auto res = runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId));
    REQUIRE(res);
    CHECK_FALSE(*res);
  }

  TEST_CASE("ResourceByteReader - interactive encoded-byte limit is exact")
  {
    // Full-size verification needs headroom on sanitizer hosts; this is a hang guard, not a latency assertion.
    constexpr auto kEncodedResourceCompletionTimeout = std::chrono::seconds{30};

    auto libraryFixture = MusicLibraryFixture{};
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor};
    auto const cacheRoot = libraryFixture.root() / "cache";
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), cacheRoot};
    auto const retireWork = guardReaderWork(runtime, executor);

    SECTION("bytes at the limit are returned")
    {
      auto bytes = std::vector<std::byte>(kMaximumInteractiveResourceBytes, std::byte{0x4A});
      auto const resourceId = writeResource(libraryFixture.library(), bytes);
      installCacheEntry(cacheRoot, bytes);
      auto res =
        runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId), kEncodedResourceCompletionTimeout);

      REQUIRE(res);
      REQUIRE(*res);
      CHECK((*res)->size() == kMaximumInteractiveResourceBytes);
      CHECK((*res)->front() == std::byte{0x4A});
      CHECK((*res)->back() == std::byte{0x4A});
    }

    SECTION("bytes above the limit are rejected before publication")
    {
      auto bytes = std::vector<std::byte>(kMaximumInteractiveResourceBytes + 1, std::byte{0x5B});
      auto const resourceId = writeResource(libraryFixture.library(), bytes);

      // The interactive cache refuses an entry no frontend may serve. Install it
      // through an administrative-sized cache so both public limits exercise the
      // same verified read.
      auto const oversizedCache = ResourceByteDiskCache{ResourceByteDiskCache::Config{
        .directory = coverCacheDirectory(cacheRoot),
        .maximumEntryBytes = bytes.size(),
      }};
      oversizedCache.store(utility::computeSha256(bytes), bytes);
      auto res =
        runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId), kEncodedResourceCompletionTimeout);

      REQUIRE_FALSE(res);
      CHECK(res.error().code == Error::Code::ValueTooLarge);

      auto exportRes =
        runQueuedTask(runtime, executor, reader.readForExportAsync(resourceId), kEncodedResourceCompletionTimeout);
      REQUIRE(exportRes);
      REQUIRE(*exportRes);
      CHECK((*exportRes)->size() == bytes.size());
    }
  }

  TEST_CASE("ResourceByteReader - a descriptor without cached bytes or a carrier yields no image")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const bytes = std::array{std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
    auto const resourceId = writeResource(libraryFixture.library(), bytes);
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor};
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), libraryFixture.root() / "cache"};
    auto const retireWork = guardReaderWork(runtime, executor);
    auto res = runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId));

    REQUIRE(res);
    CHECK_FALSE(*res);
  }

  TEST_CASE("ResourceByteReader - the carrier index is built lazily and rebuilt once per revision")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const bytes = std::array{std::byte{0xA1}, std::byte{0xB2}};
    auto const resourceId = writeResource(libraryFixture.library(), bytes);
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor};
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), libraryFixture.root() / "cache"};
    auto const retireWork = guardReaderWork(runtime, executor);

    CHECK(reader.carrierIndexBuildCount() == 0);
    REQUIRE(runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId)));
    CHECK(reader.carrierIndexBuildCount() == 1);

    SECTION("a second request at the same revision reuses the snapshot")
    {
      REQUIRE(runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId)));
      CHECK(reader.carrierIndexBuildCount() == 1);
    }

    SECTION("a request after the revision moves sees a new snapshot")
    {
      auto const revisionBytes = std::array{std::byte{0xEE}};
      std::ignore = writeResource(libraryFixture.library(), revisionBytes);
      REQUIRE(runQueuedTask(runtime, executor, reader.readInteractiveAsync(resourceId)));
      CHECK(reader.carrierIndexBuildCount() == 2);
    }
  }

  TEST_CASE("ResourceByteReader - one stale stamp costs one index build across several workers", "[concurrency]")
  {
    constexpr std::size_t kRequestCount = 50;
    auto libraryFixture = MusicLibraryFixture{};
    auto const bytes = std::array{std::byte{0xC3}, std::byte{0xD4}};
    auto const resourceId = writeResource(libraryFixture.library(), bytes);
    auto executor = QueuedExecutor{};

    // This observes the multiple-worker row of the concurrency matrix. The
    // internal rebuild mutex remains the mechanism guaranteeing one publication.
    auto runtime = async::Runtime{executor, 4};
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), libraryFixture.root() / "cache"};
    auto const retireWork = guardReaderWork(runtime, executor);
    auto completedCountPtr = std::make_shared<std::atomic<std::size_t>>(0);
    auto futures = std::vector<async::TaskFuture<Result<std::optional<std::vector<std::byte>>>>>{};
    futures.reserve(kRequestCount);

    for (std::size_t request = 0; request < kRequestCount; ++request)
    {
      futures.push_back(
        runtime.spawn(countCompletionAsync(completedCountPtr, reader.readInteractiveAsync(resourceId))));
    }

    REQUIRE(executor.tryDrainUntil(
      [&completedCountPtr] { return completedCountPtr->load() == kRequestCount; }, kLargeResourceCompletionTimeout));

    for (auto& future : futures)
    {
      REQUIRE(future.get());
    }

    CHECK(reader.carrierIndexBuildCount() == 1);
  }

  TEST_CASE("ResourceByteReader - cancelling an interactive read suppresses completion", "[concurrency]")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const bytes = std::array{std::byte{0x01}, std::byte{0x02}};
    auto const resourceId = writeResource(libraryFixture.library(), bytes);
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor};
    auto reader = ResourceByteReader{runtime, libraryFixture.library(), {}};
    auto const retireWork = guardReaderWork(runtime, executor);
    auto stopSource = std::stop_source{};
    auto completedPtr = std::make_shared<std::atomic_bool>(false);
    auto future = spawnFuture(runtime, reader.readInteractiveAsync(resourceId, stopSource.get_token()), completedPtr);
    executor.checkQueued();

    REQUIRE(stopSource.request_stop());
    REQUIRE(executor.tryDrainUntil([&completedPtr] { return isReady(completedPtr); }));
    CHECK_THROWS_AS(std::ignore = future.get(), async::OperationCancelled);
  }
} // namespace ao::rt::test
