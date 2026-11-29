// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/audio/BackendIds.h>
#include <ao/audio/BackendProvider.h>
#include <ao/audio/ChannelDeliveryEvidence.h>
#include <ao/audio/Device.h>
#include <ao/audio/Engine.h>
#include <ao/audio/LookaheadAdmission.h>
#include <ao/audio/OutputDeviceSelection.h>
#include <ao/audio/Quality.h>
#include <ao/audio/QualityAnalyzer.h>
#include <ao/audio/Transport.h>
#include <ao/audio/flow/Graph.h>
#include <ao/compat/MoveOnlyFunction.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace ao::async
{
  class Executor;
  class Runtime;
}

namespace ao::audio
{
  struct PlaybackInput;

  /**
   * @brief High-level player that coordinates multiple backends and tracks playback state.
   * Manages audio routing graphs and quality analysis.
   *
   * State-change callbacks are delivered after asynchronous Engine
   * backend/source events, provider device/graph events, or Player
   * output-selection readiness changes. Player marshals those internal
   * reactions onto the executor passed at construction before touching
   * executor-owned Player state, so user callbacks always run on the
   * executor's owning thread.
   *
   * Threading contract: public methods and the destructor must run on
   * the executor's owning thread, mirroring the layers that aggregate Player
   * (e.g. ao::rt::PlaybackService). The executor must outlive Player. Teardown
   * neutralizes marshalled callbacks that are still queued when destruction
   * starts; callbacks already running are on the executor thread, must return
   * promptly, and must defer synchronous owner destruction. Any prepared
   * playback handle must be consumed or destroyed before Player.
   */
  class Player final
  {
  public:
    struct Status final
    {
      Engine::Status engine;
      std::vector<BackendProvider::Status> availableBackends;
      std::optional<OutputDeviceSelection> optPendingOutputSelection{};
      OutputRoutingPolicy routingPolicy = OutputRoutingPolicy::Fixed;
      flow::Graph flow;
      Quality sourceQuality = Quality::Unknown;
      Quality pipelineQuality = Quality::Unknown;
      Quality quality = Quality::Unknown;
      bool qualityFullyVerified = true;
      ChannelConfidence channelConfidence = ChannelConfidence::Unknown;
      std::vector<NodeQualityAssessment> qualityAssessments{};
      bool isReady = false;

      bool operator==(Status const&) const = default;
    };

    explicit Player(async::Executor& executor);
    Player(async::Executor& executor, DecoderFactoryFn decoderFactory);
    explicit Player(async::Runtime& runtime);
    Player(async::Runtime& runtime, DecoderFactoryFn decoderFactory);
    ~Player();

    /// Stops providers and quiesces Engine callbacks before an owner releases Player.
    /// Idempotent; no other methods may be called after shutdown.
    void shutdown() noexcept;

    Player(Player const&) = delete;
    Player& operator=(Player const&) = delete;
    Player(Player&&) = delete;
    Player& operator=(Player&&) = delete;

    void addProvider(std::unique_ptr<BackendProvider> providerPtr);

    /// @brief Starts playback. Returns `InvalidState` when the backend is not
    /// yet ready (device discovery pending); the request is dropped in that case.
    Result<> play(Engine::PlaybackItem const& item, std::chrono::milliseconds initialOffset = {});
    Result<Engine::PreparedPlaybackStart> stagePlayback(Engine::PlaybackItem const& item,
                                                        std::chrono::milliseconds initialOffset = {});
    using PreparationAcceptance = compat::MoveOnlyFunction<bool()>;
    using PreparedStartCompletion =
      compat::MoveOnlyFunction<void(Result<Engine::PreparedPlaybackStart> preparedStartRes)>;
    using PreparedNextCompletion = compat::MoveOnlyFunction<void(Result<Engine::PreparedNextResult> preparedNextRes)>;

    /// Admits isolated source preparation on the async worker pool. Success
    /// reports admission only. Acceptance runs on the Player executor before
    /// Engine adoption. An acceptance veto completes once with `Conflict`;
    /// cancellation, replacement, or teardown may suppress completion.
    Result<> stagePlaybackAsync(Engine::PlaybackItem const& item,
                                std::chrono::milliseconds initialOffset,
                                PreparationAcceptance acceptance,
                                PreparedStartCompletion completion);
    Result<Engine::PlaybackStartReceipt> commitPlayback(Engine::PreparedPlaybackStart&& preparedStart);
    Result<Engine::PreparedNextResult> prepareNext(Engine::PlaybackItem const& item);
    /// Admits best-effort lookahead preparation. Success reports admission only;
    /// an acceptance veto completes once with `Conflict`, while cancellation,
    /// replacement, or teardown may suppress completion. The admission ceases to
    /// be pending before settlement callbacks run, or immediately on cancellation.
    /// A lookahead settled inline is never returned as pending. The receipt tracks
    /// Player's registration, not whether the async runtime is still running.
    Result<LookaheadAdmission> prepareNextAsync(Engine::PlaybackItem const& item,
                                                PreparationAcceptance acceptance,
                                                PreparedNextCompletion completion);
    void cancelStartPreparation();
    void cancelLookaheadPreparation();
    std::optional<Engine::PlaybackItemId> clearPreparedNext();
    /// An unconfigurable request stays pending and stops playback on the old route.
    /// Discovery may configure the requested output but does not replay the interrupted item.
    /// A missing provider or unsupported profile also returns an error.
    Result<> setOutputDevice(OutputDeviceSelection selection);
    Result<> setOutputDevice(BackendId const& backend, DeviceId const& deviceId, ProfileId const& profile)
    {
      return setOutputDevice({.backendId = backend, .deviceId = deviceId, .profileId = profile});
    }
    void pause();
    void resume();
    Engine::PreparedCancellationBarrier stopWithBarrier();
    std::optional<Engine::PreparedCancellationBarrier> tryStopWithBarrier(Engine::PlaybackItemId expectedItemId);
    /// Takes Engine's latest matching retired terminal outcome once, on the
    /// executor at a command boundary. Does not change callback floors or
    /// report realtime position.
    std::optional<Engine::TerminalReceipt> takeRetiredTerminalReceipt(std::uint64_t generation);
    void stop();
    void seek(std::chrono::milliseconds offset);
    /// Returns true when the expected current item matched and the seek was
    /// issued. Audio failures remain observable through transport status;
    /// false means rejection, never queued work.
    bool trySeek(Engine::PlaybackItemId expectedItemId, std::chrono::milliseconds offset);
    /// Returns whether Engine's settled realtime timeline still exposes the
    /// expected nonzero item as active.
    bool isCurrentPlaybackItem(Engine::PlaybackItemId expectedItemId);

    Result<> setVolume(float vol);
    Result<> setMuted(bool muted);
    Result<> toggleMute();

    Status status() const;
    Transport transport() const;
    bool isReady() const;

    void setOnTrackEnded(std::function<void(Engine::TrackEnded const&)> callback);
    void setOnTrackAdvanced(std::function<void(Engine::TrackAdvanced const&)> callback);
    void setOnPlaybackFailure(std::function<void(Engine::PlaybackFailure const&)> callback);
    void setOnStateChanged(std::function<void()> callback);

    /// Called when available output devices change; receives per-provider status snapshots.
    void setOnOutputDevicesChanged(std::function<void(std::vector<BackendProvider::Status> const&)> callback);

    /// Called when playback quality or readiness changes.
    void setOnQualityChanged(std::function<void(QualityResult const& quality, bool ready)> callback);

    // Internal visibility for tests
    void handleRouteChanged(Engine::RouteStatus const& status, std::uint64_t generation);
    std::uint64_t playbackGeneration() const noexcept;
    std::uint64_t audioPlaybackGeneration() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::audio
