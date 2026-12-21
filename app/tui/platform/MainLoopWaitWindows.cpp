// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWaitWindows.h"

#include "tui/platform/MainLoopWait.h"
#include <ao/rt/Log.h>
#include <ao/utility/Raii.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <memory>
#include <ratio>
#include <thread>
#include <tuple>
#include <utility>

namespace ao::tui
{
  namespace
  {
    using UniqueHandle = decltype(utility::makeUniquePtr<::CloseHandle>(std::declval<HANDLE>()));

    // One pass services at most this many messages so a flood cannot hold the
    // thread past its deadline; the next pass drains whatever remains queued.
    constexpr std::size_t kMaxServicedMessagesPerPass = 32;
    constexpr LONGLONG kTimerTicksPerSecond = 10'000'000;

    UniqueHandle createTurnTimer()
    {
      // Wait timeouts and unflagged timers round up to the system timer tick,
      // 15.6 ms unless some process raised the resolution; turn deadlines and
      // redraw spacing need finer waits regardless of the tick.
      if (auto* const timer =
            ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
          timer != nullptr)
      {
        return UniqueHandle{timer};
      }

      APP_LOG_WARN("TUI: high-resolution main-loop timer unavailable (Win32 error {})", ::GetLastError());
      auto timerPtr = UniqueHandle{::CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS)};

      if (!timerPtr)
      {
        APP_LOG_WARN(
          "TUI: main-loop timer unavailable (Win32 error {}); waits round to the system timer tick", ::GetLastError());
      }

      return timerPtr;
    }

    UniqueHandle createWakeEvent()
    {
      auto eventPtr = UniqueHandle{::CreateEventW(nullptr, FALSE, FALSE, nullptr)};

      if (!eventPtr)
      {
        APP_LOG_WARN(
          "TUI: main-loop wake event unavailable (Win32 error {}); turns follow deadlines only", ::GetLastError());
      }

      return eventPtr;
    }

    class WindowsMainLoopWait final : public MainLoopWait
    {
    public:
      explicit WindowsMainLoopWait(HANDLE input)
        : _input{input}, _wakeEventPtr{createWakeEvent()}, _timerPtr{createTurnTimer()}
      {
      }

      void wake() noexcept override
      {
        if (_wakeEventPtr)
        {
          std::ignore = ::SetEvent(_wakeEventPtr.get());
        }
      }

      Outcome waitUntil(Clock::time_point const earliestTime, Clock::time_point const deadline) override
      {
        if (Clock::now() < earliestTime)
        {
          sleepUntil(earliestTime);
        }

        if (!tryServiceMessages())
        {
          return Outcome::Quit;
        }

        auto const timedByHandle = _timerPtr && tryArmTimer(deadline);
        auto handles = std::array<HANDLE, 3>{};
        DWORD count = 0;

        for (auto* const handle : {_wakeEventPtr.get(), _input, timedByHandle ? _timerPtr.get() : nullptr})
        {
          if (handle != nullptr)
          {
            handles.at(count++) = handle;
          }
        }

        while (true)
        {
          auto const timeout = timedByHandle ? INFINITE : timeoutMilliseconds(deadline - Clock::now());
          auto const result =
            ::MsgWaitForMultipleObjectsEx(count, handles.data(), timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);

          if (result == WAIT_OBJECT_0 + count)
          {
            if (!tryServiceMessages())
            {
              return Outcome::Quit;
            }

            if (Clock::now() < deadline)
            {
              continue;
            }

            return Outcome::Turn;
          }

          if (result == WAIT_FAILED)
          {
            // A persistent failure would otherwise log on every turn.
            if (!std::exchange(_waitFailureLogged, true))
            {
              APP_LOG_WARN("TUI: main-loop wait failed (Win32 error {}); terminal input now waits for turn deadlines",
                           ::GetLastError());
            }

            // The wait owns every handle but the borrowed console input, so only
            // that one can go bad under it; dropping it keeps wakes and the timer.
            _input = nullptr;
            std::this_thread::sleep_until(deadline);
          }

          return Outcome::Turn;
        }
      }

    private:
      static DWORD timeoutMilliseconds(Clock::duration const remaining)
      {
        if (remaining <= Clock::duration::zero())
        {
          return 0;
        }

        auto const milliseconds = std::chrono::ceil<std::chrono::milliseconds>(remaining).count();
        return static_cast<DWORD>(std::min<std::chrono::milliseconds::rep>(milliseconds, INFINITE - 1));
      }

      bool tryArmTimer(Clock::time_point const deadline) const
      {
        // A negative due time is relative, in 100 ns units; -1 fires at once.
        using HundredNanoseconds = std::chrono::duration<LONGLONG, std::ratio<1, kTimerTicksPerSecond>>;
        auto const remaining = std::chrono::ceil<HundredNanoseconds>(deadline - Clock::now()).count();
        auto due = LARGE_INTEGER{};
        due.QuadPart = -std::max<LONGLONG>(remaining, 1);

        return ::SetWaitableTimer(_timerPtr.get(), &due, 0, nullptr, nullptr, FALSE) != 0;
      }

      void sleepUntil(Clock::time_point const wakeTime) const
      {
        if (_timerPtr && tryArmTimer(wakeTime) && ::WaitForSingleObject(_timerPtr.get(), INFINITE) == WAIT_OBJECT_0)
        {
          return;
        }

        std::this_thread::sleep_until(wakeTime);
      }

      static bool tryServiceMessages()
      {
        auto message = MSG{};

        for (std::size_t serviced = 0;
             serviced < kMaxServicedMessagesPerPass && ::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != 0;
             ++serviced)
        {
          if (message.message == WM_QUIT)
          {
            return false;
          }

          std::ignore = ::TranslateMessage(&message);
          std::ignore = ::DispatchMessageW(&message);
        }

        return true;
      }

      HANDLE _input;
      UniqueHandle _wakeEventPtr;
      UniqueHandle _timerPtr;
      bool _waitFailureLogged = false;
    };
  } // namespace

  std::unique_ptr<MainLoopWait> createTerminalMainLoopWait()
  {
    auto* const input = ::GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;

    // FTXUI reads console input records. Any other standard input, such as a
    // pipe or file, would look permanently ready, so it is not waited on.
    auto const isConsole = input != nullptr && input != INVALID_HANDLE_VALUE && ::GetConsoleMode(input, &mode) != 0;
    return std::make_unique<WindowsMainLoopWait>(isConsole ? input : nullptr);
  }

  std::unique_ptr<MainLoopWait> createMainLoopWait()
  {
    return std::make_unique<WindowsMainLoopWait>(nullptr);
  }

  std::unique_ptr<MainLoopWait> createWindowsMainLoopWait(void* input)
  {
    return std::make_unique<WindowsMainLoopWait>(input);
  }
} // namespace ao::tui
