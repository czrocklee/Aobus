// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstddef>

namespace ao::rt
{
  struct TrackRow;
}

namespace ao::tui
{
  /// The track rows a track table renders, in display order. A frame reads
  /// only its window: trackTableView() first names the window's contiguous
  /// track-index range through prepareRows(), so an implementation can load it
  /// in one batch, and then reads each row of that range through rowAt().
  /// trackTableView() itself never reads the library.
  class TrackTableRows
  {
  public:
    TrackTableRows(TrackTableRows const&) = delete;
    TrackTableRows(TrackTableRows&&) = delete;
    TrackTableRows& operator=(TrackTableRows const&) = delete;
    TrackTableRows& operator=(TrackTableRows&&) = delete;
    virtual ~TrackTableRows() = default;

    virtual std::size_t size() const noexcept = 0;
    /// Called once per frame whose window contains track rows, before rowAt(),
    /// with the window's rows [begin, end); begin < end <= size().
    virtual void prepareRows(std::size_t begin, std::size_t end) const = 0;
    /// The row at @p index < size(). The reference stays valid for the rest of
    /// the frame that prepared it.
    virtual rt::TrackRow const& rowAt(std::size_t index) const = 0;

  protected:
    TrackTableRows() = default;
  };
} // namespace ao::tui
