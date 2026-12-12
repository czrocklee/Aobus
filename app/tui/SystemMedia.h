// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <functional>
#include <memory>

namespace ao::async
{
  class Executor;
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

namespace ao::tui
{
  class MainLoopWait;

  /// The native system-media session (MPRIS, SMTC or Now Playing) of a running
  /// TUI. The build selects the backend; a build without one never starts a
  /// session. Created, retired and destroyed on the TUI main thread.
  class SystemMedia
  {
  public:
    /// Borrowed for the session's lifetime. `executor` is the TUI main-thread
    /// executor and `runtime` the async runtime whose callbacks it runs.
    struct Services final
    {
      async::Executor& executor;
      async::Runtime& runtime;
      rt::PlaybackService& playback;
      uimodel::PlaybackActions& actions;
      rt::ResourceByteMemoryCache& resourceBytes;
      std::function<void()> requestGracefulExit;
    };

    SystemMedia() = default;
    virtual ~SystemMedia() = default;

    SystemMedia(SystemMedia const&) = delete;
    SystemMedia& operator=(SystemMedia const&) = delete;
    SystemMedia(SystemMedia&&) = delete;
    SystemMedia& operator=(SystemMedia&&) = delete;

    /// Withdraws the published session and stops native commands from reaching
    /// the borrowed services. Destruction may then join native threads.
    virtual void retire() = 0;
  };

  /// Returns `waitPtr`, wrapped when the backend services native work on the
  /// main thread between turns.
  std::unique_ptr<MainLoopWait> createSystemMediaMainLoopWait(std::unique_ptr<MainLoopWait> waitPtr);

  /// Starts the build's backend. Returns null when the build has none or the
  /// platform refused the session; a refusal is logged.
  std::unique_ptr<SystemMedia> startSystemMedia(SystemMedia::Services const& services);
} // namespace ao::tui
