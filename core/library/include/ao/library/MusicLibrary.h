// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/library/LibraryInitialization.h>
#include <ao/library/LibrarySchemaPolicy.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/WriteTransaction.h>

#include <cstdint>
#include <filesystem>
#include <memory>

namespace ao::library
{
  struct MetadataHeader;
  class LibraryWrite;
  class TrackStore;
  class ListStore;
  class ResourceStore;
  class DictionaryStore;
  class FileManifestStore;
  class WritableMusicLibrary;

  class MusicLibrary final
  {
  public:
    struct Options final
    {
      static constexpr std::uint32_t kDefaultMaxReaders = 512;

      /**
       * Requested maximum number of simultaneous native read transactions.
       *
       * Zero skips LMDB's max-reader configuration. LMDB may grow its
       * persistent reader table only while this opener holds the exclusive
       * environment lock; a concurrent opener adopts the existing capacity,
       * and no opener shrinks it. The application default is higher because
       * independent runtime snapshots can overlap.
       */
      std::uint32_t maxReaders = kDefaultMaxReaders;

      /**
       * Requests a fixed map size, bypassing managed growth. LMDB still maps
       * at least the space already occupied by committed pages.
       *
       * Zero instead selects managed capacity: a fresh database starts at the
       * library floor, an existing one keeps at least the capacity it recorded,
       * raised to the floor when smaller, and each open raises the map when the
       * recorded peak has come too close to it. A nonzero value is for callers
       * that need one known capacity, including tests that have to reach it.
       */
      std::uint64_t pinnedMapBytes = 0;

      /**
       * Whether each commit is flushed to stable storage before it returns.
       *
       * Clearing it keeps commits across a process crash, but an
       * operating-system crash or power loss can then lose the most recent
       * commits or corrupt the library. Only disposable libraries, such as test
       * fixtures, clear it.
       */
      bool flushCommits = true;

      LibrarySchemaPolicy schemaPolicy = LibrarySchemaPolicy::InitializeIfEmpty;
    };

    /**
     * @brief How much this database may hold, and how far it has already grown.
     *
     * `highWaterBytes` is the peak the environment has needed, not a measure of
     * live data: deleted rows return their pages to the free list for reuse
     * without lowering it. It is the figure a capacity decision reads, because
     * the map has to cover the peak rather than the survivors.
     */
    struct StorageCapacity final
    {
      std::uint64_t mapBytes = 0;
      std::uint64_t highWaterBytes = 0;
      /// Allocated bytes of database-owned files, excluding frontend state.
      std::uint64_t diskBytes = 0;
    };

    ~MusicLibrary();

    static Result<MusicLibrary> open(std::filesystem::path musicRoot, std::filesystem::path databasePath);
    /// With RequireExisting, NotFound means storage is absent or the main catalog is empty.
    static Result<MusicLibrary> open(std::filesystem::path musicRoot,
                                     std::filesystem::path databasePath,
                                     Options options,
                                     InitialLibraryCatalog* initialCatalog = nullptr);

    /// Preview reports WouldInitialize without creating missing storage; Apply
    /// returns Initialized after committing a new schema. Both validate an existing
    /// library before returning AlreadyInitialized, reject an active writer with
    /// Conflict and release all locks before returning. As with open(), no other
    /// environment for this database may be open in the same process.
    static Result<InitializationStatus> initialize(std::filesystem::path databasePath,
                                                   InitializationMode mode,
                                                   InitializationOptions options = {});

    MusicLibrary(MusicLibrary const&) = delete;
    MusicLibrary& operator=(MusicLibrary const&) = delete;
    MusicLibrary(MusicLibrary&&) noexcept;
    MusicLibrary& operator=(MusicLibrary&&) noexcept;

    ReadTransaction readTransaction() const;
    /// The committed revision visible to this read snapshot.
    std::uint64_t libraryRevision(ReadTransaction const& transaction) const;
    /// The active operation's candidate revision, not yet committed.
    std::uint64_t libraryRevision(LibraryWrite const& write) const;
    /// The candidate revision assigned to this writer; only a successful commit publishes it.
    std::uint64_t libraryRevision(WriteTransaction const& transaction) const;

    /// The immutable header admitted when this library opened.
    MetadataHeader metadataHeader() const;
    /// The header captured from this read snapshot.
    MetadataHeader metadataHeader(ReadTransaction const& transaction) const;
    /// The header captured by the active operation's write transaction.
    MetadataHeader metadataHeader(LibraryWrite const& write) const;
    /// The header captured when this write transaction began.
    MetadataHeader metadataHeader(WriteTransaction const& transaction) const;

    TrackStore const& tracks() const;

    ListStore const& lists() const;

    ResourceStore const& resources() const;

    DictionaryStore const& dictionary() const;

    FileManifestStore const& manifest() const;

    std::filesystem::path const& rootPath() const;
    std::filesystem::path const& databasePath() const;

    /// Follows links to reject directories and aliases of open storage before atomic replacement.
    /// The parent must exist. Keep the working directory and path bindings stable through replacement.
    Result<> validateExportDestination(std::filesystem::path const& path) const;

    StorageCapacity storageCapacity() const;

  private:
    MusicLibrary() = default;

    WriteTransaction beginWriteTransaction(WriteTransaction::Options options,
                                           std::shared_ptr<void const> writerSessionAnchorPtr);

    struct Impl;
    std::unique_ptr<Impl> _implPtr;

    friend class WritableMusicLibrary;
  };
} // namespace ao::library
