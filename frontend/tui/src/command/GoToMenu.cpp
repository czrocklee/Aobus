// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/command/GoToMenu.h"

#include "tui/command/Command.h"
#include "tui/command/GoToMenuHitRegions.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/presentation/TrackPresentationText.h>
#include <ao/uimodel/library/track/TrackNavigation.h>

#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ao::tui
{
  namespace
  {
    std::string_view emptySubject(i18n::MessageCatalog const& catalog, bool const focused)
    {
      return i18n::requiredText(
        catalog, focused ? i18n::SharedMessageId::TrackNoSelection : i18n::SharedMessageId::LibraryNoCurrentTrack);
    }

    std::string subjectHeading(i18n::MessageCatalog const& catalog, GoToMenuState const& state, bool const focused)
    {
      auto const& subject = focused ? state.focused : state.nowPlaying;
      auto const label = focused ? i18n::TuiMessageId::GoToFocusedTrack : i18n::TuiMessageId::GoToNowPlaying;
      auto title = std::string{i18n::requiredText(catalog, label)};
      title.append(" · ");

      if (focused ? state.focusedStale : state.nowPlayingStale)
      {
        title.append(i18n::requiredText(catalog, i18n::TuiMessageId::GoToUnavailable));
      }
      else if (subject.trackId == kInvalidTrackId)
      {
        title.append(emptySubject(catalog, focused));
      }
      else if (focused && subject.missingFromLibrary)
      {
        title.append(i18n::requiredText(catalog, i18n::TuiMessageId::GoToTrackMissing));
      }
      else if (subject.title.empty())
      {
        title.append(
          i18n::requiredFormat(catalog, i18n::SharedMessageId::TrackFallback, {{"id", subject.trackId.raw()}}));
      }
      else
      {
        title.append(flattenCellText(subject.title));
      }

      return title;
    }

    std::string_view shortLabel(i18n::MessageCatalog const& catalog, CommandAliasSpec const& command)
    {
      if (auto const optMetadata = goToMetadata(command.action); optMetadata)
      {
        return uimodel::trackFieldLabel(catalog, optMetadata->field);
      }

      switch (command.action)
      {
        case CommandAction::RevealCurrentTrack:
          return i18n::requiredText(catalog, i18n::TuiMessageId::ShellCategoryTrack);
        case CommandAction::Back: return i18n::requiredText(catalog, i18n::TuiMessageId::GoToBack);
        case CommandAction::Forward: return i18n::requiredText(catalog, i18n::TuiMessageId::GoToForward);
        default: return i18n::requiredText(catalog, command.detail);
      }
    }

    std::string_view fieldValue(i18n::MessageCatalog const& catalog,
                                uimodel::TrackNavigationSubject const& subject,
                                rt::TrackField const field)
    {
      auto const value = [&](std::string_view text, i18n::SharedMessageId fallback)
      { return text.empty() ? i18n::requiredText(catalog, fallback) : text; };

      switch (field)
      {
        case rt::TrackField::Artist: return value(subject.artist, i18n::SharedMessageId::MissingTrackArtist);
        case rt::TrackField::Album: return value(subject.album, i18n::SharedMessageId::MissingTrackAlbum);
        case rt::TrackField::Composer: return value(subject.composer, i18n::SharedMessageId::MissingTrackComposer);
        case rt::TrackField::Work: return value(subject.work, i18n::SharedMessageId::MissingTrackWork);
        default: return {};
      }
    }
  } // namespace

  std::string GoToMetadata::unavailableReason(i18n::MessageCatalog const& catalog,
                                              uimodel::TrackNavigationSubject const& subject) const
  {
    if (subject.trackId == kInvalidTrackId)
    {
      return std::string{emptySubject(catalog, focused)};
    }

    if (subject.missingFromLibrary)
    {
      return std::string{i18n::requiredText(catalog, i18n::TuiMessageId::GoToTrackMissing)};
    }

    auto reason = i18n::TuiMessageId::GoToUnavailable;

    switch (field)
    {
      case rt::TrackField::Artist: reason = i18n::TuiMessageId::GoToNoArtist; break;
      case rt::TrackField::Composer: reason = i18n::TuiMessageId::GoToNoComposer; break;
      case rt::TrackField::Work: reason = i18n::TuiMessageId::GoToNoWork; break;
      default: break;
    }

    return std::string{i18n::requiredText(catalog, reason)};
  }

  std::optional<GoToMetadata> goToMetadata(CommandAction const action)
  {
    using enum CommandAction;

    switch (action)
    {
      case OpenCurrentArtist: return GoToMetadata{.field = rt::TrackField::Artist, .focused = false};
      case OpenCurrentAlbum: return GoToMetadata{.field = rt::TrackField::Album, .focused = false};
      case OpenCurrentComposer: return GoToMetadata{.field = rt::TrackField::Composer, .focused = false};
      case OpenCurrentWork: return GoToMetadata{.field = rt::TrackField::Work, .focused = false};
      case OpenFocusedArtist: return GoToMetadata{.field = rt::TrackField::Artist, .focused = true};
      case OpenFocusedAlbum: return GoToMetadata{.field = rt::TrackField::Album, .focused = true};
      case OpenFocusedComposer: return GoToMetadata{.field = rt::TrackField::Composer, .focused = true};
      case OpenFocusedWork: return GoToMetadata{.field = rt::TrackField::Work, .focused = true};
      default: return std::nullopt;
    }
  }

  std::string_view commandLabelForWidth(i18n::MessageCatalog const& catalog,
                                        std::optional<CommandAction> const optAction,
                                        std::string_view const label,
                                        std::int32_t const columns)
  {
    if (auto const optMetadata = optAction ? goToMetadata(*optAction) : std::nullopt;
        optMetadata && cellWidth(label) > columns)
    {
      return uimodel::trackFieldLabel(catalog, optMetadata->field);
    }

    return label;
  }

  std::span<CommandAliasSpec const> goToCommands()
  {
    static auto const kCommands = []
    {
      auto result = std::vector<CommandAliasSpec>{};

      for (auto const& command : commandAliasSpecs())
      {
        if (!command.goToKey.empty())
        {
          result.push_back(command);
        }
      }

      std::ranges::stable_partition(
        result,
        [](CommandAliasSpec const& command)
        { return command.action != CommandAction::Back && command.action != CommandAction::Forward; });
      return result;
    }();
    return kCommands;
  }

  bool canActivateGoTo(GoToMenuState const& state, CommandAction const action)
  {
    if (auto const optMetadata = goToMetadata(action); optMetadata)
    {
      auto const& subject = optMetadata->focused ? state.focused : state.nowPlaying;
      return !std::holds_alternative<std::monostate>(subject.target(optMetadata->field));
    }

    switch (action)
    {
      case CommandAction::RevealCurrentTrack: return state.nowPlaying.canRevealTrack();
      case CommandAction::Back: return state.canGoBack;
      case CommandAction::Forward: return state.canGoForward;
      default: return false;
    }
  }

  ftxui::Element goToHintBar(i18n::MessageCatalog const& textCatalog,
                             GoToMenuState const& state,
                             std::int32_t const columns,
                             GoToMenuHitRegions* const hitRegions)
  {
    using namespace ftxui;

    if (hitRegions != nullptr)
    {
      *hitRegions = {.state = state};
    }

    auto const commands = goToCommands();
    auto fixedColumns = cellWidth("Esc");

    if (columns < fixedColumns)
    {
      return filler() | clear_under;
    }

    // Reserve Escape, then admit only whole suffixes and their separators.
    auto visibleCommands = commands.first(0);
    auto const separatorColumns = cellWidth(" · ");

    for (auto const& command : commands)
    {
      auto const optionColumns = cellWidth(command.goToKey) + separatorColumns;

      if (optionColumns > columns - fixedColumns)
      {
        break;
      }

      fixedColumns += optionColumns;
      visibleCommands = commands.first(visibleCommands.size() + 1);
    }

    auto const playing = i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToNowPlaying);
    auto const focused = i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToFocusedTrack);
    auto const cancel = i18n::requiredText(textCatalog, i18n::SharedMessageId::CommonCancel);
    auto const headingsWidth = cellWidth(playing) + cellWidth(focused) + 4;
    auto const showHeadings = visibleCommands.size() == commands.size() && headingsWidth <= columns - fixedColumns;
    auto labelColumns = cellWidth(cancel) + 1;

    for (auto const& command : visibleCommands)
    {
      labelColumns += cellWidth(shortLabel(textCatalog, command)) + 1;
    }

    auto const showLabels = labelColumns <= columns - fixedColumns - (showHeadings ? headingsWidth : 0);
    auto const chip = [showLabels](std::string_view key, std::string_view label)
    { return showLabels ? style::shortcutChip(key, label) : text(key) | style::accent(); };
    auto parts = Elements{filler() | xflex};

    for (auto const& command : visibleCommands)
    {
      if (command.action != CommandAction::RevealCurrentTrack)
      {
        auto const boundary =
          command.action == CommandAction::OpenFocusedArtist || command.action == CommandAction::Back;
        parts.push_back(text(boundary ? " │ " : " · ") | dim);
      }

      if (showHeadings &&
          (command.action == CommandAction::RevealCurrentTrack || command.action == CommandAction::OpenFocusedArtist))
      {
        parts.push_back(text(command.action == CommandAction::RevealCurrentTrack ? playing : focused) | bold);
        parts.push_back(text(": "));
      }

      auto chipPtr = chip(command.goToKey, shortLabel(textCatalog, command));

      if (!canActivateGoTo(state, command.action))
      {
        chipPtr = std::move(chipPtr) | dim;
      }

      if (hitRegions != nullptr)
      {
        hitRegions->rows.push_back({.action = command.action});
        chipPtr = std::move(chipPtr) | reflect(hitRegions->rows.back().box);
      }

      parts.push_back(std::move(chipPtr));
    }

    if (!visibleCommands.empty())
    {
      parts.push_back(text(" │ ") | dim);
    }

    auto cancelPtr = chip("Esc", cancel);

    if (hitRegions != nullptr)
    {
      cancelPtr = std::move(cancelPtr) | reflect(hitRegions->cancelBox);
    }

    parts.push_back(std::move(cancelPtr));
    return hbox(std::move(parts)) | clear_under;
  }

  ftxui::Element goToMenu(i18n::MessageCatalog const& textCatalog,
                          GoToMenuState const& state,
                          std::string_view const prefix,
                          std::int32_t const selected,
                          std::int32_t const columns,
                          GoToMenuHitRegions* const hitRegions)
  {
    using namespace ftxui;

    if (hitRegions != nullptr)
    {
      *hitRegions = {.state = state};
    }

    auto const bodyColumns = style::popupPanelBodyColumns(columns);
    auto rows = Elements{};
    auto const heading = [&](bool focused)
    { rows.push_back(text(ellipsizeToCellWidth(subjectHeading(textCatalog, state, focused), bodyColumns)) | bold); };
    heading(false);
    std::int32_t index = 0;

    for (auto const& command : goToCommands())
    {
      if (command.action == CommandAction::OpenFocusedArtist)
      {
        rows.push_back(separator());
        heading(true);
      }
      else if (command.action == CommandAction::Back)
      {
        rows.push_back(separator());
        rows.push_back(
          text(ellipsizeToCellWidth(i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToHistory), bodyColumns)) |
          bold);
      }

      auto const enabled = canActivateGoTo(state, command.action);
      auto label = std::string{command.goToKey} + (enabled ? "  " : " – ");

      if (auto const optMetadata = goToMetadata(command.action); optMetadata)
      {
        auto const& subject = optMetadata->focused ? state.focused : state.nowPlaying;
        label.append(uimodel::trackFieldLabel(textCatalog, optMetadata->field));

        if (subject.canRevealTrack() || (subject.missingFromLibrary && !optMetadata->focused))
        {
          label.append(" · ").append(flattenCellText(fieldValue(textCatalog, subject, optMetadata->field)));
        }
      }
      else
      {
        auto const detail = command.action == CommandAction::RevealCurrentTrack
                              ? i18n::TuiMessageId::ShellHelpCurrentTrack
                              : command.detail;
        label.append(i18n::requiredText(textCatalog, detail));
      }

      auto rowPtr = text(fitCellTextEllipsized(label, bodyColumns));

      if (selected == index)
      {
        rowPtr = std::move(rowPtr) | style::selected() | focus;
      }

      if (!enabled)
      {
        rowPtr = std::move(rowPtr) | dim;
      }

      if (hitRegions != nullptr)
      {
        hitRegions->rows.push_back({.action = command.action});
        rowPtr = std::move(rowPtr) | reflect(hitRegions->rows.back().box);
      }

      rows.push_back(std::move(rowPtr));
      ++index;
    }

    rows.push_back(separator());
    rows.push_back(
      text(ellipsizeToCellWidth(i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToHint), bodyColumns)));
    return style::titledPanel(i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToTitle),
                              style::scrollablePanelBody(vbox(std::move(rows)) | vscroll_indicator | yframe),
                              {.rightTitle = prefix.empty() ? ":goto" : prefix}) |
           size(WIDTH, EQUAL, columns);
  }
} // namespace ao::tui
