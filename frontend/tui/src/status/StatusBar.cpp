// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/status/StatusBar.h"

#include "tui/command/CompletionHitRegions.h"
#include "tui/command/GoToMenu.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/common/TextField.h"
#include "tui/input/Keymap.h"
#include "tui/playback/PlaybackPanel.h"
#include "tui/shell/PanelResize.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusActionHitRegion.h"
#include "tui/track/TrackDetailLines.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    constexpr std::int32_t kExpandedWorkspaceHintColumns = 100;
    constexpr std::int32_t kActivityFrameColumns = 4;
    constexpr std::int32_t kMinimumActivityColumns = kActivityFrameColumns + 1;

    void clearStatusHitRegions(StatusBarViewState const& state)
    {
      if (state.navigationSearchBox != nullptr)
      {
        *state.navigationSearchBox = kEmptyMouseBox;
      }

      if (state.settingsButtonBox != nullptr)
      {
        *state.settingsButtonBox = kEmptyMouseBox;
      }

      if (state.actionHitRegions != nullptr)
      {
        state.actionHitRegions->clear();
      }

      if (state.cancelSelectionBox != nullptr)
      {
        *state.cancelSelectionBox = kEmptyMouseBox;
      }

      if (state.goToHitRegions != nullptr)
      {
        *state.goToHitRegions = {};
      }
    }

    ftxui::Element statusAction(ftxui::Element elementPtr, KeyAction action, StatusBarViewState const& state)
    {
      if (state.actionHitRegions != nullptr)
      {
        state.actionHitRegions->push_back(StatusActionHitRegion{.action = action});
        elementPtr = std::move(elementPtr) | ftxui::reflect(state.actionHitRegions->back().box);
      }

      return elementPtr;
    }

    std::string_view workspaceShortcut(KeymapPlan const& keymapPlan,
                                       KeyAction const action,
                                       bool const hasTrackSelection)
    {
      if (!hasTrackSelection && (action == KeyAction::PlaySelection || action == KeyAction::EditTags))
      {
        return {};
      }

      return keymapPlan.shortcutFor(action);
    }

    std::int32_t workspaceInputColumns(i18n::MessageCatalog const& textCatalog, KeymapPlan const& keymapPlan)
    {
      auto const filterKey = keymapPlan.shortcutFor(KeyAction::OpenQuickFilter);
      auto const key = filterKey.empty() ? keymapPlan.shortcutFor(KeyAction::OpenCommandPalette) : filterKey;
      auto const label = i18n::requiredText(
        textCatalog, filterKey.empty() ? i18n::TuiMessageId::ShellStatusCommand : i18n::TuiMessageId::ShellFilterLabel);
      return key.empty() ? 0 : cellWidth(key) + 1 + cellWidth(label);
    }

    std::int32_t reservedInputColumns(KeyAction const action,
                                      KeymapPlan const& keymapPlan,
                                      std::int32_t const inputColumns)
    {
      auto const beforeInput =
        action == KeyAction::PlaySelection ||
        (action == KeyAction::SwitchWorkspaceFocus && keymapPlan.shortcutFor(KeyAction::OpenQuickFilter).empty());
      return beforeInput && inputColumns > 0 ? inputColumns + 3 : 0;
    }

    ftxui::Element workspaceShortcuts(i18n::MessageCatalog const& textCatalog,
                                      StatusBarViewState const& state,
                                      KeymapPlan const& keymapPlan,
                                      std::int32_t availableColumns,
                                      std::int32_t const inputColumns)
    {
      using namespace ftxui;
      auto parts = Elements{};
      auto contextPtr = text("");

      auto appendSeparator = [&]
      {
        if (!parts.empty())
        {
          parts.push_back(style::mutedSeparator());
        }
      };

      auto appendChip = [&](KeyAction action, std::string_view const key, std::string_view const label)
      {
        if (key.empty())
        {
          return;
        }

        auto const columns = cellWidth(key) + 1 + cellWidth(label) + (parts.empty() ? 0 : 3);

        if (columns + reservedInputColumns(action, keymapPlan, inputColumns) > availableColumns)
        {
          return;
        }

        availableColumns -= columns;
        appendSeparator();
        parts.push_back(statusAction(style::shortcutChip(key, label), action, state));
      };

      auto const appendActionChip = [&](KeyAction const action, std::string_view const label)
      { appendChip(action, workspaceShortcut(keymapPlan, action, state.hasTrackSelection), label); };

      auto const focusKey =
        state.navigationDocked ? keymapPlan.shortcutFor(KeyAction::SwitchWorkspaceFocus) : std::string_view{};
      auto const focusLabel = i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellStatusLists);
      auto const focusColumns = focusKey.empty() ? 0 : cellWidth(focusKey) + 1 + cellWidth(focusLabel) + 3;

      auto const filterLabel = i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellFilterLabel);

      if (state.filterDraft.empty())
      {
        appendActionChip(KeyAction::PlaySelection, i18n::requiredText(textCatalog, i18n::TuiMessageId::StatusPlay));
        appendActionChip(KeyAction::OpenQuickFilter, filterLabel);
      }
      else
      {
        availableColumns -= focusColumns;
        auto const clearKey = keymapPlan.shortcutFor(KeyAction::ClearFilter);
        auto const clearLabel = i18n::requiredText(textCatalog,
                                                   state.terminalColumns < kExpandedWorkspaceHintColumns
                                                     ? i18n::TuiMessageId::StatusClear
                                                     : i18n::TuiMessageId::ShellDetailClearFilter);
        auto const clearColumns = clearKey.empty() ? 0 : cellWidth(clearKey) + 1 + cellWidth(clearLabel) + 3;
        auto const filterShortcut = keymapPlan.shortcutFor(KeyAction::EditQuickFilter);
        auto const filterKey = filterShortcut.empty() ? filterLabel : filterShortcut;
        auto const valueColumns = std::max(1, availableColumns - clearColumns - cellWidth(filterKey) - 1);
        auto const value = state.filterInvalid ? "! " + state.filterDraft : state.filterDraft;
        appendChip(KeyAction::EditQuickFilter, filterKey, ellipsizeToCellWidth(value, valueColumns));
        appendChip(KeyAction::ClearFilter, clearKey, clearLabel);

        if (availableColumns > 0)
        {
          parts.push_back(text(" "));
          --availableColumns;
        }

        contextPtr = hbox(std::move(parts));
        parts = Elements{};
        availableColumns += focusColumns;
      }

      appendChip(KeyAction::SwitchWorkspaceFocus, focusKey, focusLabel);

      appendActionChip(
        KeyAction::OpenCommandPalette, i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellStatusCommand));

      appendActionChip(KeyAction::OpenGoTo, i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToStatus));

      if (!state.navigationDocked)
      {
        appendActionChip(KeyAction::ToggleLists, i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellStatusLists));
      }

      if (state.navigationDocked || (state.shell != nullptr && state.shell->isDetailVisible()))
      {
        appendActionChip(
          KeyAction::BeginPanelResize, i18n::requiredText(textCatalog, i18n::TuiMessageId::PanelResizeStatus));
      }

      appendActionChip(KeyAction::EditTags, i18n::requiredText(textCatalog, i18n::SharedMessageId::TrackFieldTags));

      if (state.terminalColumns >= kExpandedWorkspaceHintColumns)
      {
        appendActionChip(
          KeyAction::TogglePresentations, i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellStatusView));
        appendActionChip(
          KeyAction::ToggleDetails, i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellStatusDetail));

        if (state.shell != nullptr && state.shell->isDetailVisible())
        {
          appendActionChip(KeyAction::FocusDetails, i18n::requiredText(textCatalog, i18n::TuiMessageId::DetailFocus));
        }
      }

      return hbox({std::move(contextPtr), filler(), hbox(std::move(parts))});
    }

    ftxui::Element workspaceEntryPoints(i18n::MessageCatalog const& textCatalog,
                                        StatusBarViewState const& state,
                                        KeymapPlan const& keymapPlan)
    {
      using namespace ftxui;

      auto settingsPtr = style::shortcutChip(keymapPlan.shortcutFor(KeyAction::OpenSettings),
                                             i18n::requiredText(textCatalog, i18n::SharedMessageId::SettingsTitle));

      if (state.settingsHovered)
      {
        settingsPtr = std::move(settingsPtr) | style::buttonHover();
      }

      if (state.settingsButtonBox != nullptr)
      {
        settingsPtr = std::move(settingsPtr) | reflect(*state.settingsButtonBox);
      }

      auto entryPoints = Elements{std::move(settingsPtr)};
      auto const helpShortcut = keymapPlan.shortcutFor(KeyAction::ShowHelp);

      if (!helpShortcut.empty())
      {
        entryPoints.push_back(style::mutedSeparator());
        entryPoints.push_back(statusAction(
          style::shortcutChip(helpShortcut, i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellDetailHelp)),
          KeyAction::ShowHelp,
          state));
      }

      return hbox(std::move(entryPoints));
    }
    ftxui::Element visualSelectionStatus(i18n::MessageCatalog const& textCatalog,
                                         StatusBarViewState const& state,
                                         KeymapPlan const& keymapPlan)
    {
      using namespace ftxui;

      if (state.activityStatusBox != nullptr)
      {
        *state.activityStatusBox = kEmptyMouseBox;
      }

      auto parts = Elements{
        text(i18n::requiredText(textCatalog, i18n::TuiMessageId::LibraryVisualMode)) | style::accent(),
        filler(),
      };
      auto const keepKey = keymapPlan.shortcutFor(KeyAction::SelectVisual);

      if (!keepKey.empty())
      {
        parts.push_back(style::mutedSeparator());
        parts.push_back(statusAction(
          style::shortcutChip(keepKey, i18n::requiredText(textCatalog, i18n::TuiMessageId::StatusKeepMarks)),
          KeyAction::SelectVisual,
          state));
      }

      parts.push_back(style::mutedSeparator());
      auto cancelPtr =
        style::shortcutChip("Esc", i18n::requiredText(textCatalog, i18n::TuiMessageId::StatusCancelRange));

      if (state.cancelSelectionBox != nullptr)
      {
        cancelPtr = std::move(cancelPtr) | reflect(*state.cancelSelectionBox);
      }

      parts.push_back(std::move(cancelPtr));
      return hbox(std::move(parts));
    }

    std::string_view narrowActivityMarker(uimodel::ActivityStatusKind const kind)
    {
      switch (kind)
      {
        case uimodel::ActivityStatusKind::Processing: return "…";
        case uimodel::ActivityStatusKind::Warning: return "!";
        case uimodel::ActivityStatusKind::Error: return "X";
        case uimodel::ActivityStatusKind::Info:
        case uimodel::ActivityStatusKind::Idle: return {};
      }

      return {};
    }

    ftxui::Element activityStatusSlot(StatusBarViewState const& state,
                                      std::int32_t const minColumns = style::kClassicStatusSlotColumns)
    {
      using namespace ftxui;

      auto const& compact = state.activityStatus->compact;
      auto const marker = narrowActivityMarker(compact.kind);
      auto const narrow =
        minColumns > 0 && minColumns < kActivityFrameColumns + cellWidth(activityKindLabel(compact.kind));
      auto bodyPtr = narrow && !marker.empty() ? text(marker) | bold : activityCompactLine(compact);

      if (state.activityStatusHovered)
      {
        bodyPtr = std::move(bodyPtr) | style::buttonHover();
      }

      auto slotPtr = style::statusSlot(std::move(bodyPtr), minColumns);

      if (state.activityStatusBox != nullptr)
      {
        slotPtr = std::move(slotPtr) | reflect(*state.activityStatusBox);
      }

      return slotPtr;
    }

    bool isWarningOrError(uimodel::ActivityStatusKind const kind)
    {
      return kind == uimodel::ActivityStatusKind::Warning || kind == uimodel::ActivityStatusKind::Error;
    }

    std::int32_t warningSlotColumns(ftxui::Element const& slotPtr,
                                    std::int32_t const available,
                                    std::int32_t const fallback)
    {
      slotPtr->ComputeRequirement();
      auto const width = slotPtr->requirement().min_x;
      return width <= available ? std::max(width, fallback) : fallback;
    }

    ftxui::Element workspaceStatus(i18n::MessageCatalog const& textCatalog,
                                   StatusBarViewState const& state,
                                   KeymapPlan const& keymapPlan)
    {
      using namespace ftxui;
      constexpr std::int32_t kMaximumActivityColumns = 36;
      auto entryPointsPtr = workspaceEntryPoints(textCatalog, state, keymapPlan);
      entryPointsPtr->ComputeRequirement();
      auto const workspaceColumns = std::max(0, state.terminalColumns - entryPointsPtr->requirement().min_x - 4);
      auto activityPtr = ftxui::Element{};
      std::int32_t activityColumns = 0;
      std::int32_t inputColumns = 0;

      if (hasVisibleActivity(state.activityStatus))
      {
        auto const narrowFilter = !state.filterDraft.empty() && state.terminalColumns < kExpandedWorkspaceHintColumns;

        if (!narrowFilter && workspaceColumns >= kMinimumActivityColumns)
        {
          activityColumns = std::clamp(workspaceColumns / 3, kMinimumActivityColumns, kMaximumActivityColumns);
          activityPtr = activityStatusSlot(state, activityColumns);

          if (state.filterDraft.empty() && isWarningOrError(state.activityStatus->compact.kind))
          {
            inputColumns = workspaceInputColumns(textCatalog, keymapPlan);
            activityColumns = warningSlotColumns(activityPtr, workspaceColumns - inputColumns, activityColumns);
          }

          activityPtr = std::move(activityPtr) | size(WIDTH, EQUAL, activityColumns);
        }
        else if (auto const marker = narrowActivityMarker(state.activityStatus->compact.kind);
                 !marker.empty() && workspaceColumns >= 16)
        {
          activityColumns = 3;
          activityPtr = statusAction(text(std::format(" {} ", marker)) | bold, KeyAction::ToggleNotifications, state);

          if (state.activityStatusHovered)
          {
            activityPtr = std::move(activityPtr) | style::buttonHover();
          }

          if (state.activityStatusBox != nullptr)
          {
            activityPtr = std::move(activityPtr) | reflect(*state.activityStatusBox);
          }
        }

        if (activityPtr == nullptr && state.activityStatusBox != nullptr)
        {
          *state.activityStatusBox = kEmptyMouseBox;
        }
      }

      auto parts = Elements{};

      if (activityPtr != nullptr)
      {
        parts.push_back(std::move(activityPtr));
      }

      parts.push_back(text(" "));
      parts.push_back(
        workspaceShortcuts(textCatalog, state, keymapPlan, workspaceColumns - activityColumns, inputColumns) | flex);
      parts.push_back(style::mutedSeparator());
      parts.push_back(std::move(entryPointsPtr));
      return hbox(std::move(parts));
    }

    std::string playbackModeLabel(i18n::MessageCatalog const& catalog, PlaybackModeChoice const choice)
    {
      auto const optPreset = playbackModePreset(choice.shuffle, choice.repeat);
      return optPreset ? i18n::requiredFormat(
                           catalog, i18n::SharedMessageId::PlaybackMode, {{"mode", optPreset->labelSelector}})
                       : std::string{};
    }

    ftxui::Element playbackModeStatus(i18n::MessageCatalog const& catalog, StatusBarViewState const& state)
    {
      using namespace ftxui;
      auto const& mode = *state.hoveredPlaybackMode;
      auto const current = playbackModeLabel(catalog, {.shuffle = mode.shuffle, .repeat = mode.repeat});

      if (current.empty())
      {
        return nullptr;
      }

      auto const next = playbackModeLabel(catalog, nextPlaybackMode(mode.shuffle, mode.repeat));
      auto const fullHint =
        i18n::requiredFormat(catalog, i18n::TuiMessageId::PlaybackModeHint, {{"current", current}, {"next", next}});
      auto const availableActivityColumns =
        hasVisibleActivity(state.activityStatus)
          ? std::min(style::kClassicStatusSlotColumns, std::max(0, state.terminalColumns - cellWidth(current) - 3))
          : 0;
      auto const activityColumns = availableActivityColumns >= kMinimumActivityColumns ? availableActivityColumns : 0;
      auto const columns = std::max(0, state.terminalColumns - activityColumns);
      auto const hint = cellWidth(fullHint) <= columns ? fullHint : current;
      auto activityPtr = text("");

      if (activityColumns > 0)
      {
        activityPtr = activityStatusSlot(state, activityColumns) | size(WIDTH, EQUAL, activityColumns);
      }
      else if (state.activityStatusBox != nullptr)
      {
        *state.activityStatusBox = kEmptyMouseBox;
      }

      return hbox({std::move(activityPtr), filler(), text(ellipsizeToCellWidth(hint, columns))});
    }

    ftxui::Element panelResizeStatus(i18n::MessageCatalog const& textCatalog,
                                     StatusBarViewState const& state,
                                     bool const hasActivity,
                                     PanelDivider const divider)
    {
      using namespace ftxui;
      auto const target =
        i18n::requiredText(textCatalog,
                           divider == PanelDivider::Navigation ? i18n::TuiMessageId::ShellOverlayLists
                                                               : i18n::TuiMessageId::ShellStatusDetail);
      auto const columns = std::max(
        0, state.terminalColumns - (hasActivity ? style::kClassicStatusSlotColumns : 0) - cellWidth(target) - 2);
      auto const fullHint = i18n::requiredText(textCatalog, i18n::TuiMessageId::PanelResizeKeys);
      auto const hint = cellWidth(fullHint) <= columns
                          ? fullHint
                          : i18n::requiredText(textCatalog, i18n::TuiMessageId::PanelResizeKeysCompact);
      return hbox({
        hasActivity ? activityStatusSlot(state, 0) | xflex : filler() | xflex,
        text(target) | style::accent(),
        text("  "),
        text(ellipsizeToCellWidth(hint, columns)),
      });
    }

    ftxui::Element detailStatus(i18n::MessageCatalog const& textCatalog,
                                StatusBarViewState const& state,
                                bool const hasActivity,
                                KeymapPlan const& keymap)
    {
      using namespace ftxui;
      static auto const kPaneKeys = []
      {
        auto keys = std::vector{
          Event::ArrowLeft,
          Event::ArrowRight,
          Event::Return,
          Event::Character('j'),
          Event::Character('k'),
          Event::CtrlK,
        };

        for (std::size_t index = 0; index < kTrackCreditShortcutCount; ++index)
        {
          keys.push_back(Event::Character(std::to_string(index + 1)));
        }

        return keys;
      }();

      auto hintColumns = std::max(0, state.terminalColumns - (hasActivity ? style::kClassicStatusSlotColumns : 0));
      auto const compact = i18n::requiredText(textCatalog, i18n::TuiMessageId::DetailKeysCompact);
      auto parts = Elements{hasActivity ? activityStatusSlot(state, 0) | xflex : filler() | xflex};

      if (state.hasTrackSelection)
      {
        auto const compactColumns = cellWidth(compact);
        auto const appendEdit = [&](KeyAction const action, i18n::SharedMessageId const id)
        {
          auto const key = keymap.shortcutFor(action, kPaneKeys);
          auto const label = i18n::requiredText(textCatalog, id);
          auto const columns = cellWidth(key) + 1 + cellWidth(label) + 3;

          if (!key.empty() && columns + compactColumns <= hintColumns)
          {
            parts.push_back(statusAction(style::shortcutChip(key, label), action, state));
            parts.push_back(style::mutedSeparator());
            hintColumns -= columns;
          }
        };
        appendEdit(KeyAction::EditProperties, i18n::SharedMessageId::TrackPropertiesTitle);
        appendEdit(KeyAction::EditTags, i18n::SharedMessageId::TrackFieldTags);
      }

      auto const full = i18n::requiredText(textCatalog, i18n::TuiMessageId::DetailKeys);
      parts.push_back(text(ellipsizeToCellWidth(cellWidth(full) <= hintColumns ? full : compact, hintColumns)));
      return hbox(std::move(parts));
    }

    ftxui::Element navigationStatus(i18n::MessageCatalog const& catalog,
                                    StatusBarViewState const& state,
                                    bool const hasActivity,
                                    KeymapPlan const& keymap)
    {
      using namespace ftxui;
      auto hints = Elements{};
      auto const title = i18n::requiredText(catalog, i18n::TuiMessageId::ShellOverlayLists);
      auto availableColumns = std::max(0, state.terminalColumns - cellWidth(title) - 2);

      auto const unavailable = std::to_array({
        Event::ArrowLeft,
        Event::ArrowRight,
        Event::Return,
        Event::Character("j"),
        Event::Character("k"),
        Event::Character("/"),
      });
      auto const returnKey = state.navigationSearching
                               ? std::string_view{"Tab"}
                               : keymap.shortcutFor(KeyAction::SwitchWorkspaceFocus, unavailable);

      if (!returnKey.empty() && returnKey != "Esc")
      {
        auto const hint = i18n::requiredFormat(catalog, i18n::TuiMessageId::NavigationReturn, {{"key", returnKey}});
        hints.push_back(text(hint));
        hints.push_back(style::mutedSeparator());
        availableColumns = std::max(0, availableColumns - cellWidth(hint) - 3);
      }

      if (!state.navigationSearching)
      {
        auto const searchLabel = i18n::requiredText(catalog, i18n::TuiMessageId::NavigationSearch);
        auto searchPtr = text(searchLabel);
        availableColumns = std::max(0, availableColumns - cellWidth(searchLabel) - 3);

        if (state.navigationSearchBox != nullptr)
        {
          searchPtr = std::move(searchPtr) | reflect(*state.navigationSearchBox);
        }

        hints.push_back(std::move(searchPtr));
        hints.push_back(style::mutedSeparator());
      }

      auto keys = std::string{};

      if (state.navigationSearching)
      {
        keys = i18n::requiredText(catalog, i18n::TuiMessageId::ListSearchHint);
      }
      else
      {
        // The pane keeps the workspace's Edit key, so the hint names the key
        // that reaches it after the pane's own movement, open, and delete
        // keys, and drops the verb when none does.
        auto const paneKeys = std::to_array({
          Event::ArrowUp,
          Event::ArrowDown,
          Event::ArrowLeft,
          Event::ArrowRight,
          Event::PageUp,
          Event::PageDown,
          Event::Home,
          Event::End,
          Event::Return,
          Event::Escape,
          Event::Delete,
          Event::Character("j"),
          Event::Character("k"),
          Event::Character("/"),
        });
        auto const editKey = keymap.shortcutFor(KeyAction::EditProperties, paneKeys);
        keys = i18n::requiredFormat(
          catalog,
          i18n::TuiMessageId::NavigationKeys,
          {{"edit", editKey.empty() ? std::string_view{"none"} : std::string_view{"shown"}}, {"editKey", editKey}});
      }

      auto activityPtr = hasActivity ? activityStatusSlot(state) : filler();

      if (hasActivity)
      {
        auto const reserved = state.navigationSearching || !isWarningOrError(state.activityStatus->compact.kind)
                                ? style::kClassicStatusSlotColumns
                                : warningSlotColumns(activityPtr, availableColumns, style::kClassicStatusSlotColumns);
        availableColumns = std::max(0, availableColumns - reserved);
      }

      hints.push_back(text(ellipsizeToCellWidth(keys, availableColumns)));
      return hbox({
        std::move(activityPtr) | xflex,
        text(title) | style::accent(),
        text("  "),
        hbox(std::move(hints)),
      });
    }
  } // namespace

  std::string_view activityKindLabel(uimodel::ActivityStatusKind const kind)
  {
    switch (kind)
    {
      case uimodel::ActivityStatusKind::Processing: return "work";
      case uimodel::ActivityStatusKind::Info: return "info";
      case uimodel::ActivityStatusKind::Warning: return "warn";
      case uimodel::ActivityStatusKind::Error: return "error";
      case uimodel::ActivityStatusKind::Idle: return "idle";
    }

    return "info";
  }

  uimodel::ActivityStatusKind activityKindForSeverity(rt::NotificationSeverity const severity)
  {
    switch (severity)
    {
      case rt::NotificationSeverity::Info: return uimodel::ActivityStatusKind::Info;
      case rt::NotificationSeverity::Warning: return uimodel::ActivityStatusKind::Warning;
      case rt::NotificationSeverity::Error: return uimodel::ActivityStatusKind::Error;
    }

    return uimodel::ActivityStatusKind::Info;
  }

  std::string activityProgressRail(double const fraction, std::int32_t const columns)
  {
    if (columns <= 0)
    {
      return {};
    }

    auto const clamped = std::clamp(fraction, 0.0, 1.0);
    auto const filled = static_cast<std::int32_t>(std::lround(clamped * static_cast<double>(columns)));
    auto rail = std::string{};
    rail.reserve(static_cast<std::size_t>(columns) + 2U);
    rail.push_back('[');
    rail.append(static_cast<std::size_t>(std::clamp(filled, 0, columns)), '=');
    rail.append(static_cast<std::size_t>(std::max(0, columns - filled)), '-');
    rail.push_back(']');
    return rail;
  }

  ftxui::Element activityCompactLine(uimodel::ActivityCompactState const& compact)
  {
    auto parts = ftxui::Elements{ftxui::text(" "), ftxui::text(compact.text)};

    if (compact.optProgressFraction)
    {
      parts.push_back(ftxui::text(" "));
      parts.push_back(ftxui::text(activityProgressRail(*compact.optProgressFraction, 8)));
    }

    if (compact.hasDetails)
    {
      parts.push_back(ftxui::text(" …"));
    }
    else if (compact.dismissible)
    {
      parts.push_back(ftxui::text(" ×"));
    }

    return ftxui::hbox({
      ftxui::text(activityKindLabel(compact.kind)) | ftxui::bold,
      ftxui::hbox(std::move(parts)) | ftxui::xflex_shrink,
    });
  }

  bool hasVisibleActivity(uimodel::ActivityStatusViewState const* const state) noexcept
  {
    return state != nullptr && state->compact.kind != uimodel::ActivityStatusKind::Idle && !state->compact.text.empty();
  }

  ftxui::Element statusBar(i18n::MessageCatalog const& textCatalog,
                           StatusBarViewState const& state,
                           KeymapPlan const& keymapPlan)
  {
    using namespace ftxui;

    clearStatusHitRegions(state);

    auto const hasActivity = hasVisibleActivity(state.activityStatus);
    auto const fallbackShell = ShellInteractionModel{};
    auto const& shell = state.shell == nullptr ? fallbackShell : *state.shell;

    if (shell.inputMode() == ShellInputMode::QuickFilter)
    {
      if (state.activityStatusBox != nullptr)
      {
        *state.activityStatusBox = kEmptyMouseBox;
      }

      return hbox({
               text("/ ") | style::accent(),
               textFieldValue(
                 shell.inputField(), state.inputHitRegions == nullptr ? nullptr : &state.inputHitRegions->inputOrigin) |
                 bold | flex | (state.inputHitRegions == nullptr ? nothing : reflect(state.inputHitRegions->inputBox)),
             }) |
             clear_under;
    }

    if (shell.overlay() == Overlay::GoTo)
    {
      if (state.activityStatusBox != nullptr)
      {
        *state.activityStatusBox = kEmptyMouseBox;
      }

      return goToHintBar(textCatalog, state.goToState, state.terminalColumns, state.goToHitRegions);
    }

    if (!hasActivity && state.activityStatusBox != nullptr)
    {
      *state.activityStatusBox = kEmptyMouseBox;
    }

    if (state.optResizingDivider && !shell.isInputActive() && shell.overlay() == Overlay::None)
    {
      return panelResizeStatus(textCatalog, state, hasActivity, *state.optResizingDivider);
    }

    auto const navigationInputActive = shell.isNavigationFocused() && state.navigationSearching;

    if (state.hoveredPlaybackMode != nullptr && !state.visualSelectionActive && !navigationInputActive &&
        !shell.isInputActive() && shell.overlay() == Overlay::None)
    {
      if (auto modeStatusPtr = playbackModeStatus(textCatalog, state); modeStatusPtr != nullptr)
      {
        return modeStatusPtr;
      }
    }

    if (shell.isDetailFocused() && !shell.isInputActive() && !isModalOverlay(shell.overlay()))
    {
      return detailStatus(textCatalog, state, hasActivity, keymapPlan);
    }

    if (shell.isNavigationFocused() && !shell.isInputActive() && !isModalOverlay(shell.overlay()))
    {
      return navigationStatus(textCatalog, state, hasActivity, keymapPlan);
    }

    if (state.visualSelectionActive && !isModalOverlay(shell.overlay()))
    {
      return visualSelectionStatus(textCatalog, state, keymapPlan);
    }

    if (auto const overlay = shell.overlay(); overlay != Overlay::None)
    {
      return hasActivity ? hbox({activityStatusSlot(state), filler()}) : filler();
    }

    return workspaceStatus(textCatalog, state, keymapPlan);
  }
} // namespace ao::tui
