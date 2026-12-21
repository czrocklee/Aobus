// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/platform/MainLoopWait.h"
#include "tui/platform/SystemMedia.h"

#include <memory>

namespace ao::tui
{
  std::unique_ptr<MainLoopWait> createSystemMediaMainLoopWait(std::unique_ptr<MainLoopWait> waitPtr)
  {
    return waitPtr;
  }

  std::unique_ptr<SystemMedia> startSystemMedia(SystemMedia::Services const& /*services*/)
  {
    return nullptr;
  }
} // namespace ao::tui
