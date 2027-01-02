// SPDX-License-Identifier: MIT

#pragma once

#include <ao/AudioCodec.h>

#include <optional>
#include <string_view>

namespace ao
{
  std::string_view audioCodecName(AudioCodec codec) noexcept;
  std::optional<AudioCodec> parseAudioCodecName(std::string_view name) noexcept;
} // namespace ao
