// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors

#pragma once

#include "TrackSourceDelta.h"
#include <ao/CoreIds.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <cstddef>
#include <cstdint>
#include <optional>

namespace ao::rt
{
  namespace test
  {
    struct TrackSourceAccess;
  }

  enum class TrackSourceState : std::uint8_t
  {
    Live,
    Invalidated,
  };

  /**
   * TrackSource - Abstract base class for TrackId membership lists.
   */
  class TrackSource
  {
  public:
    virtual ~TrackSource();

    TrackSource(TrackSource const&) = delete;
    TrackSource& operator=(TrackSource const&) = delete;
    TrackSource(TrackSource&&) = delete;
    TrackSource& operator=(TrackSource&&) = delete;

    virtual std::size_t size() const = 0;
    virtual TrackId trackIdAt(std::size_t index) const = 0;
    virtual std::optional<std::size_t> indexOf(TrackId id) const = 0;

    TrackSourceState state() const noexcept { return _state; }

    async::Subscription subscribe(compat::MoveOnlyFunction<void(TrackSourceDelta const&)> handler) const;

  protected:
    TrackSource() = default;

    void invalidate() noexcept;
    bool tryPrepareInvalidation() noexcept;
    void publishInvalidation() noexcept;

    // Advance the generation when installing each snapshot, not when notifying its observers.
    void markSnapshotInstalled() noexcept { ++_generation; }
    void publishInstalledDelta(TrackSourceDelta const& message, std::size_t previousSize);
    void notifyReset();

    bool tryPublishDelta(TrackSourceDelta message, std::size_t previousSize);

  private:
    virtual void discardSnapshot() noexcept {}

    TrackSourceState _state = TrackSourceState::Live;
    std::uint64_t _generation = 0;
    mutable async::Signal<std::uint64_t, TrackSourceDelta const&> _changedSignal;

    friend struct test::TrackSourceAccess;
  };
} // namespace ao::rt
