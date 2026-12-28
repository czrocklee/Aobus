// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ao::gtk::layout
{
  inline std::int32_t splitPosition(std::int32_t total, double fraction)
  {
    return total > 0 && std::isfinite(fraction)
             ? static_cast<std::int32_t>(std::round(total * std::clamp(fraction, 0.0, 1.0)))
             : 0;
  }
} // namespace ao::gtk::layout
