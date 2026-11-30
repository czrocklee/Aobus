// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/Device.h>
#include <ao/audio/LookaheadAdmission.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/PlaybackInput.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/PlaybackFailure.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/PreparedPlayback.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/playback/PlaybackEvents.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <source_location>
#include <string>

namespace ao::library
{
  class MusicLibrary;
  class ReadTransaction;
}

namespace ao::async
{
  class Executor;
}

namespace ao::audio
{
  class BackendProvider;
  class Player;
}

namespace ao::rt
{
  class PlaybackBootstrap;
  class PlaybackSessionPersistence;
  class PlaybackSuccession;
  class NotificationService;
  struct PlaybackTransportSessionState;

  /** Move-only, non-published explicit playback candidate. */
  class PreparedPlaybackStart final
  {
  public:
    ~PreparedPlaybackStart();

    PreparedPlaybackStart(PreparedPlaybackStart const&) = delete;
    PreparedPlaybackStart& operator=(PreparedPlaybackStart const&) = delete;
    PreparedPlaybackStart(PreparedPlaybackStart&&) noexcept;
    PreparedPlaybackStart& operator=(PreparedPlaybackStart&&) noexcept;

  private:
    struct Impl;

    explicit PreparedPlaybackStart(std::unique_ptr<Impl> implPtr);

    std::unique_ptr<Impl> _implPtr;

    friend class PlaybackTransport;
  };

  class PlaybackTransport final
  {
  public:
    struct NowPlayingChanged final
    {
      TrackId trackId = kInvalidTrackId;
      ListId sourceListId = kInvalidListId;
      std::optional<PreparedNextToken> optPreparedNextToken{};
    };

    struct EmptyPlayback final
    {
      TrackId trackId = kInvalidTrackId;
      audio::PlaybackInput input;
    };

    struct QualityChanged final
    {
      audio::QualityResult quality{};
      bool ready = false;
    };

    enum class SeekMode : std::uint8_t
    {
      Final,
      Preview
    };

    struct SeekUpdate final
    {
      std::chrono::milliseconds elapsed{0};
      SeekMode mode = SeekMode::Final;
    };

    using RevealTrackRequested = PlaybackRevealTrackRequest;

    struct PlaybackRequest final
    {
      NowPlayingInfo item{};
      audio::PlaybackInput input{};
      // Root-relative URI read with the track, so a saved session names the file
      // that played even after the track's id disappears from the library.
      std::string trackUri{};
      // Zero identifies a whole file; a CUE ordinal identifies one carrier member.
      std::uint16_t trackOrdinal = 0;

      bool operator==(PlaybackRequest const&) const = default;
    };

    // PlaybackTransport takes exclusive ownership of its direct audio collaborator.
    // The composition root configures Player before transferring ownership.
    PlaybackTransport(async::Executor& executor,
                      library::MusicLibrary const& library,
                      NotificationService& notifications,
                      std::unique_ptr<audio::Player> playerPtr);
    ~PlaybackTransport();

    PlaybackTransport(PlaybackTransport const&) = delete;
    PlaybackTransport& operator=(PlaybackTransport const&) = delete;
    PlaybackTransport(PlaybackTransport&&) = delete;
    PlaybackTransport& operator=(PlaybackTransport&&) = delete;

    // Returns the latest published state. Control methods refresh this snapshot
    // synchronously before they return, so after a control call returns state()
    // already reflects that command's result. Only the asynchronous Player
    // callbacks (backend/source events) advance the snapshot on a later executor
    // turn. Like every public method below, must be called on the executor's
    // owning thread (see the affinity note above the subscription methods).
    PlaybackState const& state() const;
    bool hasDeferredResume() const;
    std::chrono::milliseconds elapsed() const;

    // Subscription registration is part of the executor-affinity contract: these
    // onXxx() methods must be called on the executor's owning thread, and the
    // returned subscription must likewise be reset on that thread. Handlers are
    // invoked on the executor thread when the matching signal is emitted. A
    // handler must not synchronously destroy this transport; Debug contracts
    // require teardown to be deferred to a later executor turn.

    async::Subscription onPreparing(compat::MoveOnlyFunction<void()> handler);
    async::Subscription onStarted(compat::MoveOnlyFunction<void()> handler);
    async::Subscription onBufferingFinished(compat::MoveOnlyFunction<void()> handler);
    async::Subscription onPaused(compat::MoveOnlyFunction<void()> handler);
    // Lifecycle observers receive every published idle edge in registration order. The typed observer
    // checks occurrence ownership for succession and reports empty playback only on matching native proof.
    async::Subscription onIdle(compat::MoveOnlyFunction<void()> handler);
    async::Subscription onIdle(compat::MoveOnlyFunction<void(std::optional<EmptyPlayback> const&)> handler);
    async::Subscription onNowPlayingChanged(compat::MoveOnlyFunction<void(NowPlayingChanged const&)> handler);
    async::Subscription onOutputDeviceChanged(
      compat::MoveOnlyFunction<void(audio::OutputDeviceSelection const&)> handler);
    async::Subscription onStopped(compat::MoveOnlyFunction<void()> handler);
    async::Subscription onOutputDevicesChanged(compat::MoveOnlyFunction<void()> handler);
    async::Subscription onQualityChanged(compat::MoveOnlyFunction<void(QualityChanged const&)> handler);
    async::Subscription onVolumeChanged(compat::MoveOnlyFunction<void(float)> handler);
    async::Subscription onMutedChanged(compat::MoveOnlyFunction<void(bool)> handler);
    async::Subscription onRevealTrackRequested(compat::MoveOnlyFunction<void(RevealTrackRequested const&)> handler);
    async::Subscription onSeekUpdate(compat::MoveOnlyFunction<void(SeekUpdate const&)> handler);

    // Starts a track by id, optionally suppressing playback announcements.
    Result<PreparedCancellationBarrier> playTrack(TrackId trackId, ListId sourceListId, bool announce = true);

    // Lower-level playback entry point: start a fully-resolved request.
    // playTrack() resolves a TrackId via the library and forwards here.
    // Returns a failure when the track cannot be resolved or playback is
    // rejected before the engine starts.
    Result<PreparedPlaybackStart> stagePlayback(PlaybackRequest const& request,
                                                ListId sourceListId,
                                                std::chrono::milliseconds initialOffset = {});
    Result<PreparedCancellationBarrier> commitPlayback(PreparedPlaybackStart&& preparedStart);
    Result<PreparedCancellationBarrier> play(PlaybackRequest const& request,
                                             ListId sourceListId,
                                             std::chrono::milliseconds initialOffset = {});
    // Runtime-private synchronous preparation seam used by focused transport
    // tests. PlaybackSuccession owns production preparation through the private
    // asynchronous path below. The caller must clear the active token before
    // preparing another candidate.
    Result<PreparedNextToken> prepareNext(PlaybackRequest const& request, ListId sourceListId);
    std::optional<PreparedNextToken> clearPreparedNext();

    void pause();
    void resume();
    PreparedCancellationBarrier stop();
    bool canAdvanceFrom(PlaybackOccurrenceId expectedOccurrenceId);
    void seek(std::chrono::milliseconds elapsed, SeekMode mode = SeekMode::Final);
    // Rejection issues no seek, but may retire the active prepared-slot marker
    // while retaining consumed-splice metadata for its pending advance callback.
    bool trySeek(PlaybackOccurrenceId expectedOccurrenceId,
                 std::chrono::milliseconds elapsed,
                 SeekMode mode = SeekMode::Final);
    void setOutputDevice(audio::OutputDeviceSelection const& selection);
    void setOutputDevice(audio::BackendId const& backendId,
                         audio::DeviceId const& deviceId,
                         audio::ProfileId const& profileId)
    {
      setOutputDevice({.backendId = backendId, .deviceId = deviceId, .profileId = profileId});
    }
    void setVolume(float volume);
    void setMuted(bool muted);
    void revealPlayingTrack();
    void revealTrack(TrackId trackId, ViewId preferredViewId = kInvalidViewId, ListId preferredListId = kInvalidListId);

  private:
    friend class PlaybackBootstrap;
    friend class PlaybackSessionPersistence;
    friend class PlaybackSuccession;

    // Acceptance and cancellation proof do not imply that playback started.
    struct PlaybackStartReceipt final
    {
      PreparedCancellationBarrier cancellationBarrier{};
      bool playbackStarted = false;
    };

    void shutdown() noexcept;
    void addProvider(std::unique_ptr<audio::BackendProvider> providerPtr);
    void bindPlaybackFailureRecovery(PlaybackFailureRecoveryHandler handler);
    void unbindPlaybackFailureRecovery();
    Result<PlaybackStartReceipt> commitStagedPlayback(PreparedPlaybackStart&& preparedStart, bool announce);
    Result<PlaybackStartReceipt> startTrack(TrackId trackId, ListId sourceListId, bool announce);
    Result<> stageSuccessionPlaybackAsync(PlaybackRequest request,
                                          ListId sourceListId,
                                          compat::MoveOnlyFunction<bool()> acceptance,
                                          compat::MoveOnlyFunction<void(Result<PreparedPlaybackStart>)> completion);
    Result<audio::LookaheadAdmission> prepareSuccessionNextAsync(
      PlaybackRequest request,
      ListId sourceListId,
      compat::MoveOnlyFunction<bool()> acceptance,
      compat::MoveOnlyFunction<void(Result<PreparedNextToken>)> completion);
    // Runs inline immediately before each synchronous Player staging attempt.
    async::Subscription onSynchronousStartStaging(compat::MoveOnlyFunction<void()> handler);
    void cancelSuccessionStartPreparation();
    void cancelSuccessionLookaheadPreparation();
    PlaybackTransportSessionState playbackTransportSessionState();
    Result<std::chrono::milliseconds> restorePlaybackTransport(PlaybackTransportSessionState const& session);
    void discardPlaybackTransportSnapshot();

    struct Impl;

    // Every executor-affine member starts here: it asserts the callback-executor
    // affinity for the calling member and hands back the implementation.
    Impl* checkedImpl(std::source_location location = std::source_location::current()) const;

    std::unique_ptr<Impl> _implPtr;
  };

  // Resolves a library track into a fully-formed playback request. Shared by
  // the transport's own track-addressed entry points and by succession, which
  // resolves requests ahead of time to stage them off the executor.
  Result<PlaybackTransport::PlaybackRequest> playbackRequestForTrack(library::MusicLibrary const& library,
                                                                     TrackId trackId);
  Result<PlaybackTransport::PlaybackRequest> playbackRequestForTrack(library::MusicLibrary const& library,
                                                                     library::ReadTransaction const& transaction,
                                                                     TrackId trackId);
} // namespace ao::rt
