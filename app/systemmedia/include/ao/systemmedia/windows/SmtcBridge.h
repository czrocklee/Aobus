// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#pragma push_macro("GetCurrentTime")
#include <windows.h>
#pragma pop_macro("GetCurrentTime")

#include <cstdint>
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
  // Values are the Windows SDK media transport button ABI.
  enum class SmtcButton : std::int32_t // NOLINT(performance-enum-size)
  {
    Play = 0,
    Pause = 1,
    Stop = 2,
    Next = 6,
    Previous = 7,
  };

  /// Runs the button's playback command through `actions` on the caller's
  /// thread. Buttons outside SmtcButton, such as FastForward, do nothing.
  void dispatchSmtcButton(SmtcButton button, uimodel::PlaybackActions& actions);

  class [[nodiscard]] SmtcBridge final
  {
  public:
    /// Must be created and destroyed on `runtime`'s callback executor, which
    /// runs every button command. `window`, the executor and the borrowed
    /// services must outlive the bridge.
    static Result<std::unique_ptr<SmtcBridge>> create(HWND window,
                                                      rt::PlaybackService& playback,
                                                      uimodel::PlaybackActions& actions,
                                                      rt::ResourceByteMemoryCache& resourceBytes,
                                                      async::Runtime& runtime);
    ~SmtcBridge();

    SmtcBridge(SmtcBridge const&) = delete;
    SmtcBridge& operator=(SmtcBridge const&) = delete;
    SmtcBridge(SmtcBridge&&) = delete;
    SmtcBridge& operator=(SmtcBridge&&) = delete;

  private:
    struct Impl;

    explicit SmtcBridge(std::unique_ptr<Impl> implPtr);

    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::systemmedia
