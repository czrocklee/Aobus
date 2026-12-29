// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/CoreRuntime.h>

#include "runtime/library/LibrarySession.h"
#include "runtime/resource/ResourceByteReader.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryInitialization.h>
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

  LibrarySession::LibrarySession(async::Runtime& runtime,
                                 library::WritableMusicLibrary writer,
                                 TextOrderingPolicy const* orderingPolicy,
                                 CompletionAliasPolicy const* aliasPolicy)
    : LibrarySession{runtime, writer.library(), std::move(writer), orderingPolicy, aliasPolicy}
  {
  }

  LibrarySession::LibrarySession(async::Runtime& runtime,
                                 library::MusicLibrary& storage,
                                 library::WritableMusicLibrary&& writer,
                                 TextOrderingPolicy const* orderingPolicy,
                                 CompletionAliasPolicy const* aliasPolicy)
    : changes{runtime.callbackExecutor(), currentLibraryRevision(storage), utility::pathToUtf8(storage.databasePath())}
    , owner{runtime, std::move(writer), changes}
    , completion{storage, changes, orderingPolicy, aliasPolicy, &runtime}
    , sources{storage, changes, runtime.chunkRunner()}
  {
    sources.reloadAllTracks();
  }

  struct CoreRuntime::Impl final
  {
    std::unique_ptr<async::Executor> executorPtr;
    async::Runtime asyncRuntime;
    library::MusicLibrary musicLibrary;
    std::optional<LibrarySession> optLibrarySession;
    NotificationService notificationService;
    ResourceByteReader resourceByteReader;
    TextOrderingPolicy const* textOrderingPolicy = nullptr;
    std::shared_ptr<TextOrderingPolicy const> updatedTextOrderingPolicyPtr;
    bool stopped = false;

    Impl(std::unique_ptr<async::Executor> execPtr,
         std::filesystem::path cacheDirectory,
         library::MusicLibrary&& library,
         async::Sleeper* sleeper,
         TextOrderingPolicy const* orderingPolicy)
      : executorPtr{std::move(execPtr)}
      , asyncRuntime{*executorPtr, sleeper}
      , musicLibrary{std::move(library)}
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

    LibrarySession& librarySession() noexcept
    {
      AO_INVARIANT(optLibrarySession, "Core runtime library is not initialized");
      return *optLibrarySession;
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
      if (optLibrarySession)
      {
        optLibrarySession->owner.beginClosing();
        optLibrarySession->completion.stopQuickPreparation();
      }

      asyncRuntime.requestStop();
      asyncRuntime.join();
    }
  };

  Result<library::InitializationStatus> CoreRuntime::initializeLibrary(std::filesystem::path databasePath,
                                                                       library::InitializationMode const mode,
                                                                       std::uint64_t const musicLibraryPinnedMapBytes,
                                                                       LibraryDurability const musicLibraryDurability)
  {
    return library::MusicLibrary::initialize(std::move(databasePath),
                                             mode,
                                             {
                                               .pinnedMapBytes = musicLibraryPinnedMapBytes,
                                               .flushCommits = musicLibraryDurability == LibraryDurability::Durable,
                                             });
  }

  Result<CoreRuntime> CoreRuntime::create(std::unique_ptr<async::Executor> executorPtr,
                                          std::filesystem::path musicRoot,
                                          std::filesystem::path databasePath,
                                          std::filesystem::path cacheDirectory,
                                          std::uint64_t const musicLibraryPinnedMapBytes,
                                          LibraryDurability const musicLibraryDurability,
                                          async::Sleeper* const sleeper,
                                          TextOrderingPolicy const* const textOrderingPolicy,
                                          CompletionAliasPolicy const* const completionAliasPolicy,
                                          library::LibrarySchemaPolicy const schemaPolicy,
                                          library::InitialLibraryCatalog* initialCatalog)
  {
    if (initialCatalog != nullptr)
    {
      *initialCatalog = library::InitialLibraryCatalog::Unchecked;
    }

    if (executorPtr == nullptr)
    {
      return makeFailure(Error::Code::InvalidInput, "CoreRuntime requires an executor");
    }

    auto storageRes =
      library::MusicLibrary::open(musicRoot,
                                  databasePath,
                                  library::MusicLibrary::Options{
                                    .pinnedMapBytes = musicLibraryPinnedMapBytes,
                                    .flushCommits = musicLibraryDurability == LibraryDurability::Durable,
                                    .schemaPolicy = schemaPolicy,
                                  },
                                  initialCatalog);

    if (!storageRes)
    {
      return makeFailure(storageRes.error());
    }

    auto implPtr = std::make_unique<Impl>(
      std::move(executorPtr), std::move(cacheDirectory), std::move(*storageRes), sleeper, textOrderingPolicy);
    auto writerRes = library::WritableMusicLibrary::acquire(implPtr->musicLibrary);

    if (!writerRes)
    {
      return makeFailure(writerRes.error());
    }

    implPtr->optLibrarySession.emplace(
      implPtr->asyncRuntime, std::move(*writerRes), textOrderingPolicy, completionAliasPolicy);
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
    return _implPtr->librarySession().owner.library();
  }

  LibraryCommands& CoreRuntime::libraryCommands() noexcept
  {
    return _implPtr->librarySession().owner.libraryCommands();
  }

  LibraryJobs& CoreRuntime::libraryJobs() noexcept
  {
    return _implPtr->librarySession().owner.libraryJobs();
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
    return _implPtr->librarySession().completion;
  }

  TrackSourceCache& CoreRuntime::sources() noexcept
  {
    return _implPtr->librarySession().sources;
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
    completion().setTextOrderingPolicy(policyPtr);
    _implPtr->updatedTextOrderingPolicyPtr = std::move(policyPtr);
    _implPtr->textOrderingPolicy = _implPtr->updatedTextOrderingPolicyPtr.get();
  }
} // namespace ao::rt
