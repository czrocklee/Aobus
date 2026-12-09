// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "platform/SmtcBridge.h"

#include "platform/SmtcButton.h"
#include <ao/CoreIds.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/audio/Transport.h>
#include <ao/rt/Log.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/rt/resource/ResourceByteMemoryCache.h>
#include <ao/rt/resource/ResourceBytes.h>
#include <ao/uimodel/playback/command/PlaybackActions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/utility/ScopedRegistration.h>
#include <ao/winui/MemoryRandomAccessStream.h>
#include <ao/winui/WinUiErrorBoundary.h>

#include <systemmediatransportcontrolsinterop.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/base.h>

#include <memory>
#include <optional>
#include <stop_token>
#include <utility>

namespace ao::winui
{
  namespace
  {
    winrt::Windows::Media::MediaPlaybackStatus playbackStatus(audio::Transport const transport) noexcept
    {
      using Status = winrt::Windows::Media::MediaPlaybackStatus;

      switch (transport)
      {
        case audio::Transport::Playing:
        case audio::Transport::Opening:
        case audio::Transport::Buffering:
        case audio::Transport::Seeking: return Status::Playing;
        case audio::Transport::Paused: return Status::Paused;
        case audio::Transport::Stopping:
        case audio::Transport::Idle: return Status::Stopped;
        case audio::Transport::Error: return Status::Closed;
      }

      return Status::Closed;
    }

    std::optional<uimodel::PlaybackCommand> commandForButton(
      winrt::Windows::Media::SystemMediaTransportControlsButton const button)
    {
      using Button = winrt::Windows::Media::SystemMediaTransportControlsButton;

      switch (button)
      {
        case Button::Play: return uimodel::PlaybackCommand::Play;
        case Button::Pause: return uimodel::PlaybackCommand::Pause;
        case Button::Stop: return uimodel::PlaybackCommand::Stop;
        case Button::Next: return uimodel::PlaybackCommand::Next;
        case Button::Previous: return uimodel::PlaybackCommand::Previous;
        default: return std::nullopt;
      }
    }
  } // namespace

  void dispatchSmtcButton(winrt::Windows::Media::SystemMediaTransportControlsButton const button,
                          uimodel::PlaybackActions& actions)
  {
    if (auto const optCommand = commandForButton(button); optCommand)
    {
      actions.tryExecute(*optCommand);
    }
  }

  struct SmtcBridge::State final
  {
    winrt::Windows::Media::SystemMediaTransportControls controls{nullptr};
    uimodel::PlaybackActions* actions = nullptr;
    ResourceId displayedArtworkId{kInvalidResourceId};
    winrt::Windows::Media::SystemMediaTransportControls::ButtonPressed_revoker buttonRevoker{};
    bool active = false;
  };

  void SmtcBridge::retireNativeSession(State& state) noexcept
  {
    state.active = false;
    state.actions = nullptr;
    state.displayedArtworkId = kInvalidResourceId;
    state.buttonRevoker.revoke();

    if (!state.controls)
    {
      return;
    }

    // Unlike an in-window widget, the system transport overlay outlives this
    // window. Leaving it enabled with a stale thumbnail is visible to the user.
    runOptionalWinRt("clearing the SMTC thumbnail",
                     [&state]
                     {
                       auto const updater = state.controls.DisplayUpdater();
                       updater.Thumbnail(nullptr);
                       updater.Update();
                     });
    runOptionalWinRt("disabling SMTC controls", [&state] { state.controls.IsEnabled(false); });
  }

  SmtcBridge::SmtcBridge(HWND window,
                         winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher,
                         rt::PlaybackService& playback,
                         uimodel::PlaybackActions& actions,
                         rt::ResourceByteMemoryCache& resourceBytes,
                         async::Runtime& asyncRuntime)
    : _statePtr{std::make_shared<State>()}, _resourceBytes{resourceBytes}, _asyncRuntime{asyncRuntime}
  {
    _statePtr->actions = &actions;
    _statePtr->active = true;

    auto const interop = winrt::get_activation_factory<winrt::Windows::Media::SystemMediaTransportControls,
                                                       ::ISystemMediaTransportControlsInterop>();
    winrt::check_hresult(interop->GetForWindow(window,
                                               winrt::guid_of<winrt::Windows::Media::SystemMediaTransportControls>(),
                                               winrt::put_abi(_statePtr->controls)));

    // Arm native retirement before the first external mutation. If any later
    // WinRT call throws, constructed members still unwind even though this
    // class's destructor does not run for a failed constructor.
    _nativeSessionRetirement =
      utility::ScopedRegistration{[statePtr = _statePtr] { SmtcBridge::retireNativeSession(*statePtr); }};

    _statePtr->controls.IsEnabled(false);
    _statePtr->controls.IsPlayEnabled(false);
    _statePtr->controls.IsPauseEnabled(false);
    _statePtr->controls.IsStopEnabled(false);
    _statePtr->controls.IsNextEnabled(false);
    _statePtr->controls.IsPreviousEnabled(false);

    auto const weakStatePtr = std::weak_ptr<State>{_statePtr};
    _statePtr->buttonRevoker = _statePtr->controls.ButtonPressed(
      winrt::auto_revoke,
      [weakStatePtr, dispatcher = std::move(dispatcher)](
        winrt::Windows::Media::SystemMediaTransportControls const&,
        winrt::Windows::Media::SystemMediaTransportControlsButtonPressedEventArgs const& args)
      {
        // Only lock State on the owner thread so an in-flight press cannot
        // become the last owner of the window's controls during retirement.
        dispatcher.TryEnqueue(
          [weakStatePtr, button = args.Button()]
          {
            if (auto const statePtr = weakStatePtr.lock(); statePtr && statePtr->active && statePtr->actions != nullptr)
            {
              dispatchSmtcButton(button, *statePtr->actions);
            }
          });
      });

    // The actions signal also runs when only the focused selection changes.
    _availabilitySub = actions.onAvailabilityChanged(
      [weakStatePtr]
      {
        if (auto const statePtr = weakStatePtr.lock(); statePtr && statePtr->active)
        {
          updateCommandAvailability(*statePtr);
        }
      });
    updateCommandAvailability(*_statePtr);
    _snapshotSub =
      playback.events().onSnapshot([this](rt::PlaybackSnapshot const& snapshot) { handleSnapshot(snapshot); });
    handleSnapshot(playback.snapshot());
    _statePtr->controls.IsEnabled(true);
  }

  SmtcBridge::~SmtcBridge()
  {
    _statePtr->active = false;
    _statePtr->actions = nullptr;
    _statePtr->displayedArtworkId = kInvalidResourceId;
    _artworkRequest.reset();
    _artworkTask.reset();
    _availabilitySub.reset();
    _snapshotSub.reset();
    _nativeSessionRetirement.reset();
  }

  void SmtcBridge::updateCommandAvailability(State const& state)
  {
    runOptionalWinRt("updating SMTC command availability",
                     [&state]
                     {
                       auto const& actions = *state.actions;
                       // Active playback still advertises Play even though it is idempotent.
                       state.controls.IsPlayEnabled(actions.isCapable(uimodel::PlaybackCommand::Play));
                       state.controls.IsPauseEnabled(actions.isCapable(uimodel::PlaybackCommand::Pause));
                       state.controls.IsStopEnabled(actions.isEnabled(uimodel::PlaybackCommand::Stop));
                       state.controls.IsNextEnabled(actions.isEnabled(uimodel::PlaybackCommand::Next));
                       state.controls.IsPreviousEnabled(actions.isEnabled(uimodel::PlaybackCommand::Previous));
                     });
  }

  void SmtcBridge::handleSnapshot(rt::PlaybackSnapshot const& snapshot)
  {
    if (!_statePtr->active)
    {
      return;
    }

    runOptionalWinRt("updating the SMTC playback snapshot",
                     [this, &snapshot]
                     {
                       auto const& transport = snapshot.transport;
                       _statePtr->controls.PlaybackStatus(playbackStatus(transport.transport));
                       auto const updater = _statePtr->controls.DisplayUpdater();
                       updater.Type(winrt::Windows::Media::MediaPlaybackType::Music);
                       auto const music = updater.MusicProperties();
                       music.Title(winrt::to_hstring(transport.nowPlaying.title));
                       music.Artist(winrt::to_hstring(transport.nowPlaying.artist));
                       music.AlbumTitle(winrt::to_hstring(transport.nowPlaying.album));
                       updater.Update();

                       if (transport.nowPlaying.coverArtId == _statePtr->displayedArtworkId)
                       {
                         return;
                       }

                       updater.Thumbnail(nullptr);
                       updater.Update();
                       _statePtr->displayedArtworkId = transport.nowPlaying.coverArtId;

                       if (transport.nowPlaying.coverArtId == kInvalidResourceId)
                       {
                         _artworkRequest.reset();
                         _artworkTask.reset();
                       }
                       else
                       {
                         updateArtwork(transport.nowPlaying.coverArtId);
                       }
                     });
  }

  void SmtcBridge::updateArtwork(ResourceId const resourceId)
  {
    if (!_statePtr->active)
    {
      return;
    }

    _artworkRequest.reset();
    _artworkTask.reset();
    auto const statePtr = std::weak_ptr<State>{_statePtr};
    _artworkRequest = _resourceBytes.request(
      resourceId,
      [this, statePtr, resourceId](rt::ResourceBytes bytes)
      {
        if (auto const lockedStatePtr = statePtr.lock(); lockedStatePtr && lockedStatePtr->active &&
                                                         lockedStatePtr->displayedArtworkId == resourceId &&
                                                         !bytes.empty())
        {
          auto* const runtime = &_asyncRuntime;
          _artworkTask = runtime->spawnCancellable(
            [statePtr, runtime, resourceId, bytes = std::move(bytes)](std::stop_token const stopToken) mutable
            { return prepareAndWriteArtworkAsync(statePtr, runtime, resourceId, std::move(bytes), stopToken); },
            "Windows SMTC cover-art stream preparation");
        }
      });
  }

  async::Task<void> SmtcBridge::prepareAndWriteArtworkAsync(std::weak_ptr<State> statePtr,
                                                            async::Runtime* const runtime,
                                                            ResourceId const resourceId,
                                                            rt::ResourceBytes bytes,
                                                            std::stop_token const stopToken)
  {
    auto prepared = PreparedMemoryRandomAccessStream{};

    co_await runtime->resumeOnWorkerAsync(stopToken);
    prepared = prepareMemoryRandomAccessStream(bytes.view());

    co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

    if (auto const lockedStatePtr = statePtr.lock();
        lockedStatePtr && lockedStatePtr->active && lockedStatePtr->displayedArtworkId == resourceId)
    {
      writeArtworkStream(*lockedStatePtr, resourceId, std::move(prepared));
    }
  }

  void SmtcBridge::writeArtworkStream(State& state,
                                      ResourceId const resourceId,
                                      PreparedMemoryRandomAccessStream prepared)
  {
    if (!prepared)
    {
      return;
    }

    try
    {
      auto const stream = makeMemoryRandomAccessStream(std::move(prepared));

      if (!state.active || state.displayedArtworkId != resourceId)
      {
        return;
      }

      auto const updater = state.controls.DisplayUpdater();
      updater.Thumbnail(winrt::Windows::Storage::Streams::RandomAccessStreamReference::CreateFromStream(stream));
      updater.Update();
    }
    catch (winrt::hresult_error const& error)
    {
      APP_LOG_WARN("Windows SMTC cover-art stream failed: {}", winrt::to_string(error.message()));
    }
  }
} // namespace ao::winui
