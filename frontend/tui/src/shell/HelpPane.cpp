// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/command/GoToMenu.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/input/Keymap.h"
#include "tui/shell/Render.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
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
      std::optional<i18n::MessageRef> optGroupId{};
      i18n::MessageRef descriptionId;
      std::string_view usage{};
      std::span<KeyAction const> actions{};
    };

    constexpr auto kFocusActions = std::to_array<KeyAction>({KeyAction::SwitchWorkspaceFocus});
    constexpr auto kPreviousRowActions = std::to_array<KeyAction>({KeyAction::PreviousRow});
    constexpr auto kNextRowActions = std::to_array<KeyAction>({KeyAction::NextRow});
    constexpr auto kSectionActions = std::to_array<KeyAction>({KeyAction::PreviousSection, KeyAction::NextSection});
    constexpr auto kQuickFilterActions = std::to_array<KeyAction>({KeyAction::OpenQuickFilter});
    constexpr auto kPlaybackActions =
      std::to_array<KeyAction>({KeyAction::PlaySelection, KeyAction::PlaybackPlayPause, KeyAction::PlaybackStop});
    constexpr auto kSeekBackwardActions = std::to_array<KeyAction>({KeyAction::SeekBackward});
    constexpr auto kSeekForwardActions = std::to_array<KeyAction>({KeyAction::SeekForward});
    constexpr auto kVolumeDownActions = std::to_array<KeyAction>({KeyAction::VolumeDown});
    constexpr auto kVolumeUpActions = std::to_array<KeyAction>({KeyAction::VolumeUp});
    constexpr auto kSelectionActions = std::to_array<KeyAction>(
      {KeyAction::SelectToggle, KeyAction::SelectVisual, KeyAction::SelectAll, KeyAction::SelectClear});
    constexpr auto kFocusDetailsActions = std::to_array<KeyAction>({KeyAction::FocusDetails});
    constexpr auto kResizeActions = std::to_array<KeyAction>({KeyAction::BeginPanelResize});

    constexpr auto kHelpPaneRowSpecs = std::to_array<HelpPaneRowSpec>({
      {
        .optGroupId = i18n::TuiMessageId::KeyGroupNavigation,
        .descriptionId = i18n::TuiMessageId::GoToTitle,
        .usage = ":goto",
      },
      {.descriptionId = i18n::TuiMessageId::ShellHelpCurrentTrack, .usage = ":current"},
      {.descriptionId = i18n::SharedMessageId::GoToArtist, .usage = ":artist"},
      {.descriptionId = i18n::SharedMessageId::GoToAlbum, .usage = ":album"},
      {.descriptionId = i18n::TuiMessageId::GoToComposer, .usage = ":composer"},
      {.descriptionId = i18n::TuiMessageId::GoToWork, .usage = ":work"},
      {.descriptionId = i18n::TuiMessageId::GoToFocusedArtist, .usage = ":focused artist"},
      {.descriptionId = i18n::TuiMessageId::GoToFocusedAlbum, .usage = ":focused album"},
      {.descriptionId = i18n::TuiMessageId::GoToFocusedComposer, .usage = ":focused composer"},
      {.descriptionId = i18n::TuiMessageId::GoToFocusedWork, .usage = ":focused work"},
      {.descriptionId = i18n::SharedMessageId::WorkspaceBack, .usage = ":back"},
      {.descriptionId = i18n::SharedMessageId::WorkspaceForward, .usage = ":forward"},
      {
        .optGroupId = i18n::TuiMessageId::KeyGroupBrowse,
        .descriptionId = i18n::TuiMessageId::NavigationFocus,
        .actions = kFocusActions,
      },
      {.descriptionId = i18n::TuiMessageId::SettingsPreviousRow, .actions = kPreviousRowActions},
      {.descriptionId = i18n::TuiMessageId::SettingsNextRow, .actions = kNextRowActions},
      {
        .descriptionId = i18n::TuiMessageId::ShellHelpPreviousNextGroup,
        .actions = kSectionActions,
      },
      {
        .descriptionId = i18n::TuiMessageId::ShellDetailQuickFilter,
        .usage = kQuickFilterUsage,
        .actions = kQuickFilterActions,
      },
      {.descriptionId = i18n::TuiMessageId::ShellDetailEditQuickFilter, .usage = ":filter"},
      {.descriptionId = i18n::TuiMessageId::ShellDetailClearFilter, .usage = ":clear"},
      {.descriptionId = i18n::TuiMessageId::ShellDetailSortColumn, .usage = ":sort <column-id>"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpReloadList, .usage = ":reload"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpScan, .usage = ":scan / :scan cancel"},
      {
        .optGroupId = i18n::SharedMessageId::ListManualOrder,
        .descriptionId = i18n::SharedMessageId::ListMoveUp,
        .usage = ":order up",
      },
      {.descriptionId = i18n::SharedMessageId::ListMoveDown, .usage = ":order down"},
      {.descriptionId = i18n::SharedMessageId::ListMoveToTop, .usage = ":order top"},
      {.descriptionId = i18n::SharedMessageId::ListMoveToBottom, .usage = ":order bottom"},
      {.descriptionId = i18n::SharedMessageId::ListResetOrder, .usage = ":order reset"},
      {
        .optGroupId = i18n::TuiMessageId::KeyGroupPlayback,
        .descriptionId = i18n::TuiMessageId::ShellHelpPlayback,
        .usage = ":play :pause :stop",
        .actions = kPlaybackActions,
      },
      {.descriptionId = i18n::SharedMessageId::PlaybackControlPreviousTrack, .usage = ":previous"},
      {.descriptionId = i18n::SharedMessageId::PlaybackControlNextTrack, .usage = ":next"},
      {.descriptionId = i18n::SharedMessageId::PlaybackActionToggleShuffle, .usage = ":shuffle"},
      {.descriptionId = i18n::SharedMessageId::PlaybackActionCycleRepeat, .usage = ":repeat"},
      {.descriptionId = i18n::SharedMessageId::SettingsSeekBack, .actions = kSeekBackwardActions},
      {.descriptionId = i18n::SharedMessageId::SettingsSeekForward, .actions = kSeekForwardActions},
      {.descriptionId = i18n::SharedMessageId::SettingsVolumeDown, .actions = kVolumeDownActions},
      {.descriptionId = i18n::SharedMessageId::SettingsVolumeUp, .actions = kVolumeUpActions},
      {.descriptionId = i18n::SharedMessageId::PlaybackActionToggleMute, .usage = ":mute"},
      {
        .optGroupId = i18n::TuiMessageId::KeyGroupSelection,
        .descriptionId = i18n::TuiMessageId::ShellHelpSelect,
        .usage = ":select toggle / :select visual / :select all / :select clear",
        .actions = kSelectionActions,
      },
      {.descriptionId = i18n::TuiMessageId::ShellDetailEditProperties, .usage = ":edit"},
      {.descriptionId = i18n::TuiMessageId::ShellDetailEditTags, .usage = ":tags"},
      {
        .optGroupId = i18n::TuiMessageId::KeyGroupPanels,
        .descriptionId = i18n::TuiMessageId::ShellDetailChooseList,
        .usage = ":lists",
      },
      {.descriptionId = i18n::SharedMessageId::ListNew, .usage = ":list new"},
      {.descriptionId = i18n::SharedMessageId::ListCreateFromFilter, .usage = ":list from-filter"},
      {.descriptionId = i18n::SharedMessageId::SmartListNewPlaylistTitle, .usage = ":playlist new"},
      {.descriptionId = i18n::SharedMessageId::ListAddToPlaylist, .usage = ":playlist add"},
      {.descriptionId = i18n::SharedMessageId::PlaylistRemove, .usage = ":playlist remove"},
      {.descriptionId = i18n::SharedMessageId::ListEdit, .usage = ":list edit"},
      {.descriptionId = i18n::SharedMessageId::ListDelete, .usage = ":list delete"},
      {.descriptionId = i18n::TuiMessageId::NavigationPin, .usage = ":sidebar"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpTrackDetail, .usage = ":detail"},
      {.descriptionId = i18n::TuiMessageId::DetailFocus, .actions = kFocusDetailsActions},
      {.descriptionId = i18n::TuiMessageId::PanelResize, .usage = "Shift+← / →"},
      {.descriptionId = i18n::TuiMessageId::BeginPanelResize, .actions = kResizeActions},
      {.descriptionId = i18n::TuiMessageId::ShellHelpAudioPipeline, .usage = ":pipeline"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpOutputDevice, .usage = ":output"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpChooseView, .usage = ":views"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpNotifications, .usage = ":notifications"},
      {.descriptionId = i18n::TuiMessageId::ShellHelpSwitchPresentation, .usage = ":view <id|auto>"},
      {
        .optGroupId = i18n::TuiMessageId::KeyGroupApplication,
        .descriptionId = i18n::SharedMessageId::SettingsTitle,
        .usage = ":settings",
      },
      {.descriptionId = i18n::TuiMessageId::ShellHelpQuit, .usage = ":quit"},
    });
    constexpr std::int32_t kHelpPaneColumnGap = 2;

    struct ResolvedHelpPaneRow final
    {
      std::string group{};
      std::string shortcut{};
      std::string_view description{};
      std::optional<CommandAction> optAction{};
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

    std::string helpShortcut(KeymapPlan const& keymapPlan, std::span<KeyAction const> actions)
    {
      auto result = std::string{};

      for (auto const action : actions)
      {
        auto const shortcut = keymapPlan.shortcutFor(action);

        if (shortcut.empty())
        {
          return {};
        }

        if (!result.empty())
        {
          result += " / ";
        }

        result += shortcut;
      }

      return result;
    }

    ResolvedHelpPane resolveHelpPane(i18n::MessageCatalog const& textCatalog, KeymapPlan const& keymapPlan)
    {
      auto result = ResolvedHelpPane{};
      std::size_t index = 0;

      for (auto const& spec : kHelpPaneRowSpecs)
      {
        auto& row = result.rows[index++];

        if (spec.optGroupId)
        {
          row.group = i18n::requiredText(textCatalog, *spec.optGroupId);
        }

        if (auto const optCommand = parseCommand(spec.usage); optCommand)
        {
          row.optAction = optCommand->action;
          row.shortcut = commandShortcut(keymapPlan, optCommand->action);
        }

        if (row.shortcut.empty())
        {
          row.shortcut = helpShortcut(keymapPlan, spec.actions);
        }

        if (row.shortcut.empty())
        {
          row.shortcut = spec.usage;
        }

        row.description = i18n::requiredText(textCatalog, spec.descriptionId);
        result.shortcutColumns = std::max(result.shortcutColumns, cellWidth(row.shortcut));
        result.descriptionColumns = std::max(result.descriptionColumns, cellWidth(row.description));
      }

      result.footer = i18n::requiredFormat(textCatalog, i18n::TuiMessageId::ShellHelpFooter, {{"closeKey", "Esc"}});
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

    ftxui::Element helpPaneRow(i18n::MessageCatalog const& catalog,
                               ResolvedHelpPaneRow const& row,
                               HelpPaneColumnWidths const widths)
    {
      auto cells = ftxui::Elements{};

      if (widths.shortcut > 0)
      {
        cells.push_back(fixedHelpText(row.shortcut, widths.shortcut));
        cells.push_back(ftxui::text(std::string(static_cast<std::size_t>(widths.gap), ' ')));
      }

      auto const description = commandLabelForWidth(catalog, row.optAction, row.description, widths.description);
      cells.push_back(fixedHelpText(description, widths.description) | ftxui::flex);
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

        rows.push_back(text(ellipsizeToCellWidth(row.group, style::popupPanelBodyColumns(columns))) | style::accent());
      }

      rows.push_back(helpPaneRow(textCatalog, row, widths));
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
          style::panelBody(text(ellipsizeToCellWidth(help.footer, style::popupPanelBodyColumns(columns)))),
        })) |
      size(WIDTH, EQUAL, columns);
    return mouseRegions != nullptr ? mousePanel(std::move(panelPtr), *mouseRegions) : std::move(panelPtr);
  }
} // namespace ao::tui
