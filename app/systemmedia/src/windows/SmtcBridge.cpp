// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/systemmedia/windows/SmtcBridge.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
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
#include <ao/windows/MemoryStreamStorage.h>

#include <roapi.h>
#include <shcore.h>
#include <systemmediatransportcontrolsinterop.h>
#include <windows.media.h>
#include <windows.storage.streams.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/wrappers/corewrappers.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace ao::systemmedia
{
  namespace
  {
    namespace native = ABI::Windows::Media;
    namespace streams = ABI::Windows::Storage::Streams;
    using Microsoft::WRL::Callback;
    using Microsoft::WRL::ComPtr;
    using Microsoft::WRL::Wrappers::HString;
    using Microsoft::WRL::Wrappers::HStringReference;
    using ButtonHandler =
      ABI::Windows::Foundation::ITypedEventHandler<native::SystemMediaTransportControls*,
                                                   native::SystemMediaTransportControlsButtonPressedEventArgs*>;
    using AgileButtonHandler = Microsoft::WRL::
      Implements<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, ButtonHandler, Microsoft::WRL::FtmBase>;

    static_assert(static_cast<std::int32_t>(SmtcButton::Play) == native::SystemMediaTransportControlsButton_Play);
    static_assert(static_cast<std::int32_t>(SmtcButton::Pause) == native::SystemMediaTransportControlsButton_Pause);
    static_assert(static_cast<std::int32_t>(SmtcButton::Stop) == native::SystemMediaTransportControlsButton_Stop);
    static_assert(static_cast<std::int32_t>(SmtcButton::Next) == native::SystemMediaTransportControlsButton_Next);
    static_assert(static_cast<std::int32_t>(SmtcButton::Previous) ==
                  native::SystemMediaTransportControlsButton_Previous);

    native::MediaPlaybackStatus playbackStatus(audio::Transport const transport) noexcept
    {
      switch (transport)
      {
        case audio::Transport::Playing:
        case audio::Transport::Opening:
        case audio::Transport::Buffering:
        case audio::Transport::Seeking: return native::MediaPlaybackStatus_Playing;
        case audio::Transport::Paused: return native::MediaPlaybackStatus_Paused;
        case audio::Transport::Stopping:
        case audio::Transport::Idle: return native::MediaPlaybackStatus_Stopped;
        case audio::Transport::Error: return native::MediaPlaybackStatus_Closed;
      }

      return native::MediaPlaybackStatus_Closed;
    }

    void reportNativeFailure(HRESULT const code, std::string_view const operation)
    {
      if (FAILED(code))
      {
        APP_LOG_WARN("Windows SMTC: {} failed (0x{:08X})", operation, static_cast<std::uint32_t>(code));
      }
    }

    template<typename... Operations>
    HRESULT callUntilFailure(Operations&&... operations)
    {
      HRESULT code = S_OK;
      std::ignore = (... && SUCCEEDED(code = std::forward<Operations>(operations)()));
      return code;
    }

    HRESULT encodeText(std::string_view const text, HString& encoded)
    {
      if (text.empty())
      {
        return S_OK;
      }

      if (text.size() > static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()))
      {
        return E_INVALIDARG;
      }

      auto const count =
        ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<std::int32_t>(text.size()), nullptr, 0);

      if (count == 0)
      {
        return ::HRESULT_FROM_WIN32(::GetLastError());
      }

      auto wide = std::wstring(static_cast<std::size_t>(count), L'\0');

      if (::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<std::int32_t>(text.size()), wide.data(), count) ==
          0)
      {
        return ::HRESULT_FROM_WIN32(::GetLastError());
      }

      return encoded.Set(wide.data(), static_cast<std::uint32_t>(wide.size()));
    }

    HRESULT publishMetadata(native::ISystemMediaTransportControlsDisplayUpdater& updater,
                            rt::NowPlayingInfo const& nowPlaying)
    {
      auto title = HString{};
      auto artist = HString{};
      auto album = HString{};
      auto properties = ComPtr<native::IMusicDisplayProperties>{};
      auto albumProperties = ComPtr<native::IMusicDisplayProperties2>{};
      return callUntilFailure([&] { return encodeText(nowPlaying.title, title); },
                              [&] { return encodeText(nowPlaying.artist, artist); },
                              [&] { return encodeText(nowPlaying.album, album); },
                              [&] { return updater.put_Type(native::MediaPlaybackType_Music); },
                              [&] { return updater.get_MusicProperties(properties.GetAddressOf()); },
                              [&] { return properties->put_Title(title.Get()); },
                              [&] { return properties->put_Artist(artist.Get()); },
                              [&] { return properties.As(&albumProperties); },
                              [&] { return albumProperties->put_AlbumTitle(album.Get()); });
    }

    HRESULT publishArtwork(native::ISystemMediaTransportControlsDisplayUpdater& updater,
                           windows::PreparedMemoryStream prepared)
    {
      auto stream = ComPtr<IStream>{};
      auto randomAccess = ComPtr<streams::IRandomAccessStream>{};
      auto factory = ComPtr<streams::IRandomAccessStreamReferenceStatics>{};
      auto reference = ComPtr<streams::IRandomAccessStreamReference>{};
      return callUntilFailure([&] { return windows::makeMemoryStream(std::move(prepared), stream.GetAddressOf()); },
                              [&]
                              {
                                return ::CreateRandomAccessStreamOverStream(
                                  stream.Get(), BSOS_DEFAULT, IID_PPV_ARGS(randomAccess.GetAddressOf()));
                              },
                              [&]
                              {
                                return ::RoGetActivationFactory(
                                  HStringReference{L"Windows.Storage.Streams.RandomAccessStreamReference"}.Get(),
                                  IID_PPV_ARGS(factory.GetAddressOf()));
                              },
                              [&] { return factory->CreateFromStream(randomAccess.Get(), reference.GetAddressOf()); },
                              [&] { return updater.put_Thumbnail(reference.Get()); },
                              [&] { return updater.Update(); });
    }
  } // namespace

  void dispatchSmtcButton(SmtcButton const button, uimodel::PlaybackActions& actions)
  {
    using Command = uimodel::PlaybackCommand;

    switch (button)
    {
      case SmtcButton::Play: actions.tryExecute(Command::Play); break;
      case SmtcButton::Pause: actions.tryExecute(Command::Pause); break;
      case SmtcButton::Stop: actions.tryExecute(Command::Stop); break;
      case SmtcButton::Next: actions.tryExecute(Command::Next); break;
      case SmtcButton::Previous: actions.tryExecute(Command::Previous); break;
    }
  }

  struct SmtcBridge::Impl final
  {
    struct Admission final
    {
      std::mutex mutex;
      Impl* owner = nullptr;
    };

    Impl(uimodel::PlaybackActions& actionsValue,
         rt::ResourceByteMemoryCache& resourceBytesValue,
         async::Runtime& runtimeValue)
      : actions{actionsValue}, resourceBytes{resourceBytesValue}, runtime{runtimeValue}
    {
      AO_EXPECTS(runtime.callbackExecutor().isCurrent());
    }

    ~Impl() { retire(); }

    Impl(Impl const&) = delete;
    Impl& operator=(Impl const&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    HRESULT attach(HWND window, rt::PlaybackService& playback)
    {
      auto interop = ComPtr<ISystemMediaTransportControlsInterop>{};
      auto const attachCode = callUntilFailure(
        [&]
        {
          return ::RoGetActivationFactory(HStringReference{L"Windows.Media.SystemMediaTransportControls"}.Get(),
                                          IID_PPV_ARGS(interop.GetAddressOf()));
        },
        [&] { return interop->GetForWindow(window, IID_PPV_ARGS(controls.GetAddressOf())); },
        [&] { return controls->put_IsEnabled(static_cast<::boolean>(false)); },
        [&] { return controls->get_DisplayUpdater(updater.GetAddressOf()); });

      if (FAILED(attachCode))
      {
        return attachCode;
      }

      auto const statePtr = admissionPtr;
      {
        auto const lock = std::scoped_lock{statePtr->mutex};
        statePtr->owner = this;
      }
      auto const handler = Callback<AgileButtonHandler>(
        [statePtr](native::ISystemMediaTransportControls*,
                   native::ISystemMediaTransportControlsButtonPressedEventArgs* args) noexcept -> HRESULT
        {
          auto button = native::SystemMediaTransportControlsButton{};

          if (auto const buttonCode = args->get_Button(&button); FAILED(buttonCode))
          {
            return buttonCode;
          }

          try
          {
            // Hold the borrow through defer; retirement clears it before the executor can be destroyed.
            auto const lock = std::scoped_lock{statePtr->mutex};

            if (auto* const owner = statePtr->owner; owner != nullptr)
            {
              owner->runtime.callbackExecutor().defer(
                [statePtr, button]
                {
                  if (auto* const current = admittedOwner(*statePtr); current != nullptr)
                  {
                    dispatchSmtcButton(static_cast<SmtcButton>(button), current->actions);
                  }
                });
            }
          }
          catch (...)
          {
            AO_AUDITED_CATCH(PlatformFallback);
            return E_FAIL;
          }

          return S_OK;
        });

      if (handler.Get() == nullptr)
      {
        return E_OUTOFMEMORY;
      }

      auto token = EventRegistrationToken{};

      if (auto const code = controls->add_ButtonPressed(handler.Get(), &token); FAILED(code))
      {
        return code;
      }

      optButtonToken = token;

      availabilitySub = actions.onAvailabilityChanged([this] { updateAvailability(); });
      updateAvailability();
      snapshotSub =
        playback.events().onSnapshot([this](rt::PlaybackSnapshot const& snapshot) { handleSnapshot(snapshot); });
      handleSnapshot(playback.snapshot());
      return controls->put_IsEnabled(static_cast<::boolean>(true));
    }

    static Impl* admittedOwner(Admission& admission)
    {
      auto const lock = std::scoped_lock{admission.mutex};
      return admission.owner;
    }

    void retire() noexcept
    {
      AO_EXPECTS(runtime.callbackExecutor().isCurrent());
      {
        auto const lock = std::scoped_lock{admissionPtr->mutex};
        admissionPtr->owner = nullptr;
      }
      availabilitySub.reset();
      snapshotSub.reset();
      artworkRequest.reset();
      artworkTask.reset();

      if (optButtonToken)
      {
        reportNativeFailure(controls->remove_ButtonPressed(*optButtonToken), "removing the button handler");
        optButtonToken.reset();
      }

      if (controls.Get() != nullptr)
      {
        reportNativeFailure(controls->put_IsEnabled(static_cast<::boolean>(false)), "disabling the session");
      }

      if (updater.Get() != nullptr)
      {
        reportNativeFailure(updater->ClearAll(), "clearing Now Playing");
        reportNativeFailure(updater->Update(), "publishing cleared Now Playing");
      }

      updater.Reset();
      controls.Reset();
    }

    void updateAvailability() const
    {
      using Command = uimodel::PlaybackCommand;
      // Active playback still advertises Play even though it is idempotent.
      reportNativeFailure(controls->put_IsPlayEnabled(static_cast<::boolean>(actions.isCapable(Command::Play))),
                          "setting Play availability");
      reportNativeFailure(controls->put_IsPauseEnabled(static_cast<::boolean>(actions.isCapable(Command::Pause))),
                          "setting Pause availability");
      reportNativeFailure(controls->put_IsStopEnabled(static_cast<::boolean>(actions.isEnabled(Command::Stop))),
                          "setting Stop availability");
      reportNativeFailure(controls->put_IsNextEnabled(static_cast<::boolean>(actions.isEnabled(Command::Next))),
                          "setting Next availability");
      reportNativeFailure(controls->put_IsPreviousEnabled(static_cast<::boolean>(actions.isEnabled(Command::Previous))),
                          "setting Previous availability");
    }

    void handleSnapshot(rt::PlaybackSnapshot const& snapshot)
    {
      auto const& transport = snapshot.transport;
      auto const& nowPlaying = transport.nowPlaying;
      reportNativeFailure(controls->put_PlaybackStatus(playbackStatus(transport.transport)), "setting playback status");
      reportNativeFailure(publishMetadata(*updater.Get(), nowPlaying), "setting Now Playing metadata");

      if (artworkId != nowPlaying.coverArtId)
      {
        artworkId = nowPlaying.coverArtId;
        artworkRequest.reset();
        artworkTask.reset();
        artworkSyncPending = true;
      }

      HRESULT clearStatus = S_OK;

      if (artworkSyncPending)
      {
        clearStatus = updater->put_Thumbnail(nullptr);
        reportNativeFailure(clearStatus, "clearing artwork");
      }

      auto const publishStatus = updater->Update();
      reportNativeFailure(publishStatus, "publishing Now Playing");

      // A cover stays pending until the previous thumbnail is cleared and
      // published, so later snapshots retry the clear and the request even
      // after switching back to a cover whose request was cancelled.
      if (!artworkSyncPending || FAILED(clearStatus) || FAILED(publishStatus))
      {
        return;
      }

      artworkSyncPending = false;

      if (artworkId != kInvalidResourceId)
      {
        auto const id = artworkId;
        artworkRequest = resourceBytes.request(
          id,
          [this, id](rt::ResourceBytes bytes)
          {
            if (artworkId == id && !bytes.empty())
            {
              artworkTask = runtime.spawnCancellable(
                [statePtr = admissionPtr, runtimeBorrow = &runtime, id, bytes = std::move(bytes)](
                  std::stop_token stopToken) mutable
                { return prepareArtworkAsync(std::move(statePtr), runtimeBorrow, id, std::move(bytes), stopToken); },
                "Windows SMTC cover-art stream preparation");
            }
          });
      }
    }

    static async::Task<void> prepareArtworkAsync(std::shared_ptr<Admission> statePtr,
                                                 async::Runtime* const runtime,
                                                 ResourceId const id,
                                                 rt::ResourceBytes bytes,
                                                 std::stop_token const stopToken)
    {
      co_await runtime->resumeOnWorkerAsync(stopToken);
      auto prepared = windows::PreparedMemoryStream{};
      auto const code = windows::prepareMemoryStream(bytes.view(), prepared);
      co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

      if (auto const* const owner = admittedOwner(*statePtr); owner != nullptr && owner->artworkId == id)
      {
        if (FAILED(code))
        {
          reportNativeFailure(code, "preparing artwork");
        }
        else if (prepared)
        {
          reportNativeFailure(publishArtwork(*owner->updater.Get(), std::move(prepared)), "publishing artwork");
        }
      }
    }

    uimodel::PlaybackActions& actions;
    rt::ResourceByteMemoryCache& resourceBytes;
    async::Runtime& runtime;
    std::shared_ptr<Admission> admissionPtr = std::make_shared<Admission>();
    ComPtr<native::ISystemMediaTransportControls> controls;
    ComPtr<native::ISystemMediaTransportControlsDisplayUpdater> updater;
    std::optional<EventRegistrationToken> optButtonToken;
    async::Subscription availabilitySub;
    async::Subscription snapshotSub;
    rt::ResourceByteMemoryCache::Request artworkRequest;
    async::TaskHandle artworkTask;
    ResourceId artworkId = kInvalidResourceId;
    bool artworkSyncPending = false;
  };

  Result<std::unique_ptr<SmtcBridge>> SmtcBridge::create(HWND window,
                                                         rt::PlaybackService& playback,
                                                         uimodel::PlaybackActions& actions,
                                                         rt::ResourceByteMemoryCache& resourceBytes,
                                                         async::Runtime& runtime)
  {
    auto implPtr = std::make_unique<Impl>(actions, resourceBytes, runtime);

    if (auto const code = implPtr->attach(window, playback); FAILED(code))
    {
      return makeError(Error::Code::InitFailed,
                       std::format("Windows SMTC registration failed (0x{:08X})", static_cast<std::uint32_t>(code)));
    }

    return std::unique_ptr<SmtcBridge>{new SmtcBridge{std::move(implPtr)}};
  }

  SmtcBridge::SmtcBridge(std::unique_ptr<Impl> implPtr)
    : _implPtr{std::move(implPtr)}
  {
  }

  SmtcBridge::~SmtcBridge() = default;
} // namespace ao::systemmedia
