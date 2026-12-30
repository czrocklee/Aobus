// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"

#include "tui/common/TextCell.h"
#include "tui/input/Keymap.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/utility/String.h>

#include <ftxui/component/event.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ao::tui
{
  namespace
  {
    struct ListCreationKey final
    {
      char key;
      CommandAction action;
      i18n::TuiMessageId label;
    };

    constexpr auto kListCreationKeys = std::to_array<ListCreationKey>({
      {.key = 'N', .action = CommandAction::CreateList, .label = i18n::TuiMessageId::ListNewHint},
      {.key = 'f', .action = CommandAction::CreateListFromFilter, .label = i18n::TuiMessageId::ListFromFilterHint},
      {.key = 'P', .action = CommandAction::CreatePlaylist, .label = i18n::TuiMessageId::ListPlaylistHint},
    });

    constexpr auto kPrefixCommands = std::to_array<CommandPrefixSpec>({
      {
        .prefix = "filter ",
        .action = CommandAction::QuickFilter,
        .detail = i18n::TuiMessageId::ShellDetailQuickFilter,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
        .optShortcutAction = KeyAction::OpenQuickFilter,
      },
      {
        .prefix = "presentation ",
        .action = CommandAction::SetPresentation,
        .detail = i18n::TuiMessageId::ShellDetailTrackView,
        .category = i18n::TuiMessageId::ShellCategoryView,
        .optShortcutAction = KeyAction::TogglePresentations,
      },
      {
        .prefix = "preset ",
        .action = CommandAction::SetPresentation,
        .detail = i18n::TuiMessageId::ShellDetailTrackView,
        .category = i18n::TuiMessageId::ShellCategoryView,
      },
      {
        .prefix = "view ",
        .action = CommandAction::SetPresentation,
        .detail = i18n::TuiMessageId::ShellDetailTrackView,
        .category = i18n::TuiMessageId::ShellCategoryView,
      },
      {
        .prefix = "sort ",
        .action = CommandAction::SortColumn,
        .detail = i18n::TuiMessageId::ShellDetailSortColumn,
        .category = i18n::TuiMessageId::ShellCategoryView,
      },
    });

    constexpr auto kAliasCommands = std::to_array<CommandAliasSpec>({
      {
        .alias = "sidebar",
        .action = CommandAction::TogglePinnedLists,
        .detail = i18n::TuiMessageId::NavigationPin,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "lists",
        .action = CommandAction::OpenLists,
        .detail = i18n::TuiMessageId::ShellDetailChooseList,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "detail",
        .action = CommandAction::OpenDetail,
        .detail = i18n::TuiMessageId::ShellDetailTrackDetail,
        .category = i18n::TuiMessageId::ShellCategoryTrack,
      },
      {
        .alias = "details",
        .action = CommandAction::OpenDetail,
        .detail = i18n::TuiMessageId::ShellDetailTrackDetail,
        .category = i18n::TuiMessageId::ShellCategoryTrack,
      },
      {
        .alias = "quality",
        .action = CommandAction::OpenQuality,
        .detail = i18n::TuiMessageId::ShellDetailAudioPipeline,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "audio",
        .action = CommandAction::OpenQuality,
        .detail = i18n::TuiMessageId::ShellDetailAudioPipeline,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "pipeline",
        .action = CommandAction::OpenQuality,
        .detail = i18n::TuiMessageId::ShellDetailAudioPipeline,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "output",
        .action = CommandAction::OpenOutputDevices,
        .detail = i18n::TuiMessageId::ShellDetailOutputDevice,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "outputs",
        .action = CommandAction::OpenOutputDevices,
        .detail = i18n::TuiMessageId::ShellDetailOutputDevice,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "device",
        .action = CommandAction::OpenOutputDevices,
        .detail = i18n::TuiMessageId::ShellDetailOutputDevice,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "devices",
        .action = CommandAction::OpenOutputDevices,
        .detail = i18n::TuiMessageId::ShellDetailOutputDevice,
        .category = i18n::TuiMessageId::ShellCategoryAudio,
      },
      {
        .alias = "views",
        .action = CommandAction::OpenPresentationPanel,
        .detail = i18n::TuiMessageId::ShellDetailChooseView,
        .category = i18n::TuiMessageId::ShellCategoryView,
      },
      {
        .alias = "notifications",
        .action = CommandAction::OpenNotifications,
        .detail = i18n::TuiMessageId::ShellDetailNotificationCenter,
        .category = i18n::TuiMessageId::ShellCategoryStatus,
      },
      {
        .alias = "notification",
        .action = CommandAction::OpenNotifications,
        .detail = i18n::TuiMessageId::ShellDetailNotificationCenter,
        .category = i18n::TuiMessageId::ShellCategoryStatus,
      },
      {
        .alias = "close",
        .action = CommandAction::CloseOverlay,
        .detail = i18n::TuiMessageId::ShellDetailCloseOverlay,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "hide",
        .action = CommandAction::CloseOverlay,
        .detail = i18n::TuiMessageId::ShellDetailCloseOverlay,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "esc",
        .action = CommandAction::CloseOverlay,
        .detail = i18n::TuiMessageId::ShellDetailCloseOverlay,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "help",
        .action = CommandAction::ShowHelp,
        .detail = i18n::TuiMessageId::ShellDetailHelp,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "goto",
        .action = CommandAction::OpenGoTo,
        .detail = i18n::TuiMessageId::GoToTitle,
        .category = i18n::TuiMessageId::KeyGroupNavigation,
      },
      {
        .alias = "current",
        .goToKey = "t",
        .action = CommandAction::RevealCurrentTrack,
        .detail = i18n::TuiMessageId::ShellDetailNowPlaying,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "artist",
        .goToKey = "a",
        .action = CommandAction::OpenCurrentArtist,
        .detail = i18n::SharedMessageId::GoToArtist,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "album",
        .goToKey = "b",
        .action = CommandAction::OpenCurrentAlbum,
        .detail = i18n::SharedMessageId::GoToAlbum,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "now",
        .action = CommandAction::RevealCurrentTrack,
        .detail = i18n::TuiMessageId::ShellDetailNowPlaying,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "reveal",
        .action = CommandAction::RevealCurrentTrack,
        .detail = i18n::TuiMessageId::ShellDetailNowPlaying,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "filter",
        .action = CommandAction::EditQuickFilter,
        .detail = i18n::TuiMessageId::ShellDetailEditQuickFilter,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "clear",
        .action = CommandAction::ClearFilter,
        .detail = i18n::TuiMessageId::ShellDetailClearFilter,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "reload",
        .action = CommandAction::Reload,
        .detail = i18n::TuiMessageId::ShellDetailReloadList,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "refresh",
        .action = CommandAction::Reload,
        .detail = i18n::TuiMessageId::ShellDetailReloadList,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "scan",
        .action = CommandAction::Scan,
        .detail = i18n::TuiMessageId::ShellDetailScan,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "rescan",
        .action = CommandAction::Scan,
        .detail = i18n::TuiMessageId::ShellDetailScan,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "scan cancel",
        .action = CommandAction::ScanCancel,
        .detail = i18n::TuiMessageId::ShellDetailScanCancel,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "select toggle",
        .action = CommandAction::SelectToggle,
        .detail = i18n::TuiMessageId::ShellDetailSelectToggle,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "select visual",
        .action = CommandAction::SelectVisual,
        .detail = i18n::TuiMessageId::ShellDetailSelectVisual,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "select all",
        .action = CommandAction::SelectAll,
        .detail = i18n::TuiMessageId::ShellDetailSelectAll,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "select clear",
        .action = CommandAction::SelectClear,
        .detail = i18n::TuiMessageId::ShellDetailSelectClear,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "order up",
        .action = CommandAction::OrderMoveUp,
        .detail = i18n::SharedMessageId::ListMoveUp,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "order down",
        .action = CommandAction::OrderMoveDown,
        .detail = i18n::SharedMessageId::ListMoveDown,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "order top",
        .action = CommandAction::OrderMoveToTop,
        .detail = i18n::SharedMessageId::ListMoveToTop,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "order bottom",
        .action = CommandAction::OrderMoveToBottom,
        .detail = i18n::SharedMessageId::ListMoveToBottom,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "order reset",
        .action = CommandAction::OrderReset,
        .detail = i18n::SharedMessageId::ListResetOrder,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "settings",
        .action = CommandAction::OpenSettings,
        .detail = i18n::SharedMessageId::SettingsTitle,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "config",
        .action = CommandAction::OpenSettings,
        .detail = i18n::SharedMessageId::SettingsTitle,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "edit",
        .action = CommandAction::EditProperties,
        .detail = i18n::TuiMessageId::ShellDetailEditProperties,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "tags",
        .action = CommandAction::EditTags,
        .detail = i18n::TuiMessageId::ShellDetailEditTags,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "list new",
        .action = CommandAction::CreateList,
        .detail = i18n::SharedMessageId::ListNew,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "list from-filter",
        .action = CommandAction::CreateListFromFilter,
        .detail = i18n::SharedMessageId::ListCreateFromFilter,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "list edit",
        .action = CommandAction::EditList,
        .detail = i18n::SharedMessageId::ListEdit,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "list delete",
        .action = CommandAction::DeleteList,
        .detail = i18n::SharedMessageId::ListDelete,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "properties",
        .action = CommandAction::EditProperties,
        .detail = i18n::TuiMessageId::ShellDetailEditProperties,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "play",
        .action = CommandAction::Play,
        .detail = i18n::TuiMessageId::ShellDetailPlay,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "pause",
        .action = CommandAction::TogglePlayback,
        .detail = i18n::TuiMessageId::ShellDetailPause,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "toggle",
        .action = CommandAction::TogglePlayback,
        .detail = i18n::TuiMessageId::ShellDetailTogglePlayback,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "space",
        .action = CommandAction::TogglePlayback,
        .detail = i18n::TuiMessageId::ShellDetailTogglePlayback,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "stop",
        .action = CommandAction::Stop,
        .detail = i18n::TuiMessageId::ShellDetailStop,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "previous",
        .action = CommandAction::Previous,
        .detail = i18n::SharedMessageId::PlaybackControlPreviousTrack,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "next",
        .action = CommandAction::Next,
        .detail = i18n::SharedMessageId::PlaybackControlNextTrack,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "shuffle",
        .action = CommandAction::Shuffle,
        .detail = i18n::SharedMessageId::PlaybackActionToggleShuffle,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "repeat",
        .action = CommandAction::Repeat,
        .detail = i18n::SharedMessageId::PlaybackActionCycleRepeat,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "mute",
        .action = CommandAction::ToggleMute,
        .detail = i18n::SharedMessageId::PlaybackActionToggleMute,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "back",
        .goToKey = "[",
        .action = CommandAction::Back,
        .detail = i18n::SharedMessageId::WorkspaceBack,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "forward",
        .goToKey = "]",
        .action = CommandAction::Forward,
        .detail = i18n::SharedMessageId::WorkspaceForward,
        .category = i18n::TuiMessageId::ShellCategoryUi,
      },
      {
        .alias = "quit",
        .action = CommandAction::Quit,
        .detail = i18n::TuiMessageId::ShellDetailQuit,
        .category = i18n::TuiMessageId::ShellCategoryApp,
      },
      {
        .alias = "composer",
        .goToKey = "c",
        .action = CommandAction::OpenCurrentComposer,
        .detail = i18n::TuiMessageId::GoToComposer,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "work",
        .goToKey = "w",
        .action = CommandAction::OpenCurrentWork,
        .detail = i18n::TuiMessageId::GoToWork,
        .category = i18n::TuiMessageId::ShellCategoryPlayback,
      },
      {
        .alias = "focused artist",
        .goToKey = "A",
        .action = CommandAction::OpenFocusedArtist,
        .detail = i18n::TuiMessageId::GoToFocusedArtist,
        .category = i18n::TuiMessageId::ShellCategoryTrack,
      },
      {
        .alias = "focused album",
        .goToKey = "B",
        .action = CommandAction::OpenFocusedAlbum,
        .detail = i18n::TuiMessageId::GoToFocusedAlbum,
        .category = i18n::TuiMessageId::ShellCategoryTrack,
      },
      {
        .alias = "focused composer",
        .goToKey = "C",
        .action = CommandAction::OpenFocusedComposer,
        .detail = i18n::TuiMessageId::GoToFocusedComposer,
        .category = i18n::TuiMessageId::ShellCategoryTrack,
      },
      {
        .alias = "focused work",
        .goToKey = "W",
        .action = CommandAction::OpenFocusedWork,
        .detail = i18n::TuiMessageId::GoToFocusedWork,
        .category = i18n::TuiMessageId::ShellCategoryTrack,
      },
      {
        .alias = "playlist new",
        .action = CommandAction::CreatePlaylist,
        .detail = i18n::SharedMessageId::SmartListNewPlaylistTitle,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "playlist add",
        .action = CommandAction::AddToPlaylist,
        .detail = i18n::SharedMessageId::ListAddToPlaylist,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
      {
        .alias = "playlist remove",
        .action = CommandAction::RemoveFromPlaylist,
        .detail = i18n::SharedMessageId::PlaylistRemove,
        .category = i18n::TuiMessageId::ShellCategoryLibrary,
      },
    });

    struct CommandKeyAction final
    {
      CommandAction command = CommandAction::Quit;
      KeyAction key = KeyAction::Quit;
    };

    constexpr auto kCommandKeyActions = std::to_array<CommandKeyAction>({
      {.command = CommandAction::OpenLists, .key = KeyAction::ToggleLists},
      {.command = CommandAction::TogglePinnedLists, .key = KeyAction::TogglePinnedLists},
      {.command = CommandAction::OpenDetail, .key = KeyAction::ToggleDetails},
      {.command = CommandAction::OpenQuality, .key = KeyAction::ToggleAudioPipeline},
      {.command = CommandAction::OpenOutputDevices, .key = KeyAction::ToggleOutputDevices},
      {.command = CommandAction::OpenPresentationPanel, .key = KeyAction::TogglePresentations},
      {.command = CommandAction::OpenNotifications, .key = KeyAction::ToggleNotifications},
      {.command = CommandAction::ShowHelp, .key = KeyAction::ShowHelp},
      {.command = CommandAction::OpenGoTo, .key = KeyAction::OpenGoTo},
      {.command = CommandAction::OpenCurrentArtist, .key = KeyAction::OpenCurrentArtist},
      {.command = CommandAction::OpenCurrentAlbum, .key = KeyAction::OpenCurrentAlbum},
      {.command = CommandAction::Back, .key = KeyAction::WorkspaceBack},
      {.command = CommandAction::Forward, .key = KeyAction::WorkspaceForward},
      {.command = CommandAction::RevealCurrentTrack, .key = KeyAction::RevealCurrentTrack},
      {.command = CommandAction::EditQuickFilter, .key = KeyAction::EditQuickFilter},
      {.command = CommandAction::ClearFilter, .key = KeyAction::ClearFilter},
      {.command = CommandAction::Reload, .key = KeyAction::Reload},
      {.command = CommandAction::Scan, .key = KeyAction::Scan},
      {.command = CommandAction::ScanCancel, .key = KeyAction::ScanCancel},
      {.command = CommandAction::SelectToggle, .key = KeyAction::SelectToggle},
      {.command = CommandAction::SelectVisual, .key = KeyAction::SelectVisual},
      {.command = CommandAction::SelectAll, .key = KeyAction::SelectAll},
      {.command = CommandAction::SelectClear, .key = KeyAction::SelectClear},
      {.command = CommandAction::OrderMoveUp, .key = KeyAction::OrderMoveUp},
      {.command = CommandAction::OrderMoveDown, .key = KeyAction::OrderMoveDown},
      {.command = CommandAction::OrderMoveToTop, .key = KeyAction::OrderMoveToTop},
      {.command = CommandAction::OrderMoveToBottom, .key = KeyAction::OrderMoveToBottom},
      {.command = CommandAction::OpenSettings, .key = KeyAction::OpenSettings},
      {.command = CommandAction::EditProperties, .key = KeyAction::EditProperties},
      {.command = CommandAction::EditTags, .key = KeyAction::EditTags},
      {.command = CommandAction::Play, .key = KeyAction::PlaySelection},
      {.command = CommandAction::TogglePlayback, .key = KeyAction::PlaybackPlayPause},
      {.command = CommandAction::Stop, .key = KeyAction::PlaybackStop},
      {.command = CommandAction::Previous, .key = KeyAction::PlaybackPrevious},
      {.command = CommandAction::Next, .key = KeyAction::PlaybackNext},
      {.command = CommandAction::Shuffle, .key = KeyAction::PlaybackShuffle},
      {.command = CommandAction::Repeat, .key = KeyAction::PlaybackRepeat},
      {.command = CommandAction::ToggleMute, .key = KeyAction::ToggleMute},
      {.command = CommandAction::Quit, .key = KeyAction::Quit},
    });
  } // namespace

  std::optional<CommandAction> listCreationAction(KeymapPlan const& keymapPlan, ftxui::Event const& event)
  {
    for (auto const& binding : kListCreationKeys)
    {
      if (event == ftxui::Event::Character(binding.key) && !keymapPlan.actionFor(event))
      {
        return binding.action;
      }
    }

    return std::nullopt;
  }

  std::string listCreationHint(i18n::MessageCatalog const& catalog,
                               KeymapPlan const& keymapPlan,
                               std::int32_t const columns)
  {
    auto hint = std::string{};
    std::int32_t lineColumns = 0;

    for (auto const& binding : kListCreationKeys)
    {
      if (keymapPlan.actionFor(ftxui::Event::Character(binding.key)))
      {
        continue;
      }

      auto item = std::format("{} {}", binding.key, i18n::requiredText(catalog, binding.label));

      if (columns > 0)
      {
        item = ellipsizeToCellWidth(item, columns);
      }

      auto const itemColumns = cellWidth(item);

      if (!hint.empty())
      {
        auto const wrap = columns > 0 && lineColumns + 2 + itemColumns > columns;
        hint += wrap ? "\n" : "  ";
        lineColumns = wrap ? 0 : lineColumns + 2;
      }

      hint += item;
      lineColumns += itemColumns;
    }

    return hint;
  }

  std::span<CommandPrefixSpec const> commandPrefixSpecs()
  {
    return kPrefixCommands;
  }

  CommandPrefixSpec const* findCommandPrefix(std::string_view const input) noexcept
  {
    for (auto const& spec : kPrefixCommands)
    {
      if (utility::isEqualIgnoringAsciiCase(input.substr(0, spec.prefix.size()), spec.prefix))
      {
        return &spec;
      }
    }

    return nullptr;
  }

  std::span<CommandAliasSpec const> commandAliasSpecs()
  {
    return kAliasCommands;
  }

  std::optional<KeyAction> shortcutActionForCommand(CommandAction const action) noexcept
  {
    for (auto const& relation : kCommandKeyActions)
    {
      if (relation.command == action)
      {
        return relation.key;
      }
    }

    return std::nullopt;
  }

  std::optional<CommandAction> commandActionForKeyAction(KeyAction const action) noexcept
  {
    for (auto const& relation : kCommandKeyActions)
    {
      if (relation.key == action)
      {
        return relation.command;
      }
    }

    return std::nullopt;
  }

  std::string commandShortcut(KeymapPlan const& keymapPlan, CommandAction const action)
  {
    if (auto const optAction = shortcutActionForCommand(action); optAction)
    {
      if (auto const direct = keymapPlan.shortcutFor(*optAction); !direct.empty())
      {
        return std::string{direct};
      }
    }

    auto const prefix = keymapPlan.shortcutFor(KeyAction::OpenGoTo);

    if (!prefix.empty())
    {
      for (auto const& spec : commandAliasSpecs())
      {
        if (spec.action == action && !spec.goToKey.empty())
        {
          return std::string{prefix} + " " + std::string{spec.goToKey};
        }
      }
    }

    return {};
  }

  std::optional<Command> parseCommand(std::string_view input)
  {
    auto value = utility::trim(input);

    if (value.starts_with(':'))
    {
      value = utility::trim(value.substr(1));
    }

    if (auto const* spec = findCommandPrefix(value); spec != nullptr)
    {
      auto const argument = utility::trim(value.substr(spec->prefix.size()));
      return Command{
        .action = spec->action,
        .argument = spec->action == CommandAction::SortColumn ? utility::toLower(argument) : std::string{argument},
      };
    }

    for (auto const& spec : kAliasCommands)
    {
      if (utility::isEqualIgnoringAsciiCase(value, spec.alias))
      {
        return Command{.action = spec.action};
      }
    }

    return std::nullopt;
  }
} // namespace ao::tui
