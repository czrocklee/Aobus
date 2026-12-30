// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/playback/PlaybackService.h>

#include "runtime/playback/PlaybackBootstrap.h"
#include "runtime/playback/PlaybackSuccession.h"
#include "runtime/playback/PlaybackTransport.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/CoverArt.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/rt/Log.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackSnapshot.h>

#include <gsl-lite/gsl-lite.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <memory>
#include <source_location>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    PlaybackSourceState mapSourceState(PlaybackSuccessionSourceState const state) noexcept
    {
      switch (state)
      {
        case PlaybackSuccessionSourceState::Inactive: return PlaybackSourceState::Inactive;
        case PlaybackSuccessionSourceState::Live: return PlaybackSourceState::Live;
        case PlaybackSuccessionSourceState::Invalidated: return PlaybackSourceState::Invalidated;
      }

      return PlaybackSourceState::Inactive;
    }
  } // namespace

  struct PlaybackService::Impl final
    : PlaybackCommands
    , PlaybackEvents
  {
    struct DeferredControl final
    {
      Impl* owner = nullptr;
    };

    struct QueuedCommand final
    {
      std::uint64_t generation = 0;
      bool staleWhenSuperseded = false;
      compat::MoveOnlyFunction<Result<bool>()> operation;
      compat::MoveOnlyFunction<void()> onSettled{};
    };

    Impl(async::Executor& executorRef,
         PlaybackTransport& transportRef,
         PlaybackSuccession& successionRef,
         library::MusicLibrary const& libraryRef,
         LibraryChanges const& changesRef)
      : executor{executorRef}
      , transport{transportRef}
      , succession{successionRef}
      , library{libraryRef}
      , deferredControlPtr{std::make_shared<DeferredControl>(this)}
      , lastSnapshot{composeContent()}
      , observedAnchorTrackId{lastSnapshot.transport.nowPlaying.trackId}
      , observedAnchorSourceListId{lastSnapshot.transport.nowPlaying.sourceListId}
    {
      connectSources(changesRef);
    }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    ~Impl() override
    {
      ensureOnExecutor();
      AO_EXPECTS(!isInsideBoundary(),
                 "PlaybackService cannot be destroyed synchronously from an active publication or command, "
                 "or during automatic succession");
      subscriptions.clear();
      deferredControlPtr->owner = nullptr;
      deferredControlPtr.reset();
    }

    void ensureOnExecutor(std::source_location location = std::source_location::current()) const
    {
      AO_EXPECTS_AT(location, executor.isCurrent(), "PlaybackService invoked off the executor thread");
    }

    PlaybackSnapshot const& snapshot() const noexcept
    {
      ensureOnExecutor();
      return lastSnapshot;
    }

    std::chrono::milliseconds elapsed() const
    {
      ensureOnExecutor();
      auto const& state = lastSnapshot.transport;
      auto sampleElapsed = state.elapsed;

      if (!closed && transport.canAdvanceFrom(state.occurrenceId))
      {
        // The audio item may advance between the first identity check and the
        // sample. Never associate that successor's position with old metadata.
        if (auto const liveElapsed = transport.elapsed(); transport.canAdvanceFrom(state.occurrenceId))
        {
          sampleElapsed = liveElapsed;
        }
      }

      return state.duration > std::chrono::milliseconds{0}
               ? std::clamp(sampleElapsed, std::chrono::milliseconds{0}, state.duration)
               : std::max(sampleElapsed, std::chrono::milliseconds{0});
    }

    async::Subscription onSnapshot(PlaybackSnapshotObserver observer) override
    {
      ensureOnExecutor();
      return snapshotSignal.connect(std::move(observer));
    }

    async::Subscription onSeekPreview(compat::MoveOnlyFunction<void(std::chrono::milliseconds)> handler) override
    {
      ensureOnExecutor();
      return seekPreviewSignal.connect(std::move(handler));
    }

    async::Subscription onSeekPreviewEnded(compat::MoveOnlyFunction<void(PlaybackOccurrenceId)> handler) override
    {
      ensureOnExecutor();
      return seekPreviewEndedSignal.connect(std::move(handler));
    }

    async::Subscription onRevealTrackRequested(
      compat::MoveOnlyFunction<void(PlaybackRevealTrackRequest const&)> handler) override
    {
      ensureOnExecutor();
      return revealTrackSignal.connect(std::move(handler));
    }

    Result<> startFromView(ViewId const viewId, TrackId const startTrackId) override
    {
      return submitResult(
        [this, viewId, startTrackId] -> Result<bool>
        {
          if (auto const startedRes = succession.playFromView(viewId, startTrackId); !startedRes)
          {
            return makeFailure(startedRes.error());
          }

          // Admission starts worker preparation but does not establish a new
          // playback clock anchor. The accepted completion publishes that
          // anchor after transport and succession commit together.
          return false;
        },
        true,
        true);
    }

    void next() override
    {
      submitNavigation([this] { return succession.tryMoveNext(); });
    }

    bool tryNext(PlaybackOccurrenceId const expectedOccurrenceId) override
    {
      ensureOnExecutor();

      if (closed || isInsideBoundary() || hasQueuedCommandBacklog())
      {
        return false;
      }

      bool admitted = false;
      auto const generation = ++commandGenerationCounter;
      auto command = QueuedCommand{
        .generation = generation,
        .staleWhenSuperseded = false,
        .operation = [this, expectedOccurrenceId, generation, &admitted] -> Result<bool>
        {
          if (!transport.state().ready || !transport.canAdvanceFrom(expectedOccurrenceId))
          {
            return false;
          }

          latestInvalidatingGeneration = generation;
          admitted = true;
          return succession.tryMoveNext();
        },
      };
      std::ignore = executeCommandAndContinue(command);
      return admitted;
    }

    void previous() override
    {
      submitNavigation([this] { return succession.tryMovePrevious(); });
    }

    void clearSequence() override
    {
      submitVoid([this] { succession.clear(); }, true);
    }

    void setPlaybackMode(ShuffleMode const shuffle, RepeatMode const repeat) override
    {
      submitVoid([this, shuffle, repeat] { succession.setPlaybackMode(shuffle, repeat); }, false);
    }

    void setShuffleMode(ShuffleMode const mode) override
    {
      submitVoid([this, mode] { succession.setShuffleMode(mode); }, false);
    }

    void setRepeatMode(RepeatMode const mode) override
    {
      submitVoid([this, mode] { succession.setRepeatMode(mode); }, false);
    }

    void pause() override
    {
      submitVoid([this] { transport.pause(); }, false);
    }

    void resume() override
    {
      submitVoid([this] { transport.resume(); }, false);
    }

    void stop() override
    {
      submitVoid([this] { std::ignore = transport.stop(); }, true);
    }

    void seek(std::chrono::milliseconds const elapsed, PlaybackSeekMode const mode) override
    {
      submitVoid(
        [this, elapsed, mode]
        {
          transport.seek(elapsed,
                         mode == PlaybackSeekMode::Preview ? PlaybackTransport::SeekMode::Preview
                                                           : PlaybackTransport::SeekMode::Final);
        },
        false);
    }

    void seek(PlaybackOccurrenceId const expectedOccurrenceId,
              std::chrono::milliseconds const elapsed,
              PlaybackSeekMode const mode,
              compat::MoveOnlyFunction<void()> onSettled) override
    {
      seekPointer({.occurrenceId = expectedOccurrenceId}, elapsed, mode, std::move(onSettled));
    }

    PlaybackPointerSeek beginPointerSeek(PlaybackOccurrenceId const occurrenceId) override
    {
      ensureOnExecutor();
      return {.occurrenceId = occurrenceId, .serial = ++pointerSeekSerial};
    }

    void endOwnedPreview(PlaybackPointerSeek const gesture)
    {
      if (gesture.serial != 0 && gesture == activePreview)
      {
        pendingPreviewEnd = std::exchange(activePreview, {}).occurrenceId;
      }
    }

    void cancelPointerSeek(PlaybackPointerSeek const gesture) override
    {
      submitVoid([this, gesture] { endOwnedPreview(gesture); }, false);
    }

    void seekPointer(PlaybackPointerSeek const gesture,
                     std::chrono::milliseconds const elapsed,
                     PlaybackSeekMode const mode,
                     compat::MoveOnlyFunction<void()> onSettled) override
    {
      std::ignore = submitCommand(
        QueuedCommand{
          .operation = [this, gesture, elapsed, mode] -> Result<bool>
          {
            auto const isPreview = mode == PlaybackSeekMode::Preview;
            auto const transportMode =
              isPreview ? PlaybackTransport::SeekMode::Preview : PlaybackTransport::SeekMode::Final;

            if (transport.trySeek(gesture.occurrenceId, elapsed, transportMode))
            {
              if (isPreview)
              {
                activePreview = gesture;
              }
            }
            else if (!isPreview)
            {
              // A rejected Final has no clock publication to replace its preview.
              endOwnedPreview(gesture);
            }

            return false;
          },
          .onSettled = std::move(onSettled),
        },
        false);
    }

    void seekBy(PlaybackOccurrenceId const expectedOccurrenceId,
                std::chrono::milliseconds const delta,
                PlaybackRelativeSeekEndBehavior const endBehavior) override
    {
      submitPositioning(
        [this, expectedOccurrenceId, delta, endBehavior]
        {
          auto const duration = transport.state().duration;

          if (expectedOccurrenceId.value == 0 || expectedOccurrenceId != transport.state().occurrenceId ||
              duration <= std::chrono::milliseconds{0})
          {
            return false;
          }

          auto const elapsed = std::clamp(transport.elapsed(), std::chrono::milliseconds{0}, duration);

          if (endBehavior == PlaybackRelativeSeekEndBehavior::Next && delta > std::chrono::milliseconds{0} &&
              delta > duration - elapsed)
          {
            return transport.state().ready && succession.state().hasNext &&
                   transport.canAdvanceFrom(expectedOccurrenceId) && succession.tryMoveNext();
          }

          auto const targetElapsed = elapsed + std::clamp(delta, -elapsed, duration - elapsed);

          if (endBehavior != PlaybackRelativeSeekEndBehavior::ClampIfChanged || targetElapsed != elapsed)
          {
            std::ignore = transport.trySeek(expectedOccurrenceId, targetElapsed);
          }

          return false;
        },
        false,
        false);
    }

    bool trySeek(PlaybackOccurrenceId const expectedOccurrenceId, std::chrono::milliseconds const elapsed) override
    {
      ensureOnExecutor();

      if (closed || isInsideBoundary() || hasQueuedCommandBacklog())
      {
        return false;
      }

      bool issued = false;
      auto command = QueuedCommand{
        .generation = ++commandGenerationCounter,
        .staleWhenSuperseded = false,
        .operation = [this, expectedOccurrenceId, elapsed, &issued] -> Result<bool>
        {
          issued = transport.trySeek(expectedOccurrenceId, elapsed);
          return false;
        },
      };
      std::ignore = executeCommandAndContinue(command);
      return issued;
    }

    void setOutputDevice(audio::OutputDeviceSelection const& selection) override
    {
      submitVoid([this, selection] { transport.setOutputDevice(selection); }, true);
    }

    void setVolume(float const volume) override
    {
      submitVoid([this, volume] { transport.setVolume(volume); }, false);
    }

    void setMuted(bool const muted) override
    {
      submitVoid([this, muted] { transport.setMuted(muted); }, false);
    }

    void revealPlayingTrack() override
    {
      submitVoid([this] { transport.revealPlayingTrack(); }, false);
    }

    void revealPublishedTrack() override
    {
      auto const& published = snapshot().transport;
      submitVoid(
        [this,
         occurrenceId = published.occurrenceId,
         trackId = published.nowPlaying.trackId,
         sourceListId = published.nowPlaying.sourceListId]
        {
          if (auto const& live = transport.state(); live.occurrenceId == occurrenceId &&
                                                    live.nowPlaying.trackId == trackId &&
                                                    live.nowPlaying.sourceListId == sourceListId)
          {
            transport.revealPlayingTrack();
          }
        },
        false);
    }

    void revealTrack(TrackId const trackId, ViewId const preferredViewId, ListId const preferredListId) override
    {
      submitVoid([this, trackId, preferredViewId, preferredListId]
                 { transport.revealTrack(trackId, preferredViewId, preferredListId); },
                 false);
    }

    Result<> submitCommand(QueuedCommand command,
                           bool const invalidatesOlderCommand,
                           std::source_location location = std::source_location::current())
    {
      ensureOnExecutor(location);

      if (closed)
      {
        if (command.onSettled)
        {
          notifySeekSettled(command.onSettled);
        }

        return makeFailure(Error::Code::InvalidState, "Playback service is closed");
      }

      command.generation = ++commandGenerationCounter;

      if (invalidatesOlderCommand)
      {
        latestInvalidatingGeneration = command.generation;
      }

      if (isInsideBoundary() || hasQueuedCommandBacklog())
      {
        queuedCommands.push_back(std::move(command));

        if (!isInsideBoundary())
        {
          scheduleCommandDrain();
        }

        return {};
      }

      return executeCommandAndContinue(command);
    }

    Result<> submitResult(compat::MoveOnlyFunction<Result<bool>()> operation,
                          bool const invalidatesOlderCommand,
                          bool const staleWhenSuperseded,
                          std::source_location location = std::source_location::current())
    {
      return submitCommand(QueuedCommand{.staleWhenSuperseded = staleWhenSuperseded, .operation = std::move(operation)},
                           invalidatesOlderCommand,
                           location);
    }

    void submitVoid(compat::MoveOnlyFunction<void()> operation,
                    bool const invalidatesOlderCommand,
                    std::source_location location = std::source_location::current())
    {
      std::ignore = submitResult(
        [operation = std::move(operation)] mutable -> Result<bool>
        {
          operation();
          return false;
        },
        invalidatesOlderCommand,
        false,
        location);
    }

    void submitPositioning(compat::MoveOnlyFunction<bool()> operation,
                           bool const invalidatesOlderCommand,
                           bool const staleWhenSuperseded,
                           std::source_location location = std::source_location::current())
    {
      std::ignore = submitResult([operation = std::move(operation)] mutable -> Result<bool> { return operation(); },
                                 invalidatesOlderCommand,
                                 staleWhenSuperseded,
                                 location);
    }

    void submitNavigation(compat::MoveOnlyFunction<bool()> operation,
                          std::source_location location = std::source_location::current())
    {
      ensureOnExecutor(location);

      // A rejected navigation must not supersede older queued commands.
      if (closed || !transport.state().ready)
      {
        return;
      }

      // An earlier queued output change may make the route unavailable before
      // execution. Do not enter succession's cancellation or recovery paths.
      submitPositioning([this, operation = std::move(operation)] mutable
                        { return transport.state().ready && operation(); },
                        true,
                        true,
                        location);
    }

    Result<> executeCommand(QueuedCommand& command)
    {
      if (closed || (command.staleWhenSuperseded && command.generation < latestInvalidatingGeneration))
      {
        return {};
      }

      beginCommit();
      auto const closeCommitOnExit = gsl_lite::finally([this] { closeCommit(); });
      auto res = Result<bool>{};

      try
      {
        res = command.operation();
        settleCommit(res && *res);
      }
      catch (...)
      {
        closeService();
        throw;
      }

      if (!res)
      {
        return makeFailure(res.error());
      }

      return {};
    }

    Result<> executeCommandAndContinue(QueuedCommand& command)
    {
      // The command publishes its snapshot and leaves the commit before notifying.
      auto res = executeCommand(command);

      if (command.onSettled)
      {
        // The settlement publication schedules the drain after its observers return.
        notifySeekSettled(command.onSettled);
      }
      else
      {
        scheduleCommandDrain();
      }

      return res;
    }

    bool tryRunSynchronousCommand(compat::MoveOnlyFunction<bool()> operation)
    {
      ensureOnExecutor();

      if (closed || isInsideBoundary() || hasQueuedCommandBacklog())
      {
        return false;
      }

      auto command = QueuedCommand{
        .generation = ++commandGenerationCounter,
        .staleWhenSuperseded = false,
        .operation = [operation = std::move(operation)] mutable -> Result<bool> { return operation(); },
      };
      latestInvalidatingGeneration = command.generation;
      std::ignore = executeCommandAndContinue(command);
      return true;
    }

    void scheduleCommandDrain() noexcept
    {
      if (closed || commandDrainScheduled || queuedCommands.empty() || isInsideBoundary())
      {
        return;
      }

      commandDrainScheduled = true;
      auto const weakControlPtr = std::weak_ptr<DeferredControl>{deferredControlPtr};

      try
      {
        executor.defer(
          [weakControlPtr]
          {
            auto const controlPtr = weakControlPtr.lock();

            if (controlPtr == nullptr || controlPtr->owner == nullptr)
            {
              return;
            }

            controlPtr->owner->drainOneCommand();
          });
      }
      catch (...)
      {
        commandDrainScheduled = false;
        AO_FATAL_EXCEPTION(std::current_exception(), "playback command-drain admission");
      }
    }

    void drainOneCommand()
    {
      commandDrainScheduled = false;

      // A nested executor turn can reach an already-scheduled drain during a later boundary.
      // Leave the FIFO intact; the outer boundary schedules the next drain when it exits.
      if (closed || isInsideBoundary() || queuedCommands.empty())
      {
        return;
      }

      auto command = std::move(queuedCommands.front());
      queuedCommands.pop_front();

      if (auto const res = executeCommandAndContinue(command); !res)
      {
        APP_LOG_WARN("Queued playback command rejected: {}", res.error().message);
      }
    }

    bool isInsideBoundary() const noexcept
    {
      return commitDepth != 0 || publicationDepth != 0 || succession.isAutomaticTransitionActive();
    }

    bool hasQueuedCommandBacklog() const noexcept { return commandDrainScheduled || !queuedCommands.empty(); }

    void connectSources(LibraryChanges const& changes)
    {
      subscriptions.push_back(changes.onChanged(
        [this](LibraryChangeSet const& changeSet)
        {
          ensureOnExecutor();

          if (auto const trackId = transport.state().nowPlaying.trackId;
              trackId != kInvalidTrackId &&
              (changeSet.libraryReset || std::ranges::contains(changeSet.tracksInserted, trackId) ||
               std::ranges::contains(changeSet.tracksMutated, trackId) ||
               std::ranges::contains(changeSet.tracksDeleted, trackId)))
          {
            nowPlayingDirty = true;
            onSourceChanged();
          }
        }));

      auto const markChanged = [this] { onSourceChanged(); };

      subscriptions.push_back(transport.onPreparing(markChanged));
      subscriptions.push_back(transport.onStarted(markChanged));
      subscriptions.push_back(transport.onBufferingFinished(markChanged));
      subscriptions.push_back(transport.onPaused(markChanged));
      subscriptions.push_back(transport.onIdle([this] { onTransportIdle(); }));
      subscriptions.push_back(transport.onStopped(markChanged));
      subscriptions.push_back(transport.onOutputDevicesChanged(markChanged));
      subscriptions.push_back(transport.onNowPlayingChanged([this](PlaybackTransport::NowPlayingChanged const& event)
                                                            { onPositionAnchorChanged(event); }));
      subscriptions.push_back(transport.onOutputDeviceChanged([this](auto const&) { onSourceChanged(); }));
      subscriptions.push_back(transport.onQualityChanged([this](auto const&) { onSourceChanged(); }));
      subscriptions.push_back(transport.onVolumeChanged([this](float) { onSourceChanged(); }));
      subscriptions.push_back(transport.onMutedChanged([this](bool) { onSourceChanged(); }));
      subscriptions.push_back(
        transport.onSeekUpdate([this](PlaybackTransport::SeekUpdate const& update) { onSeekUpdate(update); }));
      subscriptions.push_back(transport.onRevealTrackRequested([this](PlaybackRevealTrackRequest const& request)
                                                               { onRevealTrackRequested(request); }));

      subscriptions.push_back(succession.onAutomaticTransitionSettled([this] { scheduleCommandDrain(); }));
      subscriptions.push_back(succession.onChanged([this](PlaybackSuccessionState const&) { onSourceChanged(); }));
      subscriptions.push_back(succession.onExplicitStartSettled(
        [this]
        {
          if (commitDepth == 0)
          {
            pendingExternalPositionAnchor = true;
          }

          onSourceChanged();
        }));
      subscriptions.push_back(
        succession.onShuffleModeChanged([this](PlaybackSuccession::ShuffleModeChanged const&) { onSourceChanged(); }));
      subscriptions.push_back(
        succession.onRepeatModeChanged([this](PlaybackSuccession::RepeatModeChanged const&) { onSourceChanged(); }));
    }

    void onSourceChanged()
    {
      if (commitDepth != 0)
      {
        return;
      }

      scheduleDeferredPublish();
    }

    void onTransportIdle()
    {
      if (commitDepth == 0)
      {
        pendingExternalPositionAnchor = true;
      }

      onSourceChanged();
    }

    void onSeekUpdate(PlaybackTransport::SeekUpdate const& update)
    {
      activePreview = {};

      if (update.mode == PlaybackTransport::SeekMode::Preview)
      {
        if (commitDepth != 0)
        {
          pendingSeekPreviews.push_back(update.elapsed);
        }
        else
        {
          emitInsideBoundary(seekPreviewSignal, update.elapsed);
        }

        return;
      }

      ++positionRevisionCounter;
      ++finalSeekRevisionCounter;
      onSourceChanged();
    }

    void onPositionAnchorChanged(PlaybackTransport::NowPlayingChanged const& event)
    {
      pendingExternalPositionAnchor = false;
      auto const repeatsEmptyAnchor = event.trackId == kInvalidTrackId && event.trackId == observedAnchorTrackId &&
                                      event.sourceListId == observedAnchorSourceListId;
      observedAnchorTrackId = event.trackId;
      observedAnchorSourceListId = event.sourceListId;

      if (repeatsEmptyAnchor)
      {
        onSourceChanged();
        return;
      }

      ++positionRevisionCounter;
      commitObservedPositionAnchor = commitDepth != 0;
      onSourceChanged();
    }

    void onRevealTrackRequested(PlaybackRevealTrackRequest request)
    {
      if (commitDepth != 0)
      {
        pendingRevealRequests.push_back(std::move(request));
        return;
      }

      emitInsideBoundary(revealTrackSignal, request);
    }

    void scheduleDeferredPublish() noexcept
    {
      if (publishScheduled)
      {
        return;
      }

      publishScheduled = true;
      auto const weakControlPtr = std::weak_ptr<DeferredControl>{deferredControlPtr};

      try
      {
        executor.defer(
          [weakControlPtr]
          {
            auto const controlPtr = weakControlPtr.lock();

            if (controlPtr == nullptr || controlPtr->owner == nullptr)
            {
              return;
            }

            controlPtr->owner->publishScheduled = false;

            if (controlPtr->owner->closed)
            {
              return;
            }

            controlPtr->owner->publishNow();
          });
      }
      catch (...)
      {
        publishScheduled = false;
        AO_FATAL_EXCEPTION(std::current_exception(), "playback snapshot-publication admission");
      }
    }

    void beginCommit()
    {
      if (commitDepth == 0)
      {
        auto const& nowPlaying = transport.state().nowPlaying;
        commitStartTrackId = nowPlaying.trackId;
        commitStartSourceListId = nowPlaying.sourceListId;
        commitObservedPositionAnchor = false;
      }

      ++commitDepth;
    }

    void settleCommit(bool const forcesPositionAnchor)
    {
      if (commitDepth > 1)
      {
        return;
      }

      auto const& nowPlaying = transport.state().nowPlaying;
      auto const subjectChanged =
        nowPlaying.trackId != commitStartTrackId || nowPlaying.sourceListId != commitStartSourceListId;

      if (!commitObservedPositionAnchor && (forcesPositionAnchor || subjectChanged))
      {
        ++positionRevisionCounter;
        observedAnchorTrackId = nowPlaying.trackId;
        observedAnchorSourceListId = nowPlaying.sourceListId;
      }

      publishNow();
      publishPendingEvents();
    }

    void closeCommit() noexcept
    {
      --commitDepth;

      // An observer can deliver a library mutation while settlement publishes
      // the preceding snapshot. Preserve that invalidation beyond this commit.
      if (commitDepth == 0 && nowPlayingDirty && !closed)
      {
        scheduleDeferredPublish();
      }
    }

    // Shared closure mechanism for normal shutdown and a terminal unexpected
    // command or settlement failure.
    void closeService() noexcept
    {
      if (closed)
      {
        return;
      }

      closed = true;
      latestInvalidatingGeneration = ++commandGenerationCounter;
      queuedCommands.clear();
      pendingSeekPreviews.clear();
      activePreview = {};
      pendingPreviewEnd = {};
      pendingRevealRequests.clear();
      subscriptions.clear();
      deferredControlPtr->owner = nullptr;
      publishScheduled = false;
      commandDrainScheduled = false;
    }

    void publishNow()
    {
      auto const& nowPlaying = transport.state().nowPlaying;
      auto const unobservedSubjectChange =
        nowPlaying.trackId != observedAnchorTrackId || nowPlaying.sourceListId != observedAnchorSourceListId;

      if (pendingExternalPositionAnchor || unobservedSubjectChange)
      {
        ++positionRevisionCounter;
        observedAnchorTrackId = nowPlaying.trackId;
        observedAnchorSourceListId = nowPlaying.sourceListId;
        pendingExternalPositionAnchor = false;
      }

      auto content = composeContent();

      if (content == lastSnapshot)
      {
        return;
      }

      lastSnapshot = std::move(content);
      emitInsideBoundary(snapshotSignal, lastSnapshot);
    }

    void publishPendingEvents()
    {
      auto const seekPreviews = std::exchange(pendingSeekPreviews, {});
      auto const revealRequests = std::exchange(pendingRevealRequests, {});
      auto const endedPreview = std::exchange(pendingPreviewEnd, {});

      if (endedPreview != PlaybackOccurrenceId{} && endedPreview == lastSnapshot.transport.occurrenceId)
      {
        emitInsideBoundary(seekPreviewEndedSignal, endedPreview);
      }

      for (auto const elapsed : seekPreviews)
      {
        emitInsideBoundary(seekPreviewSignal, elapsed);
      }

      for (auto const& request : revealRequests)
      {
        emitInsideBoundary(revealTrackSignal, request);
      }
    }

    // Publishes inside the boundary so that a command issued by an observer is
    // admitted to the queue rather than executed reentrantly; the drain runs
    // once the outermost publication returns.
    template<typename Publish>
    void publishInsideBoundary(Publish publish)
    {
      ++publicationDepth;
      publish();
      --publicationDepth;

      if (!isInsideBoundary())
      {
        scheduleCommandDrain();
      }
    }

    template<typename... Args>
    void emitInsideBoundary(async::Signal<Args...>& signal, std::type_identity_t<Args>... args)
    {
      publishInsideBoundary([&] { signal.emit(args...); });
    }

    void notifySeekSettled(compat::MoveOnlyFunction<void()>& onSettled) noexcept
    {
      publishInsideBoundary(
        [&onSettled]
        {
          try
          {
            onSettled();
          }
          catch (...)
          {
            AO_FATAL_EXCEPTION(std::current_exception(), "guarded seek settlement observer");
          }
        });
    }

    void shutdown() noexcept
    {
      ensureOnExecutor();
      AO_EXPECTS(!isInsideBoundary(),
                 "PlaybackService cannot shut down synchronously from an active publication or command, "
                 "or during automatic succession");
      closeService();
    }

    NowPlayingInfo const& resolveNowPlaying(NowPlayingInfo const& request)
    {
      if (!nowPlayingDirty && request == observedNowPlayingRequest)
      {
        return resolvedNowPlaying;
      }

      // A missing library track retains launch text while its open source plays.
      auto resolved = request;

      if (request.trackId != kInvalidTrackId)
      {
        resolved.coverArtId = kInvalidResourceId;
        auto const transaction = library.readTransaction();
        auto const reader = library.tracks().reader(transaction);

        if (auto const optView = reader.get(request.trackId, library::TrackStore::Reader::LoadMode::Both); optView)
        {
          auto const metadata = optView->metadata();
          auto const& dictionary = library.dictionary();
          resolved.title = std::string{metadata.title()};
          resolved.artist = std::string{dictionary.getOrDefault(metadata.artistId())};
          resolved.album = std::string{dictionary.getOrDefault(metadata.albumId())};
          resolved.coverArtId = optView->coverArt()
                                  .primary()
                                  .transform([](library::CoverArt const cover) { return cover.resourceId; })
                                  .value_or(kInvalidResourceId);
        }
      }

      observedNowPlayingRequest = request;
      resolvedNowPlaying = std::move(resolved);
      nowPlayingDirty = false;
      return resolvedNowPlaying;
    }

    PlaybackSnapshot composeContent()
    {
      auto const& transportState = transport.state();
      auto const& successionState = succession.state();

      return PlaybackSnapshot{
        .transport =
          PlaybackTransportSnapshot{
            .transport = transportState.transport,
            .ready = transportState.ready,
            .hasDeferredResume = transport.hasDeferredResume(),
            .occurrenceId = transportState.occurrenceId,
            .positionRevision = PlaybackPositionRevision{.value = positionRevisionCounter},
            .finalSeekRevision = PlaybackFinalSeekRevision{.value = finalSeekRevisionCounter},
            .elapsed = transportState.elapsed,
            .duration = transportState.duration,
            .nowPlaying = resolveNowPlaying(transportState.nowPlaying),
            .volume = transportState.volume,
            .output = transportState.output,
            .quality = transportState.quality,
          },
        .succession =
          PlaybackSuccessionSnapshot{
            .sourceState = mapSourceState(successionState.sourceState),
            .currentTrackId = successionState.currentTrackId,
            .sourceListId = successionState.sourceListId,
            .hasNext = successionState.hasNext,
            .hasPrevious = successionState.hasPrevious,
            .shuffle = successionState.shuffle,
            .repeat = successionState.repeat,
          },
      };
    }

    async::Executor& executor;
    PlaybackTransport& transport;
    PlaybackSuccession& succession;
    library::MusicLibrary const& library;

    async::Signal<PlaybackSnapshot const&> snapshotSignal;
    async::Signal<std::chrono::milliseconds> seekPreviewSignal;
    async::Signal<PlaybackOccurrenceId> seekPreviewEndedSignal;
    PlaybackPointerSeek activePreview{};
    PlaybackOccurrenceId pendingPreviewEnd{};
    std::uint64_t pointerSeekSerial = 0;
    async::Signal<PlaybackRevealTrackRequest const&> revealTrackSignal;

    std::vector<async::Subscription> subscriptions;
    std::shared_ptr<DeferredControl> deferredControlPtr;

    // Commands, publications and automatic succession transitions hold the same command FIFO.
    // An outer commit owns its anchor evidence and transient events until settlement. Each
    // scheduled marker represents at most one deferred task; shutdown revokes its owner link.
    std::deque<QueuedCommand> queuedCommands;
    std::vector<std::chrono::milliseconds> pendingSeekPreviews;
    std::vector<PlaybackRevealTrackRequest> pendingRevealRequests;
    std::uint64_t positionRevisionCounter = 0;
    std::uint64_t finalSeekRevisionCounter = 0;
    std::uint64_t commandGenerationCounter = 0;
    std::uint64_t latestInvalidatingGeneration = 0;
    TrackId commitStartTrackId = kInvalidTrackId;
    ListId commitStartSourceListId = kInvalidListId;
    NowPlayingInfo observedNowPlayingRequest{};
    NowPlayingInfo resolvedNowPlaying{};
    bool nowPlayingDirty = true;
    PlaybackSnapshot lastSnapshot{};
    TrackId observedAnchorTrackId = kInvalidTrackId;
    ListId observedAnchorSourceListId = kInvalidListId;
    std::size_t commitDepth = 0;
    std::size_t publicationDepth = 0;
    bool commitObservedPositionAnchor = false;
    bool pendingExternalPositionAnchor = false;
    bool publishScheduled = false;
    bool commandDrainScheduled = false;
    bool closed = false;
  };

  PlaybackBootstrap::PlaybackBootstrap(PlaybackTransport& transport) noexcept
    : _transport{transport}
  {
  }

  PlaybackService PlaybackBootstrap::createPlaybackService(async::Executor& executor,
                                                           PlaybackSuccession& succession,
                                                           library::MusicLibrary const& library,
                                                           LibraryChanges const& changes)
  {
    return PlaybackService{std::make_unique<PlaybackService::Impl>(executor, _transport, succession, library, changes)};
  }

  void PlaybackBootstrap::addProvider(std::unique_ptr<audio::BackendProvider> providerPtr)
  {
    _transport.addProvider(std::move(providerPtr));
  }

  void PlaybackBootstrap::shutdown() noexcept
  {
    _transport.shutdown();
  }

  PlaybackService::PlaybackService(std::unique_ptr<Impl> implPtr)
    : _implPtr{std::move(implPtr)}
  {
  }

  PlaybackService::~PlaybackService() = default;

  PlaybackSnapshot const& PlaybackService::snapshot() const
  {
    return _implPtr->snapshot();
  }

  std::chrono::milliseconds PlaybackService::elapsed() const
  {
    return _implPtr->elapsed();
  }

  PlaybackCommands& PlaybackService::commands() noexcept
  {
    _implPtr->ensureOnExecutor();
    return *_implPtr;
  }

  PlaybackEvents& PlaybackService::events() noexcept
  {
    _implPtr->ensureOnExecutor();
    return *_implPtr;
  }

  bool PlaybackService::tryRunSynchronousCommand(compat::MoveOnlyFunction<bool()> operation)
  {
    return _implPtr->tryRunSynchronousCommand(std::move(operation));
  }

  void PlaybackService::shutdown() noexcept
  {
    _implPtr->shutdown();
  }
} // namespace ao::rt
