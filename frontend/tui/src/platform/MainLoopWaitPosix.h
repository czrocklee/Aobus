// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/platform/MainLoopWait.h"

#include <cstdint>
#include <memory>

namespace ao::tui
{
  /// Waits on the readable descriptor `inputFd`, borrowed for the wait's lifetime.
  std::unique_ptr<MainLoopWait> createPosixMainLoopWait(std::int32_t inputFd);
} // namespace ao::tui
