// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

// Use the SDK entry point for HWND without leaking the macro that collides with XAML.
#pragma push_macro("GetCurrentTime")
#include <windows.h>
#pragma pop_macro("GetCurrentTime")

#include <memory>

namespace ao::async
{
  class Runtime;
}

namespace ao::rt
{
  class PlaybackService;
  class ResourceByteMemoryCache;
}

namespace ao::uimodel
{
  class PlaybackActions;
}

namespace ao::systemmedia
{
  class SmtcBridge;
}

namespace ao::winui
{
  /// Playback commands that survive shell rebuilds, and the window's optional system media controls.
  class MainWindowPlayback final
  {
  public:
    MainWindowPlayback();
    ~MainWindowPlayback();

    MainWindowPlayback(MainWindowPlayback const&) = delete;
    MainWindowPlayback& operator=(MainWindowPlayback const&) = delete;
    MainWindowPlayback(MainWindowPlayback&&) = delete;
    MainWindowPlayback& operator=(MainWindowPlayback&&) = delete;

    void bindCommands(uimodel::PlaybackActions& actions) noexcept;
    Result<> bindSystemMediaControls(HWND window,
                                     rt::PlaybackService& playback,
                                     uimodel::PlaybackActions& actions,
                                     rt::ResourceByteMemoryCache& resourceBytes,
                                     async::Runtime& asyncRuntime);
    void unbind() noexcept;
    void playPause();
    void stop();

  private:
    std::unique_ptr<systemmedia::SmtcBridge> _smtcPtr;
    // Session-owned; bound at frame activation and cleared before the session is released.
    uimodel::PlaybackActions* _actions = nullptr;
  };
} // namespace ao::winui
