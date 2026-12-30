// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/input/Keymap.h"
#include <ao/i18n/MessageRef.h>

#include <ftxui/component/event.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  enum class CommandAction : std::uint8_t
  {
    QuickFilter,
    EditQuickFilter,
    OpenLists,
    TogglePinnedLists,
    OpenDetail,
    OpenQuality,
    OpenOutputDevices,
    OpenPresentationPanel,
    OpenNotifications,
    CloseOverlay,
    ShowHelp,
    OpenGoTo,
    RevealCurrentTrack,
    OpenCurrentArtist,
    OpenCurrentAlbum,
    OpenCurrentComposer,
    OpenCurrentWork,
    OpenFocusedArtist,
    OpenFocusedAlbum,
    OpenFocusedComposer,
    OpenFocusedWork,
    SetPresentation,
    SortColumn,
    ClearFilter,
    Reload,
    Scan,
    ScanCancel,
    SelectToggle,
    SelectVisual,
    SelectAll,
    SelectClear,
    OrderMoveUp,
    OrderMoveDown,
    OrderMoveToTop,
    OrderMoveToBottom,
    OrderReset,
    EditProperties,
    EditTags,
    CreateList,
    CreateListFromFilter,
    CreatePlaylist,
    AddToPlaylist,
    RemoveFromPlaylist,
    EditList,
    DeleteList,
    OpenSettings,
    Play,
    TogglePlayback,
    Stop,
    Previous,
    Next,
    Shuffle,
    Repeat,
    ToggleMute,
    Back,
    Forward,
    Quit,
  };

  struct Command final
  {
    CommandAction action = CommandAction::QuickFilter;
    std::string argument{};
  };

  inline constexpr std::string_view kQuickFilterUsage = ":filter <text>";

  struct CommandPrefixSpec final
  {
    std::string_view prefix;
    CommandAction action;
    i18n::TuiMessageId detail;
    i18n::TuiMessageId category;
    /// Related action whose current shortcut opens the picker or editor for this argument.
    std::optional<KeyAction> optShortcutAction{};
  };

  struct CommandAliasSpec final
  {
    std::string_view alias;
    /// Fixed mnemonic in the Go to menu, empty for commands outside that menu.
    std::string_view goToKey{};
    CommandAction action;
    i18n::MessageRef detail;
    i18n::TuiMessageId category;
  };

  std::span<CommandPrefixSpec const> commandPrefixSpecs();
  CommandPrefixSpec const* findCommandPrefix(std::string_view input) noexcept;
  std::span<CommandAliasSpec const> commandAliasSpecs();
  /// The root shortcut worth showing beside a command alias, when one has the same semantics.
  std::optional<KeyAction> shortcutActionForCommand(CommandAction action) noexcept;
  std::optional<CommandAction> commandActionForKeyAction(KeyAction action) noexcept;
  /// Effective direct shortcut, or the Go to menu path when no direct key is bound.
  std::string commandShortcut(KeymapPlan const& keymapPlan, CommandAction action);
  std::optional<CommandAction> listCreationAction(KeymapPlan const& keymapPlan, ftxui::Event const& event);
  std::string listCreationHint(i18n::MessageCatalog const& catalog,
                               KeymapPlan const& keymapPlan,
                               std::int32_t columns = 0);
  std::optional<Command> parseCommand(std::string_view input);
} // namespace ao::tui
