// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/app/PeriodicRefresh.h"

#include <ao/Contract.h>
#include <ao/utility/ThreadName.h>

#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <mutex>
#include <stop_token>
#include <tuple>
#include <utility>

namespace ao::tui
{
  namespace
  {
    void runPeriodicRefresh(std::stop_token const& stopToken,
                            std::chrono::milliseconds const interval,
                            std::function<void()> const& tick,
                            PeriodicRefresh::ReadTime const& readTime)
    {
      if (!tick)
      {
        return;
      }

      auto mutex = std::mutex{};
      auto wake = std::condition_variable_any{};
      auto const stopRequested = [&stopToken] { return stopToken.stop_requested(); };

      while (!stopRequested())
      {
        {
          auto lock = std::unique_lock{mutex};
          auto const deadline = readTime() + interval;
          std::ignore = wake.wait_until(lock, stopToken, deadline, stopRequested);
        }

        if (!stopRequested())
        {
          tick();
        }
      }
    }
  } // namespace

  PeriodicRefresh::PeriodicRefresh(std::chrono::milliseconds const interval,
                                   std::function<void()> tick,
                                   ReadTime readTime)
    : _thread{[interval, tick = std::move(tick), readTime = std::move(readTime)](std::stop_token const& stopToken)
              {
                setCurrentThreadName("ao-tui-refresh");

                try
                {
                  runPeriodicRefresh(stopToken, interval, tick, readTime);
                }
                catch (...)
                {
                  AO_FATAL_EXCEPTION(std::current_exception(), "TUI periodic-refresh thread");
                }
              }}
  {
  }
} // namespace ao::tui
