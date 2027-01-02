// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace ao::audio
{
  enum class Quality : std::uint8_t
  {
    Unknown,
    BitwisePerfect,
    LosslessPadded,
    LosslessFloat,
    LinearIntervention,
    LossySource,
    Clipped,
  };
} // namespace ao::audio
