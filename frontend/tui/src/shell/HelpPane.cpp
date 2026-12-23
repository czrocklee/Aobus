// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/input/Keymap.h"
#include "tui/shell/Render.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/shell/ShellText.h"
#include <ao/i18n/MessageCatalog.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui
{
  namespace
  {
    struct HelpPaneRowSpec final
    {
      i18n::MessageId groupId = i18n::MessageId::Count;
      i18n::MessageId descriptionId = i18n::MessageId::Count;
      std::string_view command{};
    };

    constexpr auto kHelpPaneRowSpecs = std::to_array<HelpPaneRowSpec>({
      {
        .groupId = i18n::MessageId::TuiKeyGroupNavigation,
        .descriptionId = i18n::MessageId::TuiGoToTitle,
        .command = ":goto",
      },
      {.descriptionId = i18n::MessageId::TuiShellHelpCurrentTrack, .command = ":current"},
      {.descriptionId = i18n::MessageId::TuiGoToArtist, .command = ":artist"},
      {.descriptionId = i18n::MessageId::TuiGoToAlbum, .command = ":album"},
      {.descriptionId = i18n::MessageId::TuiWorkspaceBack, .command = ":back"},
      {.descriptionId = i18n::MessageId::TuiWorkspaceForward, .command = ":forward"},
      {.groupId = i18n::MessageId::TuiKeyGroupBrowse, .descriptionId = i18n::MessageId::TuiNavigationFocus},
      {.descriptionId = i18n::MessageId::TuiSettingsPreviousRow},
      {.descriptionId = i18n::MessageId::TuiSettingsNextRow},
      {.descriptionId = i18n::MessageId::TuiShellHelpPreviousNextGroup},
      {.descriptionId = i18n::MessageId::TuiShellHelpQuickFilter, .command = kQuickFilterUsage},
      {.descriptionId = i18n::MessageId::TuiShellDetailEditQuickFilter, .command = ":filter"},
      {.descriptionId = i18n::MessageId::TuiShellHelpClearFilter, .command = ":clear"},
      {.descriptionId = i18n::MessageId::TuiShellDetailSortColumn, .command = ":sort <column-id>"},
      {.descriptionId = i18n::MessageId::TuiShellHelpReloadList, .command = ":reload"},
      {.descriptionId = i18n::MessageId::TuiShellHelpScan, .command = ":scan / :scan cancel"},
      {
        .groupId = i18n::MessageId::TrackPresentationListOrder,
        .descriptionId = i18n::MessageId::ListMoveUp,
        .command = ":order up",
      },
      {.descriptionId = i18n::MessageId::ListMoveDown, .command = ":order down"},
      {.descriptionId = i18n::MessageId::ListMoveToTop, .command = ":order top"},
      {.descriptionId = i18n::MessageId::ListMoveToBottom, .command = ":order bottom"},
      {.descriptionId = i18n::MessageId::ListResetOrder, .command = ":order reset"},
      {
        .groupId = i18n::MessageId::TuiKeyGroupPlayback,
        .descriptionId = i18n::MessageId::TuiShellHelpPlayback,
        .command = ":play :pause :stop",
      },
      {.descriptionId = i18n::MessageId::PlaybackControlPreviousTrack, .command = ":previous"},
      {.descriptionId = i18n::MessageId::PlaybackControlNextTrack, .command = ":next"},
      {.descriptionId = i18n::MessageId::PlaybackActionToggleShuffle, .command = ":shuffle"},
      {.descriptionId = i18n::MessageId::PlaybackActionCycleRepeat, .command = ":repeat"},
      {.descriptionId = i18n::MessageId::TuiSettingsSeekBack},
      {.descriptionId = i18n::MessageId::TuiSettingsSeekForward},
      {.descriptionId = i18n::MessageId::TuiSettingsVolumeDown},
      {.descriptionId = i18n::MessageId::TuiSettingsVolumeUp},
      {.descriptionId = i18n::MessageId::PlaybackActionToggleMute, .command = ":mute"},
      {
        .groupId = i18n::MessageId::TuiKeyGroupSelection,
        .descriptionId = i18n::MessageId::TuiShellHelpSelect,
        .command = ":select toggle / :select visual / :select all / :select clear",
      },
      {.descriptionId = i18n::MessageId::TuiShellDetailEditProperties, .command = ":edit"},
      {.descriptionId = i18n::MessageId::TuiShellDetailEditTags, .command = ":tags"},
      {
        .groupId = i18n::MessageId::TuiKeyGroupPanels,
        .descriptionId = i18n::MessageId::TuiShellHelpChooseList,
        .command = ":lists",
      },
      {.descriptionId = i18n::MessageId::ListNew, .command = ":list new"},
      {.descriptionId = i18n::MessageId::ListEdit, .command = ":list edit"},
      {.descriptionId = i18n::MessageId::ListDelete, .command = ":list delete"},
      {.descriptionId = i18n::MessageId::TuiNavigationPin, .command = ":sidebar"},
      {.descriptionId = i18n::MessageId::TuiShellHelpTrackDetail, .command = ":detail"},
      {.descriptionId = i18n::MessageId::TuiDetailFocus},
      {.descriptionId = i18n::MessageId::TuiPanelResize},
      {.descriptionId = i18n::MessageId::TuiBeginPanelResize},
      {.descriptionId = i18n::MessageId::TuiShellHelpAudioPipeline, .command = ":pipeline"},
      {.descriptionId = i18n::MessageId::TuiShellHelpOutputDevice, .command = ":output"},
      {.descriptionId = i18n::MessageId::TuiShellHelpChooseView, .command = ":views"},
      {.descriptionId = i18n::MessageId::TuiShellHelpNotifications, .command = ":notifications"},
      {.descriptionId = i18n::MessageId::TuiShellHelpSwitchPresentation, .command = ":view <id>"},
      {
        .groupId = i18n::MessageId::TuiKeyGroupApplication,
        .descriptionId = i18n::MessageId::SettingsTitle,
        .command = ":settings",
      },
      {.descriptionId = i18n::MessageId::TuiShellHelpQuit, .command = ":quit"},
    });
    constexpr std::int32_t kHelpPaneColumnGap = 2;

    struct ResolvedHelpPaneRow final
    {
      std::string group{};
      std::string shortcut{};
      std::string description{};
    };

    struct ResolvedHelpPane final
    {
      std::array<ResolvedHelpPaneRow, kHelpPaneRowSpecs.size()> rows{};
      std::string footer{};
      std::int32_t shortcutColumns = 0;
      std::int32_t descriptionColumns = 0;
    };

    struct HelpPaneColumnWidths final
    {
      std::int32_t shortcut = 0;
      std::int32_t description = 0;
      std::int32_t gap = 0;
    };

    std::string helpShortcut(KeymapPlan const& keymapPlan, HelpPaneRowSpec const& spec)
    {
      auto const joinComplete = [&](std::span<KeyAction const> const actions)
      {
        auto result = std::string{};

        for (auto const action : actions)
        {
          auto const shortcut = keymapPlan.shortcutFor(action);

          if (shortcut.empty())
          {
            return std::string{};
          }

          if (!result.empty())
          {
            result += " / ";
          }

          result += shortcut;
        }

        return result;
      };

      if (auto const optCommand = parseCommand(spec.command); optCommand)
      {
        if (auto shortcut = commandShortcut(keymapPlan, optCommand->action); !shortcut.empty())
        {
          return shortcut;
        }
      }

      switch (spec.descriptionId)
      {
        case i18n::MessageId::TuiSettingsPreviousRow:
          return std::string{keymapPlan.shortcutFor(KeyAction::PreviousRow)};
        case i18n::MessageId::TuiSettingsNextRow: return std::string{keymapPlan.shortcutFor(KeyAction::NextRow)};
        case i18n::MessageId::TuiBeginPanelResize:
          return std::string{keymapPlan.shortcutFor(KeyAction::BeginPanelResize)};
        case i18n::MessageId::TuiPanelResize: return "Shift+← / →";
        case i18n::MessageId::TuiDetailFocus: return std::string{keymapPlan.shortcutFor(KeyAction::FocusDetails)};
        case i18n::MessageId::TuiNavigationFocus:
          return std::string{keymapPlan.shortcutFor(KeyAction::SwitchWorkspaceFocus)};
        case i18n::MessageId::TuiShellHelpQuickFilter:
          return std::string{keymapPlan.shortcutFor(KeyAction::OpenQuickFilter)};
        case i18n::MessageId::TuiShellHelpPlayback:
        {
          constexpr auto kActions =
            std::to_array({KeyAction::PlaySelection, KeyAction::PlaybackPlayPause, KeyAction::PlaybackStop});
          return joinComplete(kActions);
        }
        case i18n::MessageId::TuiShellHelpPreviousNextGroup:
        {
          constexpr auto kActions = std::to_array({KeyAction::PreviousSection, KeyAction::NextSection});
          return joinComplete(kActions);
        }
        case i18n::MessageId::TuiSettingsSeekBack: return std::string{keymapPlan.shortcutFor(KeyAction::SeekBackward)};
        case i18n::MessageId::TuiSettingsSeekForward:
          return std::string{keymapPlan.shortcutFor(KeyAction::SeekForward)};
        case i18n::MessageId::TuiSettingsVolumeDown: return std::string{keymapPlan.shortcutFor(KeyAction::VolumeDown)};
        case i18n::MessageId::TuiSettingsVolumeUp: return std::string{keymapPlan.shortcutFor(KeyAction::VolumeUp)};
        case i18n::MessageId::TuiShellHelpSelect:
        {
          constexpr auto kActions = std::to_array(
            {KeyAction::SelectToggle, KeyAction::SelectVisual, KeyAction::SelectAll, KeyAction::SelectClear});
          return joinComplete(kActions);
        }
        case i18n::MessageId::TuiShellHelpQuit: return std::string{keymapPlan.shortcutFor(KeyAction::Quit)};
        default: return {};
      }
    }

    ResolvedHelpPane resolveHelpPane(i18n::MessageCatalog const& textCatalog, KeymapPlan const& keymapPlan)
    {
      auto result = ResolvedHelpPane{};

      for (std::size_t index = 0; index < kHelpPaneRowSpecs.size(); ++index)
      {
        auto const& spec = kHelpPaneRowSpecs[index];
        auto& row = result.rows[index];

        if (spec.groupId != i18n::MessageId::Count)
        {
          row.group = i18n::requiredText(textCatalog, spec.groupId);
        }

        row.shortcut = helpShortcut(keymapPlan, spec);

        if (row.shortcut.empty())
        {
          row.shortcut = spec.command;
        }

        row.description = i18n::requiredText(textCatalog, spec.descriptionId);
        result.shortcutColumns = std::max(result.shortcutColumns, cellWidth(row.shortcut));
        result.descriptionColumns = std::max(result.descriptionColumns, cellWidth(row.description));
      }

      result.footer = chromeText(textCatalog, i18n::MessageId::TuiShellHelpFooter);
      return result;
    }

    std::int32_t resolvedHelpPaneColumns(ResolvedHelpPane const& help,
                                         std::string_view const title,
                                         std::int32_t const terminalColumns)
    {
      auto const rowColumns = help.shortcutColumns + help.descriptionColumns + kHelpPaneColumnGap;
      auto const contentColumns = std::max({cellWidth(title), cellWidth(help.footer), rowColumns});

      return style::popupPanelColumnsForContent(contentColumns, terminalColumns);
    }

    HelpPaneColumnWidths helpPaneColumnWidths(ResolvedHelpPane const& help, std::int32_t const panelColumns)
    {
      auto const bodyColumns = style::popupPanelBodyColumns(panelColumns);
      auto const gap = bodyColumns > kHelpPaneColumnGap ? kHelpPaneColumnGap : 0;
      auto const availableColumns = bodyColumns - gap;
      auto const shortcutColumns = std::min(help.shortcutColumns, availableColumns / 2);
      return HelpPaneColumnWidths{
        .shortcut = shortcutColumns,
        .description = availableColumns - shortcutColumns,
        .gap = gap,
      };
    }

    ftxui::Element fixedHelpText(std::string_view const value, std::int32_t const columns)
    {
      return ftxui::text(fitCellText(ellipsizeToCellWidth(value, columns), columns)) |
             ftxui::size(ftxui::WIDTH, ftxui::EQUAL, columns);
    }

    ftxui::Element helpPaneRow(ResolvedHelpPaneRow const& row, HelpPaneColumnWidths const widths)
    {
      auto cells = ftxui::Elements{};

      if (widths.shortcut > 0)
      {
        cells.push_back(fixedHelpText(row.shortcut, widths.shortcut));
        cells.push_back(ftxui::text(std::string(static_cast<std::size_t>(widths.gap), ' ')));
      }

      cells.push_back(fixedHelpText(row.description, widths.description) | ftxui::flex);
      return ftxui::hbox(std::move(cells));
    }
  } // namespace

  ftxui::Element helpPane(i18n::MessageCatalog const& textCatalog,
                          KeymapPlan const& keymapPlan,
                          std::int32_t const terminalColumns,
                          PanelMouseRegions* const mouseRegions,
                          std::int32_t const scrollRow)
  {
    using namespace ftxui;

    auto const help = resolveHelpPane(textCatalog, keymapPlan);
    auto const title = std::string{overlayLabel(textCatalog, Overlay::Help)};
    auto const columns = resolvedHelpPaneColumns(help, title, terminalColumns);
    auto const widths = helpPaneColumnWidths(help, columns);

    auto rows = Elements{};
    rows.reserve(kHelpPaneRowSpecs.size());

    for (auto const& row : help.rows)
    {
      if (!row.group.empty())
      {
        if (!rows.empty())
        {
          rows.push_back(separator());
        }

        rows.push_back(text(ellipsizeToCellWidth(row.group, style::popupPanelBodyColumns(columns))) | bold |
                       style::accent());
      }

      rows.push_back(helpPaneRow(row, widths));
    }

    auto bodyPtr = vbox(std::move(rows));

    if (mouseRegions != nullptr)
    {
      bodyPtr = std::move(bodyPtr) | reflectLayout(mouseRegions->contentBox) | focusPosition(0, scrollRow) |
                vscroll_indicator | yframe | ftxui::reflect(mouseRegions->navigationBox) | flex;
    }

    auto panelPtr =
      style::titledPanel(
        title,
        vbox({
          (mouseRegions != nullptr ? style::scrollablePanelBody : style::panelBody)(std::move(bodyPtr)),
          style::panelBody(separator()),
          style::panelBody(text(ellipsizeToCellWidth(help.footer, style::popupPanelBodyColumns(columns))) | dim),
        })) |
      size(WIDTH, EQUAL, columns);
    return mouseRegions != nullptr ? mousePanel(std::move(panelPtr), *mouseRegions) : std::move(panelPtr);
  }
} // namespace ao::tui
