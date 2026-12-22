// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/utility/StrongType.h>

#include <cstdint>

namespace ao
{
  using SampleRate = utility::StrongType<std::uint32_t, struct SampleRateTag>; // Hz
  using Bitrate = utility::StrongType<std::uint32_t, struct BitrateTag>;       // bits per second
  using Channels = utility::StrongType<std::uint8_t, struct ChannelsTag>;
  using BitDepth = utility::StrongType<std::uint8_t, struct BitDepthTag>; // bits per sample
} // namespace ao
