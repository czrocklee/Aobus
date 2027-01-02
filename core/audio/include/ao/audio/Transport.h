// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace ao::audio
{
  enum class Transport : std::uint8_t
  {
    Idle,
    Opening,
    Buffering,
    Playing,
    Paused,
    Seeking,
    Stopping,
    Error,
  };
} // namespace ao::audio
