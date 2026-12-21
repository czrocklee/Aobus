// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/async/QueuedExecutorBase.h>

#include <ftxui/component/screen_interactive.hpp>

namespace ao::tui
{
  class MainLoopWait;

  class Executor final : public async::QueuedExecutorBase
  {
  public:
    /// Borrows `screen` and `mainLoopWait` until destruction; each wake ends
    /// the main-loop wait so queued work runs on the next terminal turn.
    Executor(ftxui::ScreenInteractive& screen, MainLoopWait& mainLoopWait);
    ~Executor() override = default;

    Executor(Executor const&) = delete;
    Executor& operator=(Executor const&) = delete;
    Executor(Executor&&) = delete;
    Executor& operator=(Executor&&) = delete;

    void drainPendingTasks();

  private:
    void wake() noexcept override;

    ftxui::ScreenInteractive& _screen;
    MainLoopWait& _mainLoopWait;
  };
} // namespace ao::tui
