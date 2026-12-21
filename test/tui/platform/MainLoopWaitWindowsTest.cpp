// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWaitWindows.h"

#include "test/tui/support/MainLoopWaitTestSupport.h"
#include "tui/platform/MainLoopWait.h"

#include <catch2/catch_test_macros.hpp>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdint>
#include <tuple>

namespace ao::tui::test
{
  namespace
  {
    // A manual-reset event that stands in for console input.
    class InputEvent final
    {
    public:
      InputEvent()
        : _event{::CreateEventW(nullptr, TRUE, FALSE, nullptr)}
      {
        REQUIRE(_event != nullptr);
      }

      ~InputEvent() { std::ignore = ::CloseHandle(_event); }

      InputEvent(InputEvent const&) = delete;
      InputEvent& operator=(InputEvent const&) = delete;
      InputEvent(InputEvent&&) = delete;
      InputEvent& operator=(InputEvent&&) = delete;

      HANDLE handle() const { return _event; }

      void signal() const { REQUIRE(::SetEvent(_event) != 0); }

      void reset() const { REQUIRE(::ResetEvent(_event) != 0); }

    private:
      HANDLE _event;
    };

    // More than one bounded servicing pass, so some messages are still queued
    // when the wait starts.
    constexpr std::int32_t kQueuedMessageCount = 100;

    void postAppMessages()
    {
      for (std::int32_t index = 0; index < kQueuedMessageCount; ++index)
      {
        REQUIRE(::PostThreadMessageW(::GetCurrentThreadId(), WM_APP, 0, 0) != 0);
      }
    }

    std::int32_t drainAppMessages()
    {
      auto message = MSG{};
      std::int32_t drained = 0;

      while (::PeekMessageW(&message, nullptr, WM_APP, WM_APP, PM_REMOVE) != 0)
      {
        ++drained;
      }

      return drained;
    }
  } // namespace

  TEST_CASE("MainLoopWait - a signaled input handle ends each wait until it is reset")
  {
    auto const input = InputEvent{};
    auto const waitPtr = createWindowsMainLoopWait(input.handle());

    input.signal();

    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);
    CHECK(waitElapsed(*waitPtr, {}, kUnreachedTimeout) < kPromptLatency);

    input.reset();

    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);
  }

  TEST_CASE("MainLoopWait - Windows thread messages are serviced without ending the wait")
  {
    auto const waitPtr = createMainLoopWait();
    REQUIRE(::PostThreadMessageW(::GetCurrentThreadId(), WM_APP, 0, 0) != 0);

    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);

    auto message = MSG{};
    CHECK(::PeekMessageW(&message, nullptr, WM_APP, WM_APP, PM_REMOVE) == 0);
  }

  TEST_CASE("MainLoopWait - a Windows quit message ends the wait as Quit")
  {
    auto const waitPtr = createMainLoopWait();
    ::PostQuitMessage(0);

    auto const start = MainLoopWait::Clock::now();
    CHECK(waitPtr->waitUntil({}, start + kUnreachedTimeout) == MainLoopWait::Outcome::Quit);
    CHECK(MainLoopWait::Clock::now() - start < kPromptLatency);
  }

  TEST_CASE("MainLoopWait - Windows messages still queued when the wait starts are serviced inside it")
  {
    auto const waitPtr = createMainLoopWait();
    postAppMessages();

    CHECK(waitElapsed(*waitPtr, {}, kShortTimeout) >= kShortTimeout - kEarlyReturnThreshold);
    CHECK(drainAppMessages() == 0);
  }

  TEST_CASE("MainLoopWait - a Windows quit message behind queued messages ends the wait as Quit")
  {
    auto const waitPtr = createMainLoopWait();
    postAppMessages();
    ::PostQuitMessage(0);

    auto const start = MainLoopWait::Clock::now();
    CHECK(waitPtr->waitUntil({}, start + kUnreachedTimeout) == MainLoopWait::Outcome::Quit);
    CHECK(MainLoopWait::Clock::now() - start < kPromptLatency);
    CHECK(drainAppMessages() == 0);
  }

  TEST_CASE("MainLoopWait - a Windows message flood does not hold a past-deadline wait")
  {
    auto const waitPtr = createMainLoopWait();
    postAppMessages();

    CHECK(waitPtr->waitUntil({}, MainLoopWait::Clock::now()) == MainLoopWait::Outcome::Turn);
    CHECK(drainAppMessages() > 0);
  }
} // namespace ao::tui::test
