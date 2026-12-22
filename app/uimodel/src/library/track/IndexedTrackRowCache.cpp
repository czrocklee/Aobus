// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/library/track/IndexedTrackRowCache.h>

#include <ao/Contract.h>
#include <ao/rt/TrackRow.h>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <optional>
#include <utility>

namespace ao::uimodel
{
  IndexedTrackRowCache::IndexedTrackRowCache(std::size_t const maximumEntries)
    : _maximumEntries{std::max<std::size_t>(1, maximumEntries)}
  {
    _entries.reserve(_maximumEntries);
  }

  void IndexedTrackRowCache::reset(std::size_t const sourceSize, Loader loader)
  {
    _sourceSize = sourceSize;
    _loader = std::move(loader);
    _lru.clear();
    _entries.clear();
  }

  rt::TrackRow const* IndexedTrackRowCache::rowAt(std::size_t const index)
  {
    if (index >= _sourceSize || !_loader)
    {
      return nullptr;
    }

    if (auto const it = _entries.find(index); it != _entries.end())
    {
      _lru.splice(_lru.end(), _lru, it->second);
      return &it->second->row;
    }

    auto optRow = _loader(index);

    // A loader that reads this index through the cache has already stored it,
    // whatever this load returned; keep that entry so the row pointer it handed
    // out stays valid.
    if (auto const it = _entries.find(index); it != _entries.end())
    {
      _lru.splice(_lru.end(), _lru, it->second);
      return &it->second->row;
    }

    if (!optRow)
    {
      return nullptr;
    }

    if (_entries.size() == _maximumEntries)
    {
      auto const oldest = _lru.begin();
      _entries.erase(oldest->index);
      _lru.pop_front();
    }

    _lru.push_back(Entry{.index = index, .row = std::move(*optRow)});
    auto const node = std::prev(_lru.end());
    auto const inserted = _entries.emplace(index, node).second;
    AO_INVARIANT(inserted, "IndexedTrackRowCache stored index {} twice", index);
    return &node->row;
  }
} // namespace ao::uimodel
