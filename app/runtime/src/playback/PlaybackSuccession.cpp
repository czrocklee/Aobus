// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/playback/PlaybackSuccession.h"

#include "runtime/playback/PlaybackCursorSession.h"
#include "runtime/playback/PlaybackRestartDeadline.h"
#include "runtime/playback/PlaybackTransport.h"
#include "runtime/playback/ProjectionAnchor.h"
#include "runtime/playback/ShuffleHistory.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/Signal.h>
#include <ao/audio/LookaheadAdmission.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/PlaybackInput.h>
#include <ao/audio/Transport.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/NotificationIds.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackFailure.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/PreparedPlayback.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/source/TrackSourceCache.h>

#include <gsl-lite/gsl-lite.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <random>
#include <source_location>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    constexpr std::size_t kMaxConsecutivePlaybackFailures = 3;

    bool isRecoverableTrackFailure(PlaybackFailure const& failure) noexcept
    {
      return failure.recoverable &&
             (failure.kind == PlaybackFailureKind::TrackOpen || failure.kind == PlaybackFailureKind::Decode);
    }
  } // namespace

  struct PlaybackSuccession::Impl final
  {
    enum class NavigationDirection : std::uint8_t
    {
      Forward,
      Backward,
    };

    enum class DecodeRecovery : std::uint8_t
    {
      Inactive,
      NoStartedCandidate,
      StartedCandidate,
    };

    struct RestorableCursorSnapshot final
    {
      PlaybackLaunchSpec launchSpec;
      TrackId currentTrackId = kInvalidTrackId;
      std::size_t anchorIndex = 0;
    };

    struct PendingViewStart final
    {
      TrackId trackId = kInvalidTrackId;
      std::unique_ptr<PlaybackCursorSession> sessionPtr;
    };

    struct PendingLookahead final
    {
      TrackId trackId = kInvalidTrackId;
      ListId sourceListId = kInvalidListId;
      PlaybackOccurrenceId occurrenceId{};
      PlaybackTransport::PlaybackRequest request{};
      audio::LookaheadAdmission admission{};
      // Bounded per shuffle retry chain, not across the lifetime of the playing occurrence.
      std::size_t attemptCount = 0;
      ShuffleHistory::OnExhaustion onExhaustion = ShuffleHistory::OnExhaustion::DiscardCandidate;
      std::vector<TrackId> failedPreparationTrackIds;
    };

    struct FailedLookahead final
    {
      TrackId trackId;
      audio::PlaybackInput input;
    };

    Impl(async::Executor& executor,
         ViewService& views,
         TrackSourceCache& sources,
         library::MusicLibrary const& library,
         PlaybackTransport& transport,
         NotificationService& notifications,
         async::Runtime& asyncRuntime,
         ShuffleChooserFactory shuffleChooserFactory)
      : executor{executor}
      , views{views}
      , sources{sources}
      , library{library}
      , transport{transport}
      , notifications{notifications}
      , shuffleChooserFactory{std::move(shuffleChooserFactory)}
      , restartDeadline{asyncRuntime,
                        [this] { return this->transport.elapsed(); },
                        [this](bool const available) { handleRestartAvailabilityChanged(available); }}
    {
    }

    ~Impl() { shutdown(); }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    void ensureOnExecutor(std::source_location location = std::source_location::current()) const
    {
      AO_EXPECTS_AT(location, executor.isCurrent(), "PlaybackSuccession invoked off the executor thread");
    }

    ShuffleHistory::CandidateChooser makeCandidateChooser()
    {
      if (shuffleChooserFactory)
      {
        return shuffleChooserFactory();
      }

      return [generator = std::mt19937{std::random_device{}()}](std::span<TrackId const> candidates) mutable
      {
        if (candidates.empty())
        {
          return kInvalidTrackId;
        }

        auto distribution = std::uniform_int_distribution<std::size_t>{0, candidates.size() - 1};
        return candidates[distribution(generator)];
      };
    }

    bool isClosing() const noexcept { return closing; }

    bool isClockRunning() const { return transport.state().transport == audio::Transport::Playing; }

    static PlaybackSuccessionSourceState sourceStateFor(PlaybackCursorSession const* session) noexcept
    {
      if (session == nullptr)
      {
        return PlaybackSuccessionSourceState::Inactive;
      }

      return session->cursor().sourceState() == PlaybackCursor::SourceState::Live
               ? PlaybackSuccessionSourceState::Live
               : PlaybackSuccessionSourceState::Invalidated;
    }

    static bool isSameSemanticTuple(PlaybackSuccessionState const& lhs, PlaybackSuccessionState const& rhs) noexcept
    {
      return lhs.sourceState == rhs.sourceState && lhs.currentTrackId == rhs.currentTrackId &&
             lhs.hasNext == rhs.hasNext && lhs.hasPrevious == rhs.hasPrevious &&
             lhs.optResolvedSuccessor == rhs.optResolvedSuccessor;
    }

    void synchronizeState()
    {
      auto next = PlaybackSuccessionState{
        .sourceState = sourceStateFor(sessionPtr.get()),
        .shuffle = shuffleMode,
        .repeat = repeatMode,
      };

      if (sessionPtr)
      {
        auto const& cursor = sessionPtr->cursor();
        auto const& semantic = cursor.semanticTuple();
        next.currentTrackId = semantic.currentTrackId;
        next.sourceListId = cursor.launchSpec().sourceListId;
        next.hasNext = semantic.hasNext;
        next.hasPrevious = semantic.hasPrevious;
        next.optResolvedSuccessor = semantic.optResolvedSuccessor;
      }

      auto const semanticChanged = !isSameSemanticTuple(state, next);

      state = std::move(next);

      if (semanticChanged && !isClosing())
      {
        changedSignal.emit(state);
      }
    }

    void captureRestorableSnapshot()
    {
      if (!sessionPtr)
      {
        return;
      }

      auto const& cursor = sessionPtr->cursor();
      optLastRestorableSnapshot = RestorableCursorSnapshot{
        .launchSpec = cursor.launchSpec(),
        .currentTrackId = cursor.currentTrackId(),
        .anchorIndex = cursor.anchor().anchorIndex(),
      };
    }

    void notifyRestorableStateChanged()
    {
      if (!isClosing())
      {
        restorableStateChangedSignal.emit();
      }
    }

    void cancelPendingStart()
    {
      optPendingViewStart.reset();
      transport.cancelSuccessionStartPreparation();
    }

    void cancelPendingLookahead()
    {
      pendingLookaheadPtr.reset();
      transport.cancelSuccessionLookaheadPreparation();
    }

    void forgetSessionLookahead()
    {
      optInstalledLookahead.reset();
      failedLookaheadInputs = std::vector<FailedLookahead>{};
      lookaheadOccurrenceId = {};
    }

    bool isLookaheadCandidateCurrent(PendingLookahead const& pending) const
    {
      return !isClosing() && sessionPtr && transport.state().occurrenceId == pending.occurrenceId &&
             sessionPtr->cursor().launchSpec().sourceListId == pending.sourceListId &&
             sessionPtr->cursor().sourceState() == PlaybackCursor::SourceState::Live &&
             sessionPtr->cursor().semanticTuple().optResolvedSuccessor == pending.trackId &&
             sessionPtr->indexOf(pending.trackId).has_value();
    }

    bool isPendingLookaheadCurrent(std::shared_ptr<PendingLookahead> const& pendingPtr) const
    {
      return pendingLookaheadPtr == pendingPtr && isLookaheadCandidateCurrent(*pendingPtr);
    }

    bool acceptsPendingStart()
    {
      return !isClosing() && optPendingViewStart && optPendingViewStart->sessionPtr &&
             optPendingViewStart->sessionPtr->cursor().sourceState() == PlaybackCursor::SourceState::Live &&
             optPendingViewStart->sessionPtr->indexOf(optPendingViewStart->trackId).has_value();
    }

    void completePendingStart(Result<PreparedPlaybackStart> preparedStartRes)
    {
      if (!optPendingViewStart)
      {
        return;
      }

      if (!preparedStartRes)
      {
        optPendingViewStart.reset();
        return;
      }

      auto pending = std::move(*optPendingViewStart);
      optPendingViewStart.reset();
      auto startRes = transport.commitStagedPlayback(std::move(*preparedStartRes), false);

      if (!startRes || isClosing())
      {
        return;
      }

      if (sessionPtr)
      {
        sessionPtr->clearPreparedCoveredBy(startRes->cancellationBarrier);
        captureRestorableSnapshot();
      }

      // The candidate was built at admission time. Mode commands remain live
      // while preparation runs, so settle it against the latest preferences
      // before the candidate becomes the authoritative cursor.
      std::ignore = pending.sessionPtr->setPlaybackMode(shuffleMode, repeatMode);
      sessionPtr = std::move(pending.sessionPtr);
      startObservingCurrentSession();
      // An accepted user start begins a fresh streak, even if final setup failed.
      resetFailureState();
      restartDeadline.replaceSession(std::chrono::milliseconds{0}, startRes->playbackStarted && isClockRunning());
      tryReprepareNext(false);
      synchronizeState();
      notifyRestorableStateChanged();

      if (!isClosing())
      {
        explicitStartSettledSignal.emit();
      }
    }

    void deactivateSession()
    {
      cancelPendingStart();
      cancelPendingLookahead();

      if (!sessionPtr)
      {
        return;
      }

      captureRestorableSnapshot();
      auto const optDisarmedToken = transport.clearPreparedNext();
      sessionPtr->invalidatePreparedNext(optDisarmedToken);
      sessionPtr.reset();
      forgetSessionLookahead();
      restartDeadline.clearSession();
      resetFailureState();
      synchronizeState();
    }

    void stopTerminal(bool postNotification)
    {
      cancelPendingStart();
      cancelPendingLookahead();

      if (!sessionPtr)
      {
        return;
      }

      captureRestorableSnapshot();
      stoppingTransport = true;

      if (auto const barrier = transport.stop(); sessionPtr)
      {
        sessionPtr->clearPreparedCoveredBy(barrier);
      }

      stoppingTransport = false;
      sessionPtr.reset();
      forgetSessionLookahead();
      restartDeadline.clearSession();
      resetFailureState();
      synchronizeState();

      if (postNotification && !isClosing())
      {
        notifications.post(NotificationRequest{
          .severity = NotificationSeverity::Info,
          .message = NotificationReport{.templateId = NotificationReportTemplate::PlaybackSequenceFinished},
          .lifetime = NotificationLifetime::transient(),
        });
      }
    }

    void resetFailureState() noexcept
    {
      optSkipReportKey.reset();
      skippedFailureCount = 0;
      decodeRecovery = DecodeRecovery::Inactive;

      if (sessionPtr)
      {
        sessionPtr->resetConsecutiveFailureCount();
      }
    }

    void reportSkippedTrack()
    {
      ++skippedFailureCount;

      if (!optSkipReportKey)
      {
        ++nextSkipReportKey;
        optSkipReportKey.emplace(std::format("playback-sequence.skipped-tracks.{}", nextSkipReportKey));
      }

      notifications.createOrUpdate(*optSkipReportKey,
                                   NotificationRequest{
                                     .severity = NotificationSeverity::Warning,
                                     .message =
                                       NotificationReport{
                                         .templateId = NotificationReportTemplate::PlaybackTracksSkipped,
                                         .count = skippedFailureCount,
                                       },
                                     .lifetime = NotificationLifetime::history(),
                                   });
    }

    void reportFailureLimit()
    {
      notifications.post(NotificationRequest{
        .severity = NotificationSeverity::Error,
        .message =
          NotificationReport{
            .templateId = NotificationReportTemplate::PlaybackStoppedAfterFailures,
            .count = kMaxConsecutivePlaybackFailures,
          },
        .lifetime = NotificationLifetime::pinned(),
      });
    }

    void reportTerminalTrackFailure(PlaybackFailure const& failure)
    {
      notifications.post(NotificationRequest{
        .severity = NotificationSeverity::Error,
        .message =
          NotificationReport{
            .templateId = NotificationReportTemplate::PlaybackStoppedForTrack,
            .trackId = failure.trackId,
            .subject = failure.title,
            .detail = failure.error.message,
          },
        .lifetime = NotificationLifetime::pinned(),
      });
    }

    void startObservingCurrentSession()
    {
      forgetSessionLookahead();
      sessionPtr->startObserving(
        [this](PlaybackCursor::Changes const changes, bool const sourceInvalidated)
        {
          if (!isClosing())
          {
            handleProjectionBatch(changes, sourceInvalidated);
          }
        });
    }

    void handleProjectionBatch(PlaybackCursor::Changes const changes, bool const sourceInvalidated)
    {
      if (!sessionPtr)
      {
        return;
      }

      if (sourceInvalidated)
      {
        disarmLookahead();
        captureRestorableSnapshot();
      }
      else
      {
        tryReprepareNext(false);
      }

      if (changes.semanticChanged || sourceInvalidated)
      {
        synchronizeState();
      }

      if (changes.restorableStateChanged)
      {
        notifyRestorableStateChanged();
      }
    }

    bool tryRetryLookahead(PendingLookahead pending)
    {
      if (!isLookaheadCandidateCurrent(pending) || sessionPtr->cursor().shuffleMode() != ShuffleMode::On ||
          sessionPtr->cursor().repeatMode() == RepeatMode::One ||
          pending.attemptCount >= kMaxConsecutivePlaybackFailures)
      {
        return false;
      }

      // Preparation failures exclude a Track within this chain. For installed failures,
      // exclude only the input that failed: a relink can be a viable alternative.
      auto excluded = pending.failedPreparationTrackIds;

      if (!failedLookaheadInputs.empty())
      {
        auto const transaction = library.readTransaction();

        for (auto const& failed : failedLookaheadInputs)
        {
          if (!std::ranges::contains(excluded, failed.trackId))
          {
            auto const requestRes = playbackRequestForTrack(library, transaction, failed.trackId);

            if (requestRes && requestRes->input == failed.input)
            {
              excluded.push_back(failed.trackId);
            }
          }
        }
      }

      auto const optRetry = sessionPtr->rerollShuffleForward(excluded, pending.onExhaustion);

      if (!optRetry)
      {
        return false;
      }

      if (auto const effect = sessionPtr->refreshSemanticState(); effect.semanticChanged)
      {
        synchronizeState();
      }

      pending.trackId = *optRetry;
      return tryPrepareLookahead(std::move(pending), playbackRequestForTrack(library, *optRetry));
    }

    bool tryRetryPreparationFailure(PendingLookahead pending)
    {
      pending.failedPreparationTrackIds.push_back(pending.trackId);
      return tryRetryLookahead(std::move(pending));
    }

    bool tryCompleteLookahead(std::shared_ptr<PendingLookahead> const& pendingPtr,
                              Result<PreparedNextToken> preparedRes)
    {
      if (pendingLookaheadPtr != pendingPtr)
      {
        return false;
      }

      auto pending = std::move(*pendingPtr);
      pendingLookaheadPtr.reset();

      if (!preparedRes)
      {
        return preparedRes.error().code != Error::Code::Conflict && tryRetryPreparationFailure(std::move(pending));
      }

      if (!sessionPtr)
      {
        std::ignore = transport.clearPreparedNext();
        return false;
      }

      auto& session = *sessionPtr;
      session.preparedNextRegistry().activate(
        *preparedRes, session.anchorFor(pending.trackId, session.cursor().anchor().anchorIndex()));

      if (!isLookaheadCandidateCurrent(pending))
      {
        // Register before disarming: the render thread may already have
        // latched this token. An exact disarm forgets it, while a missing
        // acknowledgement retires the commitment until the winner arrives.
        auto const optDisarmedToken = transport.clearPreparedNext();
        session.invalidatePreparedNext(optDisarmedToken);
        return false;
      }

      optInstalledLookahead.emplace(std::move(pending));
      return true;
    }

    enum class LookaheadTrigger : std::uint8_t
    {
      ResolvedSuccessor,
      AfterInstalledFailure,
    };

    bool tryPrepareLookahead(PendingLookahead pending,
                             Result<PlaybackTransport::PlaybackRequest> requestRes,
                             LookaheadTrigger const trigger = LookaheadTrigger::ResolvedSuccessor)
    {
      if (requestRes &&
          std::ranges::any_of(failedLookaheadInputs,
                              [&](FailedLookahead const& failed)
                              { return failed.trackId == pending.trackId && failed.input == requestRes->input; }))
      {
        // Only the installed failure itself can reroll on a suppressed input. A fresh
        // admission (for example after a seek) doesn't change the foreground reservation.
        return trigger == LookaheadTrigger::AfterInstalledFailure && tryRetryLookahead(std::move(pending));
      }

      ++pending.attemptCount;

      if (!requestRes)
      {
        return requestRes.error().code != Error::Code::InvalidState &&
               requestRes.error().code != Error::Code::Conflict && tryRetryPreparationFailure(std::move(pending));
      }

      pending.request = *requestRes;
      auto const sourceListId = pending.sourceListId;
      auto const pendingPtr = std::make_shared<PendingLookahead>(std::move(pending));
      auto const pendingWeakPtr = std::weak_ptr{pendingPtr};
      pendingLookaheadPtr = pendingPtr;

      auto admittedRes = transport.prepareSuccessionNextAsync(
        std::move(*requestRes),
        sourceListId,
        [this, pendingWeakPtr]
        {
          auto const lockedPendingPtr = pendingWeakPtr.lock();
          return lockedPendingPtr && isPendingLookaheadCurrent(lockedPendingPtr);
        },
        [this, pendingWeakPtr](Result<PreparedNextToken> preparedRes)
        {
          if (auto const lockedPendingPtr = pendingWeakPtr.lock(); lockedPendingPtr)
          {
            std::ignore = tryCompleteLookahead(lockedPendingPtr, std::move(preparedRes));
          }
        });

      if (!admittedRes)
      {
        if (admittedRes.error().code == Error::Code::InvalidState)
        {
          // A missing output or released stream cannot admit lookahead. The candidate itself did not fail.
          if (pendingLookaheadPtr == pendingPtr)
          {
            pendingLookaheadPtr.reset();
          }

          return false;
        }

        return tryCompleteLookahead(pendingPtr, std::unexpected{admittedRes.error()});
      }

      if (pendingLookaheadPtr == pendingPtr)
      {
        pendingPtr->admission = std::move(*admittedRes);
      }

      return true;
    }

    void disarmLookahead()
    {
      pendingLookaheadPtr.reset();
      optInstalledLookahead.reset();
      auto const optDisarmedToken = transport.clearPreparedNext();

      if (sessionPtr)
      {
        sessionPtr->invalidatePreparedNext(optDisarmedToken);
      }
    }

    bool tryReprepareNext(bool const force)
    {
      auto const occurrenceId = transport.state().occurrenceId;

      if (lookaheadOccurrenceId != occurrenceId)
      {
        failedLookaheadInputs.clear();
        lookaheadOccurrenceId = occurrenceId;
      }

      auto const optSuccessor = sessionPtr ? sessionPtr->cursor().semanticTuple().optResolvedSuccessor : std::nullopt;

      if (!optSuccessor)
      {
        disarmLookahead();
        return false;
      }

      auto& session = *sessionPtr;
      auto const successor = *optSuccessor;

      if (auto const& registry = session.preparedNextRegistry(); !force)
      {
        if (auto const optActiveToken = registry.activeToken(); optActiveToken)
        {
          if (auto const optAnchor = registry.anchorFor(*optActiveToken);
              optAnchor && optAnchor->trackId() == successor)
          {
            return true;
          }
        }
      }

      auto const canReuse = !force && pendingLookaheadPtr && pendingLookaheadPtr->admission.isPending() &&
                            isLookaheadCandidateCurrent(*pendingLookaheadPtr);

      if (!canReuse)
      {
        // Disarm an obsolete commitment before library I/O: render can still latch it.
        disarmLookahead();
      }

      auto requestRes = playbackRequestForTrack(library, successor);

      if (canReuse)
      {
        if (requestRes && pendingLookaheadPtr->request == *requestRes)
        {
          return true;
        }

        disarmLookahead();
      }

      return tryPrepareLookahead(
        PendingLookahead{
          .trackId = successor,
          .sourceListId = session.cursor().launchSpec().sourceListId,
          .occurrenceId = occurrenceId,
          .failedPreparationTrackIds = {},
        },
        std::move(requestRes));
    }

    Result<> startTrack(TrackId const trackId, ShuffleHistory::TransitionOrigin const origin)
    {
      if (!sessionPtr)
      {
        return makeError(Error::Code::InvalidState, "No active playback sequence");
      }

      auto startRes = transport.startTrack(trackId, sessionPtr->cursor().launchSpec().sourceListId, false);

      if (!startRes)
      {
        return std::unexpected{startRes.error()};
      }

      if (isClosing())
      {
        return {};
      }

      sessionPtr->clearPreparedCoveredBy(startRes->cancellationBarrier);
      auto adoptedRes = sessionPtr->adoptCurrent(trackId, std::nullopt, origin);

      if (!adoptedRes)
      {
        return std::unexpected{adoptedRes.error()};
      }

      if (startRes->playbackStarted)
      {
        sessionPtr->resetEmptyTraversal();
      }

      if (decodeRecovery != DecodeRecovery::Inactive)
      {
        // Navigation starts at offset zero with synchronous preroll. Its receipt distinguishes a start
        // from immediate EOF even if a short track has already finished by the time we observe transport.
        decodeRecovery =
          startRes->playbackStarted ? DecodeRecovery::StartedCandidate : DecodeRecovery::NoStartedCandidate;
      }
      else if (startRes->playbackStarted)
      {
        resetFailureState();
      }

      restartDeadline.replaceSession(std::chrono::milliseconds{0}, startRes->playbackStarted && isClockRunning());
      tryReprepareNext(false);
      synchronizeState();
      notifyRestorableStateChanged();
      return {};
    }

    std::optional<TrackId> nextFailureCandidate(TrackId const failedTrackId,
                                                NavigationDirection const direction,
                                                std::span<TrackId const> attemptedTrackIds) const
    {
      if (!sessionPtr || sessionPtr->cursor().sourceState() == PlaybackCursor::SourceState::Invalidated ||
          sessionPtr->cursor().repeatMode() == RepeatMode::One)
      {
        return std::nullopt;
      }

      auto const projectionSize = sessionPtr->projectionSize();

      if (projectionSize == 0)
      {
        return std::nullopt;
      }

      auto const startIndex = sessionPtr->indexOf(failedTrackId).value_or(sessionPtr->cursor().anchor().anchorIndex());

      for (std::size_t offset = 1; offset <= projectionSize; ++offset)
      {
        std::size_t index = 0;

        if (direction == NavigationDirection::Forward)
        {
          if (startIndex + offset >= projectionSize && sessionPtr->cursor().repeatMode() != RepeatMode::All)
          {
            break;
          }

          index = (startIndex + offset) % projectionSize;
        }
        else
        {
          if (offset > startIndex && sessionPtr->cursor().repeatMode() != RepeatMode::All)
          {
            break;
          }

          index = (startIndex + projectionSize - (offset % projectionSize)) % projectionSize;
        }

        if (auto const candidate = sessionPtr->trackIdAt(index); !std::ranges::contains(attemptedTrackIds, candidate))
        {
          return candidate;
        }
      }

      return std::nullopt;
    }

    std::optional<TrackId> nextShuffleFailureCandidate(ShuffleHistory::TransitionOrigin const origin,
                                                       NavigationDirection const direction,
                                                       std::span<TrackId const> attemptedTrackIds) const
    {
      if (!sessionPtr)
      {
        return std::nullopt;
      }

      if (origin == ShuffleHistory::TransitionOrigin::HistoryPrevious)
      {
        for (std::size_t retryCount = 0; retryCount < ShuffleHistory::kHistoryCapacity; ++retryCount)
        {
          auto const retry = sessionPtr->resolvePrevious();

          if (retry.action != PlaybackCursor::CommandAction::StartTrack)
          {
            break;
          }

          if (!std::ranges::contains(attemptedTrackIds, retry.trackId))
          {
            return retry.trackId;
          }
        }

        return std::nullopt;
      }

      if (direction != NavigationDirection::Forward)
      {
        return std::nullopt;
      }

      std::ignore = sessionPtr->rerollShuffleForward(attemptedTrackIds, ShuffleHistory::OnExhaustion::DiscardCandidate);
      std::ignore = sessionPtr->refreshSemanticState();

      if (auto const retry = sessionPtr->cursor().resolveNext();
          retry.action == PlaybackCursor::CommandAction::StartTrack &&
          !std::ranges::contains(attemptedTrackIds, retry.trackId))
      {
        return retry.trackId;
      }

      return std::nullopt;
    }

    std::optional<TrackId> nextNavigationFailureCandidate(TrackId const failedTrackId,
                                                          ShuffleHistory::TransitionOrigin const origin,
                                                          NavigationDirection const direction,
                                                          std::span<TrackId const> attemptedTrackIds) const
    {
      if (sessionPtr && sessionPtr->cursor().shuffleMode() == ShuffleMode::On)
      {
        return nextShuffleFailureCandidate(origin, direction, attemptedTrackIds);
      }

      return nextFailureCandidate(failedTrackId, direction, attemptedTrackIds);
    }

    void settleExhaustedNavigation(bool const stopWhenExhausted)
    {
      if (sessionPtr)
      {
        if (auto const effect = sessionPtr->refreshSemanticState(); effect.semanticChanged)
        {
          synchronizeState();
        }
      }

      if (stopWhenExhausted)
      {
        stopTerminal(false);
      }
    }

    // A handled navigation includes a requested stop or failure-limit termination.
    // Candidate exhaustion remains unhandled even if settling it stops playback.
    bool tryHandleNavigation(PlaybackCursor::CommandResolution resolution,
                             ShuffleHistory::TransitionOrigin const origin,
                             NavigationDirection const direction,
                             bool const stopWhenExhausted)
    {
      if (!sessionPtr)
      {
        return false;
      }

      if (resolution.action == PlaybackCursor::CommandAction::NoOp)
      {
        return false;
      }

      if (resolution.action == PlaybackCursor::CommandAction::Stop)
      {
        stopTerminal(stopWhenExhausted);
        return true;
      }

      auto attemptedTrackIds = std::vector<TrackId>{};
      auto candidate = resolution.trackId;
      auto candidateOrigin = origin;

      while (attemptedTrackIds.size() < kMaxConsecutivePlaybackFailures)
      {
        attemptedTrackIds.push_back(candidate);
        auto const playedRes = startTrack(candidate,
                                          resolution.action == PlaybackCursor::CommandAction::RestartCurrent
                                            ? ShuffleHistory::TransitionOrigin::Restart
                                            : candidateOrigin);

        if (playedRes)
        {
          return true;
        }

        if (sessionPtr)
        {
          sessionPtr->resetEmptyTraversal();
        }

        reportSkippedTrack();
        auto const failureCount =
          sessionPtr ? sessionPtr->incrementConsecutiveFailureCount() : kMaxConsecutivePlaybackFailures;

        if (failureCount >= kMaxConsecutivePlaybackFailures)
        {
          reportFailureLimit();
          stopTerminal(false);
          return true;
        }

        auto const optCandidate =
          nextNavigationFailureCandidate(candidate, candidateOrigin, direction, attemptedTrackIds);

        if (!optCandidate)
        {
          settleExhaustedNavigation(stopWhenExhausted);
          return false;
        }

        candidate = *optCandidate;
        resolution.action = PlaybackCursor::CommandAction::StartTrack;

        if (candidateOrigin != ShuffleHistory::TransitionOrigin::HistoryPrevious)
        {
          candidateOrigin = direction == NavigationDirection::Forward
                              ? ShuffleHistory::TransitionOrigin::Forward
                              : ShuffleHistory::TransitionOrigin::SequentialPrevious;
        }
      }

      return false;
    }

    void advanceNatural(std::optional<PlaybackTransport::EmptyPlayback> const& optEmpty)
    {
      if (!sessionPtr)
      {
        return;
      }

      if (transport.state().output.optPendingOutputSelection)
      {
        // The item really ended; there is neither a held track to resume nor
        // a route for its successor. Retire the sequence without skipping a
        // healthy candidate or stopping the already idle transport a second time.
        deactivateSession();
        return;
      }

      // A clean end breaks the streak before the successor is tried; an end without a start does not.
      if (decodeRecovery == DecodeRecovery::StartedCandidate)
      {
        resetFailureState();
      }

      if (!optEmpty)
      {
        sessionPtr->resetEmptyTraversal();
      }

      auto const next =
        optEmpty ? sessionPtr->resolveAfterEmpty(optEmpty->input, library) : sessionPtr->cursor().resolveNext();
      std::ignore =
        tryHandleNavigation(next, ShuffleHistory::TransitionOrigin::Forward, NavigationDirection::Forward, true);
    }

    void handleNowPlayingChanged(PlaybackTransport::NowPlayingChanged const& event)
    {
      if (!sessionPtr || event.trackId == kInvalidTrackId)
      {
        return;
      }

      if (event.sourceListId != sessionPtr->cursor().launchSpec().sourceListId)
      {
        if (!event.optPreparedNextToken)
        {
          deactivateSession();
        }

        return;
      }

      auto const adoptedRes =
        sessionPtr->adoptCurrent(event.trackId, event.optPreparedNextToken, ShuffleHistory::TransitionOrigin::Forward);

      if (!adoptedRes)
      {
        return;
      }

      // A natural transition that settles before a pending explicit start
      // establishes the winning live context. Prevent that older candidate
      // from committing over the accepted transition.
      cancelPendingStart();
      sessionPtr->resetEmptyTraversal();
      resetFailureState();
      // A prepared successor starts a new timeline; an explicit resume may reopen at its held offset.
      auto const elapsed = event.optPreparedNextToken ? std::chrono::milliseconds{0} : transport.state().elapsed;
      restartDeadline.replaceSession(elapsed, isClockRunning());
      tryReprepareNext(false);
      synchronizeState();
      notifyRestorableStateChanged();
    }

    PlaybackFailureDisposition handlePlaybackFailure(PlaybackFailure const& failure)
    {
      if (!sessionPtr || failure.sourceListId != sessionPtr->cursor().launchSpec().sourceListId)
      {
        return PlaybackFailureDisposition::Unhandled;
      }

      if (failure.optPreparedNextToken)
      {
        auto& registry = sessionPtr->preparedNextRegistry();

        auto const wasActive = registry.activeToken() == failure.optPreparedNextToken;

        if (!registry.tryAcknowledgeDisarm(*failure.optPreparedNextToken))
        {
          return PlaybackFailureDisposition::Unhandled;
        }

        if (!wasActive)
        {
          // Delivery can follow replacement of a token the engine had already disarmed.
          // Its acknowledgement must not disturb the replacement, even for the same Track.
          return PlaybackFailureDisposition::Recovered;
        }

        if (failure.kind == PlaybackFailureKind::Decode && failure.recoverable)
        {
          auto optInstalled = std::exchange(optInstalledLookahead, std::nullopt);

          if (optInstalled && optInstalled->occurrenceId == transport.state().occurrenceId)
          {
            // Repeat One can retain the commitment across a projection gap. Its input still
            // failed for this occurrence, even if there is no eligible retry right now.
            failedLookaheadInputs.push_back(
              {.trackId = optInstalled->trackId, .input = std::move(optInstalled->request.input)});

            if (optInstalled->attemptCount < kMaxConsecutivePlaybackFailures &&
                isLookaheadCandidateCurrent(*optInstalled))
            {
              optInstalled->onExhaustion = ShuffleHistory::OnExhaustion::KeepCandidate;
              auto requestRes = playbackRequestForTrack(library, optInstalled->trackId);
              tryPrepareLookahead(
                std::move(*optInstalled), std::move(requestRes), LookaheadTrigger::AfterInstalledFailure);
            }
          }

          return PlaybackFailureDisposition::Recovered;
        }

        sessionPtr->shuffleHistory().tryDiscardForwardCandidate(failure.trackId);
        std::ignore = sessionPtr->refreshSemanticState();
        tryReprepareNext(false);
        synchronizeState();
        return PlaybackFailureDisposition::Recovered;
      }

      if (failure.trackId != sessionPtr->cursor().currentTrackId())
      {
        return PlaybackFailureDisposition::Unhandled;
      }

      sessionPtr->resetEmptyTraversal();

      if (!transport.state().ready || !isRecoverableTrackFailure(failure) ||
          sessionPtr->cursor().sourceState() == PlaybackCursor::SourceState::Invalidated)
      {
        if (failure.kind == PlaybackFailureKind::TrackOpen || failure.kind == PlaybackFailureKind::Decode)
        {
          reportTerminalTrackFailure(failure);
        }

        stopTerminal(false);
        return PlaybackFailureDisposition::Stopped;
      }

      auto const failureCount = sessionPtr->incrementConsecutiveFailureCount();

      if (failureCount >= kMaxConsecutivePlaybackFailures)
      {
        reportFailureLimit();
        stopTerminal(false);
        return PlaybackFailureDisposition::Stopped;
      }

      if (failure.kind == PlaybackFailureKind::Decode)
      {
        decodeRecovery = DecodeRecovery::NoStartedCandidate;
      }

      reportSkippedTrack();
      auto const recovered = tryHandleNavigation(sessionPtr->cursor().resolveNext(),
                                                 ShuffleHistory::TransitionOrigin::Forward,
                                                 NavigationDirection::Forward,
                                                 true);
      return recovered && sessionPtr ? PlaybackFailureDisposition::Recovered : PlaybackFailureDisposition::Stopped;
    }

    void synchronizeSessionWithTransport(bool positionChanged = false)
    {
      if (isClosing() || !sessionPtr)
      {
        return;
      }

      // A deferred hold has released the decoder. Only an explicit resume can reopen it.
      if (transport.hasDeferredResume())
      {
        sessionPtr->resetEmptyTraversal();

        if (decodeRecovery != DecodeRecovery::Inactive)
        {
          resetFailureState();
        }
      }

      // A route reopen or resume can leave play intent active without a running clock.
      // Read the current state rather than treating the notification as a clock edge.
      if (auto const running = isClockRunning(); running != restartDeadline.isRunning())
      {
        if (running)
        {
          restartDeadline.resume(transport.elapsed());
        }
        else
        {
          restartDeadline.pause(transport.elapsed());
        }
      }
      else if (positionChanged)
      {
        restartDeadline.seek(transport.elapsed());
      }
    }

    void handleRestartAvailabilityChanged(bool const available)
    {
      if (!sessionPtr || isClosing())
      {
        return;
      }

      auto const effect = sessionPtr->setPreviousRestartAvailable(available);

      if (effect.semanticChanged)
      {
        synchronizeState();
      }
    }

    template<typename Operation>
    auto runAutomaticTransition(Operation operation)
    {
      auto const wasActive = std::exchange(automaticTransitionActive, true);
      auto const finish = gsl_lite::finally(
        [this, wasActive]
        {
          automaticTransitionActive = wasActive;

          if (!wasActive)
          {
            automaticTransitionSettledSignal.emit();
          }
        });
      return operation();
    }

    void start()
    {
      transport.bindPlaybackFailureRecovery(
        [this](PlaybackFailure const& failure)
        {
          if (!isClosing())
          {
            return runAutomaticTransition([&] { return handlePlaybackFailure(failure); });
          }

          return PlaybackFailureDisposition::Unhandled;
        });
      synchronousStartStagingSubscription =
        transport.onSynchronousStartStaging([this] { optPendingViewStart.reset(); });
      idleSubscription = transport.onIdle(
        [this](std::optional<PlaybackTransport::EmptyPlayback> const& optEmpty)
        {
          if (!isClosing() && sessionPtr && !stoppingTransport &&
              transport.state().transport == audio::Transport::Idle &&
              (!optEmpty || optEmpty->trackId == sessionPtr->cursor().currentTrackId()))
          {
            runAutomaticTransition([&] { advanceNatural(optEmpty); });
          }
        });
      nowPlayingSubscription = transport.onNowPlayingChanged(
        [this](PlaybackTransport::NowPlayingChanged const& event)
        {
          if (!isClosing())
          {
            handleNowPlayingChanged(event);
          }
        });
      outputSubscription = transport.onOutputDeviceChanged(
        [this](audio::OutputDeviceSelection const&)
        {
          if (!isClosing())
          {
            cancelPendingStart();
            synchronizeSessionWithTransport();
            tryReprepareNext(true);
          }
        });
      seekSubscription = transport.onSeekUpdate(
        [this](PlaybackTransport::SeekUpdate const& event)
        {
          if (!isClosing() && sessionPtr && event.mode == PlaybackTransport::SeekMode::Final)
          {
            cancelPendingStart();
            sessionPtr->resetEmptyTraversal();
            synchronizeSessionWithTransport(true);
            tryReprepareNext(true);
          }
          else if (!isClosing() && event.mode == PlaybackTransport::SeekMode::Final)
          {
            cancelPendingStart();
          }
        });
      auto const transportChanged = [this] { synchronizeSessionWithTransport(); };
      startedSubscription = transport.onStarted(transportChanged);
      bufferingFinishedSubscription = transport.onBufferingFinished(transportChanged);
      pausedSubscription = transport.onPaused(transportChanged);
      stoppedSubscription = transport.onStopped(
        [this]
        {
          if (!isClosing() && !stoppingTransport)
          {
            deactivateSession();
          }
        });
    }

    void shutdown() noexcept
    {
      if (closing)
      {
        return;
      }

      closing = true;

      cancelPendingStart();
      cancelPendingLookahead();

      transport.unbindPlaybackFailureRecovery();
      synchronousStartStagingSubscription.reset();
      idleSubscription.reset();
      nowPlayingSubscription.reset();
      outputSubscription.reset();
      seekSubscription.reset();
      startedSubscription.reset();
      bufferingFinishedSubscription.reset();
      pausedSubscription.reset();
      stoppedSubscription.reset();
      restartDeadline.shutdown();
      sessionPtr.reset();
      changedSignal.disconnectAll();
      explicitStartSettledSignal.disconnectAll();
      automaticTransitionSettledSignal.disconnectAll();
      shuffleModeChangedSignal.disconnectAll();
      repeatModeChangedSignal.disconnectAll();
      restorableStateChangedSignal.disconnectAll();
    }

    async::Executor& executor;
    ViewService& views;
    TrackSourceCache& sources;
    library::MusicLibrary const& library;
    PlaybackTransport& transport;
    NotificationService& notifications;
    ShuffleChooserFactory shuffleChooserFactory;
    PlaybackSuccessionState state{};
    ShuffleMode shuffleMode = ShuffleMode::Off;
    RepeatMode repeatMode = RepeatMode::Off;
    std::unique_ptr<PlaybackCursorSession> sessionPtr;
    std::optional<PendingViewStart> optPendingViewStart;
    std::shared_ptr<PendingLookahead> pendingLookaheadPtr;
    std::optional<PendingLookahead> optInstalledLookahead;
    PlaybackOccurrenceId lookaheadOccurrenceId{};
    std::vector<FailedLookahead> failedLookaheadInputs;
    std::optional<RestorableCursorSnapshot> optLastRestorableSnapshot;
    async::Signal<PlaybackSuccessionState const&> changedSignal;
    async::Signal<> explicitStartSettledSignal;
    async::Signal<> automaticTransitionSettledSignal;
    async::Signal<PlaybackSuccession::ShuffleModeChanged const&> shuffleModeChangedSignal;
    async::Signal<PlaybackSuccession::RepeatModeChanged const&> repeatModeChangedSignal;
    async::Signal<> restorableStateChangedSignal;
    PlaybackRestartDeadline restartDeadline;
    async::Subscription synchronousStartStagingSubscription;
    async::Subscription idleSubscription;
    async::Subscription nowPlayingSubscription;
    async::Subscription outputSubscription;
    async::Subscription seekSubscription;
    async::Subscription startedSubscription;
    async::Subscription bufferingFinishedSubscription;
    async::Subscription pausedSubscription;
    async::Subscription stoppedSubscription;
    std::optional<NotificationReportKey> optSkipReportKey;
    std::uint64_t nextSkipReportKey = 0;
    std::size_t skippedFailureCount = 0;
    DecodeRecovery decodeRecovery = DecodeRecovery::Inactive;
    bool closing = false;
    bool stoppingTransport = false;
    bool automaticTransitionActive = false;
  };

  PlaybackSuccession::Impl* PlaybackSuccession::checkedImpl(std::source_location const location) const
  {
    _implPtr->ensureOnExecutor(location);
    return _implPtr.get();
  }

  PlaybackSuccession::PlaybackSuccession(async::Executor& executor,
                                         ViewService& views,
                                         TrackSourceCache& sources,
                                         library::MusicLibrary const& library,
                                         PlaybackTransport& transport,
                                         NotificationService& notifications,
                                         async::Runtime& asyncRuntime,
                                         ShuffleChooserFactory shuffleChooserFactory)
    : _implPtr{
        std::make_unique<Impl>(executor,
                               views,
                               sources,
                               library,
                               transport,
                               notifications,
                               asyncRuntime,
                               std::move(shuffleChooserFactory)),
      }
  {
    _implPtr->start();
  }

  PlaybackSuccession::~PlaybackSuccession() = default;

  Result<> PlaybackSuccession::playFromView(ViewId const viewId, TrackId const startTrackId)
  {
    auto* const impl = checkedImpl();
    impl->cancelPendingStart();
    impl->cancelPendingLookahead();

    auto launchSpecRes = impl->views.capturePlaybackLaunchSpec(viewId);

    if (!launchSpecRes)
    {
      return std::unexpected{launchSpecRes.error()};
    }

    auto candidateSessionRes = PlaybackCursorSession::create(*launchSpecRes,
                                                             startTrackId,
                                                             impl->sources,
                                                             impl->views,
                                                             impl->repeatMode,
                                                             impl->shuffleMode,
                                                             impl->makeCandidateChooser());

    if (!candidateSessionRes)
    {
      return std::unexpected{candidateSessionRes.error()};
    }

    auto requestRes = playbackRequestForTrack(impl->library, startTrackId);

    if (!requestRes)
    {
      return std::unexpected{requestRes.error()};
    }

    impl->optPendingViewStart.emplace(Impl::PendingViewStart{
      .trackId = startTrackId,
      .sessionPtr = std::move(*candidateSessionRes),
    });
    auto admittedRes = impl->transport.stageSuccessionPlaybackAsync(
      *requestRes,
      launchSpecRes->sourceListId,
      [impl] { return impl->acceptsPendingStart(); },
      [impl](Result<PreparedPlaybackStart> preparedStartRes) mutable
      { impl->completePendingStart(std::move(preparedStartRes)); });

    if (!admittedRes)
    {
      impl->optPendingViewStart.reset();
      return std::unexpected{admittedRes.error()};
    }

    return {};
  }

  bool PlaybackSuccession::tryMoveNext()
  {
    auto* const impl = checkedImpl();
    impl->cancelPendingStart();
    impl->cancelPendingLookahead();

    if (!impl->sessionPtr)
    {
      return false;
    }

    impl->sessionPtr->resetEmptyTraversal();
    impl->resetFailureState();
    return impl->tryHandleNavigation(impl->sessionPtr->cursor().resolveNext(),
                                     ShuffleHistory::TransitionOrigin::Forward,
                                     Impl::NavigationDirection::Forward,
                                     true);
  }

  bool PlaybackSuccession::tryMovePrevious()
  {
    auto* const impl = checkedImpl();
    impl->cancelPendingStart();
    impl->cancelPendingLookahead();

    if (!impl->sessionPtr)
    {
      return false;
    }

    impl->sessionPtr->resetEmptyTraversal();
    impl->resetFailureState();
    auto const shufflePrevious = impl->sessionPtr->cursor().shuffleMode() == ShuffleMode::On &&
                                 !impl->sessionPtr->cursor().isPreviousRestartAvailable();
    auto const resolution = impl->sessionPtr->resolvePrevious();

    if (shufflePrevious && resolution.action == PlaybackCursor::CommandAction::NoOp)
    {
      if (auto const effect = impl->sessionPtr->refreshSemanticState(); effect.semanticChanged)
      {
        impl->synchronizeState();
      }
    }

    return impl->tryHandleNavigation(resolution,
                                     shufflePrevious ? ShuffleHistory::TransitionOrigin::HistoryPrevious
                                                     : ShuffleHistory::TransitionOrigin::SequentialPrevious,
                                     Impl::NavigationDirection::Backward,
                                     false);
  }

  void PlaybackSuccession::clear()
  {
    auto* const impl = checkedImpl();

    impl->deactivateSession();
  }

  void PlaybackSuccession::setPlaybackMode(ShuffleMode const shuffle, RepeatMode const repeat)
  {
    auto* const impl = checkedImpl();
    auto const shuffleChanged = impl->shuffleMode != shuffle;
    auto const repeatChanged = impl->repeatMode != repeat;

    if (!shuffleChanged && !repeatChanged)
    {
      return;
    }

    impl->shuffleMode = shuffle;
    impl->repeatMode = repeat;

    if (impl->sessionPtr)
    {
      std::ignore = impl->sessionPtr->setPlaybackMode(shuffle, repeat);
      impl->tryReprepareNext(true);
    }

    impl->synchronizeState();

    // Observers see the final pair and must defer emitting-owner teardown.
    if (shuffleChanged)
    {
      impl->shuffleModeChangedSignal.emit(ShuffleModeChanged{.mode = shuffle});
    }

    if (!impl->isClosing() && repeatChanged)
    {
      impl->repeatModeChangedSignal.emit(RepeatModeChanged{.mode = repeat});
    }

    impl->notifyRestorableStateChanged();
  }

  void PlaybackSuccession::setShuffleMode(ShuffleMode const mode)
  {
    setPlaybackMode(mode, checkedImpl()->repeatMode);
  }

  void PlaybackSuccession::setRepeatMode(RepeatMode const mode)
  {
    setPlaybackMode(checkedImpl()->shuffleMode, mode);
  }

  PlaybackSuccessionState const& PlaybackSuccession::state() const
  {
    auto const* const impl = checkedImpl();
    return impl->state;
  }

  async::Subscription PlaybackSuccession::onChanged(
    compat::MoveOnlyFunction<void(PlaybackSuccessionState const&)> handler)
  {
    auto* const impl = checkedImpl();
    return impl->changedSignal.connect(std::move(handler));
  }

  async::Subscription PlaybackSuccession::onExplicitStartSettled(compat::MoveOnlyFunction<void()> handler)
  {
    auto* const impl = checkedImpl();
    return impl->explicitStartSettledSignal.connect(std::move(handler));
  }

  async::Subscription PlaybackSuccession::onShuffleModeChanged(
    compat::MoveOnlyFunction<void(ShuffleModeChanged const&)> handler)
  {
    auto* const impl = checkedImpl();
    return impl->shuffleModeChangedSignal.connect(std::move(handler));
  }

  async::Subscription PlaybackSuccession::onRepeatModeChanged(
    compat::MoveOnlyFunction<void(RepeatModeChanged const&)> handler)
  {
    auto* const impl = checkedImpl();
    return impl->repeatModeChangedSignal.connect(std::move(handler));
  }

  bool PlaybackSuccession::isAutomaticTransitionActive() const noexcept
  {
    return checkedImpl()->automaticTransitionActive;
  }

  async::Subscription PlaybackSuccession::onAutomaticTransitionSettled(compat::MoveOnlyFunction<void()> handler)
  {
    return checkedImpl()->automaticTransitionSettledSignal.connect(std::move(handler));
  }

  bool PlaybackSuccession::hasActivePlaybackSession() const
  {
    auto const* const impl = checkedImpl();
    return impl->sessionPtr != nullptr;
  }

  bool PlaybackSuccession::hasRestorablePlaybackSession() const
  {
    auto const* const impl = checkedImpl();
    return impl->sessionPtr || impl->optLastRestorableSnapshot;
  }

  bool PlaybackSuccession::tryCapturePlaybackSessionSnapshot(PlaybackLaunchSpec& launchSpec,
                                                             TrackId& currentTrackId,
                                                             std::size_t& anchorIndex) const
  {
    auto* const impl = checkedImpl();

    if (impl->sessionPtr)
    {
      auto const& cursor = impl->sessionPtr->cursor();
      launchSpec = cursor.launchSpec();
      currentTrackId = cursor.currentTrackId();
      anchorIndex = cursor.anchor().anchorIndex();
      return true;
    }

    if (!impl->optLastRestorableSnapshot)
    {
      return false;
    }

    launchSpec = impl->optLastRestorableSnapshot->launchSpec;
    currentTrackId = impl->optLastRestorableSnapshot->currentTrackId;
    anchorIndex = impl->optLastRestorableSnapshot->anchorIndex;
    return true;
  }

  Result<std::unique_ptr<PlaybackCursorSession>> PlaybackSuccession::preparePlaybackSessionRestore(
    PlaybackLaunchSpec launchSpec,
    TrackId const currentTrackId,
    std::size_t const anchorIndex,
    ShuffleMode const restoredShuffleMode,
    RepeatMode const restoredRepeatMode)
  {
    auto* const impl = checkedImpl();
    return PlaybackCursorSession::createForRestore(std::move(launchSpec),
                                                   currentTrackId,
                                                   anchorIndex,
                                                   impl->sources,
                                                   impl->views,
                                                   restoredRepeatMode,
                                                   restoredShuffleMode,
                                                   impl->makeCandidateChooser());
  }

  // Every accepted restore step is part of this noexcept commit.
  void PlaybackSuccession::commitPlaybackSessionRestore(std::unique_ptr<PlaybackCursorSession> sessionPtr,
                                                        ShuffleMode const restoredShuffleMode,
                                                        RepeatMode const restoredRepeatMode,
                                                        std::chrono::milliseconds const elapsed) noexcept
  {
    auto* const impl = checkedImpl();

    if (!sessionPtr)
    {
      return;
    }

    // Transport canceled the start worker without completing it; retire its cursor here.
    impl->optPendingViewStart.reset();
    impl->sessionPtr = std::move(sessionPtr);
    impl->optLastRestorableSnapshot.reset();
    impl->shuffleMode = restoredShuffleMode;
    impl->repeatMode = restoredRepeatMode;
    impl->resetFailureState();
    impl->startObservingCurrentSession();
    impl->restartDeadline.replaceSession(elapsed, false);
    impl->tryReprepareNext(false);
    impl->synchronizeState();

    // Restored preferences are published synchronously; observers must defer
    // emitting-owner teardown to a later executor turn.
    impl->shuffleModeChangedSignal.emit(ShuffleModeChanged{.mode = restoredShuffleMode});

    if (!impl->isClosing())
    {
      impl->repeatModeChangedSignal.emit(RepeatModeChanged{.mode = restoredRepeatMode});
    }
  }

  void PlaybackSuccession::discardPlaybackSessionSnapshot()
  {
    auto* const impl = checkedImpl();
    impl->optLastRestorableSnapshot.reset();
  }

  async::Subscription PlaybackSuccession::onRestorableStateChanged(compat::MoveOnlyFunction<void()> handler)
  {
    auto* const impl = checkedImpl();
    return impl->restorableStateChangedSignal.connect(std::move(handler));
  }
} // namespace ao::rt
