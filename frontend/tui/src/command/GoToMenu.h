// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/command/Command.h"

#include <ftxui/dom/elements.hpp>

#include <cstdint>
#include <span>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  struct GoToMenuHitRegions;
  struct GoToMenuState;

  ftxui::Element goToHintBar(i18n::MessageCatalog const& textCatalog,
                             GoToMenuState const& state,
                             std::int32_t columns,
                             GoToMenuHitRegions* hitRegions = nullptr);

  std::span<CommandAliasSpec const> goToCommands();
  bool canActivateGoTo(GoToMenuState const& state, CommandAction action);
  ftxui::Element goToMenu(i18n::MessageCatalog const& textCatalog,
                          GoToMenuState const& state,
                          std::int32_t selected,
                          std::int32_t columns,
                          GoToMenuHitRegions* hitRegions = nullptr);
} // namespace ao::tui
