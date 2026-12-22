// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/ChunkRunner.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  namespace detail
  {
    class RuntimeOperationProbe;
  }

  struct SourceSpec final
  {
    ListId baseListId = kInvalidListId;
    std::string filterExpression{};

    bool operator==(SourceSpec const&) const = default;
  };

  struct SourceSpecHash final
  {
    std::size_t operator()(SourceSpec const& spec) const noexcept;
  };

  class LibraryChanges;
  class TrackSourceCache final
  {
  public:
    /**
     * @param scanChunks Chunk runner whose worker pool runs partitioned
     *        smart-list membership scans over large upstream sources; any
     *        parallel runner borrows an async runtime that must outlive this
     *        cache. A default runner keeps scans serial on the calling thread.
     */
    TrackSourceCache(library::MusicLibrary const& library,
                     LibraryChanges const& changes,
                     async::ChunkRunner scanChunks = {});
    ~TrackSourceCache();

    TrackSourceCache(TrackSourceCache const&) = delete;
    TrackSourceCache& operator=(TrackSourceCache const&) = delete;
    TrackSourceCache(TrackSourceCache&&) = delete;
    TrackSourceCache& operator=(TrackSourceCache&&) = delete;

    Result<TrackSourceLease> acquire(ListId listId);
    Result<TrackSourceLease> acquire(SourceSpec const& spec);
    std::optional<Error> sourceError(TrackSourceLease const& lease) const;
    /**
     * @brief The effective sequence of a live source whose definition evaluates.
     *
     * This is the only membership a saved List order may be bound to. A source
     * whose stored filter does not parse or compile shows no members, and
     * forgetting hidden positions against that membership would forget every
     * saved position, so it is refused.
     */
    Result<std::vector<TrackId>> orderableTrackIds(TrackSourceLease const& lease) const;
    void reloadAllTracks();

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;

    friend class detail::RuntimeOperationProbe;
  };
} // namespace ao::rt
