// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/systemmedia/windows/SmtcBridge.h>

// Select classic COM before the C++/WinRT projection fixes its interface ABI.
#pragma push_macro("GetCurrentTime")
#include <unknwn.h>
#pragma pop_macro("GetCurrentTime")

#include <winrt/Windows.Media.h>

namespace ao::uimodel
{
  class PlaybackActions;
}

namespace ao::winui
{
  /// Handle a native SMTC button on the owner dispatcher. Unsupported buttons do nothing; there is no result reply.
  inline void dispatchSmtcButton(winrt::Windows::Media::SystemMediaTransportControlsButton const button,
                                 uimodel::PlaybackActions& actions)
  {
    systemmedia::dispatchSmtcButton(static_cast<systemmedia::SmtcButton>(button), actions);
  }
} // namespace ao::winui
