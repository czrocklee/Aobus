// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/PlayStatsLayout.h>
#include <ao/lmdb/Database.h>

#include <cstddef>
#include <optional>
#include <utility>

namespace ao::library
{
  namespace detail
  {
    class LibraryIdentity;
    class WriteTransactionAccess;
  }

  class ReadTransaction;
  class WriteTransaction;
  class MusicLibrary;

  /**
   * PlayStatsStore - the `play_stats` table, one row per played Track.
   *
   * Every key is also a `tracks_hot` key, and a never-played Track has no row.
   * Deleting a Track deletes its row in the same transaction, so the table never
   * outlives the Tracks it describes.
   */
  class PlayStatsStore final
  {
  public:
    class Reader;
    class Writer;

    Reader reader(ReadTransaction const& transaction) const;

  private:
    Writer writer(WriteTransaction& transaction) const;
    PlayStatsStore(lmdb::IntegerKeyDatabase db, detail::LibraryIdentity const& identity)
      : _database{std::move(db)}, _identity{&identity}
    {
    }

    lmdb::IntegerKeyDatabase _database;
    detail::LibraryIdentity const* _identity;

    friend class MusicLibrary;
    friend class detail::WriteTransactionAccess;
  };

  class PlayStatsStore::Reader final
  {
  public:
    // Absence means the Track was never played. Native read faults are fatal,
    // and a post-open row that breaks the stored-row rules is an invariant fault.
    std::optional<PlayStats> get(TrackId id) const;

    /** Number of played Tracks visible in this snapshot. */
    std::size_t entryCount() const;

  private:
    explicit Reader(lmdb::IntegerKeyDatabase::Reader reader)
      : _reader{std::move(reader)}
    {
    }

    lmdb::IntegerKeyDatabase::Reader _reader;
    friend class PlayStatsStore;
  };

  class [[nodiscard]] PlayStatsStore::Writer final
  {
  public:
    std::optional<PlayStats> get(TrackId id) const;

    /** Stores @p stats exactly; it must satisfy isStorablePlayStats(). */
    Result<> put(TrackId id, PlayStats const& stats);

    /** Returns true if a row was removed, false if the Track had none. */
    bool tryRemove(TrackId id) { return _writer.tryDelete(id.raw()); }

    Result<> clear() { return _writer.clear(); }

  private:
    explicit Writer(lmdb::IntegerKeyDatabase::Writer writer)
      : _writer{std::move(writer)}
    {
    }

    lmdb::IntegerKeyDatabase::Writer _writer;
    friend class PlayStatsStore;
  };
} // namespace ao::library
