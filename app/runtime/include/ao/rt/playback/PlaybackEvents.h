// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/playback/PlaybackSnapshot.h>

#include <chrono>

namespace ao::rt
{
  using PlaybackSnapshotObserver = compat::MoveOnlyFunction<void(PlaybackSnapshot const&)>;

  /** Transient application-navigation request emitted by the playback boundary. */
  struct PlaybackRevealTrackRequest final
  {
    TrackId trackId = kInvalidTrackId;
    ViewId preferredViewId = kInvalidViewId;
    ListId preferredListId = kInvalidListId;
    // A playing-track command follows source membership; explicit view reveals keep their target.
    bool fromPlaybackSource = false;
  };

  /**
   * Playback publication and transient-event subscriptions. The current
   * snapshot remains owned and read directly through `PlaybackService`; this role
   * reports when a new snapshot is published and carries events that are not
   * self-contained application state. Every method is
   * callback-executor-affine; handlers run on the executor thread and must
   * defer owner teardown to a later turn. Ordinary playback commands issued by
   * a handler never run inline. A queued start can be superseded before it runs.
   * During delivery, `tryNext` and `trySeek` return `false` instead of queuing.
   */
  class PlaybackEvents
  {
  public:
    virtual ~PlaybackEvents() = default;

    PlaybackEvents(PlaybackEvents const&) = delete;
    PlaybackEvents& operator=(PlaybackEvents const&) = delete;
    PlaybackEvents(PlaybackEvents&&) = delete;
    PlaybackEvents& operator=(PlaybackEvents&&) = delete;

    virtual async::Subscription onSnapshot(PlaybackSnapshotObserver observer) = 0;
    virtual async::Subscription onSeekPreview(compat::MoveOnlyFunction<void(std::chrono::milliseconds)> handler) = 0;
    // Cancellation or a rejected pointer Final can end its preview without a snapshot or position revision.
    virtual async::Subscription onSeekPreviewEnded(compat::MoveOnlyFunction<void(PlaybackOccurrenceId)> handler) = 0;
    virtual async::Subscription onRevealTrackRequested(
      compat::MoveOnlyFunction<void(PlaybackRevealTrackRequest const&)> handler) = 0;

  protected:
    PlaybackEvents() = default;
  };
} // namespace ao::rt
