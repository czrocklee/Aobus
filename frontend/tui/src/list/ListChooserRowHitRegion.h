// SPDX-License-Identifier: MIT

#pragma once

#include <ao/CoreIds.h>

#include <ftxui/screen/box.hpp>

namespace ao::tui
{
  struct ListChooserRowHitRegion final
  {
    ListId id = kInvalidListId;
    ftxui::Box box{};
  };
} // namespace ao::tui
