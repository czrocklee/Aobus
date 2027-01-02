// SPDX-License-Identifier: MIT

#pragma once

#include <ao/audio/Transport.h>

#include <chrono>
#include <string>

namespace ao::tui
{
  std::string formatDuration(std::chrono::milliseconds duration);
  bool shouldTickTransportClock(audio::Transport transport);
} // namespace ao::tui
