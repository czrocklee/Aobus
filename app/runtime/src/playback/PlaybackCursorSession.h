// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "runtime/playback/PlaybackCursor.h"
#include "runtime/playback/PreparedNextRegistry.h"
#include "runtime/playback/ProjectionAnchor.h"
#include "runtime/playback/ShuffleHistory.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/PlaybackLaunchSpec.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PreparedPlayback.h>
#include <ao/rt/source/TrackSourceLease.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ao::audio
{
  struct PlaybackInput;
}

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class TrackListProjection;
  class TrackSourceCache;
  class ViewService;
  struct TrackListProjectionDeltaBatch;

  /** Owns one bounded live-list playback source/projection conversation. */
  class [[nodiscard]] PlaybackCursorSession final : private PlaybackCursorPolicy
  {
  public:
    using ProjectionBatchHandler =
      compat::MoveOnlyFunction<void(PlaybackCursor::Changes changes, bool sourceInvalidated)>;

    static Result<std::unique_ptr<PlaybackCursorSession>> create(PlaybackLaunchSpec launchSpec,
                                                                 TrackId startTrackId,
                                                                 TrackSourceCache& sources,
                                                                 ViewService const& views,
                                                                 RepeatMode repeatMode,
                                                                 ShuffleMode shuffleMode,
                                                                 ShuffleHistory::CandidateChooser candidateChooser);

    /**
     * A surviving track outside the projection stays a Gap. Pass nullopt for a deleted track to promote the row at
     * anchorIndex, wrapping to row zero only under Repeat All. No replacement yields a successful null session.
     */
    static Result<std::unique_ptr<PlaybackCursorSession>> createForRestore(
      PlaybackLaunchSpec launchSpec,
      std::optional<TrackId> optCurrentTrackId,
      std::size_t anchorIndex,
      TrackSourceCache& sources,
      ViewService const& views,
      RepeatMode repeatMode,
      ShuffleMode shuffleMode,
      ShuffleHistory::CandidateChooser candidateChooser);

    ~PlaybackCursorSession() override;

    PlaybackCursorSession(PlaybackCursorSession const&) = delete;
    PlaybackCursorSession& operator=(PlaybackCursorSession const&) = delete;
    PlaybackCursorSession(PlaybackCursorSession&&) = delete;
    PlaybackCursorSession& operator=(PlaybackCursorSession&&) = delete;

    /** Starts observation only after the service owns this complete session. */
    void startObserving(ProjectionBatchHandler handler);

    PlaybackCursor& cursor() noexcept { return _cursor; }
    PlaybackCursor const& cursor() const noexcept { return _cursor; }
    PreparedNextRegistry& preparedNextRegistry() noexcept { return _preparedNextRegistry; }
    PreparedNextRegistry const& preparedNextRegistry() const noexcept { return _preparedNextRegistry; }
    ShuffleHistory& shuffleHistory() noexcept { return _shuffleHistory; }
    std::optional<TrackId> rerollShuffleForward(std::span<TrackId const> excludedTrackIds,
                                                ShuffleHistory::OnExhaustion onExhaustion);

    // Public snapshot access is also the private cursor-policy implementation.
    // NOLINTNEXTLINE(misc-override-with-different-visibility)
    std::size_t projectionSize() const override;
    // NOLINTNEXTLINE(misc-override-with-different-visibility)
    TrackId trackIdAt(std::size_t index) const override;
    // NOLINTNEXTLINE(misc-override-with-different-visibility)
    std::optional<std::size_t> indexOf(TrackId trackId) const override;

    ProjectionAnchor anchorFor(TrackId trackId, std::size_t fallbackGap) const;
    PlaybackCursor::Changes refreshSemanticState();
    PlaybackCursor::Changes setPreviousRestartAvailable(bool available);
    PlaybackCursor::Changes setPlaybackMode(ShuffleMode shuffle, RepeatMode repeat);
    PlaybackCursor::CommandResolution resolvePrevious();
    PlaybackCursor::CommandResolution resolveAfterEmpty(audio::PlaybackInput const& endedInput,
                                                        library::MusicLibrary const& library);
    void resetEmptyTraversal() noexcept;
    Result<PlaybackCursor::Changes> adoptCurrent(TrackId trackId,
                                                 std::optional<PreparedNextToken> optPreparedNextToken,
                                                 ShuffleHistory::TransitionOrigin origin);

    void invalidatePreparedNext(std::optional<PreparedNextToken> optDisarmedToken);
    void clearPreparedCoveredBy(PreparedCancellationBarrier barrier) noexcept;

    std::size_t incrementConsecutiveFailureCount() noexcept { return ++_consecutiveFailureCount; }
    void resetConsecutiveFailureCount() noexcept { _consecutiveFailureCount = 0; }

    // Construction is exposed only in this runtime-internal header so shared launch/restore factories can build it.
    PlaybackCursorSession(PlaybackLaunchSpec launchSpec,
                          TrackSourceLease baseSourceLease,
                          std::unique_ptr<TrackListProjection> projectionPtr,
                          ProjectionAnchor currentAnchor,
                          RepeatMode repeatMode,
                          ShuffleMode shuffleMode,
                          ShuffleHistory::CandidateChooser candidateChooser);

  private:
    struct EmptyTraversal;

    void handleProjectionBatch(TrackListProjectionDeltaBatch const& batch);
    void refreshEmptyMembership();
    void rememberEmptyInput(audio::PlaybackInput const& endedInput, library::MusicLibrary const& library);
    std::optional<TrackId> untriedShuffleCandidate();
    std::optional<TrackId> untriedSequentialCandidate(TrackId first) const;
    std::vector<TrackId> projectionSnapshot() const;

    std::optional<TrackId> shuffleForwardCandidate(TrackId currentTrackId,
                                                   bool currentIsBound,
                                                   bool repeatAll) override;
    bool hasShufflePrevious(TrackId currentTrackId) const override;
    std::optional<TrackId> popShufflePrevious(TrackId currentTrackId) override;
    void invalidateShuffleForwardCandidate() noexcept override;
    void clearShuffleState() noexcept override;

    TrackSourceLease _baseSourceLease;
    std::unique_ptr<TrackListProjection> _projectionPtr;
    ShuffleHistory _shuffleHistory;
    PlaybackCursor _cursor;
    PreparedNextRegistry _preparedNextRegistry;
    ProjectionBatchHandler _projectionBatchHandler;
    async::Subscription _projectionSubscription;
    std::size_t _consecutiveFailureCount = 0;
    std::unique_ptr<EmptyTraversal> _emptyTraversalPtr;
  };
} // namespace ao::rt
