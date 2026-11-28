// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#include <ao/rt/source/TrackSource.h>

#include <ao/Contract.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/source/TrackSourceDelta.h>

#include <cstddef>
#include <cstdint>
#include <tuple>
#include <utility>
#include <variant>

namespace ao::rt
{
  TrackSource::~TrackSource() = default;

  async::Subscription TrackSource::subscribe(compat::MoveOnlyFunction<void(TrackSourceDelta const&)> handler) const
  {
    AO_EXPECTS(static_cast<bool>(handler), "Track source subscription handler must not be empty");

    if (_state == TrackSourceState::Invalidated)
    {
      handler(SourceInvalidated{});
      return {};
    }

    return _changedSignal.connect(
      [seen = _generation, handler = std::move(handler)](
        std::uint64_t generation, TrackSourceDelta const& batch) mutable
      {
        if (generation <= seen)
        {
          return;
        }

        // A skipped generation leaves an edit without its predecessor. Advance
        // before invoking the observer so nested delivery sees the new cursor.
        auto const skipped = generation - seen > 1;
        seen = generation;

        if (skipped && std::holds_alternative<delta::RegularTrackEditScript>(batch))
        {
          handler(SourceReset{});
        }
        else
        {
          handler(batch);
        }
      });
  }

  void TrackSource::invalidate() noexcept
  {
    if (tryPrepareInvalidation())
    {
      publishInvalidation();
    }
  }

  bool TrackSource::tryPrepareInvalidation() noexcept
  {
    if (_state == TrackSourceState::Invalidated)
    {
      return false;
    }

    _state = TrackSourceState::Invalidated;
    markSnapshotInstalled();
    discardSnapshot();
    return true;
  }

  void TrackSource::publishInvalidation() noexcept
  {
    _changedSignal.emitAndDisconnect(_generation, SourceInvalidated{});
  }

  void TrackSource::notifyReset()
  {
    std::ignore = tryPublishDelta(SourceReset{}, size());
  }

  bool TrackSource::tryPublishDelta(TrackSourceDelta message, std::size_t const previousSize)
  {
    if (_state == TrackSourceState::Invalidated)
    {
      return false;
    }

    markSnapshotInstalled();
    publishInstalledDelta(message, previousSize);
    return true;
  }

  void TrackSource::publishInstalledDelta(TrackSourceDelta const& message, std::size_t const previousSize)
  {
    AO_INVARIANT(isValidTrackSourceDelta(message, previousSize) && !std::holds_alternative<SourceInvalidated>(message));
    _changedSignal.emit(_generation, message);
  }
} // namespace ao::rt
