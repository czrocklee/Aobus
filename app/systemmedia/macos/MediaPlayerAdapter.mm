// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/systemmedia/macos/MediaPlayerAdapter.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/async/Executor.h>
#include <ao/async/Subscription.h>
#include <ao/audio/Transport.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/resource/ResourceByteMemoryCache.h>
#include <ao/rt/resource/ResourceBytes.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#import <AppKit/AppKit.h>
#import <MediaPlayer/MediaPlayer.h>
#import <dispatch/dispatch.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>

namespace ao::systemmedia
{
  namespace
  {
    constexpr std::size_t kCommandCount = 7;
    constexpr double kMillisecondsPerSecond = 1000.0;
    constexpr double kMillisecondCastLimit = -static_cast<double>(std::numeric_limits<std::int64_t>::min());

    constexpr std::size_t commandIndex(MediaRemoteCommand const command) noexcept
    {
      return static_cast<std::size_t>(command);
    }

    static_assert(commandIndex(MediaRemoteCommand::ChangePosition) + 1 == kCommandCount);

    void withNativePool(dispatch_block_t block)
    {
      AO_EXPECTS(NSThread.isMainThread);
      @autoreleasepool
      {
        block();
      }
    }

    NSString* nativeText(std::string_view const text)
    {
      auto* const value = [[NSString alloc] initWithBytes:text.data() length:text.size() encoding:NSUTF8StringEncoding];
      return value != nil ? value : @"";
    }

    double nativeSeconds(std::chrono::milliseconds const duration) noexcept
    {
      return std::chrono::duration<double>{duration}.count();
    }

    bool isValidRemoteCommandEvent(MediaRemoteCommandEvent const& event) noexcept
    {
      auto const& optPositionSeconds = event.optPositionSeconds;

      if (event.command != MediaRemoteCommand::ChangePosition)
      {
        return !optPositionSeconds;
      }

      return optPositionSeconds && std::isfinite(*optPositionSeconds) && *optPositionSeconds >= 0.0 &&
             *optPositionSeconds <= kMillisecondCastLimit / kMillisecondsPerSecond;
    }

    bool isActiveTransport(audio::Transport const transport) noexcept
    {
      return transport == audio::Transport::Opening || transport == audio::Transport::Buffering ||
             transport == audio::Transport::Playing || transport == audio::Transport::Seeking;
    }

    MPNowPlayingPlaybackState playbackState(audio::Transport const transport) noexcept
    {
      switch (transport)
      {
        case audio::Transport::Opening:
        case audio::Transport::Buffering:
        case audio::Transport::Playing:
        case audio::Transport::Seeking: return MPNowPlayingPlaybackStatePlaying;
        case audio::Transport::Paused: return MPNowPlayingPlaybackStatePaused;
        case audio::Transport::Stopping:
        case audio::Transport::Idle: return MPNowPlayingPlaybackStateStopped;
        case audio::Transport::Error: return MPNowPlayingPlaybackStateInterrupted;
      }

      return MPNowPlayingPlaybackStateUnknown;
    }

    MPRemoteCommandHandlerStatus nativeStatus(MediaRemoteCommandStatus const status) noexcept
    {
      switch (status)
      {
        case MediaRemoteCommandStatus::Success: return MPRemoteCommandHandlerStatusSuccess;
        case MediaRemoteCommandStatus::NoActionableNowPlayingItem:
          return MPRemoteCommandHandlerStatusNoActionableNowPlayingItem;
        case MediaRemoteCommandStatus::CommandFailed: return MPRemoteCommandHandlerStatusCommandFailed;
      }

      return MPRemoteCommandHandlerStatusCommandFailed;
    }

    std::optional<uimodel::PlaybackCommand> playbackCommand(MediaRemoteCommand const command) noexcept
    {
      switch (command)
      {
        case MediaRemoteCommand::Play: return uimodel::PlaybackCommand::Play;
        case MediaRemoteCommand::Pause: return uimodel::PlaybackCommand::Pause;
        case MediaRemoteCommand::PlayPause: return uimodel::PlaybackCommand::PlayPause;
        case MediaRemoteCommand::Previous: return uimodel::PlaybackCommand::Previous;
        case MediaRemoteCommand::Next: return uimodel::PlaybackCommand::Next;
        case MediaRemoteCommand::Stop: return uimodel::PlaybackCommand::Stop;
        case MediaRemoteCommand::ChangePosition: return std::nullopt;
      }

      return std::nullopt;
    }

    struct NativeCommandRegistration final
    {
      MPRemoteCommand* command = nil;
      id target = nil;
    };

    struct AdmittedCommand final
    {
      MediaRemoteCommand command = MediaRemoteCommand::PlayPause;
      rt::PlaybackOccurrenceId expectedOccurrenceId{};
      std::optional<std::chrono::milliseconds> optPosition;
    };
  } // namespace

  struct MediaPlayerAdapter::Impl final
  {
    struct AdmissionSnapshot final
    {
      rt::PlaybackOccurrenceId occurrenceId{};
      std::chrono::milliseconds duration{0};
      std::array<bool, kCommandCount> available{};
    };

    struct AdmissionGate final
    {
      mutable std::mutex mutex;
      Impl* owner = nullptr;
      async::Executor* optOwnerExecutor = nullptr;
      AdmissionSnapshot snapshot{};
      std::uint64_t admittedCommandCount = 0;
      std::uint64_t settledCommandCount = 0;
      std::uint64_t handledCommandCount = 0;
      std::size_t registeredCommandCount = 0;
      std::size_t activeDeliveryCount = 0;
      bool retired = false;
    };

    struct [[nodiscard]] NativeSession final
    {
      explicit NativeSession(std::shared_ptr<AdmissionGate> gateValuePtr)
        : gatePtr{std::move(gateValuePtr)}
      {
      }
      ~NativeSession() { retire(); }

      NativeSession(NativeSession const&) = delete;
      NativeSession& operator=(NativeSession const&) = delete;
      NativeSession(NativeSession&&) = delete;
      NativeSession& operator=(NativeSession&&) = delete;

      void retire() noexcept
      {
        if (retired)
        {
          return;
        }

        retired = true;

        {
          auto const lock = std::scoped_lock{gatePtr->mutex};
          gatePtr->retired = true;
          gatePtr->owner = nullptr;
          gatePtr->optOwnerExecutor = nullptr;
          gatePtr->snapshot = {};
        }

        withNativePool(^{
          for (auto& registration : commands)
          {
            auto* const command = registration.command;
            command.enabled = NO;
            [command removeTarget:registration.target];
            registration = {};
          }

          auto* const center = MPNowPlayingInfoCenter.defaultCenter;
          center.nowPlayingInfo = nil;
          center.playbackState = MPNowPlayingPlaybackStateStopped;
        });

        auto const lock = std::scoped_lock{gatePtr->mutex};
        gatePtr->registeredCommandCount = 0;
      }

      std::shared_ptr<AdmissionGate> gatePtr;
      std::array<NativeCommandRegistration, kCommandCount> commands{};
      bool retired = false;
    };

    Impl(rt::PlaybackService& playbackValue,
         uimodel::PlaybackActions& actionsValue,
         rt::ResourceByteMemoryCache& resourceBytesValue,
         async::Executor* ownerExecutor,
         Clock clockValue)
      : playback{playbackValue}
      , actions{actionsValue}
      , commands{playback.commands()}
      , resourceBytes{resourceBytesValue}
      , clock{std::move(clockValue)}
      , gatePtr{std::make_shared<AdmissionGate>()}
      , nativeSession{gatePtr}
    {
      AO_EXPECTS(NSThread.isMainThread);
      AO_EXPECTS(ownerExecutor == nullptr || ownerExecutor->isCurrent());
      AO_EXPECTS(clock);
      gatePtr->owner = this;
      gatePtr->optOwnerExecutor = ownerExecutor;
      withNativePool(^{ registerCommands(); });
      snapshotSub =
        playback.events().onSnapshot([this](rt::PlaybackSnapshot const& snapshot) { handleSnapshot(snapshot); });
      // Selection changes can enable Play without publishing a playback snapshot.
      availabilitySub = actions.onAvailabilityChanged([this] { refreshCommandAvailability(playback.snapshot()); });
      handleSnapshot(playback.snapshot());
    }

    ~Impl() { retire(); }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    // The queued delivery must own the shared pointer, not capture a caller's reference storage.
    static MediaRemoteCommandStatus admit(std::shared_ptr<AdmissionGate> gatePtr,
                                          MediaRemoteCommandEvent const& event) noexcept
    {
      if (!isValidRemoteCommandEvent(event))
      {
        return MediaRemoteCommandStatus::CommandFailed;
      }

      auto const command = event.command;
      auto const& optPositionSeconds = event.optPositionSeconds;
      auto admitted = AdmittedCommand{.command = command, .optPosition = std::nullopt};

      {
        auto const lock = std::scoped_lock{gatePtr->mutex};

        if (gatePtr->retired)
        {
          return MediaRemoteCommandStatus::CommandFailed;
        }

        auto const index = commandIndex(command);

        if (index >= kCommandCount)
        {
          return MediaRemoteCommandStatus::CommandFailed;
        }

        auto const& snapshot = gatePtr->snapshot;
        auto const available = snapshot.available[index];
        auto const durationSeconds = nativeSeconds(snapshot.duration);
        auto const atEnd = available && optPositionSeconds && *optPositionSeconds == durationSeconds;
        auto const positionMilliseconds = optPositionSeconds.value_or(0.0) * kMillisecondsPerSecond;

        // Only an actionable exact endpoint can bypass the cast limit.
        if (!atEnd && positionMilliseconds >= kMillisecondCastLimit)
        {
          return MediaRemoteCommandStatus::CommandFailed;
        }

        if (!available)
        {
          return MediaRemoteCommandStatus::NoActionableNowPlayingItem;
        }

        if (optPositionSeconds)
        {
          if (snapshot.duration <= std::chrono::milliseconds{0} || *optPositionSeconds > durationSeconds)
          {
            return MediaRemoteCommandStatus::CommandFailed;
          }

          // Scaling can round an interior position up. Only exact native equality selects the endpoint.
          admitted.optPosition =
            atEnd ? snapshot.duration
                  : std::min(std::chrono::milliseconds{static_cast<std::int64_t>(positionMilliseconds)},
                             snapshot.duration - std::chrono::milliseconds{1});
          admitted.expectedOccurrenceId = snapshot.occurrenceId;
        }

        // The executor borrow is valid only while holding the admission lock;
        // defer never runs the delivery inline or waits for the playback owner.
        if (auto* const executor = gatePtr->optOwnerExecutor; executor != nullptr)
        {
          try
          {
            executor->defer([gatePtr, admitted] { deliver(gatePtr, admitted); });
          }
          catch (...)
          {
            AO_AUDITED_CATCH(PlatformFallback);
            return MediaRemoteCommandStatus::CommandFailed;
          }
        }
        else
        {
          ::dispatch_async(dispatch_get_main_queue(), ^{ deliver(gatePtr, admitted); });
        }

        ++gatePtr->admittedCommandCount;
      }

      return MediaRemoteCommandStatus::Success;
    }

    static void deliver(std::shared_ptr<AdmissionGate> const& gatePtr, AdmittedCommand const& admitted) noexcept
    {
      Impl* owner = nullptr;
      {
        auto const lock = std::scoped_lock{gatePtr->mutex};
        owner = gatePtr->owner;

        if (owner == nullptr)
        {
          return;
        }

        ++gatePtr->activeDeliveryCount;
      }

      try
      {
        auto const handled = owner->tryHandleAdmitted(admitted);
        auto const lock = std::scoped_lock{gatePtr->mutex};
        ++gatePtr->settledCommandCount;
        --gatePtr->activeDeliveryCount;

        if (handled && !gatePtr->retired)
        {
          ++gatePtr->handledCommandCount;
        }
      }
      catch (...)
      {
        {
          auto const lock = std::scoped_lock{gatePtr->mutex};
          AO_INVARIANT(gatePtr->activeDeliveryCount > 0);
          --gatePtr->activeDeliveryCount;
        }

        AO_FATAL_EXCEPTION(std::current_exception(), "macOS MediaPlayer command callback");
      }
    }

    void registerCommands()
    {
      auto* const center = MPRemoteCommandCenter.sharedCommandCenter;
      // Native commands default to enabled, including those without a handler.
      center.enableLanguageOptionCommand.enabled = NO;
      center.disableLanguageOptionCommand.enabled = NO;
      center.changePlaybackRateCommand.enabled = NO;
      center.changeRepeatModeCommand.enabled = NO;
      center.changeShuffleModeCommand.enabled = NO;
      center.skipForwardCommand.enabled = NO;
      center.skipBackwardCommand.enabled = NO;
      center.seekForwardCommand.enabled = NO;
      center.seekBackwardCommand.enabled = NO;
      center.ratingCommand.enabled = NO;
      center.likeCommand.enabled = NO;
      center.dislikeCommand.enabled = NO;
      center.bookmarkCommand.enabled = NO;

      registerCommand(center.playCommand, MediaRemoteCommand::Play);
      registerCommand(center.pauseCommand, MediaRemoteCommand::Pause);
      registerCommand(center.togglePlayPauseCommand, MediaRemoteCommand::PlayPause);
      registerCommand(center.stopCommand, MediaRemoteCommand::Stop);

      registerCommand(center.previousTrackCommand, MediaRemoteCommand::Previous);
      registerCommand(center.nextTrackCommand, MediaRemoteCommand::Next);
      registerCommand(center.changePlaybackPositionCommand, MediaRemoteCommand::ChangePosition);
    }

    void registerCommand(MPRemoteCommand* command, MediaRemoteCommand const mediaCommand)
    {
      auto& registration = nativeSession.commands[commandIndex(mediaCommand)];
      AO_INVARIANT(registration.command == nil, "A native media command must be registered exactly once");
      auto const handler = makeRemoteCommandHandler(gatePtr);
      id const target = [command addTargetWithHandler:^MPRemoteCommandHandlerStatus(MPRemoteCommandEvent* event) {
        auto nativeEvent = MediaRemoteCommandEvent{.command = mediaCommand};

        if (mediaCommand == MediaRemoteCommand::ChangePosition)
        {
          if ([event isKindOfClass:MPChangePlaybackPositionCommandEvent.class] == NO)
          {
            return MPRemoteCommandHandlerStatusCommandFailed;
          }

          nativeEvent.optPositionSeconds = static_cast<MPChangePlaybackPositionCommandEvent*>(event).positionTime;
        }

        return nativeStatus(handler(nativeEvent));
      }];
      AO_INVARIANT(target != nil, "Native media command registration must return an owned target");
      registration = {.command = command, .target = target};

      {
        auto const lock = std::scoped_lock{gatePtr->mutex};
        ++gatePtr->registeredCommandCount;
      }
    }

    static MediaRemoteCommandHandler makeRemoteCommandHandler(std::shared_ptr<AdmissionGate> gatePtr)
    {
      return [gatePtr = std::move(gatePtr)](MediaRemoteCommandEvent const& event) noexcept
      { return admit(gatePtr, event); };
    }

    bool tryHandleAdmitted(AdmittedCommand const& admitted)
    {
      AO_EXPECTS(NSThread.isMainThread);

      auto const& snapshot = playback.snapshot();
      auto const transport = snapshot.transport.transport;

      if (admitted.command == MediaRemoteCommand::ChangePosition)
      {
        if (!admitted.optPosition || snapshot.transport.occurrenceId != admitted.expectedOccurrenceId)
        {
          return false;
        }

        commands.seek(admitted.expectedOccurrenceId, *admitted.optPosition);
        return true;
      }

      if (admitted.command == MediaRemoteCommand::Play && isActiveTransport(transport))
      {
        return true;
      }

      if (admitted.command == MediaRemoteCommand::Pause && transport == audio::Transport::Paused)
      {
        return true;
      }

      auto const optCommand = playbackCommand(admitted.command);
      return optCommand && actions.tryExecute(*optCommand);
    }

    void refreshCommandAvailability(rt::PlaybackSnapshot const& snapshot)
    {
      AO_EXPECTS(NSThread.isMainThread);

      if (retired)
      {
        return;
      }

      auto nextAdmission = AdmissionSnapshot{};
      auto const& transport = snapshot.transport;
      nextAdmission.occurrenceId = transport.occurrenceId;
      nextAdmission.duration = transport.duration;
      nextAdmission.available[commandIndex(MediaRemoteCommand::Play)] =
        actions.isCapable(uimodel::PlaybackCommand::Play);
      nextAdmission.available[commandIndex(MediaRemoteCommand::Pause)] =
        transport.transport == audio::Transport::Paused || actions.isEnabled(uimodel::PlaybackCommand::Pause);
      nextAdmission.available[commandIndex(MediaRemoteCommand::PlayPause)] =
        actions.isEnabled(uimodel::PlaybackCommand::PlayPause);
      nextAdmission.available[commandIndex(MediaRemoteCommand::Previous)] =
        actions.isEnabled(uimodel::PlaybackCommand::Previous);
      nextAdmission.available[commandIndex(MediaRemoteCommand::Next)] =
        actions.isEnabled(uimodel::PlaybackCommand::Next);
      nextAdmission.available[commandIndex(MediaRemoteCommand::Stop)] =
        actions.isEnabled(uimodel::PlaybackCommand::Stop);
      nextAdmission.available[commandIndex(MediaRemoteCommand::ChangePosition)] = transport.hasSeekableSubject();

      auto previousAvailable = std::array<bool, kCommandCount>{};
      {
        auto const lock = std::scoped_lock{gatePtr->mutex};
        previousAvailable = gatePtr->snapshot.available;
        gatePtr->snapshot = nextAdmission;
      }

      if (!hasSnapshot || previousAvailable != nextAdmission.available)
      {
        withNativePool(^{
          for (std::size_t index = 0; index < nativeSession.commands.size(); ++index)
          {
            if (!hasSnapshot || previousAvailable[index] != nextAdmission.available[index])
            {
              auto* const command = nativeSession.commands[index].command;
              command.enabled = static_cast<BOOL>(nextAdmission.available[index]);
            }
          }
        });
      }
    }

    void handleSnapshot(rt::PlaybackSnapshot const& snapshot)
    {
      AO_EXPECTS(NSThread.isMainThread);

      if (retired)
      {
        return;
      }

      refreshCommandAvailability(snapshot);
      auto const& next = snapshot.transport;
      auto const clockChanged = !hasSnapshot || next.transport != currentTransport ||
                                next.positionRevision != positionRevision || next.duration != duration;
      auto const publicationChanged =
        clockChanged || next.nowPlaying != nowPlaying ||
        (next.transport == audio::Transport::Idle && next.hasDeferredResume != hasDeferredResume);
      hasDeferredResume = next.hasDeferredResume;

      if (!publicationChanged)
      {
        return;
      }

      if (clockChanged)
      {
        currentTransport = next.transport;
        positionRevision = next.positionRevision;
        duration = next.duration;
        // Metadata-only snapshots can carry an old elapsed sample, not a new clock anchor.
        clockElapsed = next.elapsed;
        clockReceivedAt = clock();
      }

      hasSnapshot = true;
      nowPlaying = next.nowPlaying;

      if (displayedCoverId != nowPlaying.coverArtId)
      {
        artworkRequest.reset();
        displayedCoverId = nowPlaying.coverArtId;
        artwork = nil;

        if (displayedCoverId != kInvalidResourceId)
        {
          auto const requestedId = displayedCoverId;
          artworkRequest = resourceBytes.request(requestedId,
                                                 [this, requestedId](rt::ResourceBytes bytes)
                                                 {
                                                   if (!retired && displayedCoverId == requestedId && !bytes.empty())
                                                   {
                                                     auto const encoded = bytes.view();
                                                     withNativePool(^{
                                                       auto* const data = [NSData dataWithBytes:encoded.data()
                                                                                         length:encoded.size()];
                                                       artwork = [[NSImage alloc] initWithData:data];
                                                     });
                                                     publishNowPlaying();
                                                   }
                                                 });

          if (!artworkRequest)
          {
            // A synchronous cache hit already published the updated snapshot.
            return;
          }
        }
      }

      publishNowPlaying();
    }

    void publishNowPlaying() const
    {
      AO_EXPECTS(NSThread.isMainThread);
      auto elapsed = std::max(clockElapsed, std::chrono::milliseconds{0});

      if (currentTransport == audio::Transport::Playing && nowPlaying.trackId != kInvalidTrackId)
      {
        elapsed += std::chrono::duration_cast<std::chrono::milliseconds>(clock() - clockReceivedAt);
      }

      if (duration > std::chrono::milliseconds{0})
      {
        elapsed = std::min(elapsed, duration);
      }

      withNativePool(^{ publishNativeNowPlaying(elapsed); });
    }

    void publishNativeNowPlaying(std::chrono::milliseconds const elapsed) const
    {
      AO_EXPECTS(NSThread.isMainThread);
      auto* const center = MPNowPlayingInfoCenter.defaultCenter;
      center.playbackState = playbackState(currentTransport);

      if (nowPlaying.trackId == kInvalidTrackId || (currentTransport == audio::Transport::Idle && !hasDeferredResume))
      {
        center.nowPlayingInfo = nil;
        return;
      }

      auto* const info = [NSMutableDictionary dictionary];
      info[MPMediaItemPropertyTitle] = nativeText(nowPlaying.title);
      info[MPMediaItemPropertyArtist] = nativeText(nowPlaying.artist);
      info[MPMediaItemPropertyAlbumTitle] = nativeText(nowPlaying.album);
      info[MPMediaItemPropertyPlaybackDuration] = [NSNumber numberWithDouble:nativeSeconds(duration)];
      info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = [NSNumber numberWithDouble:nativeSeconds(elapsed)];
      info[MPNowPlayingInfoPropertyPlaybackRate] = @(currentTransport == audio::Transport::Playing ? 1.0 : 0.0);

      if (artwork != nil && displayedCoverId == nowPlaying.coverArtId)
      {
        NSImage* const capturedArtwork = [artwork copy];
        info[MPMediaItemPropertyArtwork] =
          [[MPMediaItemArtwork alloc] initWithBoundsSize:capturedArtwork.size
                                          requestHandler:^NSImage*(CGSize) { return capturedArtwork; }];
      }

      center.nowPlayingInfo = info;
    }

    void retire() noexcept
    {
      AO_EXPECTS(NSThread.isMainThread);

      if (retired)
      {
        return;
      }

      retired = true;

      nativeSession.retire();
      availabilitySub.reset();
      snapshotSub.reset();
      artworkRequest.reset();
      displayedCoverId = kInvalidResourceId;
      artwork = nil;
    }

    MediaPlayerDiagnostics diagnostics() const noexcept
    {
      auto const lock = std::scoped_lock{gatePtr->mutex};
      return {
        .registeredCommandCount = gatePtr->registeredCommandCount,
        .admittedCommandCount = gatePtr->admittedCommandCount,
        .settledCommandCount = gatePtr->settledCommandCount,
        .handledCommandCount = gatePtr->handledCommandCount,
        .retired = gatePtr->retired,
      };
    }

    rt::PlaybackService& playback;
    uimodel::PlaybackActions& actions;
    rt::PlaybackCommands& commands;
    rt::ResourceByteMemoryCache& resourceBytes;
    Clock clock;
    std::shared_ptr<AdmissionGate> gatePtr;
    NativeSession nativeSession;
    async::Subscription snapshotSub;
    async::Subscription availabilitySub;
    rt::ResourceByteMemoryCache::Request artworkRequest;
    audio::Transport currentTransport = audio::Transport::Idle;
    rt::PlaybackPositionRevision positionRevision{};
    std::chrono::milliseconds duration{0};
    rt::NowPlayingInfo nowPlaying{};
    bool hasDeferredResume = false;
    bool hasSnapshot = false;
    std::chrono::steady_clock::time_point clockReceivedAt{};
    std::chrono::milliseconds clockElapsed{0};
    ResourceId displayedCoverId = kInvalidResourceId;
    NSImage* artwork = nil;
    bool retired = false;
  };

  MediaPlayerAdapter::MediaPlayerAdapter(rt::PlaybackService& playback,
                                         uimodel::PlaybackActions& actions,
                                         rt::ResourceByteMemoryCache& resourceBytes,
                                         Clock clock)
    : _implPtr{std::make_unique<Impl>(playback, actions, resourceBytes, nullptr, std::move(clock))}
  {
  }

  MediaPlayerAdapter::MediaPlayerAdapter(rt::PlaybackService& playback,
                                         uimodel::PlaybackActions& actions,
                                         rt::ResourceByteMemoryCache& resourceBytes,
                                         async::Executor& ownerExecutor,
                                         Clock clock)
    : _implPtr{std::make_unique<Impl>(playback, actions, resourceBytes, &ownerExecutor, std::move(clock))}
  {
  }

  MediaPlayerAdapter::~MediaPlayerAdapter() = default;

  MediaRemoteCommandHandler MediaPlayerAdapter::remoteCommandHandler() const
  {
    return Impl::makeRemoteCommandHandler(_implPtr->gatePtr);
  }

  bool MediaPlayerAdapter::isCommandAvailable(MediaRemoteCommand const command) const noexcept
  {
    auto const lock = std::scoped_lock{_implPtr->gatePtr->mutex};
    auto const index = commandIndex(command);
    return index < kCommandCount && !_implPtr->gatePtr->retired && _implPtr->gatePtr->snapshot.available[index];
  }

  MediaPlayerDiagnostics MediaPlayerAdapter::diagnostics() const noexcept
  {
    return _implPtr->diagnostics();
  }

  bool MediaPlayerAdapter::isPerforming() const noexcept
  {
    auto const lock = std::scoped_lock{_implPtr->gatePtr->mutex};
    return _implPtr->gatePtr->activeDeliveryCount > 0;
  }

  void MediaPlayerAdapter::retire() noexcept
  {
    _implPtr->retire();
  }
} // namespace ao::systemmedia
