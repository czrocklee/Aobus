// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/CommandPalettePanel.h"

#include "tui/command/Command.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/CompletionHitRegions.h"
#include "tui/command/GoToMenu.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/SelectableList.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/common/TextField.h"
#include "tui/input/Keymap.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/shell/ShellText.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::tui
{
  namespace
  {
    constexpr std::int32_t kCommandPaletteDefaultColumns = 72;
    constexpr std::int32_t kCommandPaletteMinColumns = 56;
    constexpr std::int32_t kCommandPaletteDefaultRows = 18;
    constexpr std::int32_t kCommandPaletteMinRows = 12;
    constexpr std::int32_t kCommandPaletteMaxRows = 20;
    constexpr double kCommandPaletteWidthRatio = 0.40;
    constexpr double kCommandPaletteHeightRatio = 0.35;
    constexpr std::size_t kCommandCompletionRowCellReserve = 6;
    constexpr std::int32_t kQuickFilterPanelChromeRows = 3;
    constexpr std::int32_t kQuickFilterActionRows = 2;
    constexpr std::int32_t kQuickFilterErrorRows = 2;

    struct CommandPaletteEntryDescriptor final
    {
      std::string_view category{};
      std::optional<CommandAction> optAction{};
      std::string trailing{};
    };

    ftxui::Element fixedText(std::string_view const value, std::int32_t const columns)
    {
      return ftxui::text(fitCellText(value, columns)) | ftxui::size(ftxui::WIDTH, ftxui::EQUAL, columns);
    }

    CommandPaletteEntryDescriptor commandPaletteEntryDescriptor(i18n::MessageCatalog const& textCatalog,
                                                                CommandCompletionItem const& item,
                                                                KeymapPlan const& keymapPlan)
    {
      auto descriptor = CommandPaletteEntryDescriptor{};

      if (auto const* prefix = std::get_if<std::reference_wrapper<CommandPrefixSpec const>>(&item.command);
          prefix != nullptr)
      {
        auto const& spec = prefix->get();
        descriptor.category = i18n::requiredText(textCatalog, spec.category);

        if (spec.optShortcutAction)
        {
          descriptor.trailing = keymapPlan.shortcutFor(*spec.optShortcutAction);
        }
      }
      else if (auto const* alias = std::get_if<std::reference_wrapper<CommandAliasSpec const>>(&item.command);
               alias != nullptr)
      {
        auto const& spec = alias->get();
        descriptor.category = i18n::requiredText(textCatalog, spec.category);
        descriptor.optAction = spec.action;
        descriptor.trailing = commandShortcut(keymapPlan, spec.action);
      }

      if (descriptor.trailing.empty())
      {
        descriptor.trailing = uimodel::completionDetail(textCatalog, item.completion.detail);
      }

      return descriptor;
    }

    std::vector<SelectableListRow> commandCompletionRows(CommandCompletionResult const& completion,
                                                         i18n::MessageCatalog const& textCatalog,
                                                         KeymapPlan const& keymapPlan,
                                                         std::int32_t const selectedIndex,
                                                         std::int32_t const contentColumns,
                                                         CompletionHitRegions* hitRegions)
    {
      using namespace ftxui;

      std::int32_t categoryColumns = 0;
      std::int32_t trailingColumns = 0;

      for (auto const& item : completion.items)
      {
        auto const descriptor = commandPaletteEntryDescriptor(textCatalog, item, keymapPlan);
        categoryColumns = std::max(categoryColumns, cellWidth(descriptor.category));
        trailingColumns = std::max(trailingColumns, cellWidth(descriptor.trailing));
      }

      // Keep the completion label readable when category or detail text is long.
      categoryColumns = std::min(categoryColumns, std::max(0, (contentColumns / 4) - 2));
      auto const remainingColumns = contentColumns - 2 - (categoryColumns > 0 ? categoryColumns + 2 : 0);
      auto const trailingLimit = categoryColumns > 0 ? (remainingColumns - 2) / 2 : (contentColumns / 3) - 2;
      trailingColumns = std::min(trailingColumns, std::max(0, trailingLimit));
      auto const labelColumns = std::max(0, remainingColumns - (trailingColumns > 0 ? trailingColumns + 2 : 0));

      auto rows = std::vector<SelectableListRow>{};
      rows.reserve(completion.items.size());

      if (hitRegions != nullptr)
      {
        hitRegions->rows.assign(completion.items.size(), kEmptyMouseBox);
        hitRegions->insertions.clear();
        hitRegions->replaceBegin = completion.replaceBegin;
        hitRegions->replaceEnd = completion.replaceEnd;

        for (auto const& item : completion.items)
        {
          hitRegions->insertions.push_back(item.completion.insertText);
        }
      }

      for (std::size_t index = 0; index < completion.items.size(); ++index)
      {
        auto const& item = completion.items[index];
        auto const descriptor = commandPaletteEntryDescriptor(textCatalog, item, keymapPlan);
        auto cells = Elements{};
        cells.reserve(kCommandCompletionRowCellReserve);
        auto const selected = std::cmp_equal(index, selectedIndex);
        cells.push_back(fixedText(selected ? "> " : "  ", 2));

        if (categoryColumns > 0)
        {
          cells.push_back(fixedText(descriptor.category, categoryColumns));
          cells.push_back(text("  "));
        }

        auto const label =
          commandLabelForWidth(textCatalog, descriptor.optAction, item.completion.displayText, labelColumns);
        cells.push_back(text(fitCellTextEllipsized(label, labelColumns)) | size(WIDTH, EQUAL, labelColumns) | flex);

        if (trailingColumns > 0)
        {
          auto trailingPtr = text(fitCellTextEllipsized(descriptor.trailing, trailingColumns, CellAlignment::Right)) |
                             size(WIDTH, EQUAL, trailingColumns);
          cells.push_back(text("  "));
          cells.push_back(selected ? std::move(trailingPtr) : std::move(trailingPtr) | style::accent());
        }

        auto rowPtr = hbox(std::move(cells));

        rows.push_back(SelectableListRow{
          .elementPtr = std::move(rowPtr),
          .selected = selected,
          .box = hitRegions != nullptr ? &hitRegions->rows[index] : nullptr,
        });
      }

      return rows;
    }

    std::string quickFilterFooter(i18n::MessageCatalog const& textCatalog,
                                  ShellInteractionModel const& shell,
                                  uimodel::TrackFilterMode const mode)
    {
      auto id = i18n::TuiMessageId::QuickFilterLiteralFooter;

      if (!shell.shouldApplyFilterOnEnter())
      {
        id = i18n::TuiMessageId::QuickFilterUnchangedFooter;
      }
      else if (mode == uimodel::TrackFilterMode::None)
      {
        id = shell.isInputTouched() ? i18n::TuiMessageId::QuickFilterClearedFooter
                                    : i18n::TuiMessageId::QuickFilterEmptyFooter;
      }
      else if (shell.commandCompletion())
      {
        return i18n::requiredFormat(textCatalog,
                                    i18n::TuiMessageId::ShellQuickFilterFooter,
                                    {{"acceptKey", "Enter"}, {"completeKey", "Tab"}, {"keepKey", "Esc"}});
      }

      return i18n::requiredFormat(textCatalog, id, {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
    }

    ftxui::Element commandCompletionList(i18n::MessageCatalog const& textCatalog,
                                         ShellInteractionModel const& shell,
                                         KeymapPlan const& keymapPlan,
                                         std::int32_t const contentColumns,
                                         CompletionHitRegions* hitRegions)
    {
      if (hitRegions != nullptr)
      {
        *hitRegions = CompletionHitRegions{.draft = shell.inputDraft(), .cursor = shell.inputField().cursor()};
      }

      if (auto const& optCompletion = shell.commandCompletion(); optCompletion)
      {
        return style::scrollablePanelBody(selectableList(
          commandCompletionRows(
            *optCompletion, textCatalog, keymapPlan, shell.commandCompletionSelection(), contentColumns, hitRegions),
          SelectableListOptions{
            .focusRow = shell.commandCompletionSelection(),
            .horizontalScroll = false,
            .flex = true,
            .viewportBox = (hitRegions != nullptr) ? &hitRegions->listBox : nullptr,
          }));
      }

      if (!shell.isCommandCompletionDefinitive())
      {
        return style::panelBody(ftxui::filler());
      }

      if (shell.inputMode() == ShellInputMode::QuickFilter)
      {
        return style::panelBody(
          ftxui::paragraph(chromeText(textCatalog, i18n::SharedMessageId::QuickFilterNoSuggestions)) | ftxui::flex);
      }

      return style::scrollablePanelBody(
        selectableList({},
                       SelectableListOptions{
                         .emptyText = chromeText(textCatalog, i18n::TuiMessageId::ShellCommandPaletteNoMatches),
                         .horizontalScroll = false,
                         .flex = true,
                         .centerEmpty = true,
                         .viewportBox = (hitRegions != nullptr) ? &hitRegions->listBox : nullptr,
                       }));
    }
  } // namespace

  std::int32_t commandPalettePanelColumns(std::int32_t const terminalColumns)
  {
    if (terminalColumns <= 0)
    {
      return kCommandPaletteDefaultColumns;
    }

    auto const proportionalColumns =
      static_cast<std::int32_t>(std::lround(static_cast<double>(terminalColumns) * kCommandPaletteWidthRatio));
    auto const desiredColumns = std::max(kCommandPaletteMinColumns, proportionalColumns);
    return std::min(desiredColumns, terminalColumns);
  }

  std::int32_t commandPalettePanelRows(std::int32_t const terminalRows)
  {
    if (terminalRows <= 0)
    {
      return kCommandPaletteDefaultRows;
    }

    auto const proportionalRows =
      static_cast<std::int32_t>(std::lround(static_cast<double>(terminalRows) * kCommandPaletteHeightRatio));
    auto const desiredRows = std::clamp(proportionalRows, kCommandPaletteMinRows, kCommandPaletteMaxRows);
    return std::min(desiredRows, terminalRows);
  }

  std::int32_t quickFilterPanelRows(ShellInteractionModel const& shell,
                                    QuickFilterPanelState const state,
                                    std::int32_t const terminalRows)
  {
    auto const& optCompletion = shell.commandCompletion();
    auto const completionRows = optCompletion ? static_cast<std::int32_t>(optCompletion->items.size()) : 2;
    auto const desiredRows = completionRows + kQuickFilterPanelChromeRows +
                             (state.canSubmit ? kQuickFilterActionRows : 0) +
                             (state.hasVisibleError() ? kQuickFilterErrorRows : 0);

    if (terminalRows <= 0)
    {
      return desiredRows;
    }

    return std::min(desiredRows, std::max(1, terminalRows - 1));
  }

  ftxui::Element commandPalettePanel(i18n::MessageCatalog const& textCatalog,
                                     ShellInteractionModel const& shell,
                                     KeymapPlan const& keymapPlan,
                                     std::int32_t columns,
                                     CompletionHitRegions* hitRegions,
                                     std::string_view const actionHint)
  {
    using namespace ftxui;

    if (columns <= 0)
    {
      columns = commandPalettePanelColumns(0);
    }

    auto rows = Elements{};
    rows.push_back(style::panelBody(hbox({
      text("> ") | style::accent(),
      text(":") | style::accent(),
      textFieldValue(shell.inputField(), hitRegions == nullptr ? nullptr : &hitRegions->inputOrigin) | bold | flex |
        (hitRegions == nullptr ? nothing : reflect(hitRegions->inputBox)),
    })));
    rows.push_back(style::panelBody(separator()));

    auto const contentColumns = style::popupPanelBodyColumns(columns);
    rows.push_back(commandCompletionList(textCatalog, shell, keymapPlan, contentColumns, hitRegions));

    auto const footer = i18n::requiredFormat(textCatalog,
                                             i18n::TuiMessageId::ShellCommandPaletteFooter,
                                             {{"completeKey", "Tab"}, {"runKey", "Enter"}, {"cancelKey", "Esc"}});
    rows.push_back(style::panelBody(separator()));
    rows.push_back(style::panelBody(style::panelFooterHint(footer)));
    auto const hint =
      actionHint.empty() ? i18n::requiredText(textCatalog, i18n::TuiMessageId::InputHistoryHint) : actionHint;
    rows.push_back(style::panelBody(style::panelFooterHint(ellipsizeToCellWidth(hint, contentColumns))));

    return style::titledPanel(
             chromeText(textCatalog, i18n::TuiMessageId::ShellCommandPaletteTitle), vbox(std::move(rows))) |
           size(WIDTH, EQUAL, columns);
  }

  ftxui::Element quickFilterCompletionPanel(i18n::MessageCatalog const& textCatalog,
                                            ShellInteractionModel const& shell,
                                            KeymapPlan const& keymapPlan,
                                            QuickFilterPanelState const state,
                                            std::int32_t columns,
                                            CompletionHitRegions* hitRegions)
  {
    using namespace ftxui;

    if (columns <= 0)
    {
      columns = commandPalettePanelColumns(0);
    }

    auto rows = Elements{};
    auto const contentColumns = style::popupPanelBodyColumns(columns);
    auto const mode = uimodel::classifyTrackFilter(shell.inputDraft(), shell.filterSyntax());

    if (state.hasVisibleError())
    {
      rows.push_back(style::panelBody(fixedText(state.filterError, contentColumns) | style::danger()));
      rows.push_back(style::panelBody(separator()));
    }

    rows.push_back(commandCompletionList(textCatalog, shell, keymapPlan, contentColumns, hitRegions));

    if (state.canSubmit)
    {
      rows.push_back(style::panelBody(separator()));
      rows.push_back(style::panelBody(paragraph(quickFilterFooter(textCatalog, shell, mode))));
    }

    constexpr std::int32_t kHistoryHintColumns = 80;

    if (columns >= kHistoryHintColumns)
    {
      rows.push_back(
        style::panelBody(style::panelFooterHint(chromeText(textCatalog, i18n::TuiMessageId::InputHistoryHint))));
    }

    auto const title = mode == uimodel::TrackFilterMode::Expression
                         ? i18n::SharedMessageId::ShellQuickFilterExpressionTitle
                         : i18n::SharedMessageId::ShellQuickFilterTitle;
    return style::titledPanel(chromeText(textCatalog, title), vbox(std::move(rows))) | size(WIDTH, EQUAL, columns);
  }
} // namespace ao::tui
