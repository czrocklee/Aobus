// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "cli/Output.h"
#include <ao/Contract.h>
#include <ao/async/Task.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/rt/library/LibraryDurability.h>

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class CoreRuntime;
  class Library;
}

namespace ao::cli
{
  struct CliOptions final
  {
    std::filesystem::path root{"."};
    std::optional<std::filesystem::path> optDatabasePath{};
  };

  // Confined to the CLI invocation thread. Composition-root shutdown is
  // serialized with commands; do not stop the underlying runtime during an
  // accepted runTask(), including from within the command.
  class CliRuntime final
  {
  public:
    /**
     * @param optCacheDirectory Overrides the platform cache location; tests supply one to keep the real
     * cover cache out of their results.
     */
    explicit CliRuntime(std::ostream& out,
                        std::ostream& err,
                        std::uint64_t musicLibraryPinnedMapBytes = 0,
                        rt::LibraryDurability musicLibraryDurability = rt::LibraryDurability::Durable,
                        std::optional<std::filesystem::path> optCacheDirectory = std::nullopt);
    ~CliRuntime();

    CliRuntime(CliRuntime const&) = delete;
    CliRuntime& operator=(CliRuntime const&) = delete;
    CliRuntime(CliRuntime&&) = delete;
    CliRuntime& operator=(CliRuntime&&) = delete;

    // Only before the first session access. No storage remains open on return.
    library::InitializationStatus initializeLibrary(library::InitializationMode mode);
    rt::CoreRuntime& core();
    library::MusicLibrary const& musicLibrary();
    rt::Library const& library();

    // The latest revision committed by this invocation, without opening storage.
    std::optional<std::uint64_t> committedRevision() const noexcept;

    // Pumps the owner loop; a task submitted after stop is rejected with async::OperationCancelled.
    void runTask(async::Task<void> task);

    template<typename T>
      requires(!std::is_void_v<T>)
    T runTask(async::Task<T> task)
    {
      auto const optResultPtr = std::make_shared<std::optional<T>>();
      runTask(storeTaskResultAsync(std::move(task), optResultPtr));
      auto optResult = std::move(*optResultPtr);

      AO_INVARIANT(optResult, "CLI task completed without publishing its result");

      return std::move(*optResult);
    }

    CliOptions& options() noexcept { return _options; }
    CliOptions const& options() const noexcept { return _options; }
    CliIo& io() noexcept { return _io; }
    CliIo const& io() const noexcept { return _io; }

  private:
    std::filesystem::path databasePath() const;

    template<typename T>
    static async::Task<void> storeTaskResultAsync(async::Task<T> task, std::shared_ptr<std::optional<T>> optResultPtr)
    {
      optResultPtr->emplace(co_await std::move(task));
    }

    struct Storage;

    CliOptions _options;
    CliIo _io;
    std::uint64_t _musicLibraryPinnedMapBytes = 0;
    rt::LibraryDurability _musicLibraryDurability = rt::LibraryDurability::Durable;
    std::optional<std::filesystem::path> _optCacheDirectory;
    std::unique_ptr<Storage> _storagePtr;
  };
} // namespace ao::cli
