// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace ao::rt
{
  enum class ShuffleMode : std::uint8_t
  {
    Off,
    On,
  };

  enum class RepeatMode : std::uint8_t
  {
    Off,
    One,
    All,
  };
} // namespace ao::rt
