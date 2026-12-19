// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <array>
#include <cstddef>

namespace ao::tui
{
  struct DetailSectionState final
  {
    std::array<bool, 2> expanded{true, false};
    std::size_t selected = 0;
    bool revealSelected = false;
  };
} // namespace ao::tui
