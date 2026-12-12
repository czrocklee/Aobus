// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <chrono>
#include <cstdint>
#include <memory>

namespace ao::tui
{
  /// Blocks the TUI main thread between nonblocking FTXUI turns. Construct,
  /// wait on, and destroy it on that thread. Every thread that may call
  /// wake() must be joined, or must stop calling it, before destruction.
  class MainLoopWait
  {
  public:
    using Clock = std::chrono::steady_clock;

    enum class Outcome : std::uint8_t
    {
      Turn,
      /// The thread's native message queue received a normal quit request.
      Quit,
    };

    MainLoopWait() = default;
    virtual ~MainLoopWait() = default;

    MainLoopWait(MainLoopWait const&) = delete;
    MainLoopWait& operator=(MainLoopWait const&) = delete;
    MainLoopWait(MainLoopWait&&) = delete;
    MainLoopWait& operator=(MainLoopWait&&) = delete;

    /// Ends the current wait, or the next one if none is in progress. Callable
    /// from any thread, but not from a signal handler.
    virtual void wake() noexcept = 0;

    /// Returns no earlier than `earliestTime`, then as soon as terminal input is
    /// readable or wake() has been called since the previous return, and
    /// otherwise at `deadline`. Native work owned by the calling thread may
    /// run inside the wait; a past deadline still services it.
    virtual Outcome waitUntil(Clock::time_point earliestTime, Clock::time_point deadline) = 0;
  };

  /// Waits on the terminal input FTXUI reads. When there is none, waits end
  /// only on wake() and deadlines.
  std::unique_ptr<MainLoopWait> createTerminalMainLoopWait();

  /// Creates a wait without terminal input; it ends only on wake() and deadlines.
  std::unique_ptr<MainLoopWait> createMainLoopWait();
} // namespace ao::tui
