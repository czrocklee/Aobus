// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <chrono>
#include <functional>
#include <thread>

namespace ao::tui
{
  class PeriodicRefresh final
  {
  public:
    using Clock = std::chrono::steady_clock;
    using ReadTime = std::function<Clock::time_point()>;

    /// Calls tick and readTime on its worker; destruction stops and joins that worker.
    PeriodicRefresh(std::chrono::milliseconds interval, std::function<void()> tick, ReadTime readTime = Clock::now);
    PeriodicRefresh(PeriodicRefresh const&) = delete;
    PeriodicRefresh& operator=(PeriodicRefresh const&) = delete;
    PeriodicRefresh(PeriodicRefresh&&) = delete;
    PeriodicRefresh& operator=(PeriodicRefresh&&) = delete;
    ~PeriodicRefresh() = default;

  private:
    std::jthread _thread;
  };
} // namespace ao::tui
