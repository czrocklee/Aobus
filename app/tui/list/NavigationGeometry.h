// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/shell/PanelWidths.h"

#include <cstdint>

namespace ao::tui
{
  inline constexpr std::int32_t kNavigationColumns = 26;

  struct NavigationGeometry final
  {
    bool canDock = false;
    bool docked = false;
    std::int32_t columns = 0;
    std::int32_t trackColumns = 1;
    std::int32_t detailColumns = 0;
    std::int32_t terminalColumns = 0;
    bool operator==(NavigationGeometry const&) const = default;
  };

  NavigationGeometry navigationGeometry(std::int32_t terminalColumns,
                                        std::int32_t detailColumns,
                                        bool pinned,
                                        bool separateBorders = false,
                                        PanelWidths widths = {});
} // namespace ao::tui
