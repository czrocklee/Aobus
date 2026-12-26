// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/source/TrackSourceDeltaBuilder.h"

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/rt/TrackEditScript.h>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <span>

namespace ao::rt
{
  TrackSourceDeltaBuilder::TrackSourceDeltaBuilder(std::size_t const initialSize) noexcept
    : _initialSize{initialSize}
  {
  }

  void TrackSourceDeltaBuilder::remove(std::size_t const originalIndex, TrackId const trackId)
  {
    _removals.push_back(IndexedTrack{.index = originalIndex, .trackId = trackId});
  }

  void TrackSourceDeltaBuilder::insert(std::size_t const postRemovalIndex, TrackId const trackId)
  {
    _insertions.push_back(IndexedTrack{.index = postRemovalIndex, .trackId = trackId});
  }

  void TrackSourceDeltaBuilder::update(std::size_t const finalIndex, TrackId const trackId)
  {
    _updates.push_back(IndexedTrack{.index = finalIndex, .trackId = trackId});
  }

  std::optional<delta::RegularTrackEditScript> TrackSourceDeltaBuilder::build()
  {
    if (_removals.empty() && _insertions.empty() && _updates.empty())
    {
      return std::nullopt;
    }

    std::ranges::sort(_removals, {}, &IndexedTrack::index);
    std::ranges::sort(_insertions, {}, &IndexedTrack::index);
    std::ranges::sort(_updates, {}, &IndexedTrack::index);

    for (std::size_t index = 0; index < _removals.size(); ++index)
    {
      auto const& removal = _removals[index];
      AO_INVARIANT(removal.index < _initialSize);
      AO_INVARIANT(index == 0 || removal.index != _removals[index - 1].index);
    }

    for (std::size_t index = 1; index < _insertions.size(); ++index)
    {
      AO_INVARIANT(_insertions[index].index > _insertions[index - 1].index);
    }

    auto coalescer = delta::Coalescer{};

    for (auto const& removal : _removals | std::views::reverse)
    {
      coalescer.appendRemove(removal.index, std::span{&removal.trackId, 1});
    }

    for (auto const& insertion : _insertions)
    {
      coalescer.appendInsert(insertion.index, std::span{&insertion.trackId, 1});
    }

    for (auto const& update : _updates)
    {
      coalescer.appendUpdate(update.index, std::span{&update.trackId, 1});
    }

    auto script = coalescer.take();
    AO_INVARIANT(delta::isValid(script, _initialSize));
    return script;
  }
} // namespace ao::rt
