// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/library/LibraryTrackRows.h"

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace ao::tui
{
  LibraryTrackRows::LibraryTrackRows(rt::Library const& library, std::size_t const maxCachedRows)
    : _library{library}, _maxCachedRows{maxCachedRows}
  {
  }

  void LibraryTrackRows::assign(std::vector<TrackId> ids, rt::TrackRowPathMode const pathMode)
  {
    _ids = std::move(ids);
    _indexById.clear();
    _windowBegin = 0;
    _windowEnd = 0;

    if (pathMode != _pathMode)
    {
      _rowsById.clear();
      _pathMode = pathMode;
    }
  }

  void LibraryTrackRows::clear() noexcept
  {
    _ids.clear();
    _indexById.clear();
    _rowsById.clear();
    _windowBegin = 0;
    _windowEnd = 0;
  }

  void LibraryTrackRows::evict(std::span<TrackId const> const ids) noexcept
  {
    if (_rowsById.empty())
    {
      return;
    }

    for (auto const id : ids)
    {
      _rowsById.erase(id);
    }
  }

  void LibraryTrackRows::evictAll() noexcept
  {
    _rowsById.clear();
  }

  TrackId LibraryTrackRows::idAt(std::size_t const index) const noexcept
  {
    return index < _ids.size() ? _ids[index] : kInvalidTrackId;
  }

  std::optional<std::size_t> LibraryTrackRows::indexOf(TrackId const id, std::optional<std::size_t> const optHint) const
  {
    if (id == kInvalidTrackId)
    {
      return std::nullopt;
    }

    if (optHint && *optHint < _ids.size() && _ids[*optHint] == id)
    {
      return optHint;
    }

    if (_indexById.empty() && !_ids.empty())
    {
      _indexById.reserve(_ids.size());

      for (std::size_t index = 0; index < _ids.size(); ++index)
      {
        _indexById.emplace(_ids[index], index);
      }
    }

    if (auto const it = _indexById.find(id); it != _indexById.end())
    {
      return it->second;
    }

    return std::nullopt;
  }

  rt::TrackRow const& LibraryTrackRows::operator[](std::size_t const index) const
  {
    AO_EXPECTS(index < _ids.size(), "Track row index must address a row of the view");
    return cachedRow(_ids[index]).row;
  }

  rt::TrackRow const* LibraryTrackRows::findRow(std::size_t const index) const
  {
    if (index >= _ids.size())
    {
      return nullptr;
    }

    auto const& cached = cachedRow(_ids[index]);
    return cached.present ? &cached.row : nullptr;
  }

  void LibraryTrackRows::prepareRows(std::size_t const begin, std::size_t const end) const
  {
    _windowEnd = std::min(end, _ids.size());
    _windowBegin = std::min(begin, _windowEnd);
    auto missing = std::vector<TrackId>{};

    for (auto const id : std::span{_ids}.subspan(_windowBegin, _windowEnd - _windowBegin))
    {
      if (!_rowsById.contains(id))
      {
        missing.push_back(id);
      }
    }

    // Also trims a cache that direct reads filled past the bound.
    makeRoom(missing.size());

    if (missing.empty())
    {
      return;
    }

    auto const snapshot = _library.snapshot();

    for (auto const id : missing)
    {
      _rowsById.insert_or_assign(id, readRow(snapshot, id));
    }
  }

  LibraryTrackRows::CachedRow const& LibraryTrackRows::cachedRow(TrackId const id) const
  {
    if (auto const it = _rowsById.find(id); it != _rowsById.end())
    {
      return it->second;
    }

    makeRoom(1);
    return _rowsById.emplace(id, readRow(_library.snapshot(), id)).first->second;
  }

  LibraryTrackRows::CachedRow LibraryTrackRows::readRow(rt::LibrarySnapshot const& snapshot, TrackId const id) const
  {
    if (auto optRow = snapshot.trackRow(id, _pathMode); optRow)
    {
      return CachedRow{.row = std::move(*optRow), .present = true};
    }

    return CachedRow{.row = rt::TrackRow{.id = id}, .present = false};
  }

  void LibraryTrackRows::makeRoom(std::size_t const incoming) const
  {
    if (_rowsById.size() + incoming <= _maxCachedRows)
    {
      return;
    }

    if (_windowBegin == _windowEnd)
    {
      _rowsById.clear();
      return;
    }

    // Rows outside the most recently prepared window go and the window stays
    // whole, so a window that fills the bound leaves the incoming row over it.
    auto const window = std::span{_ids}.subspan(_windowBegin, _windowEnd - _windowBegin);
    auto keep = std::vector<TrackId>{window.begin(), window.end()};
    std::ranges::sort(keep);
    std::erase_if(_rowsById, [&keep](auto const& entry) { return !std::ranges::binary_search(keep, entry.first); });
  }
} // namespace ao::tui
