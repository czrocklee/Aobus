// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/common/MouseBindings.h"
#include <ao/CoreIds.h>

#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <vector>

namespace ao::tui
{
  struct NavigationRowHit final
  {
    ListId id = kInvalidListId;
    ftxui::Box row = kEmptyMouseBox;
    ftxui::Box disclosure = kEmptyMouseBox;
  };

  struct NavigationHitRegions final
  {
    PanelMouseRegions panel{};
    std::uint64_t revision = 0;
    std::vector<NavigationRowHit> rows{};
  };
} // namespace ao::tui
