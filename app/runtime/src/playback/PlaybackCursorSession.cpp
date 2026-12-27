// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/playback/PlaybackCursorSession.h"

#include "runtime/playback/PlaybackTransport.h"
#include "runtime/playback/ProjectionAnchor.h"
#include "runtime/playback/ShuffleHistory.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/audio/PlaybackInput.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/PlaybackLaunchSpec.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PreparedPlayback.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceCache.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt
{
  namespace
  {
    Result<std::unique_ptr<PlaybackCursorSession>> buildSession(PlaybackLaunchSpec launchSpec,
                                                                std::optional<TrackId> optCurrentTrackId,
                                                                std::optional<std::size_t> const optSavedAnchor,
                                                                TrackSourceCache& sources,
                                                                ViewService const& views,
                                                                RepeatMode const repeatMode,
                                                                ShuffleMode const shuffleMode,
                                                                ShuffleHistory::CandidateChooser candidateChooser)
    {
      AO_EXPECTS(optCurrentTrackId || optSavedAnchor, "Playback session requires a current track or a saved anchor");

      if (launchSpec.sourceListId == kInvalidListId || optCurrentTrackId == kInvalidTrackId)
      {
        return makeError(Error::Code::InvalidInput, "Playback launch requires valid source and track identities");
      }

      auto baseSourceRes = sources.acquire(launchSpec.sourceListId);

      if (!baseSourceRes)
      {
        return std::unexpected{baseSourceRes.error()};
      }

      auto baseSourceLease = std::move(*baseSourceRes);
      auto projectionSourceLease = baseSourceLease;

      if (!launchSpec.quickFilterExpression.empty())
      {
        auto filteredRes = sources.acquire(
          SourceSpec{.baseListId = launchSpec.sourceListId, .filterExpression = launchSpec.quickFilterExpression});

        if (!filteredRes)
        {
          return std::unexpected{filteredRes.error()};
        }

        projectionSourceLease = std::move(*filteredRes);
      }

      if (auto const optError = sources.sourceError(projectionSourceLease); optError)
      {
        return std::unexpected{*optError};
      }

      if (projectionSourceLease->state() == TrackSourceState::Invalidated)
      {
        return makeError(Error::Code::InvalidState, "Playback source was invalidated during launch");
      }

      auto projectionPtr = views.createTransientTrackListProjection(std::move(projectionSourceLease), launchSpec.order);
      auto optCurrentIndex = optCurrentTrackId ? projectionPtr->indexOf(*optCurrentTrackId) : std::nullopt;

      if (!optCurrentIndex && !optSavedAnchor)
      {
        return makeError(Error::Code::NotFound, "Start track is not present in the captured playback projection");
      }

      auto const size = projectionPtr->size();

      if (!optCurrentTrackId)
      {
        if (*optSavedAnchor >= size && (size == 0 || repeatMode != RepeatMode::All))
        {
          return nullptr;
        }

        optCurrentIndex = *optSavedAnchor < size ? *optSavedAnchor : 0;
        optCurrentTrackId = projectionPtr->trackIdAt(*optCurrentIndex);
      }

      auto currentAnchor = optCurrentIndex ? ProjectionAnchor::bound(*optCurrentTrackId, *optCurrentIndex, size)
                                           : ProjectionAnchor::gap(*optCurrentTrackId, *optSavedAnchor, size);
      return std::make_unique<PlaybackCursorSession>(std::move(launchSpec),
                                                     std::move(baseSourceLease),
                                                     std::move(projectionPtr),
                                                     std::move(currentAnchor),
                                                     repeatMode,
                                                     shuffleMode,
                                                     std::move(candidateChooser));
    }
  } // namespace

  struct PlaybackCursorSession::EmptyTraversal final
  {
    std::unordered_map<TrackId, audio::PlaybackInput> triedInputs;
    std::optional<std::uint64_t> optVerifiedRevision;
  };

  Result<std::unique_ptr<PlaybackCursorSession>> PlaybackCursorSession::create(
    PlaybackLaunchSpec launchSpec,
    TrackId const startTrackId,
    TrackSourceCache& sources,
    ViewService const& views,
    RepeatMode const repeatMode,
    ShuffleMode const shuffleMode,
    ShuffleHistory::CandidateChooser candidateChooser)
  {
    return buildSession(std::move(launchSpec),
                        startTrackId,
                        std::nullopt,
                        sources,
                        views,
                        repeatMode,
                        shuffleMode,
                        std::move(candidateChooser));
  }

  Result<std::unique_ptr<PlaybackCursorSession>> PlaybackCursorSession::createForRestore(
    PlaybackLaunchSpec launchSpec,
    std::optional<TrackId> const optCurrentTrackId,
    std::size_t const anchorIndex,
    TrackSourceCache& sources,
    ViewService const& views,
    RepeatMode const repeatMode,
    ShuffleMode const shuffleMode,
    ShuffleHistory::CandidateChooser candidateChooser)
  {
    return buildSession(std::move(launchSpec),
                        optCurrentTrackId,
                        anchorIndex,
                        sources,
                        views,
                        repeatMode,
                        shuffleMode,
                        std::move(candidateChooser));
  }

  PlaybackCursorSession::PlaybackCursorSession(PlaybackLaunchSpec launchSpec,
                                               TrackSourceLease baseSourceLease,
                                               std::unique_ptr<TrackListProjection> projectionPtr,
                                               ProjectionAnchor currentAnchor,
                                               RepeatMode const repeatMode,
                                               ShuffleMode const shuffleMode,
                                               ShuffleHistory::CandidateChooser candidateChooser)
    : _baseSourceLease{std::move(baseSourceLease)}
    , _projectionPtr{std::move(projectionPtr)}
    , _shuffleHistory{std::move(candidateChooser)}
    , _cursor{std::move(launchSpec), std::move(currentAnchor), repeatMode, shuffleMode, *this}
  {
  }

  PlaybackCursorSession::~PlaybackCursorSession() = default;

  void PlaybackCursorSession::startObserving(ProjectionBatchHandler handler)
  {
    AO_EXPECTS(!_projectionSubscription, "Playback cursor session is already observing its projection");
    AO_EXPECTS(handler, "Playback cursor session requires a projection batch handler");

    _projectionBatchHandler = std::move(handler);
    _projectionSubscription =
      _projectionPtr->subscribe([this](TrackListProjectionDeltaBatch const& batch) { handleProjectionBatch(batch); });
  }

  std::size_t PlaybackCursorSession::projectionSize() const
  {
    return _projectionPtr->size();
  }

  TrackId PlaybackCursorSession::trackIdAt(std::size_t const index) const
  {
    return _projectionPtr->trackIdAt(index);
  }

  std::optional<std::size_t> PlaybackCursorSession::indexOf(TrackId const trackId) const
  {
    return _projectionPtr->indexOf(trackId);
  }

  ProjectionAnchor PlaybackCursorSession::anchorFor(TrackId const trackId, std::size_t const fallbackGap) const
  {
    if (auto const optIndex = indexOf(trackId); optIndex)
    {
      return ProjectionAnchor::bound(trackId, *optIndex, projectionSize());
    }

    return ProjectionAnchor::gap(trackId, fallbackGap, projectionSize());
  }

  PlaybackCursor::Changes PlaybackCursorSession::refreshSemanticState()
  {
    return _cursor.refreshSemanticState(*this);
  }

  PlaybackCursor::Changes PlaybackCursorSession::setPreviousRestartAvailable(bool const available)
  {
    return _cursor.setPreviousRestartAvailable(available, *this);
  }

  PlaybackCursor::Changes PlaybackCursorSession::setPlaybackMode(ShuffleMode const shuffle, RepeatMode const repeat)
  {
    auto const changes = _cursor.setPlaybackMode(shuffle, repeat, *this);
    refreshEmptyMembership();
    return changes;
  }

  PlaybackCursor::CommandResolution PlaybackCursorSession::resolvePrevious()
  {
    return _cursor.resolvePrevious(*this);
  }

  void PlaybackCursorSession::resetEmptyTraversal() noexcept
  {
    _emptyTraversalPtr.reset();
  }

  void PlaybackCursorSession::refreshEmptyMembership()
  {
    if (!_emptyTraversalPtr)
    {
      return;
    }

    std::erase_if(_emptyTraversalPtr->triedInputs,
                  [this](auto const& entry)
                  {
                    return !indexOf(entry.first) &&
                           !(_cursor.repeatMode() == RepeatMode::One && entry.first == _cursor.currentTrackId());
                  });
  }

  std::optional<TrackId> PlaybackCursorSession::untriedShuffleCandidate()
  {
    auto candidates = projectionSnapshot();
    auto const excludeCurrent = _cursor.anchor().state() == ProjectionAnchor::State::Bound &&
                                (candidates.size() != 1 || _cursor.repeatMode() != RepeatMode::All);
    std::erase_if(
      candidates,
      [this, excludeCurrent](TrackId const id)
      { return (excludeCurrent && id == _cursor.currentTrackId()) || _emptyTraversalPtr->triedInputs.contains(id); });

    if (candidates.empty())
    {
      return std::nullopt;
    }

    auto const selected = _shuffleHistory.chooseCandidate(candidates);
    AO_INVARIANT(std::ranges::contains(candidates, selected), "Shuffle candidate chooser returned an ineligible track");
    return selected;
  }

  void PlaybackCursorSession::rememberEmptyInput(audio::PlaybackInput const& endedInput,
                                                 library::MusicLibrary const& library)
  {
    if (!_emptyTraversalPtr)
    {
      _emptyTraversalPtr = std::make_unique<EmptyTraversal>();
    }

    auto& traversal = *_emptyTraversalPtr;

    if (auto const current = _cursor.currentTrackId(); _cursor.repeatMode() == RepeatMode::One || indexOf(current))
    {
      traversal.triedInputs.insert_or_assign(current, endedInput);
    }

    // The first open may predate this traversal. Later automatic opens occur after
    // the preceding resolution: if its library revision is unchanged, their inputs
    // still match. Revalidate relinks, segment/manifest changes, etc. in one snapshot.
    auto const transaction = library.readTransaction();

    if (auto const revision = library.libraryRevision(transaction); traversal.optVerifiedRevision != revision)
    {
      std::erase_if(traversal.triedInputs,
                    [&](auto const& entry)
                    {
                      auto const requestRes = playbackRequestForTrack(library, transaction, entry.first);
                      return !requestRes || requestRes->input != entry.second;
                    });
      traversal.optVerifiedRevision = revision;
    }
  }

  std::optional<TrackId> PlaybackCursorSession::untriedSequentialCandidate(TrackId const first) const
  {
    // resolveNext already applied Bound/Gap eligibility to the first row.
    auto const optFirstIndex = indexOf(first);
    AO_INVARIANT(optFirstIndex, "Resolved sequential successor is missing from the live projection");

    auto index = *optFirstIndex;
    auto const size = projectionSize();

    for (std::size_t offset = 1; offset < size; ++offset)
    {
      if (++index == size)
      {
        if (_cursor.repeatMode() != RepeatMode::All)
        {
          break;
        }

        index = 0;
      }

      if (auto const id = trackIdAt(index); !_emptyTraversalPtr->triedInputs.contains(id))
      {
        return id;
      }
    }

    return std::nullopt;
  }

  PlaybackCursor::CommandResolution PlaybackCursorSession::resolveAfterEmpty(audio::PlaybackInput const& endedInput,
                                                                             library::MusicLibrary const& library)
  {
    auto const next = _cursor.resolveNext();

    if (next.action != PlaybackCursor::CommandAction::StartTrack)
    {
      return next;
    }

    rememberEmptyInput(endedInput, library);

    if (!_emptyTraversalPtr->triedInputs.contains(next.trackId))
    {
      return next;
    }

    auto optUntried = std::optional<TrackId>{};

    if (_cursor.repeatMode() != RepeatMode::One)
    {
      optUntried =
        _cursor.shuffleMode() == ShuffleMode::On ? untriedShuffleCandidate() : untriedSequentialCandidate(next.trackId);
    }

    return optUntried ? PlaybackCursor::CommandResolution{.action = PlaybackCursor::CommandAction::StartTrack,
                                                          .trackId = *optUntried,}
                      : PlaybackCursor::CommandResolution{.action = PlaybackCursor::CommandAction::Stop};
  }

  std::optional<TrackId> PlaybackCursorSession::rerollShuffleForward(std::span<TrackId const> const excludedTrackIds,
                                                                     ShuffleHistory::OnExhaustion const onExhaustion)
  {
    auto const projection = projectionSnapshot();
    return _shuffleHistory.rerollForwardCandidate(projection,
                                                  _cursor.currentTrackId(),
                                                  _cursor.anchor().state() == ProjectionAnchor::State::Bound,
                                                  _cursor.repeatMode() == RepeatMode::All,
                                                  excludedTrackIds,
                                                  onExhaustion);
  }

  Result<PlaybackCursor::Changes> PlaybackCursorSession::adoptCurrent(
    TrackId const trackId,
    std::optional<PreparedNextToken> const optPreparedNextToken,
    ShuffleHistory::TransitionOrigin const origin)
  {
    if (trackId == kInvalidTrackId)
    {
      return makeError(Error::Code::InvalidInput, "Playback transition requires a valid track identity");
    }

    auto const leavingTrackId = _cursor.currentTrackId();

    if (_cursor.sourceState() == PlaybackCursor::SourceState::Invalidated)
    {
      if (optPreparedNextToken)
      {
        auto const optWinner = _preparedNextRegistry.resolveWinner(*optPreparedNextToken);
        AO_INVARIANT(optWinner, "Prepared transition token is unknown to this playback session");
      }
      else
      {
        _preparedNextRegistry.clear();
      }

      return _cursor.adoptInvalidatedCurrent(trackId);
    }

    auto optAnchor = std::optional<ProjectionAnchor>{};

    if (optPreparedNextToken)
    {
      optAnchor = _preparedNextRegistry.resolveWinner(*optPreparedNextToken);

      AO_INVARIANT(optAnchor, "Prepared transition token is unknown to this playback session");
    }
    else
    {
      _preparedNextRegistry.clear();
      optAnchor = anchorFor(trackId, _cursor.anchor().anchorIndex());
    }

    _shuffleHistory.recordTransition(leavingTrackId, trackId, origin);
    return _cursor.adoptLiveCurrent(std::move(*optAnchor), *this);
  }

  void PlaybackCursorSession::invalidatePreparedNext(std::optional<PreparedNextToken> const optDisarmedToken)
  {
    _preparedNextRegistry.invalidate(optDisarmedToken);
  }

  void PlaybackCursorSession::clearPreparedCoveredBy(PreparedCancellationBarrier const barrier) noexcept
  {
    _preparedNextRegistry.clearCoveredByBarrier(barrier);
  }

  void PlaybackCursorSession::handleProjectionBatch(TrackListProjectionDeltaBatch const& batch)
  {
    auto const sourceInvalidated =
      batch.deltas.size() == 1 && std::holds_alternative<ProjectionSourceInvalidated>(batch.deltas.front());
    auto changes = PlaybackCursor::Changes{};

    if (sourceInvalidated)
    {
      resetEmptyTraversal();
      changes = _cursor.invalidateSource(*this);
    }
    else
    {
      _preparedNextRegistry.applyBatch(
        batch, projectionSize(), [this](TrackId const trackId) { return indexOf(trackId); });
      changes = _cursor.applyProjectionBatch(batch, *this);
      refreshEmptyMembership();
    }

    _projectionBatchHandler(changes, sourceInvalidated);
  }

  std::vector<TrackId> PlaybackCursorSession::projectionSnapshot() const
  {
    auto trackIds = std::vector<TrackId>{};
    trackIds.reserve(projectionSize());

    for (std::size_t index = 0; index < projectionSize(); ++index)
    {
      trackIds.push_back(trackIdAt(index));
    }

    return trackIds;
  }

  std::optional<TrackId> PlaybackCursorSession::shuffleForwardCandidate(TrackId const currentTrackId,
                                                                        bool const currentIsBound,
                                                                        bool const repeatAll)
  {
    auto const projection = projectionSnapshot();
    return _shuffleHistory.forwardCandidate(projection, currentTrackId, currentIsBound, repeatAll);
  }

  bool PlaybackCursorSession::hasShufflePrevious(TrackId const currentTrackId) const
  {
    return _shuffleHistory.hasPrevious(currentTrackId, [this](TrackId const id) { return indexOf(id).has_value(); });
  }

  std::optional<TrackId> PlaybackCursorSession::popShufflePrevious(TrackId const currentTrackId)
  {
    return _shuffleHistory.popPrevious(currentTrackId, [this](TrackId const id) { return indexOf(id).has_value(); });
  }

  void PlaybackCursorSession::invalidateShuffleForwardCandidate() noexcept
  {
    _shuffleHistory.invalidateForwardCandidate();
  }

  void PlaybackCursorSession::clearShuffleState() noexcept
  {
    _shuffleHistory.clear();
  }
} // namespace ao::rt
