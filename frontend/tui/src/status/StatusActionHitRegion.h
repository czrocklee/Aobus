// SPDX-License-Identifier: MIT

#pragma once

#include "tui/common/MouseBindings.h"
#include "tui/input/Keymap.h"

#include <ftxui/screen/box.hpp>

namespace ao::tui
{
  struct StatusActionHitRegion final
  {
    KeyAction action = KeyAction::ShowHelp;
    ftxui::Box box = kEmptyMouseBox;
  };
} // namespace ao::tui
