// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/playback/command/PlaybackActions.h>

#include <ao/CoreIds.h>
#include <ao/async/Subscription.h>
#include <ao/audio/Transport.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <memory>
#include <utility>

namespace ao::uimodel
{
  namespace
  {
    enum class PlayIntent : std::uint8_t
    {
      None,
      Resume,
      StartSelection,
    };

    PlayIntent playIntent(rt::PlaybackTransportSnapshot const& transport) noexcept
    {
      // A pending route blocks both resume and a new start. Never substitute a browsed track for a held one.
      if (transport.output.optPendingOutputSelection)
      {
        return PlayIntent::None;
      }

      if (transport.transport == audio::Transport::Paused)
      {
        return PlayIntent::Resume;
      }

      if (!transport.ready)
      {
        return PlayIntent::None;
      }

      if (transport.transport == audio::Transport::Idle)
      {
        return transport.hasDeferredResume ? PlayIntent::Resume : PlayIntent::StartSelection;
      }

      return transport.transport == audio::Transport::Error ? PlayIntent::StartSelection : PlayIntent::None;
    }

    bool isActivePlayback(audio::Transport const transport) noexcept
    {
      return transport == audio::Transport::Opening || transport == audio::Transport::Buffering ||
             transport == audio::Transport::Playing || transport == audio::Transport::Seeking;
    }

    bool canStop(rt::PlaybackTransportSnapshot const& transport) noexcept
    {
      return isActivePlayback(transport.transport) || transport.transport == audio::Transport::Paused ||
             transport.transport == audio::Transport::Error;
    }

    constexpr std::size_t commandIndex(PlaybackCommand const command) noexcept
    {
      return static_cast<std::size_t>(command);
    }

    static_assert(commandIndex(PlaybackCommand::CycleRepeat) < 8);

    rt::RepeatMode nextRepeatMode(rt::RepeatMode mode) noexcept
    {
      switch (mode)
      {
        case rt::RepeatMode::Off: return rt::RepeatMode::All;
        case rt::RepeatMode::All: return rt::RepeatMode::One;
        case rt::RepeatMode::One: return rt::RepeatMode::Off;
      }

      return rt::RepeatMode::Off;
    }
  } // namespace

  struct PlaybackActions::FocusedSelection final
  {
    FocusedSelection(PlaybackActions& ownerValue, rt::WorkspaceService& workspaceValue, rt::ViewService& viewsValue)
      : owner{ownerValue}, workspace{workspaceValue}, views{viewsValue}
    {
      workspaceSub = workspace.onChanged([this](auto const&) { bindProjection(); });
      projectionSub = views.onProjectionChanged(
        [this](auto const& change)
        {
          if (change.viewId == workspace.snapshot().activeViewId)
          {
            bindProjection();
          }
        });
      selectionSub = views.onSelectionChanged(
        [this](auto const& change)
        {
          if (change.viewId == workspace.snapshot().activeViewId)
          {
            refresh();
          }
        });
    }

    bool hasVisibleSelection() const
    {
      return views.firstVisibleSelectedTrack(workspace.snapshot().activeViewId) != kInvalidTrackId;
    }

    void refresh() { owner.setSelectionAvailable(hasVisibleSelection()); }

    void bindProjection()
    {
      auto projectionRes = views.findTrackListProjection(workspace.snapshot().activeViewId);
      auto currentPtr = projectionRes ? std::move(*projectionRes) : nullptr;

      if (currentPtr != projectionPtr)
      {
        deltaSub.reset();
        projectionPtr = std::move(currentPtr);

        if (projectionPtr)
        {
          // subscribe delivers its initial reset synchronously. Publish that
          // state below, only after installing the subscription: an observer
          // can navigate (and thus replace this binding) from refresh().
          deltaSub = projectionPtr->subscribe(
            [this](auto const&)
            {
              if (deltaSub)
              {
                refresh();
              }
            });
        }
      }

      refresh();
    }

    PlaybackActions& owner;
    rt::WorkspaceService& workspace;
    rt::ViewService& views;
    std::shared_ptr<rt::TrackListProjection const> projectionPtr;
    async::Subscription workspaceSub;
    async::Subscription projectionSub;
    async::Subscription selectionSub;
    async::Subscription deltaSub;
  };

  PlaybackActions::NotificationInputs::NotificationInputs(rt::PlaybackSnapshot const& snapshot) noexcept
    : transport{snapshot.transport.transport}
    , ready{snapshot.transport.ready}
    , nowPlayingTrackId{snapshot.transport.nowPlaying.trackId}
    , hasDeferredResume{snapshot.transport.hasDeferredResume}
    , hasPendingOutputSelection{snapshot.transport.output.optPendingOutputSelection.has_value()}
    , currentTrackId{snapshot.succession.currentTrackId}
    , sourceState{snapshot.succession.sourceState}
    , hasNext{snapshot.succession.hasNext}
    , hasPrevious{snapshot.succession.hasPrevious}
    , shuffle{snapshot.succession.shuffle}
    , repeat{snapshot.succession.repeat}
  {
  }

  PlaybackActions::PlaybackActions(rt::PlaybackService& playback, std::function<bool()> playSelection)
    : _playback{playback}
    , _commands{playback.commands()}
    , _playSelection{std::move(playSelection)}
    , _lastNotificationInputs{playback.snapshot()}
  {
    _snapshotSub =
      _playback.events().onSnapshot([this](rt::PlaybackSnapshot const& snapshot) { handleSnapshot(snapshot); });
  }

  PlaybackActions::~PlaybackActions() = default;

  void PlaybackActions::bindFocusedSelection(rt::WorkspaceService& workspace, rt::ViewService& views)
  {
    _focusedSelectionPtr = std::make_unique<FocusedSelection>(*this, workspace, views);
    _focusedSelectionPtr->bindProjection();
  }

  void PlaybackActions::setSelectionAvailable(bool const available)
  {
    if (std::exchange(_selectionAvailable, available) != available)
    {
      _commandAvailabilityChangedSignals[commandIndex(PlaybackCommand::Play)].emit();
      _commandAvailabilityChangedSignals[commandIndex(PlaybackCommand::PlayPause)].emit();
      _availabilityChangedSignal.emit();
    }
  }

  bool PlaybackActions::tryExecute(PlaybackCommand command)
  {
    if (!isEnabled(command))
    {
      return false;
    }

    auto const& snapshot = _playback.snapshot();
    auto const& transport = snapshot.transport;

    switch (auto const& succession = snapshot.succession; command)
    {
      case PlaybackCommand::Play:
      case PlaybackCommand::PlayPause:
        if (command == PlaybackCommand::PlayPause && isActivePlayback(transport.transport))
        {
          _commands.pause();
        }
        else if (playIntent(transport) == PlayIntent::Resume)
        {
          _commands.resume();
        }
        else
        {
          return _playSelection && _playSelection();
        }

        break;

      case PlaybackCommand::Pause: _commands.pause(); break;

      case PlaybackCommand::Stop: _commands.stop(); break;

      case PlaybackCommand::Next: _commands.next(); break;

      case PlaybackCommand::Previous: _commands.previous(); break;

      case PlaybackCommand::ToggleShuffle:
        _commands.setShuffleMode(succession.shuffle == rt::ShuffleMode::Off ? rt::ShuffleMode::On
                                                                            : rt::ShuffleMode::Off);
        break;

      case PlaybackCommand::CycleRepeat: _commands.setRepeatMode(nextRepeatMode(succession.repeat)); break;
    }

    return true;
  }

  bool PlaybackActions::isEnabled(PlaybackCommand command) const
  {
    auto const& snapshot = _playback.snapshot();
    auto const& transport = snapshot.transport;
    auto const playEnabled = [&]
    {
      if (auto const intent = playIntent(transport); intent != PlayIntent::StartSelection)
      {
        return intent == PlayIntent::Resume;
      }

      // A command can arrive before our focus or projection subscriber refreshes the presentation.
      return _focusedSelectionPtr ? _focusedSelectionPtr->hasVisibleSelection() : _selectionAvailable;
    };

    switch (auto const& succession = snapshot.succession; command)
    {
      case PlaybackCommand::Play: return playEnabled();
      case PlaybackCommand::Pause: return isActivePlayback(transport.transport);
      case PlaybackCommand::PlayPause: return isActivePlayback(transport.transport) || playEnabled();
      case PlaybackCommand::Stop: return canStop(transport);
      case PlaybackCommand::Next: return transport.ready && succession.hasNext;
      case PlaybackCommand::Previous: return transport.ready && succession.hasPrevious;
      case PlaybackCommand::ToggleShuffle:
      case PlaybackCommand::CycleRepeat: return transport.ready;
    }

    return false;
  }

  bool PlaybackActions::isCapable(PlaybackCommand command) const
  {
    switch (auto const& transport = _playback.snapshot().transport; command)
    {
      case PlaybackCommand::Play:
        // A repeated Play is already satisfied while playback is active.
        return isActivePlayback(transport.transport) || isEnabled(command);
      case PlaybackCommand::Pause: return transport.nowPlaying.trackId != kInvalidTrackId;
      case PlaybackCommand::PlayPause:
        return isActivePlayback(transport.transport) || playIntent(transport) != PlayIntent::None;
      case PlaybackCommand::Next:
      case PlaybackCommand::Previous:
      case PlaybackCommand::Stop:
      case PlaybackCommand::ToggleShuffle:
      case PlaybackCommand::CycleRepeat: return isEnabled(command);
    }

    return false;
  }

  async::Subscription PlaybackActions::onAvailabilityChanged(compat::MoveOnlyFunction<void()> handler)
  {
    return _availabilityChangedSignal.connect(std::move(handler));
  }

  async::Subscription PlaybackActions::onAvailabilityChanged(PlaybackCommand const command,
                                                             compat::MoveOnlyFunction<void()> handler)
  {
    return _commandAvailabilityChangedSignals[commandIndex(command)].connect(std::move(handler));
  }

  void PlaybackActions::handleSnapshot(rt::PlaybackSnapshot const& snapshot)
  {
    auto const after = NotificationInputs{snapshot};
    auto const before = std::exchange(_lastNotificationInputs, after);

    auto changed = std::array<bool, kCommandCount>{};
    auto const mark = [&changed](std::initializer_list<PlaybackCommand> const commands)
    {
      for (auto const command : commands)
      {
        changed[commandIndex(command)] = true;
      }
    };

    // Notify each command whose availability or presented state may have changed.
    if (after.transport != before.transport)
    {
      mark({PlaybackCommand::Play, PlaybackCommand::Pause, PlaybackCommand::PlayPause, PlaybackCommand::Stop});
    }

    if (after.ready != before.ready)
    {
      mark({PlaybackCommand::Play,
            PlaybackCommand::Pause,
            PlaybackCommand::PlayPause,
            PlaybackCommand::Next,
            PlaybackCommand::Previous,
            PlaybackCommand::ToggleShuffle,
            PlaybackCommand::CycleRepeat});
    }

    if (after.nowPlayingTrackId != before.nowPlayingTrackId)
    {
      mark({PlaybackCommand::Play,
            PlaybackCommand::Pause,
            PlaybackCommand::PlayPause,
            PlaybackCommand::Stop,
            PlaybackCommand::Next,
            PlaybackCommand::Previous});
    }

    if (after.hasDeferredResume != before.hasDeferredResume ||
        after.hasPendingOutputSelection != before.hasPendingOutputSelection)
    {
      mark({PlaybackCommand::Play, PlaybackCommand::PlayPause});
    }

    if (after.hasNext != before.hasNext || after.hasPrevious != before.hasPrevious ||
        after.currentTrackId != before.currentTrackId || after.sourceState != before.sourceState)
    {
      mark({PlaybackCommand::Next, PlaybackCommand::Previous});
    }

    if (after.shuffle != before.shuffle)
    {
      mark({PlaybackCommand::ToggleShuffle});
    }

    if (after.repeat != before.repeat)
    {
      mark({PlaybackCommand::CycleRepeat});
    }

    bool anyChanged = false;

    for (std::size_t index = 0; index < kCommandCount; ++index)
    {
      if (changed[index])
      {
        anyChanged = true;
        _commandAvailabilityChangedSignals[index].emit();
      }
    }

    if (anyChanged)
    {
      _availabilityChangedSignal.emit();
    }
  }
} // namespace ao::uimodel
