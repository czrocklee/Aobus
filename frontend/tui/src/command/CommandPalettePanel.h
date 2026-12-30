// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/input/Keymap.h"
#include "tui/shell/ShellInteractionModel.h"

#include <cstdint>
#include <memory>
#include <string_view>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  struct CompletionHitRegions;

  struct QuickFilterPanelState final
  {
    bool canSubmit;
    std::string_view filterError{};

    bool hasVisibleError() const noexcept { return canSubmit && !filterError.empty(); }
  };

  std::int32_t commandPalettePanelColumns(std::int32_t terminalColumns);
  std::int32_t commandPalettePanelRows(std::int32_t terminalRows);
  std::int32_t quickFilterPanelRows(ShellInteractionModel const& shell,
                                    QuickFilterPanelState state,
                                    std::int32_t terminalRows);
  ftxui::Element commandPalettePanel(i18n::MessageCatalog const& textCatalog,
                                     ShellInteractionModel const& shell,
                                     KeymapPlan const& keymapPlan,
                                     std::int32_t columns = 0,
                                     CompletionHitRegions* hitRegions = nullptr,
                                     std::string_view navigationHint = {});
  ftxui::Element quickFilterCompletionPanel(i18n::MessageCatalog const& textCatalog,
                                            ShellInteractionModel const& shell,
                                            KeymapPlan const& keymapPlan,
                                            QuickFilterPanelState state,
                                            std::int32_t columns = 0,
                                            CompletionHitRegions* hitRegions = nullptr);
} // namespace ao::tui
