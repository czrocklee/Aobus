// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/command/Command.h"
#include <ao/rt/TrackField.h>

#include <ftxui/dom/elements.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::uimodel
{
  struct TrackNavigationSubject;
}

namespace ao::tui
{
  struct GoToMenuHitRegions;
  struct GoToMenuState;

  ftxui::Element goToHintBar(i18n::MessageCatalog const& textCatalog,
                             GoToMenuState const& state,
                             std::int32_t columns,
                             GoToMenuHitRegions* hitRegions = nullptr);

  struct GoToMetadata final
  {
    rt::TrackField field;
    bool focused;

    std::string unavailableReason(i18n::MessageCatalog const& catalog,
                                  uimodel::TrackNavigationSubject const& subject) const;
  };

  std::optional<GoToMetadata> goToMetadata(CommandAction action);
  std::string_view commandLabelForWidth(i18n::MessageCatalog const& catalog,
                                        std::optional<CommandAction> optAction,
                                        std::string_view label,
                                        std::int32_t columns);
  std::span<CommandAliasSpec const> goToCommands();
  bool canActivateGoTo(GoToMenuState const& state, CommandAction action);
  ftxui::Element goToMenu(i18n::MessageCatalog const& textCatalog,
                          GoToMenuState const& state,
                          std::string_view prefix,
                          std::int32_t selected,
                          std::int32_t columns,
                          GoToMenuHitRegions* hitRegions = nullptr);
} // namespace ao::tui
