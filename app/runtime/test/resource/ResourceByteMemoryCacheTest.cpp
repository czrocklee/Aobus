// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/resource/ResourceByteMemoryCache.h>

#include "async/testing/AsyncTestSupport.h"
#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/MusicLibraryTestSupport.h"
#include "library/testing/ResourceStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/resource/ResourceByteDiskCache.h"
#include "runtime/resource/ResourceByteReader.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/ResourceStore.h>
#include <ao/rt/AppRuntime.h>
#include <ao/rt/ConfigStore.h>
#include <ao/rt/CoreRuntime.h>
#include <ao/rt/Log.h>
#include <ao/rt/library/LibraryPaths.h>
#include <ao/rt/resource/ResourceBytes.h>
#include <ao/utility/Sha256.h>

#include <boost/asio/error.hpp>
#include <boost/system/system_error.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <gsl-lite/gsl-lite.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    // Declare before the runtime so unwinding joins its workers before logger shutdown.
    class ScopedWarningLog final
    {
    public:
      ScopedWarningLog()
      {
        Log::shutdown(); // initialize() preserves an already-active process logger and its output directory.
        Log::initialize(LogLevel::Warn, _directory.path(), LogConsoleMode::Disabled);
      }
      ~ScopedWarningLog() { Log::shutdown(); }

      ScopedWarningLog(ScopedWarningLog const&) = delete;
      ScopedWarningLog& operator=(ScopedWarningLog const&) = delete;
      ScopedWarningLog(ScopedWarningLog&&) = delete;
      ScopedWarningLog& operator=(ScopedWarningLog&&) = delete;

      // Call only after the runtime workers have joined. Shutdown flushes the async logger.
      std::vector<std::string> finishAndReadWarnings() const
      {
        Log::shutdown();
        auto input = std::ifstream{_directory.path() / "app.log"};
        REQUIRE(input);
        auto line = std::string{};
        auto warnings = std::vector<std::string>{};

        while (std::getline(input, line))
        {
          if (line.contains("] [warning] app: "))
          {
            warnings.push_back(line);
          }
        }

        REQUIRE(input.eof());
        return warnings;
      }

    private:
      ao::test::TempDir _directory;
    };

    class RuntimeOwner final
    {
    public:
      RuntimeOwner()
      {
        auto executorPtr = std::make_unique<QueuedExecutor>();
        _executor = executorPtr.get();
        _runtimePtr = std::make_shared<CoreRuntime>(
          ao::test::requireValue(CoreRuntime::create(std::move(executorPtr),
                                                     _tempDir.path(),
                                                     LibraryPaths{_tempDir.path()}.databasePath(),
                                                     _tempDir.path() / "cache",
                                                     library::test::kTestMusicLibraryMapBytes)));
      }

      ~RuntimeOwner()
      {
        _runtimePtr->async().requestStop();
        _runtimePtr->async().join();
      }

      RuntimeOwner(RuntimeOwner const&) = delete;
      RuntimeOwner& operator=(RuntimeOwner const&) = delete;
      RuntimeOwner(RuntimeOwner&&) = delete;
      RuntimeOwner& operator=(RuntimeOwner&&) = delete;

      QueuedExecutor& executor() const noexcept { return *_executor; }
      std::shared_ptr<CoreRuntime> const& runtimePtr() const noexcept { return _runtimePtr; }

    private:
      ao::test::TempDir _tempDir;
      QueuedExecutor* _executor = nullptr;
      std::shared_ptr<CoreRuntime> _runtimePtr;
    };

    ResourceId writeResource(std::filesystem::path const& musicRoot,
                             std::filesystem::path const& databasePath,
                             std::span<std::byte const> const bytes)
    {
      auto library = library::test::makeTestMusicLibrary(musicRoot, databasePath);
      auto transaction = library::test::writeTransaction(library);
      auto res = library::test::physicalWriter(library.resources(), transaction).create(bytes);
      REQUIRE(res);
      REQUIRE(transaction.commit());
      return *res;
    }

    /// The row names content and holds none, so a read has to find it somewhere.
    /// The derived cache is the tier that needs no media file.
    void installCacheEntry(std::filesystem::path const& cacheRoot, std::span<std::byte const> bytes)
    {
      auto const cache = ResourceByteDiskCache{ResourceByteDiskCache::Config{
        .directory = coverCacheDirectory(cacheRoot),
        .maximumEntryBytes = kMaximumInteractiveResourceBytes,
      }};
      cache.store(utility::computeSha256(bytes), bytes);
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> waitForReleaseAsync(
      AsyncTestState<std::size_t> readCount,
      AsyncBarrier* release,
      std::vector<std::byte> bytes,
      std::stop_token const stopToken)
    {
      readCount.increment();
      release->wait();
      async::throwIfStopRequested(stopToken);
      co_return std::optional{std::move(bytes)};
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> readAfterReleaseAsync(
      AsyncTestState<std::size_t> readCount,
      AsyncBarrier* release,
      std::vector<std::byte> bytes,
      ResourceId /*resourceId*/,
      std::stop_token const stopToken)
    {
      return waitForReleaseAsync(std::move(readCount), release, std::move(bytes), stopToken);
    }

    enum class ReadFailure : std::uint8_t
    {
      ReturnedError,
      TaskBoostException,
      InvocationBoostException,
      InvocationException,
    };

    struct InjectedReaderException final
    {};

    [[noreturn]] void throwBoostReadFailure()
    {
      throw boost::system::system_error{boost::asio::error::connection_reset};
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> failReadAsync(ReadFailure const failure)
    {
      if (failure == ReadFailure::TaskBoostException)
      {
        throwBoostReadFailure();
      }

      co_return makeFailure(Error::Code::IoError, "injected resource read failure");
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> returnBytesAsync(std::vector<std::byte> bytes)
    {
      co_return std::optional{std::move(bytes)};
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> readCustomBytesAsync(std::vector<std::byte> bytes,
                                                                                    ResourceId /*resourceId*/,
                                                                                    std::stop_token /*stopToken*/)
    {
      return returnBytesAsync(std::move(bytes));
    }

    [[noreturn]] void throwReadCancellation(bool const nativeAsio)
    {
      if (nativeAsio)
      {
        throw boost::system::system_error{boost::asio::error::operation_aborted};
      }

      async::throwOperationCancelled();
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> cancelReadAsync(bool const nativeAsio)
    {
      throwReadCancellation(nativeAsio);
      co_return std::nullopt;
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> readAcrossRebindTaskAsync(
      AsyncTestState<std::size_t> readCount,
      AsyncTestState<bool> firstReadReleased,
      AsyncBarrier* release,
      std::stop_token const stopToken)
    {
      if (auto const attempt = readCount.increment(); attempt == 1)
      {
        release->wait();
        firstReadReleased.set(true);
        async::throwIfStopRequested(stopToken);
      }

      co_return std::optional{std::vector{std::byte{0x21}, std::byte{0x22}}};
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> readAcrossRebindAsync(
      AsyncTestState<std::size_t> readCount,
      AsyncTestState<bool> firstReadReleased,
      AsyncBarrier* release,
      ResourceId /*resourceId*/,
      std::stop_token const stopToken)
    {
      return readAcrossRebindTaskAsync(std::move(readCount), std::move(firstReadReleased), release, stopToken);
    }

    async::Task<Result<std::optional<std::vector<std::byte>>>> readSizedBytesAsync(
      AsyncTestState<std::size_t> readCount,
      bool const oversizedFourthResource,
      ResourceId const resourceId,
      std::stop_token /*stopToken*/)
    {
      readCount.increment();
      auto const byteCount = oversizedFourthResource && resourceId == ResourceId{4} ? std::size_t{6} : std::size_t{2};
      co_return std::optional{std::vector<std::byte>(byteCount, std::byte{0x4A})};
    }

    std::vector<std::byte> requestAndWait(ResourceByteMemoryCache& cache,
                                          RuntimeOwner const& owner,
                                          ResourceId const resourceId)
    {
      auto received = std::vector<std::byte>{};
      bool completed = false;
      auto request = cache.request(resourceId,
                                   [&](ResourceBytes bytes)
                                   {
                                     received.assign(bytes.view().begin(), bytes.view().end());
                                     completed = true;
                                   });

      if (!completed)
      {
        REQUIRE(request);
        REQUIRE(owner.executor().tryDrainUntil([&] { return completed; }));
      }

      return received;
    }
  } // namespace

  TEST_CASE("ResourceByteMemoryCache - default runtime read delivers exact bytes on the callback executor",
            "[concurrency]")
  {
    auto const tempDir = ao::test::TempDir{};
    auto const paths = LibraryPaths{tempDir.path()};
    auto const expected = std::array{std::byte{0x10}, std::byte{0x20}, std::byte{0x30}};
    auto const resourceId = writeResource(tempDir.path(), paths.databasePath(), expected);
    installCacheEntry(tempDir.path() / "cache", expected);
    auto executorPtr = std::make_unique<QueuedExecutor>();
    auto* const executor = executorPtr.get();
    auto owner = ao::test::requireValue(AppRuntimeOwner::open(AppRuntimeDependencies{
      .executorPtr = std::move(executorPtr),
      .musicRoot = tempDir.path(),
      .databasePath = paths.databasePath(),
      .cacheDirectory = tempDir.path() / "cache",
      .musicLibraryPinnedMapBytes = library::test::kTestMusicLibraryMapBytes,
      .workspaceConfigStorePtr = std::make_unique<ConfigStore>(tempDir.path() / "workspace.yaml"),
    }));
    auto received = std::vector<std::byte>{};
    bool callbackOnExecutor = false;
    auto request = owner.runtime().resourceBytes().request(resourceId,
                                                           [&](ResourceBytes bytes)
                                                           {
                                                             received.assign(bytes.view().begin(), bytes.view().end());
                                                             callbackOnExecutor = executor->isCurrent();
                                                           });

    REQUIRE(request);
    REQUIRE(executor->tryDrainUntil([&] { return received.size() == expected.size(); }));
    CHECK(received == std::vector<std::byte>(expected.begin(), expected.end()));
    CHECK(callbackOnExecutor);

    owner.shutdown();
  }

  TEST_CASE("ResourceByteMemoryCache - equal requests share one read and cache immutable bytes", "[concurrency]")
  {
    auto release = AsyncBarrier{};
    auto const owner = RuntimeOwner{};
    auto const releaseGuard = gsl_lite::finally([&] { release.release(); });
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto const expected = std::vector{std::byte{0x31}, std::byte{0x32}};
    auto cache = ResourceByteMemoryCache{
      owner.runtimePtr()->async(), std::bind_front(readAfterReleaseAsync, readCount, &release, expected)};
    auto callbackOrder = std::vector<std::int32_t>{};
    auto received = std::vector<std::vector<std::byte>>{};
    auto first = cache.request(ResourceId{7},
                               [&](ResourceBytes bytes)
                               {
                                 callbackOrder.push_back(1);
                                 received.emplace_back(bytes.view().begin(), bytes.view().end());
                               });
    REQUIRE(first);
    REQUIRE(readCount.tryWaitUntil(1));
    auto second = cache.request(ResourceId{7},
                                [&](ResourceBytes bytes)
                                {
                                  callbackOrder.push_back(2);
                                  received.emplace_back(bytes.view().begin(), bytes.view().end());
                                });
    REQUIRE(second);
    CHECK(readCount.load() == 1);

    release.release();
    REQUIRE(owner.executor().tryDrainUntil([&] { return received.size() == 2; }));
    CHECK(callbackOrder == std::vector<std::int32_t>{1, 2});
    CHECK(received == std::vector<std::vector<std::byte>>{expected, expected});

    auto cached = cache.request(ResourceId{7},
                                [&](ResourceBytes bytes)
                                {
                                  callbackOrder.push_back(3);
                                  received.emplace_back(bytes.view().begin(), bytes.view().end());
                                });
    CHECK_FALSE(cached);
    CHECK(readCount.load() == 1);
    CHECK(callbackOrder == std::vector<std::int32_t>{1, 2, 3});
    CHECK(received.back() == expected);
  }

  TEST_CASE("ResourceByteMemoryCache - entry budget evicts the least recently used id")
  {
    auto const owner = RuntimeOwner{};
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto cache = ResourceByteMemoryCache{
      owner.runtimePtr()->async(), std::bind_front(readSizedBytesAsync, readCount, false), 2, 100};

    CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
    CHECK(readCount.load() == 2);

    CHECK(requestAndWait(cache, owner, ResourceId{3}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
    CHECK(readCount.load() == 4);
  }

  TEST_CASE("ResourceByteMemoryCache - invalid id starts no read and invokes no callback")
  {
    auto const owner = RuntimeOwner{};
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto cache =
      ResourceByteMemoryCache{owner.runtimePtr()->async(), std::bind_front(readSizedBytesAsync, readCount, false)};
    bool invalidCompleted = false;
    auto invalidRequest = cache.request(kInvalidResourceId, [&](ResourceBytes) { invalidCompleted = true; });
    CHECK_FALSE(invalidRequest);
    CHECK_FALSE(invalidCompleted);
    owner.runtimePtr()->async().requestStop();
    owner.runtimePtr()->async().join();
    CHECK(readCount.load() == 0);
    CHECK_FALSE(invalidCompleted);
  }

  TEST_CASE("ResourceByteMemoryCache - byte budget evicts entries and does not retain an oversized payload")
  {
    auto const owner = RuntimeOwner{};
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto cache =
      ResourceByteMemoryCache{owner.runtimePtr()->async(), std::bind_front(readSizedBytesAsync, readCount, true), 4, 5};

    CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{3}).size() == 2);
    CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
    CHECK(readCount.load() == 4);

    CHECK(requestAndWait(cache, owner, ResourceId{4}).size() == 6);
    CHECK(requestAndWait(cache, owner, ResourceId{4}).size() == 6);
    CHECK(readCount.load() == 6);
  }

  TEST_CASE("ResourceByteMemoryCache - zero capacities clamp to the smallest usable budgets")
  {
    auto const owner = RuntimeOwner{};
    auto const readCount = AsyncTestState<std::size_t>::create(0);

    SECTION("zero entries retains exactly one entry")
    {
      auto cache = ResourceByteMemoryCache{
        owner.runtimePtr()->async(), std::bind_front(readSizedBytesAsync, readCount, false), 0, 100};

      CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
      CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
      CHECK(readCount.load() == 1);
      CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
      CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 2);
      CHECK(readCount.load() == 3);
    }

    SECTION("zero bytes retains one byte but not a larger payload")
    {
      auto readBytes = [readCount](ResourceId const resourceId, std::stop_token const stopToken)
      {
        readCount.increment();
        auto const byteCount = resourceId == ResourceId{1} ? std::size_t{1} : std::size_t{2};
        return readCustomBytesAsync(std::vector<std::byte>(byteCount, std::byte{0x4A}), resourceId, stopToken);
      };
      auto cache = ResourceByteMemoryCache{owner.runtimePtr()->async(), std::move(readBytes), 4, 0};

      CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 1);
      CHECK(requestAndWait(cache, owner, ResourceId{1}).size() == 1);
      CHECK(readCount.load() == 1);
      CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
      CHECK(requestAndWait(cache, owner, ResourceId{2}).size() == 2);
      CHECK(readCount.load() == 3);
    }
  }

  TEST_CASE("ResourceByteMemoryCache - cached request completes synchronously")
  {
    auto const owner = RuntimeOwner{};
    auto const expected = std::vector{std::byte{0x23}, std::byte{0x24}};
    auto cache = ResourceByteMemoryCache{owner.runtimePtr()->async(), std::bind_front(readCustomBytesAsync, expected)};
    auto warmedBytes = ResourceBytes{};
    auto warmRequest = cache.request(ResourceId{73}, [&](ResourceBytes bytes) { warmedBytes = std::move(bytes); });

    REQUIRE(warmRequest);
    REQUIRE(owner.executor().tryDrainUntil([&] { return !warmedBytes.empty(); }));

    bool requestReturned = false;
    bool callbackBeforeReturn = false;
    std::size_t callbackCount = 0;
    auto retained = ResourceBytes{};
    auto cachedRequest = cache.request(ResourceId{73},
                                       [&](ResourceBytes bytes)
                                       {
                                         callbackBeforeReturn = !requestReturned;
                                         ++callbackCount;
                                         retained = std::move(bytes);
                                       });
    requestReturned = true;

    CHECK_FALSE(cachedRequest);
    CHECK(callbackBeforeReturn);
    CHECK(callbackCount == 1);
    CHECK(std::vector<std::byte>{retained.view().begin(), retained.view().end()} == expected);
  }

  TEST_CASE("ResourceByteMemoryCache - custom source delivers bytes that survive cache destruction", "[concurrency]")
  {
    auto const owner = RuntimeOwner{};
    auto const expected = std::vector{std::byte{0x27}, std::byte{0x28}};
    auto cachePtr = std::make_unique<ResourceByteMemoryCache>(
      owner.runtimePtr()->async(), std::bind_front(readCustomBytesAsync, expected));
    auto retained = ResourceBytes{};
    auto request = cachePtr->request(ResourceId{72}, [&](ResourceBytes bytes) { retained = std::move(bytes); });

    REQUIRE(request);
    REQUIRE(owner.executor().tryDrainUntil([&] { return !retained.empty(); }));
    auto const* storage = retained.view().data();
    cachePtr.reset();

    CHECK(std::vector<std::byte>{retained.view().begin(), retained.view().end()} == expected);
    CHECK(retained.view().data() == storage);
  }

  TEST_CASE("ResourceByteMemoryCache - retained bytes survive eviction and reloading the same id")
  {
    auto const owner = RuntimeOwner{};
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto const expected = std::vector{std::byte{0x27}, std::byte{0x28}};
    auto const other = std::vector{std::byte{0x51}, std::byte{0x52}};
    auto readBytes = [readCount, expected, other](ResourceId const resourceId, std::stop_token const stopToken)
    {
      readCount.increment();
      return readCustomBytesAsync(resourceId == ResourceId{1} ? expected : other, resourceId, stopToken);
    };
    auto cache = ResourceByteMemoryCache{owner.runtimePtr()->async(), std::move(readBytes), 1, 100};
    auto retained = ResourceBytes{};
    auto request = cache.request(ResourceId{1}, [&](ResourceBytes bytes) { retained = std::move(bytes); });
    REQUIRE(request);
    REQUIRE(owner.executor().tryDrainUntil([&] { return !retained.empty(); }));
    auto const* storage = retained.view().data();

    CHECK(requestAndWait(cache, owner, ResourceId{2}) == other);
    CHECK(std::vector<std::byte>{retained.view().begin(), retained.view().end()} == expected);
    CHECK(retained.view().data() == storage);
    CHECK(requestAndWait(cache, owner, ResourceId{1}) == expected);
    CHECK(readCount.load() == 3);
    CHECK(std::vector<std::byte>{retained.view().begin(), retained.view().end()} == expected);
    CHECK(retained.view().data() == storage);
  }

  TEST_CASE("ResourceByteMemoryCache - a failed read completes all waiters and permits a shared retry", "[concurrency]")
  {
    auto const failure = GENERATE(ReadFailure::ReturnedError,
                                  ReadFailure::TaskBoostException,
                                  ReadFailure::InvocationBoostException,
                                  ReadFailure::InvocationException);
    CAPTURE(failure);
    auto const log = ScopedWarningLog{};
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto const expected = std::vector{std::byte{0x41}, std::byte{0x42}};
    auto cache = ResourceByteMemoryCache{
      runtime,
      [failure, readCount, expected](ResourceId, std::stop_token)
      {
        if (readCount.increment() != 1)
        {
          return returnBytesAsync(expected);
        }

        if (failure == ReadFailure::InvocationException)
        {
          // The injection sentinel deliberately derives from nothing, proving
          // the cache propagates arbitrary exception types.
          // NOLINTNEXTLINE(bugprone-std-exception-baseclass)
          throw InjectedReaderException{};
        }

        if (failure == ReadFailure::InvocationBoostException)
        {
          throwBoostReadFailure();
        }

        return failReadAsync(failure);
      },
    };
    auto received = std::vector<std::vector<std::byte>>{};
    auto const request = [&]
    {
      return cache.request(
        ResourceId{8}, [&](ResourceBytes bytes) { received.emplace_back(bytes.view().begin(), bytes.view().end()); });
    };
    auto first = request();
    auto second = request();

    REQUIRE(first);
    REQUIRE(second);
    REQUIRE(executor.tryDrainUntil([&] { return received.size() >= 2; }));
    CHECK(readCount.load() == 1);
    CHECK(received == std::vector<std::vector<std::byte>>{{}, {}});
    received.clear();

    auto firstRetry = request();
    auto secondRetry = request();

    REQUIRE(firstRetry);
    REQUIRE(secondRetry);
    REQUIRE(executor.tryDrainUntil([&] { return received.size() >= 2; }));
    CHECK(readCount.load() == 2);
    CHECK(received == std::vector<std::vector<std::byte>>{expected, expected});

    if (failure != ReadFailure::ReturnedError)
    {
      runtime.join();
      auto const warnings = log.finishAndReadWarnings();
      REQUIRE(warnings.size() == 1);
      CHECK(warnings.front().contains("Resource byte reader failed for resource 8:"));
    }
  }

  TEST_CASE("ResourceByteMemoryCache - cancellation neither invokes a waiter nor logs a warning", "[concurrency]")
  {
    auto const cancelOnInvocation = GENERATE(false, true);
    auto const nativeAsio = GENERATE(false, true);
    CAPTURE(cancelOnInvocation, nativeAsio);
    auto const log = ScopedWarningLog{};
    auto executor = QueuedExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto const expected = std::vector{std::byte{0x41}};
    auto const readStarted = AsyncTestState<bool>::create(false);
    auto cache = ResourceByteMemoryCache{
      runtime,
      [cancelOnInvocation, nativeAsio, expected, readStarted](ResourceId id, std::stop_token)
      {
        if (id != ResourceId{9})
        {
          return returnBytesAsync(expected);
        }

        // Deliberately violate the ReadBytes stop-token contract to observe cancellation with live waiters.
        readStarted.set(true);

        if (cancelOnInvocation)
        {
          throwReadCancellation(nativeAsio);
        }

        return cancelReadAsync(nativeAsio);
      },
    };
    auto const callbackCount = AsyncTestState<std::size_t>::create(0);
    auto cancelled = cache.request(ResourceId{9}, [callbackCount](ResourceBytes) { callbackCount.increment(); });
    REQUIRE(cancelled);
    REQUIRE(readStarted.tryWaitUntil(true));

    // On the single worker any empty fallback would queue its delivery before
    // this later read. Keep callback admission open so it cannot hide a delivery.
    auto optReceived = std::optional<ResourceBytes>{};
    auto witness = cache.request(ResourceId{10}, [&](ResourceBytes bytes) { optReceived = std::move(bytes); });
    REQUIRE(witness);
    REQUIRE(executor.tryDrainUntil([&] { return optReceived.has_value(); }));
    CHECK(std::vector<std::byte>{optReceived->view().begin(), optReceived->view().end()} == expected);
    CHECK(callbackCount.load() == 0);
    runtime.join();
    CHECK(log.finishAndReadWarnings().empty());
  }

  TEST_CASE("ResourceByteMemoryCache - destruction fences an old flight from a same-id replacement", "[concurrency]")
  {
    auto release = AsyncBarrier{};
    auto const owner = RuntimeOwner{};
    auto const releaseGuard = gsl_lite::finally([&] { release.release(); });
    auto const readCount = AsyncTestState<std::size_t>::create(0);
    auto const firstReadReleased = AsyncTestState<bool>::create(false);
    auto const readBytes = std::bind_front(readAcrossRebindAsync, readCount, firstReadReleased, &release);
    auto cachePtr = std::make_unique<ResourceByteMemoryCache>(owner.runtimePtr()->async(), readBytes);
    auto callbackCount = AsyncTestState<std::size_t>::create(0);
    auto received = std::vector<std::byte>{};
    auto oldRequest = cachePtr->request(ResourceId{10}, [callbackCount](ResourceBytes) { callbackCount.increment(); });

    REQUIRE(oldRequest);
    REQUIRE(readCount.tryWaitUntil(1));
    cachePtr.reset();
    release.release();
    REQUIRE(firstReadReleased.tryWaitUntil(true));

    auto replacementCache = ResourceByteMemoryCache{owner.runtimePtr()->async(), readBytes};
    auto replacement = replacementCache.request(ResourceId{10},
                                                [&](ResourceBytes bytes)
                                                {
                                                  received.assign(bytes.view().begin(), bytes.view().end());
                                                  callbackCount.increment();
                                                });
    REQUIRE(replacement);
    REQUIRE(owner.executor().tryDrainUntil([&] { return callbackCount.load() == 1; }));
    CHECK(readCount.load() == 2);
    CHECK(received == std::vector<std::byte>{std::byte{0x21}, std::byte{0x22}});

    owner.runtimePtr()->async().requestStop();
    owner.runtimePtr()->async().join();
    CHECK(callbackCount.load() == 1);
  }
} // namespace ao::rt::test
