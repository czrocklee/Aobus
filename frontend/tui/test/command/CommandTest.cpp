// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"

#include "tui/input/Keymap.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>
#include <utility>

namespace ao::tui::test
{
  namespace
  {
    Command requiredCommand(std::string_view const input)
    {
      auto const optCommand = parseCommand(input);
      REQUIRE(optCommand);
      return *optCommand;
    }
  } // namespace

  TEST_CASE("Command - command parser recognizes terminal app commands")
  {
    CHECK(requiredCommand(":lists").action == CommandAction::OpenLists);
    CHECK(requiredCommand(":sidebar").action == CommandAction::TogglePinnedLists);
    CHECK(requiredCommand(":goto").action == CommandAction::OpenGoTo);
    CHECK(requiredCommand(":artist").action == CommandAction::OpenCurrentArtist);
    CHECK(requiredCommand(":album").action == CommandAction::OpenCurrentAlbum);
    CHECK(requiredCommand(":composer").action == CommandAction::OpenCurrentComposer);
    CHECK(requiredCommand(":work").action == CommandAction::OpenCurrentWork);
    CHECK(requiredCommand(":focused artist").action == CommandAction::OpenFocusedArtist);
    CHECK(requiredCommand(":focused album").action == CommandAction::OpenFocusedAlbum);
    CHECK(requiredCommand(":focused composer").action == CommandAction::OpenFocusedComposer);
    CHECK(requiredCommand(":focused work").action == CommandAction::OpenFocusedWork);
    CHECK_FALSE(parseCommand(":focused"));
    CHECK_FALSE(parseCommand(":focused track"));
    CHECK(requiredCommand(":detail").action == CommandAction::OpenDetail);
    CHECK(requiredCommand("details").action == CommandAction::OpenDetail);
    CHECK(requiredCommand(":quality").action == CommandAction::OpenQuality);
    CHECK(requiredCommand("audio").action == CommandAction::OpenQuality);
    CHECK(requiredCommand(":pipeline").action == CommandAction::OpenQuality);
    CHECK(requiredCommand(":output").action == CommandAction::OpenOutputDevices);
    CHECK(requiredCommand(":devices").action == CommandAction::OpenOutputDevices);
    CHECK(requiredCommand("outputs").action == CommandAction::OpenOutputDevices);
    CHECK(requiredCommand("device").action == CommandAction::OpenOutputDevices);
    CHECK(requiredCommand(":views").action == CommandAction::OpenPresentationPanel);

    CHECK(requiredCommand(":notifications").action == CommandAction::OpenNotifications);
    CHECK(requiredCommand("notification").action == CommandAction::OpenNotifications);

    CHECK(requiredCommand("help").action == CommandAction::ShowHelp);
    CHECK(requiredCommand(":current").action == CommandAction::RevealCurrentTrack);
    auto presentationCommand = requiredCommand(":view albums");
    CHECK(presentationCommand.action == CommandAction::SetPresentation);
    CHECK(presentationCommand.argument == "albums");
    presentationCommand = requiredCommand(":presentation tagging");
    CHECK(presentationCommand.action == CommandAction::SetPresentation);
    CHECK(presentationCommand.argument == "tagging");
    presentationCommand = requiredCommand(":PrEsEt Albums");
    CHECK(presentationCommand.action == CommandAction::SetPresentation);
    CHECK(presentationCommand.argument == "Albums");
    CHECK(requiredCommand("now").action == CommandAction::RevealCurrentTrack);
    CHECK(requiredCommand("reveal").action == CommandAction::RevealCurrentTrack);
    CHECK(requiredCommand("clear").action == CommandAction::ClearFilter);
    CHECK(requiredCommand("reload").action == CommandAction::Reload);
    CHECK(requiredCommand("refresh").action == CommandAction::Reload);
    CHECK(requiredCommand("scan").action == CommandAction::Scan);
    CHECK(requiredCommand("rescan").action == CommandAction::Scan);
    CHECK(requiredCommand("scan cancel").action == CommandAction::ScanCancel);
    CHECK(requiredCommand(":scan cancel").action == CommandAction::ScanCancel);
    CHECK(requiredCommand("select toggle").action == CommandAction::SelectToggle);
    CHECK(requiredCommand("select visual").action == CommandAction::SelectVisual);
    CHECK(requiredCommand("select all").action == CommandAction::SelectAll);
    CHECK(requiredCommand("select clear").action == CommandAction::SelectClear);
    CHECK(requiredCommand(":order up").action == CommandAction::OrderMoveUp);
    CHECK(requiredCommand(":order down").action == CommandAction::OrderMoveDown);
    CHECK(requiredCommand("order top").action == CommandAction::OrderMoveToTop);
    CHECK(requiredCommand("order bottom").action == CommandAction::OrderMoveToBottom);
    CHECK(requiredCommand(":order reset").action == CommandAction::OrderReset);
    CHECK(requiredCommand("settings").action == CommandAction::OpenSettings);
    CHECK(requiredCommand("config").action == CommandAction::OpenSettings);
    CHECK(requiredCommand("tags").action == CommandAction::EditTags);
    CHECK(requiredCommand(":list new").action == CommandAction::CreateList);
    CHECK(requiredCommand(":list FROM-filter").action == CommandAction::CreateListFromFilter);
    CHECK_FALSE(parseCommand("list from-filter extra"));
    CHECK(requiredCommand(":PlayList NEW").action == CommandAction::CreatePlaylist);
    CHECK_FALSE(parseCommand("playlist"));
    CHECK_FALSE(parseCommand("playlist new extra"));
    CHECK(requiredCommand(":playlist add").action == CommandAction::AddToPlaylist);
    CHECK(requiredCommand(":Playlist REMOVE").action == CommandAction::RemoveFromPlaylist);
    CHECK_FALSE(parseCommand("playlist add extra"));
    CHECK_FALSE(parseCommand("playlist remove extra"));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::CreatePlaylist));
    CHECK(requiredCommand("list edit").action == CommandAction::EditList);
    CHECK(requiredCommand(":list delete").action == CommandAction::DeleteList);
    CHECK_FALSE(parseCommand(":list"));
    CHECK_FALSE(parseCommand("list"));
    CHECK_FALSE(parseCommand("list new extra"));
    CHECK(requiredCommand("edit").action == CommandAction::EditProperties);
    CHECK(requiredCommand("properties").action == CommandAction::EditProperties);
    CHECK(requiredCommand("play").action == CommandAction::Play);
    CHECK(requiredCommand("pause").action == CommandAction::TogglePlayback);
    CHECK(requiredCommand("toggle").action == CommandAction::TogglePlayback);
    CHECK(requiredCommand("space").action == CommandAction::TogglePlayback);
    CHECK(requiredCommand("stop").action == CommandAction::Stop);
    CHECK(requiredCommand("quit").action == CommandAction::Quit);
    CHECK(requiredCommand("close").action == CommandAction::CloseOverlay);
    CHECK(requiredCommand(":previous").action == CommandAction::Previous);
    CHECK(requiredCommand(":next").action == CommandAction::Next);
    CHECK(requiredCommand(":shuffle").action == CommandAction::Shuffle);
    CHECK(requiredCommand(":repeat").action == CommandAction::Repeat);
    CHECK(requiredCommand(":mute").action == CommandAction::ToggleMute);
    CHECK(requiredCommand(":back").action == CommandAction::Back);
    CHECK(requiredCommand(":forward").action == CommandAction::Forward);
    CHECK_FALSE(parseCommand(":c"));
    CHECK_FALSE(parseCommand(":C"));
    CHECK_FALSE(parseCommand(":r"));
    CHECK(requiredCommand("hide").action == CommandAction::CloseOverlay);
    CHECK(requiredCommand("esc").action == CommandAction::CloseOverlay);
    CHECK(requiredCommand("  :DeViCe  ").action == CommandAction::OpenOutputDevices);
  }

  TEST_CASE("Command - command and root key actions share one relation")
  {
    constexpr auto kRelations = std::to_array<std::pair<CommandAction, KeyAction>>({
      {CommandAction::OpenLists, KeyAction::ToggleLists},
      {CommandAction::TogglePinnedLists, KeyAction::TogglePinnedLists},
      {CommandAction::OpenGoTo, KeyAction::OpenGoTo},
      {CommandAction::OpenCurrentArtist, KeyAction::OpenCurrentArtist},
      {CommandAction::OpenCurrentAlbum, KeyAction::OpenCurrentAlbum},
      {CommandAction::Back, KeyAction::WorkspaceBack},
      {CommandAction::Forward, KeyAction::WorkspaceForward},
      {CommandAction::OpenDetail, KeyAction::ToggleDetails},
      {CommandAction::OpenQuality, KeyAction::ToggleAudioPipeline},
      {CommandAction::OpenOutputDevices, KeyAction::ToggleOutputDevices},
      {CommandAction::OpenPresentationPanel, KeyAction::TogglePresentations},
      {CommandAction::OpenNotifications, KeyAction::ToggleNotifications},
      {CommandAction::ShowHelp, KeyAction::ShowHelp},
      {CommandAction::RevealCurrentTrack, KeyAction::RevealCurrentTrack},
      {CommandAction::EditQuickFilter, KeyAction::EditQuickFilter},
      {CommandAction::ClearFilter, KeyAction::ClearFilter},
      {CommandAction::Reload, KeyAction::Reload},
      {CommandAction::Scan, KeyAction::Scan},
      {CommandAction::ScanCancel, KeyAction::ScanCancel},
      {CommandAction::SelectToggle, KeyAction::SelectToggle},
      {CommandAction::SelectVisual, KeyAction::SelectVisual},
      {CommandAction::SelectAll, KeyAction::SelectAll},
      {CommandAction::SelectClear, KeyAction::SelectClear},
      {CommandAction::OrderMoveUp, KeyAction::OrderMoveUp},
      {CommandAction::OrderMoveDown, KeyAction::OrderMoveDown},
      {CommandAction::OrderMoveToTop, KeyAction::OrderMoveToTop},
      {CommandAction::OrderMoveToBottom, KeyAction::OrderMoveToBottom},
      {CommandAction::OpenSettings, KeyAction::OpenSettings},
      {CommandAction::EditProperties, KeyAction::EditProperties},
      {CommandAction::EditTags, KeyAction::EditTags},
      {CommandAction::Play, KeyAction::PlaySelection},
      {CommandAction::TogglePlayback, KeyAction::PlaybackPlayPause},
      {CommandAction::Previous, KeyAction::PlaybackPrevious},
      {CommandAction::Next, KeyAction::PlaybackNext},
      {CommandAction::Shuffle, KeyAction::PlaybackShuffle},
      {CommandAction::Repeat, KeyAction::PlaybackRepeat},
      {CommandAction::ToggleMute, KeyAction::ToggleMute},
      {CommandAction::Stop, KeyAction::PlaybackStop},
      {CommandAction::Quit, KeyAction::Quit},
    });

    for (auto const& [command, key] : kRelations)
    {
      CHECK(shortcutActionForCommand(command) == key);
      CHECK(commandActionForKeyAction(key) == command);
    }

    CHECK_FALSE(shortcutActionForCommand(CommandAction::OpenCurrentComposer));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::OpenCurrentWork));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::OpenFocusedArtist));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::OpenFocusedAlbum));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::OpenFocusedComposer));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::OpenFocusedWork));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::QuickFilter));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::CloseOverlay));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::SetPresentation));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::OrderReset));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::CreateList));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::EditList));
    CHECK_FALSE(shortcutActionForCommand(CommandAction::DeleteList));
    CHECK_FALSE(commandActionForKeyAction(KeyAction::OpenCommandPalette));
    CHECK_FALSE(commandActionForKeyAction(KeyAction::OpenQuickFilter));
    CHECK_FALSE(commandActionForKeyAction(KeyAction::PreviousSection));
  }

  TEST_CASE("Command - only explicit filter commands become quick filters")
  {
    CHECK_FALSE(parseCommand("/aimer midnight"));
    CHECK_FALSE(parseCommand("/lists"));
    CHECK_FALSE(parseCommand("/filter live acoustic"));
    CHECK_FALSE(parseCommand("unknown"));
    CHECK_FALSE(parseCommand("scan foo"));
    CHECK_FALSE(parseCommand("scan  cancel"));
    CHECK_FALSE(parseCommand("select"));
    CHECK_FALSE(parseCommand("order sideways"));
    CHECK_FALSE(parseCommand("order"));
    CHECK_FALSE(parseCommand("  "));

    CHECK(requiredCommand(" :FiLtEr  ").action == CommandAction::EditQuickFilter);
    CHECK_FALSE(parseCommand("filtering"));

    auto command = requiredCommand(":filter live acoustic");
    CHECK(command.action == CommandAction::QuickFilter);
    CHECK(command.argument == "live acoustic");

    command = requiredCommand("  :FiLtEr   Spaced Query   ");
    CHECK(command.action == CommandAction::QuickFilter);
    CHECK(command.argument == "Spaced Query");

    command = requiredCommand(":filter  artist  album");
    CHECK(command.action == CommandAction::QuickFilter);
    CHECK(command.argument == "artist  album");

    command = requiredCommand("  :view   my  presentation   ");
    CHECK(command.action == CommandAction::SetPresentation);
    CHECK(command.argument == "my  presentation");
  }
} // namespace ao::tui::test
