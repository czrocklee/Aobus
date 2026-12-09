// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/CoreRuntime.h>

#include "library/LibraryOwner.h"
#include "resource/ResourceByteReader.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/WritableMusicLibrary.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryDurability.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/utility/Path.h>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    std::uint64_t currentLibraryRevision(library::MusicLibrary const& library)
    {
      auto const transaction = library.readTransaction();
      return library.libraryRevision(transaction);
    }
  } // namespace

  struct CoreRuntime::Impl final
  {
    std::unique_ptr<async::Executor> executorPtr;
    async::Runtime asyncRuntime;
    library::MusicLibrary musicLibrary;
    LibraryChanges libraryChanges;
    std::optional<LibraryOwner> optLibrary;
    CompletionService completionService;
    TrackSourceCache trackSourceCache;
    NotificationService notificationService;
    ResourceByteReader resourceByteReader;
    TextOrderingPolicy const* textOrderingPolicy = nullptr;
    std::shared_ptr<TextOrderingPolicy const> updatedTextOrderingPolicyPtr;
    bool stopped = false;

    Impl(std::unique_ptr<async::Executor> execPtr,
         std::filesystem::path cacheDirectory,
         library::MusicLibrary&& library,
         async::Sleeper* sleeper,
         TextOrderingPolicy const* orderingPolicy,
         CompletionAliasPolicy const* aliasPolicy)
      : executorPtr{std::move(execPtr)}
      , asyncRuntime{*executorPtr, sleeper}
      , musicLibrary{std::move(library)}
      , libraryChanges{*executorPtr,
                       currentLibraryRevision(musicLibrary),
                       utility::pathToUtf8(musicLibrary.databasePath())}
      , completionService{musicLibrary, libraryChanges, orderingPolicy, aliasPolicy}
      // Partitioned smart-list membership scans borrow the async runtime's
      // worker pool; asyncRuntime is declared above and outlives the cache.
      , trackSourceCache{musicLibrary, libraryChanges, asyncRuntime.chunkRunner()}
      , notificationService{asyncRuntime}
      , resourceByteReader{asyncRuntime, musicLibrary, cacheDirectory}
      , textOrderingPolicy{orderingPolicy}
    {
    }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() { shutdown(); }

    LibraryOwner& libraryOwner() noexcept
    {
      AO_INVARIANT(optLibrary, "Core runtime library is not initialized");
      return *optLibrary;
    }

    void shutdown() noexcept
    {
      if (stopped)
      {
        return;
      }

      stopped = true;
      // Seal mutation/publication admission before callback resumption closes,
      // while workers can still release lane leases. Joining stops worker
      // execution before storage teardown; it does not reclaim every frame.
      if (optLibrary)
      {
        optLibrary->beginClosing();
      }

      asyncRuntime.requestStop();
      asyncRuntime.join();
    }
  };

  Result<CoreRuntime> CoreRuntime::create(std::unique_ptr<async::Executor> executorPtr,
                                          std::filesystem::path musicRoot,
                                          std::filesystem::path databasePath,
                                          std::filesystem::path cacheDirectory,
                                          std::uint64_t const musicLibraryPinnedMapBytes,
                                          LibraryDurability const musicLibraryDurability,
                                          async::Sleeper* const sleeper,
                                          TextOrderingPolicy const* const textOrderingPolicy,
                                          CompletionAliasPolicy const* const completionAliasPolicy,
                                          library::LibrarySchemaPolicy const schemaPolicy)
  {
    if (executorPtr == nullptr)
    {
      return makeError(Error::Code::InvalidInput, "CoreRuntime requires an executor");
    }

    auto storageRes =
      library::MusicLibrary::open(musicRoot,
                                  databasePath,
                                  library::MusicLibrary::Options{
                                    .pinnedMapBytes = musicLibraryPinnedMapBytes,
                                    .flushCommits = musicLibraryDurability == LibraryDurability::Durable,
                                    .schemaPolicy = schemaPolicy,
                                  });

    if (!storageRes)
    {
      return std::unexpected{storageRes.error()};
    }

    auto implPtr = std::make_unique<Impl>(std::move(executorPtr),
                                          std::move(cacheDirectory),
                                          std::move(*storageRes),
                                          sleeper,
                                          textOrderingPolicy,
                                          completionAliasPolicy);
    auto writerRes = library::WritableMusicLibrary::acquire(implPtr->musicLibrary);

    if (!writerRes)
    {
      return std::unexpected{writerRes.error()};
    }

    implPtr->optLibrary.emplace(implPtr->asyncRuntime, std::move(*writerRes), implPtr->libraryChanges);
    implPtr->trackSourceCache.reloadAllTracks();
    return CoreRuntime{std::move(implPtr)};
  }

  CoreRuntime::CoreRuntime(std::unique_ptr<Impl> implPtr)
    : _implPtr{std::move(implPtr)}
  {
  }
  CoreRuntime::~CoreRuntime() = default;
  CoreRuntime::CoreRuntime(CoreRuntime&& other) noexcept = default;

  void CoreRuntime::shutdown() noexcept
  {
    if (_implPtr)
    {
      _implPtr->shutdown();
    }
  }

  library::MusicLibrary const& CoreRuntime::musicLibrary() const noexcept
  {
    return _implPtr->musicLibrary;
  }

  Library const& CoreRuntime::library() const noexcept
  {
    return _implPtr->libraryOwner().library();
  }

  LibraryCommands& CoreRuntime::libraryCommands() noexcept
  {
    return _implPtr->libraryOwner().libraryCommands();
  }

  LibraryJobs& CoreRuntime::libraryJobs() noexcept
  {
    return _implPtr->libraryOwner().libraryJobs();
  }

  std::filesystem::path const& CoreRuntime::musicRoot() const noexcept
  {
    return _implPtr->musicLibrary.rootPath();
  }

  std::filesystem::path const& CoreRuntime::databasePath() const noexcept
  {
    return _implPtr->musicLibrary.databasePath();
  }

  CompletionService& CoreRuntime::completion() noexcept
  {
    return _implPtr->completionService;
  }

  TrackSourceCache& CoreRuntime::sources() noexcept
  {
    return _implPtr->trackSourceCache;
  }

  NotificationService& CoreRuntime::notifications() noexcept
  {
    return _implPtr->notificationService;
  }

  TextOrderingPolicy const* CoreRuntime::textOrderingPolicy() const noexcept
  {
    return _implPtr->textOrderingPolicy;
  }

  async::Runtime& CoreRuntime::async() noexcept
  {
    return _implPtr->asyncRuntime;
  }

  async::Task<Result<std::optional<std::vector<std::byte>>>> CoreRuntime::readResourceBytesForExportAsync(
    ResourceId const resourceId,
    std::stop_token const stopToken)
  {
    return _implPtr->resourceByteReader.readForExportAsync(resourceId, stopToken);
  }

  async::Task<Result<std::optional<std::vector<std::byte>>>> CoreRuntime::readInteractiveResourceBytesAsync(
    ResourceId const resourceId,
    std::stop_token const stopToken)
  {
    return _implPtr->resourceByteReader.readInteractiveAsync(resourceId, stopToken);
  }

  void CoreRuntime::setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr)
  {
    AO_EXPECTS(_implPtr->executorPtr->isCurrent(), "CoreRuntime ordering update invoked off the executor thread");
    _implPtr->completionService.setTextOrderingPolicy(policyPtr);
    _implPtr->updatedTextOrderingPolicyPtr = std::move(policyPtr);
    _implPtr->textOrderingPolicy = _implPtr->updatedTextOrderingPolicyPtr.get();
  }
} // namespace ao::rt
