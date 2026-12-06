// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/library/TrackStore.h>

#include "lmdb/detail/TransactionFailure.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/ReadTransaction.h>
#include <ao/library/TrackView.h>
#include <ao/library/WriteTransaction.h>
#include <ao/lmdb/Database.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <utility>

namespace ao::library
{
  namespace
  {
    void validateLoadedTrack(TrackView const& view, TrackStore::Reader::LoadMode const mode)
    {
      if (mode == TrackStore::Reader::LoadMode::Hot || mode == TrackStore::Reader::LoadMode::Both)
      {
        AO_INVARIANT(view.isHotValid(), "Hot Track record is structurally corrupt after library validation");
      }

      if (mode == TrackStore::Reader::LoadMode::Cold || mode == TrackStore::Reader::LoadMode::Both)
      {
        AO_INVARIANT(view.isColdValid(), "Cold Track record is structurally corrupt after library validation");
      }
    }

    template<typename Lookup>
    std::optional<TrackView> loadTrack(Lookup const& hot,
                                       Lookup const& cold,
                                       TrackId id,
                                       TrackStore::Reader::LoadMode mode)
    {
      using LoadMode = TrackStore::Reader::LoadMode;
      auto optHot = std::optional<std::span<std::byte const>>{};
      auto optCold = std::optional<std::span<std::byte const>>{};

      if (mode == LoadMode::Hot || mode == LoadMode::Both)
      {
        optHot = hot.get(id.raw());
      }

      if (mode == LoadMode::Cold || mode == LoadMode::Both)
      {
        optCold = cold.get(id.raw());
      }

      if (mode == LoadMode::Both)
      {
        AO_INVARIANT(
          optHot.has_value() == optCold.has_value(), "Track hot/cold presence diverged after library validation");
      }

      if ((mode != LoadMode::Cold && !optHot) || (mode != LoadMode::Hot && !optCold))
      {
        return std::nullopt;
      }

      auto view =
        TrackView{optHot.value_or(std::span<std::byte const>{}), optCold.value_or(std::span<std::byte const>{})};
      validateLoadedTrack(view, mode);
      return view;
    }
  } // namespace

  // TrackStore implementation
  TrackStore::TrackStore(lmdb::IntegerKeyDatabase hotDb,
                         lmdb::IntegerKeyDatabase coldDb,
                         detail::LibraryIdentity const& identity)
    : _hotDb{std::move(hotDb)}, _coldDb{std::move(coldDb)}, _identity{&identity}
  {
  }

  TrackStore::Reader TrackStore::reader(ReadTransaction const& transaction) const
  {
    auto const& native = transaction.native(*_identity);
    return Reader{_hotDb.reader(native), _coldDb.reader(native)};
  }

  TrackStore::Reader TrackStore::reader(WriteTransaction const& transaction) const
  {
    auto const& native = transaction.native(*_identity);
    return Reader{_hotDb.reader(native), _coldDb.reader(native)};
  }

  TrackStore::Reader TrackStore::reader(LibraryWrite const& write) const
  {
    auto const& native = write.native(*_identity);
    return Reader{_hotDb.reader(native), _coldDb.reader(native)};
  }

  TrackStore::Writer TrackStore::writer(WriteTransaction& transaction) const
  {
    auto& native = transaction.native(*_identity);
    auto writer = Writer{_hotDb.writer(native), _coldDb.writer(native)};
    // Ids above every committed one stay unallocated after the highest rows are deleted.
    writer._hotWriter.raiseMaxKey(transaction.committedIdSpace(*_identity).lastTrackId);
    return writer;
  }

  std::uint32_t TrackStore::lastStoredId(WriteTransaction const& transaction) const
  {
    return _hotDb.reader(transaction.native(*_identity)).maxKey();
  }

  // TrackStore::Reader implementation
  TrackStore::Reader::Reader(lmdb::IntegerKeyDatabase::Reader hotReader, lmdb::IntegerKeyDatabase::Reader coldReader)
    : _hotReader{std::move(hotReader)}, _coldReader{std::move(coldReader)}
  {
  }

  std::optional<TrackView> TrackStore::Reader::get(TrackId id, LoadMode mode) const
  {
    return loadTrack(_hotReader, _coldReader, id, mode);
  }

  bool shouldUseTrackCursorScan(std::span<TrackId const> ids, std::size_t const rowCount)
  {
    if (ids.size() < 2 || ids.back() <= ids.front())
    {
      return false;
    }

    // The scan seeks to the first requested ID and stops after the last, so it
    // visits at most the rows inside that key span. Prefer it when the request
    // covers at least a quarter of those rows: a dense run inside a larger
    // table (such as one chunk of a partitioned rebuild) qualifies as well as a
    // dense selection over the whole table.
    constexpr std::size_t kCursorScanDensityDenominator = 4;
    auto const keySpan = static_cast<std::uint64_t>(ids.back().raw()) - ids.front().raw() + 1U;
    auto const visitedBound = static_cast<std::size_t>(std::min(keySpan, static_cast<std::uint64_t>(rowCount)));
    auto const minimumDenseSelection = (visitedBound / kCursorScanDensityDenominator) +
                                       static_cast<std::size_t>(visitedBound % kCursorScanDensityDenominator != 0);

    if (rowCount == 0 || ids.size() < minimumDenseSelection)
    {
      return false;
    }

    return std::ranges::adjacent_find(ids, std::ranges::greater_equal{}) == ids.end();
  }

  bool TrackStore::Reader::shouldUseCursorScan(std::span<TrackId const> ids, LoadMode const mode) const
  {
    // Point lookups for requests that cannot drive an ascending scan; checking
    // the endpoints first skips the row-count statistics (mdb_stat) for
    // single-ID and non-ascending requests.
    if (ids.size() < 2 || ids.back() <= ids.front())
    {
      return false;
    }

    auto const rowCount = [&]
    {
      switch (mode)
      {
        case LoadMode::Hot: return _hotReader.entryCount();
        case LoadMode::Cold: return _coldReader.entryCount();
        case LoadMode::Both: return entryCount();
      }

      AO_FATAL("Unknown Track load mode");
    }();

    return shouldUseTrackCursorScan(ids, rowCount);
  }

  std::size_t TrackStore::Reader::entryCount() const
  {
    auto const hotCount = _hotReader.entryCount();
    auto const coldCount = _coldReader.entryCount();
    AO_INVARIANT(hotCount == coldCount, "Track hot/cold row counts diverged after library validation");
    return hotCount;
  }

  TrackStore::Reader::Iterator TrackStore::Reader::begin() const
  {
    return beginFor(LoadMode::Both);
  }

  TrackStore::Reader::Iterator TrackStore::Reader::beginFor(LoadMode mode) const
  {
    using DatabaseIterator = lmdb::IntegerKeyDatabase::Reader::Iterator;

    switch (mode)
    {
      case LoadMode::Hot: return Iterator{_hotReader.begin(), DatabaseIterator{}, mode};
      case LoadMode::Cold: return Iterator{DatabaseIterator{}, _coldReader.begin(), mode};
      case LoadMode::Both: return Iterator{_hotReader.begin(), _coldReader.begin(), mode};
    }

    AO_FATAL("Unknown Track load mode");
  }

  TrackStore::Reader::Iterator TrackStore::Reader::beginFor(LoadMode mode, std::uint32_t const firstId) const
  {
    using DatabaseIterator = lmdb::IntegerKeyDatabase::Reader::Iterator;

    switch (mode)
    {
      case LoadMode::Hot: return Iterator{_hotReader.lowerBound(firstId), DatabaseIterator{}, mode};
      case LoadMode::Cold: return Iterator{DatabaseIterator{}, _coldReader.lowerBound(firstId), mode};
      case LoadMode::Both: return Iterator{_hotReader.lowerBound(firstId), _coldReader.lowerBound(firstId), mode};
    }

    AO_FATAL("Unknown Track load mode");
  }

  // TrackStore::Reader::Iterator implementation
  TrackStore::Reader::Iterator::Iterator(lmdb::IntegerKeyDatabase::Reader::Iterator&& hotIter,
                                         lmdb::IntegerKeyDatabase::Reader::Iterator&& coldIter,
                                         Reader::LoadMode mode)
    : _hotIter{std::move(hotIter)}, _coldIter{std::move(coldIter)}, _mode{mode}
  {
    if (_mode == LoadMode::Both)
    {
      validateBothPosition();
    }
  }

  void TrackStore::Reader::Iterator::validateBothPosition() const
  {
    if (_mode != LoadMode::Both)
    {
      return;
    }

    auto const end = lmdb::IntegerKeyDatabase::Reader::Iterator{};
    auto const hotAtEnd = _hotIter == end;
    auto const coldAtEnd = _coldIter == end;
    AO_INVARIANT(hotAtEnd == coldAtEnd);

    if (!hotAtEnd)
    {
      auto const hotId = static_cast<std::uint32_t>((*_hotIter).first);
      auto const coldId = static_cast<std::uint32_t>((*_coldIter).first);
      AO_INVARIANT(hotId == coldId);
    }
  }

  bool TrackStore::Reader::Iterator::operator==(Iterator const& other) const
  {
    if (_mode != other._mode)
    {
      return false;
    }

    if (_mode == LoadMode::Hot)
    {
      return _hotIter == other._hotIter;
    }

    if (_mode == LoadMode::Cold)
    {
      return _coldIter == other._coldIter;
    }

    return _hotIter == other._hotIter && _coldIter == other._coldIter;
  }

  bool TrackStore::Reader::Iterator::operator==(EndSentinel /*unused*/) const
  {
    auto const end = lmdb::IntegerKeyDatabase::Reader::Iterator{};

    if (_mode == LoadMode::Hot)
    {
      return _hotIter == end;
    }

    if (_mode == LoadMode::Cold)
    {
      return _coldIter == end;
    }

    validateBothPosition();
    return _hotIter == end;
  }

  TrackStore::Reader::Iterator& TrackStore::Reader::Iterator::operator++()
  {
    if (_mode == LoadMode::Both)
    {
      ++_hotIter;
      ++_coldIter;
      validateBothPosition();
      return *this;
    }

    if (_mode == LoadMode::Hot)
    {
      ++_hotIter;
    }
    else
    {
      ++_coldIter;
    }

    return *this;
  }

  TrackStore::Reader::Iterator::value_type TrackStore::Reader::Iterator::operator*() const
  {
    validateBothPosition();

    auto trackId = TrackId{};
    auto hotBuffer = std::span<std::byte const>{};
    auto coldBuffer = std::span<std::byte const>{};

    if (_mode != LoadMode::Cold)
    {
      auto const item = *_hotIter;
      trackId = TrackId{static_cast<std::uint32_t>(item.first)};
      hotBuffer = item.second;
    }

    if (_mode != LoadMode::Hot)
    {
      auto const item = *_coldIter;

      if (_mode == LoadMode::Cold)
      {
        trackId = TrackId{static_cast<std::uint32_t>(item.first)};
      }

      coldBuffer = item.second;
    }

    auto view = TrackView{hotBuffer, coldBuffer};
    validateLoadedTrack(view, _mode);

    return {trackId, view};
  }

  // TrackStore::Writer implementation
  TrackStore::Writer::Writer(lmdb::IntegerKeyDatabase::Writer hotWriter, lmdb::IntegerKeyDatabase::Writer coldWriter)
    : _hotWriter{std::move(hotWriter)}, _coldWriter{std::move(coldWriter)}
  {
  }

  std::optional<TrackView> TrackStore::Writer::get(TrackId id, Reader::LoadMode mode) const
  {
    return loadTrack(_hotWriter, _coldWriter, id, mode);
  }

  bool TrackStore::Writer::tryRemove(TrackId id)
  {
    auto const hotRemoved = _hotWriter.tryDelete(id.raw());
    auto const coldRemoved = _coldWriter.tryDelete(id.raw());
    return hotRemoved || coldRemoved;
  }

  Result<> TrackStore::Writer::clear()
  {
    auto const lastId = _hotWriter.maxKey();

    if (auto res = _hotWriter.clear(); !res)
    {
      lmdb::detail::throwTransactionFailure(std::move(res.error()));
    }

    if (auto res = _coldWriter.clear(); !res)
    {
      lmdb::detail::throwTransactionFailure(std::move(res.error()));
    }

    _hotWriter.raiseMaxKey(lastId);
    return {};
  }

  TrackId TrackStore::Writer::lastAllocatedId() const noexcept
  {
    return TrackId{_hotWriter.maxKey()};
  }
} // namespace ao::library
