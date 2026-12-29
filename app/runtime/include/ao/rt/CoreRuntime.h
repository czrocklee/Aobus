// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/rt/library/LibraryDurability.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::async
{
  class Executor;
  class Runtime;
  class Sleeper;
}

namespace ao::rt
{
  class CompletionAliasPolicy;
  class CompletionService;
  class Library;
  class LibraryCommands;
  class LibraryJobs;
  class TrackSourceCache;
  class NotificationService;
  class TextOrderingPolicy;

  class CoreRuntime final
  {
  public:
    /// No session is retained. The database must not already be open in this process.
    static Result<library::InitializationStatus> initializeLibrary(
      std::filesystem::path databasePath,
      library::InitializationMode mode,
      std::uint64_t musicLibraryPinnedMapBytes = 0,
      LibraryDurability musicLibraryDurability = LibraryDurability::Durable);

    /// Returns a move-only value whose implementation graph has stable internal
    /// addresses. Place the wrapper before publishing a borrow of the facade.
    /// @param cacheDirectory Resolved by the composition root. Empty is supported: a cover read then
    ///        re-extracts from a carrier file every time, and loses the image once all carrier files are gone.
    static Result<CoreRuntime> create(
      std::unique_ptr<async::Executor> executorPtr,
      std::filesystem::path musicRoot,
      std::filesystem::path databasePath,
      std::filesystem::path cacheDirectory = {},
      std::uint64_t musicLibraryPinnedMapBytes = 0,
      LibraryDurability musicLibraryDurability = LibraryDurability::Durable,
      async::Sleeper* sleeper = nullptr,
      TextOrderingPolicy const* textOrderingPolicy = nullptr,
      CompletionAliasPolicy const* completionAliasPolicy = nullptr,
      library::LibrarySchemaPolicy schemaPolicy = library::LibrarySchemaPolicy::InitializeIfEmpty,
      library::InitialLibraryCatalog* initialCatalog = nullptr);
    ~CoreRuntime();

    // Composition-root teardown must not run from a synchronous runtime
    // observer. Defer shutdown to a later callback-executor turn instead.
    void shutdown() noexcept;

    CoreRuntime(CoreRuntime const&) = delete;
    CoreRuntime& operator=(CoreRuntime const&) = delete;
    CoreRuntime(CoreRuntime&& other) noexcept;
    CoreRuntime& operator=(CoreRuntime&&) = delete;

    library::MusicLibrary const& musicLibrary() const noexcept;
    Library const& library() const noexcept;
    LibraryCommands& libraryCommands() noexcept;
    LibraryJobs& libraryJobs() noexcept;

    std::filesystem::path const& musicRoot() const noexcept;
    std::filesystem::path const& databasePath() const noexcept;

    CompletionService& completion() noexcept;
    TrackSourceCache& sources() noexcept;
    NotificationService& notifications() noexcept;
    TextOrderingPolicy const* textOrderingPolicy() const noexcept;

    async::Runtime& async() noexcept;
    /// CLI-only raw export path; uses the same verified walk without the interactive ceiling.
    async::Task<Result<std::optional<std::vector<std::byte>>>> readResourceBytesForExportAsync(
      ResourceId resourceId,
      std::stop_token stopToken = {});

    /// Updates completion ordering and the policy supplied to new consumers on the callback executor.
    void setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr);

  private:
    friend class AppRuntime;

    struct Impl;
    explicit CoreRuntime(std::unique_ptr<Impl> implPtr);
    async::Task<Result<std::optional<std::vector<std::byte>>>> readInteractiveResourceBytesAsync(
      ResourceId resourceId,
      std::stop_token stopToken);
    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::rt
