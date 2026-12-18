// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Contract.h>
#include <ao/Error.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace ao::lmdb
{
  class Environment;
  class WriteTransaction;
}

namespace ao::library
{
  namespace detail
  {
    class LibraryIdentity;
    class PhysicalStoreAccess;
    class WriteTransactionAccess;

    template<typename Type>
    struct IsResult : std::false_type
    {};

    template<typename Value>
    struct IsResult<Result<Value>> : std::true_type
    {};
  } // namespace detail

  class DictionaryStore;
  class FileManifestStore;
  class LibraryWrite;
  class ListWriter;
  class ListStore;
  class MetadataStore;
  class MusicLibrary;
  class PlayStatsStore;
  class PlayStatsWriter;
  class ResourceStore;
  struct IdSpace;
  struct MetadataHeader;
  class TrackBuilder;
  class TrackWriter;
  class TrackStore;

  /**
   * Owns one coherent library write, including its transaction-local dictionary.
   *
   * Dropping the object aborts the native transaction and discards staged
   * dictionary mappings. Only commit() can publish those mappings.
   */
  class [[nodiscard]] WriteTransaction final
  {
  public:
    struct Options final
    {
      // Data-only test seam that terminates the native transaction at the
      // commit boundary and returns the supplied failure. It cannot re-enter
      // library code while writer/publication locks are held.
      std::optional<Error> optInjectedCommitFailure = std::nullopt;
    };

    ~WriteTransaction();

    WriteTransaction(WriteTransaction const&) = delete;
    WriteTransaction& operator=(WriteTransaction const&) = delete;
    WriteTransaction(WriteTransaction&&) noexcept;
    WriteTransaction& operator=(WriteTransaction&& other) noexcept;

    /**
     * Runs one root write operation inside this transaction.
     *
     * A recoverable operation error, native transaction failure, or private
     * library error carrier aborts the whole transaction before the error is
     * returned. Any other exception also aborts the transaction before it is
     * rethrown. Successful operations leave the transaction active for commit().
     * The callback cannot nest apply() or commit the transaction; savepoint
     * semantics are not provided.
     */
    template<typename Function,
             typename OperationResult = std::remove_cvref_t<std::invoke_result_t<Function, LibraryWrite&>>>
      requires detail::IsResult<OperationResult>::value
    OperationResult apply(Function&& function)
    {
      try
      {
        auto optResult = std::optional<OperationResult>{};
        auto boundaryRes = applyBoundary(
          [&function, &optResult](LibraryWrite& write) -> Result<>
          {
            optResult.emplace(std::invoke(std::forward<Function>(function), write));

            if (!*optResult)
            {
              return std::unexpected{std::move(optResult->error())};
            }

            return {};
          });

        if (!boundaryRes)
        {
          return std::unexpected{std::move(boundaryRes.error())};
        }

        AO_INVARIANT(optResult, "Library write operation completed without publishing its result");
        return std::move(*optResult);
      }
      catch (...)
      {
        // This also covers allocation or result-transfer failure outside the
        // erased callback invocation itself.
        abort();
        throw;
      }
    }

    // Publishes every staged row and makes the Track and List ids allocated in
    // this transaction permanent. Until then those ids are provisional: abort
    // or a failed commit leaves the id space unchanged, so they may be
    // allocated again.
    Result<> commit();
    // Explicitly terminates an active transaction. The destructor performs the
    // same rollback when an operation unwinds without committing.
    void abort() noexcept;

  private:
    struct Impl;
    static Result<WriteTransaction> begin(lmdb::Environment& environment,
                                          TrackStore& tracks,
                                          ListStore& lists,
                                          ResourceStore& resources,
                                          DictionaryStore& dictionary,
                                          FileManifestStore& manifest,
                                          PlayStatsStore& playStats,
                                          MetadataStore& metadata,
                                          detail::LibraryIdentity const& identity,
                                          Options options,
                                          std::shared_ptr<void const> writerSessionAnchorPtr = {});
    explicit WriteTransaction(std::unique_ptr<Impl> implPtr);
    Result<> applyBoundary(compat::MoveOnlyFunction<Result<>(LibraryWrite&)> function);

    lmdb::WriteTransaction& native(detail::LibraryIdentity const& identity);
    lmdb::WriteTransaction const& native(detail::LibraryIdentity const& identity) const;
    ListStore const& listStore() const;
    ResourceStore const& resourceStore() const;
    TrackWriter tracks();
    ListWriter lists();
    PlayStatsWriter playStats();
    // The id space as committed before this transaction began.
    IdSpace committedIdSpace(detail::LibraryIdentity const& identity) const;
    // The highest Track id ever allocated, including ids this transaction
    // staged; it equals the Track mark a commit at this point would record.
    std::uint32_t lastAllocatedTrackId() const;
    std::uint64_t libraryRevision(detail::LibraryIdentity const& identity) const;
    std::uint64_t baseRevision() const;
    MetadataHeader metadataHeader(detail::LibraryIdentity const& identity) const;
    void requireOperationActive() const;

    std::unique_ptr<Impl> _implPtr;

    friend class FileManifestStore;
    friend class ListStore;
    friend class LibraryWrite;
    friend class MusicLibrary;
    friend class PlayStatsStore;
    friend class PlayStatsWriter;
    friend class ResourceStore;
    friend class TrackStore;
    friend class TrackWriter;
    friend class ListWriter;
    friend class detail::PhysicalStoreAccess;
    // Reaches the per-store writers, whose nested return types would otherwise
    // pull every store header into this one.
    friend class detail::WriteTransactionAccess;
  };
} // namespace ao::library
