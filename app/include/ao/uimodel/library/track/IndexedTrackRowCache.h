// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/rt/TrackRow.h>

#include <cstddef>
#include <functional>
#include <list>
#include <optional>
#include <unordered_map>

namespace ao::uimodel
{
  class IndexedTrackRowCache final
  {
  public:
    using Loader = std::function<std::optional<rt::TrackRow>(std::size_t)>;

    static constexpr std::size_t kDefaultMaximumEntries = 2048;

    explicit IndexedTrackRowCache(std::size_t maximumEntries = kDefaultMaximumEntries);
    ~IndexedTrackRowCache() = default;

    // Copying would leave _entries' iterators pointing into the source's _lru;
    // moves are safe because list nodes (and therefore their iterators) transfer.
    IndexedTrackRowCache(IndexedTrackRowCache const&) = delete;
    IndexedTrackRowCache& operator=(IndexedTrackRowCache const&) = delete;
    IndexedTrackRowCache(IndexedTrackRowCache&&) = default;
    IndexedTrackRowCache& operator=(IndexedTrackRowCache&&) = default;

    void reset(std::size_t sourceSize, Loader loader);
    rt::TrackRow const* rowAt(std::size_t index);

    std::size_t sourceSize() const noexcept { return _sourceSize; }
    std::size_t maximumEntries() const noexcept { return _maximumEntries; }
    bool contains(std::size_t index) const noexcept { return _entries.contains(index); }

  private:
    struct Entry final
    {
      std::size_t index = 0;
      rt::TrackRow row{};
    };

    std::size_t _maximumEntries = kDefaultMaximumEntries;
    std::size_t _sourceSize = 0;
    Loader _loader{};
    // LRU order: front is the least recently used entry. List nodes keep the
    // rowAt() pointer stable; the map only finds the node to splice or erase.
    std::list<Entry> _lru{};
    std::unordered_map<std::size_t, std::list<Entry>::iterator> _entries{};
  };
} // namespace ao::uimodel
