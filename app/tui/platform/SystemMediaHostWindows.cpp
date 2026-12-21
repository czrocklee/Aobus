// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/SystemMediaHostWindows.h"

#include <ao/rt/Log.h>

#include <atomic>
#include <cstdint>
#include <format>
#include <tuple>

namespace ao::tui
{
  namespace
  {
    // Window classes are keyed process-wide by name, so each host instance
    // registers its own uniquely named class and unregisters it without
    // touching other instances.
    std::atomic<std::uint32_t> gWindowClassSequence{0}; // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

    LRESULT CALLBACK hostWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
      // Only the host destroys the window, after the SMTC session that uses it
      // has retired. A close request from outside, such as taskkill without
      // /F, would otherwise destroy it under the live session.
      if (message == WM_CLOSE)
      {
        return 0;
      }

      return ::DefWindowProcW(window, message, wParam, lParam);
    }
  } // namespace

  SystemMediaHost::SystemMediaHost()
  {
    auto const sequence = gWindowClassSequence.fetch_add(1, std::memory_order_relaxed);
    _windowClassName = std::format(L"AobusTuiSystemMediaHost{}", sequence);
    auto* const instance = ::GetModuleHandleW(nullptr);
    auto windowClass = WNDCLASSEXW{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = &hostWindowProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = _windowClassName.c_str();

    if (::RegisterClassExW(&windowClass) == 0)
    {
      APP_LOG_WARN("TUI: system media host could not register its window class (Win32 error {})", ::GetLastError());
      _windowClassName.clear();

      return;
    }

    _window = ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                _windowClassName.c_str(),
                                L"Aobus TUI",
                                WS_OVERLAPPED,
                                CW_USEDEFAULT,
                                CW_USEDEFAULT,
                                CW_USEDEFAULT,
                                CW_USEDEFAULT,
                                nullptr,
                                nullptr,
                                instance,
                                nullptr);

    if (_window == nullptr)
    {
      APP_LOG_WARN("TUI: system media host could not create its window (Win32 error {})", ::GetLastError());

      std::ignore = ::UnregisterClassW(_windowClassName.c_str(), instance);
      _windowClassName.clear();
    }
  }

  SystemMediaHost::~SystemMediaHost()
  {
    if (_window != nullptr)
    {
      std::ignore = ::DestroyWindow(_window);
    }

    if (!_windowClassName.empty())
    {
      std::ignore = ::UnregisterClassW(_windowClassName.c_str(), ::GetModuleHandleW(nullptr));
    }
  }
} // namespace ao::tui
