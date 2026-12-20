// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "Keymap.h"
#include "MouseBindings.h"

#include <ftxui/screen/box.hpp>

namespace ao::tui
{
  struct StatusActionHitRegion final
  {
    KeyAction action = KeyAction::ShowHelp;
    ftxui::Box box = kEmptyMouseBox;
  };
} // namespace ao::tui
