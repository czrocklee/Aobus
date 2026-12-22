// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/audio/SampleEncoding.h>

#include <cstddef>
#include <span>

namespace ao::audio::backend::detail
{
  /// `gain` is in [0.0, 1.0]; `pcm` holds interleaved samples of `encoding`.
  void applyAlsaSoftwareGain(std::span<std::byte> pcm, SampleEncoding encoding, float gain) noexcept;
} // namespace ao::audio::backend::detail
