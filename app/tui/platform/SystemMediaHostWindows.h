// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#pragma push_macro("GetCurrentTime")
#include <windows.h>
#pragma pop_macro("GetCurrentTime")

#include <string>

namespace ao::tui
{
  // Owns the unshown top-level Win32 window that anchors the Windows
  // system-media (SMTC) session. The window is created and destroyed
  // synchronously on the calling (TUI main) thread, whose MainLoopWait services
  // its messages between terminal turns instead of a dedicated pump thread.
  // The window ignores WM_CLOSE; only the host's destructor destroys it.
  // The host is COM-free: the owner-side bridge acquires the SMTC controls
  // for window() on the same thread. A process disables system media by
  // never constructing the host.
  class [[nodiscard]] SystemMediaHost final
  {
  public:
    /// Creates the anchor window on the calling thread; standard allocation
    /// failures propagate. A registration or creation refusal is not an
    /// exception: window() reports it as null.
    SystemMediaHost();

    /// Destroys the window on the creating thread. The caller must have
    /// retired the SMTC bridge created for window() first.
    ~SystemMediaHost();

    /// Anchor for the owner-side SMTC bridge; null while this host refused
    /// or failed to create its window, so system media stays unavailable.
    HWND window() const noexcept { return _window; }

    SystemMediaHost(SystemMediaHost const&) = delete;
    SystemMediaHost& operator=(SystemMediaHost const&) = delete;
    SystemMediaHost(SystemMediaHost&&) = delete;
    SystemMediaHost& operator=(SystemMediaHost&&) = delete;

  private:
    // Registered class name; empty while nothing was registered.
    std::wstring _windowClassName;
    HWND _window = nullptr;
  };
} // namespace ao::tui
