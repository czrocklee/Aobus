// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/uimodel/FrameClock.h>

#include <chrono>

namespace ao::winui
{
  inline uimodel::FrameClock::TimePoint playbackFrameTime() noexcept
  {
    return uimodel::FrameClock::TimePoint{
      std::chrono::duration_cast<uimodel::FrameClock::Duration>(std::chrono::steady_clock::now().time_since_epoch())};
  }
} // namespace ao::winui
