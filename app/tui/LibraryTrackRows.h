// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "TrackTable.h"
#include <ao/CoreIds.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <cstddef>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ao::rt
{
  class Library;
}

namespace ao::tui
{
  /// The rows of the TUI's active track view in display order. It holds the
  /// view's track ids and reads TrackRow data only on demand into a bounded
  /// cache, so installing, re-sorting, or reloading a view reads no row data;
  /// a frame reads only the rows its window shows.
  ///
  /// A row reference stays valid until assign(), clear(), evict(), evictAll(),
  /// or a read that has to make room. Making room drops only rows outside the
  /// most recently prepared window, so a frame's rows stay valid for it.
  /// A track the library no longer holds reads as a placeholder that carries
  /// only its id until the view drops it.
  ///
  /// Each row shows the library revision it was read at, so rows read before
  /// and after a commit differ until the owner evicts the rows that commit's
  /// change set names.
  class LibraryTrackRows final : public TrackTableRows
  {
  public:
    // Each cached row owns its resolved strings, a few hundred bytes for a
    // typical track, so the default holds several windows of rows in well
    // under a megabyte. Making room keeps the prepared window whole, so the
    // cache holds at most max(bound, window size + 1) rows: a window that
    // fills the bound still leaves room for one row read outside it.
    static constexpr std::size_t kDefaultMaxCachedRows = 1U << 10;

    explicit LibraryTrackRows(rt::Library const& library, std::size_t maxCachedRows = kDefaultMaxCachedRows);

    /// Replaces the display order, in which each id appears once, as in a
    /// TrackListProjection. Cached rows are kept unless @p pathMode differs
    /// from the mode they were read with.
    void assign(std::vector<TrackId> ids, rt::TrackRowPathMode pathMode);
    /// Empties the display order and the cache.
    void clear() noexcept;
    /// Drops the cached rows of @p ids, so their next access reads them again.
    void evict(std::span<TrackId const> ids) noexcept;
    void evictAll() noexcept;

    std::size_t size() const noexcept override { return _ids.size(); }
    bool empty() const noexcept { return _ids.empty(); }
    std::span<TrackId const> ids() const noexcept { return _ids; }
    /// The id at @p index, or kInvalidTrackId past the end.
    TrackId idAt(std::size_t index) const noexcept;
    /// The position of @p id in the display order. @p optHint, such as the
    /// projection's index for the id, answers when it matches; otherwise an
    /// index over the current order is built once and reused.
    std::optional<std::size_t> indexOf(TrackId id, std::optional<std::size_t> optHint = std::nullopt) const;

    /// The row at @p index < size(), read on a cache miss.
    rt::TrackRow const& operator[](std::size_t index) const;
    rt::TrackRow const& front() const { return (*this)[0]; }
    rt::TrackRow const& back() const { return (*this)[size() - 1]; }
    /// The row at @p index, or nullptr past the end or when the library no
    /// longer holds the track.
    rt::TrackRow const* findRow(std::size_t index) const;

    /// Reads every uncached row of [begin, end) through one library snapshot
    /// and makes it the window whose rows stay when room is made.
    void prepareRows(std::size_t begin, std::size_t end) const override;
    rt::TrackRow const& rowAt(std::size_t const index) const override { return (*this)[index]; }

    std::size_t cachedRowCount() const noexcept { return _rowsById.size(); }

  private:
    struct CachedRow final
    {
      rt::TrackRow row{};
      bool present = false;
    };

    CachedRow const& cachedRow(TrackId id) const;
    CachedRow readRow(rt::LibrarySnapshot const& snapshot, TrackId id) const;
    void makeRoom(std::size_t incoming) const;

    rt::Library const& _library;
    std::size_t _maxCachedRows;
    std::vector<TrackId> _ids{};
    rt::TrackRowPathMode _pathMode = rt::TrackRowPathMode::IfUntitled;
    // The most recently prepared window, as positions in _ids.
    mutable std::size_t _windowBegin = 0;
    mutable std::size_t _windowEnd = 0;
    // Node-based so that a row reference survives inserting other rows and
    // rehashing, which the lifetime promise above relies on.
    mutable std::unordered_map<TrackId, CachedRow> _rowsById{};
    mutable std::unordered_map<TrackId, std::size_t> _indexById{};
  };
} // namespace ao::tui
