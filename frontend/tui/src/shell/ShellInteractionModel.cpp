// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/shell/ShellInteractionModel.h"

#include "tui/command/CommandCompletionResult.h"
#include "tui/input/Keymap.h"
#include "tui/shell/ShellInputDraft.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/String.h>

#include <ftxui/component/event.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace ao::tui
{
  void ShellInteractionModel::setNavigationPinned(bool const pinned) noexcept
  {
    _navigationPinned = pinned;

    if (!pinned && isNavigationFocused())
    {
      focusTracks();
    }
  }

  void ShellInteractionModel::focusNavigation() noexcept
  {
    _workspaceFocus = WorkspaceFocus::Lists;
  }

  void ShellInteractionModel::reconcileNavigationLayout(bool const canDock) noexcept
  {
    if (!_navigationPinned || !canDock)
    {
      if (isNavigationFocused())
      {
        focusTracks();
      }

      return;
    }

    if (_overlay == Overlay::ListChooser)
    {
      closeOverlay();
      focusNavigation();
    }
  }

  void ShellInteractionModel::toggleNavigation(bool const canDock) noexcept
  {
    if (!_navigationPinned || !canDock)
    {
      focusTracks();

      if (_overlay == Overlay::ListChooser)
      {
        closeOverlay();
      }
      else
      {
        openOverlay(Overlay::ListChooser);
      }

      return;
    }

    focusNavigation();
  }

  void ShellInteractionModel::toggleNavigationPin() noexcept
  {
    setNavigationPinned(!_navigationPinned);

    if (_navigationPinned)
    {
      focusNavigation();
    }
  }

  void ShellInteractionModel::switchWorkspaceFocus(bool const canDock) noexcept
  {
    if (isNavigationFocused() || isDetailFocused())
    {
      focusTracks();
    }
    else if (_navigationPinned && canDock)
    {
      focusNavigation();
    }
  }

  bool isModalOverlay(Overlay const overlay) noexcept
  {
    switch (overlay)
    {
      case Overlay::None: return false;
      case Overlay::QualityPanel:
      case Overlay::OutputDevices:
      case Overlay::PresentationPanel:
      case Overlay::Notifications:
      case Overlay::Help:
      case Overlay::ListChooser:
      case Overlay::GoTo: return true;
    }

    return true;
  }

  std::string_view overlayLabel(i18n::MessageCatalog const& textCatalog, Overlay const overlay)
  {
    switch (overlay)
    {
      case Overlay::None: return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayTracks);
      case Overlay::QualityPanel: return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayPipeline);
      case Overlay::OutputDevices: return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayOutput);
      case Overlay::PresentationPanel: return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayViews);
      case Overlay::Notifications:
        return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayNotifications);
      case Overlay::Help: return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayHelp);
      case Overlay::ListChooser: return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayLists);
      case Overlay::GoTo: return i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToTitle);
    }

    return i18n::requiredText(textCatalog, i18n::TuiMessageId::ShellOverlayTracks);
  }

  std::string overlayHint(i18n::MessageCatalog const& textCatalog, KeymapPlan const& keymapPlan, Overlay const overlay)
  {
    switch (overlay)
    {
      case Overlay::None:
      case Overlay::Notifications:
      case Overlay::Help: return {};
      case Overlay::ListChooser:
      {
        auto const unavailable = std::to_array({
          ftxui::Event::Return,
          ftxui::Event::Character("j"),
          ftxui::Event::Character("k"),
          ftxui::Event::Character("/"),
        });
        auto const pinKey = keymapPlan.shortcutFor(KeyAction::TogglePinnedLists, unavailable);
        return i18n::requiredFormat(textCatalog,
                                    i18n::TuiMessageId::ShellHintLists,
                                    {
                                      {"toggleState", "unbound"},
                                      {"toggleKey", ""},
                                      {"pinState", pinKey.empty() ? "unbound" : "bound"},
                                      {"pinKey", pinKey},
                                      {"openKey", "Enter"},
                                      {"closeKey", "Esc"},
                                    });
      }
      case Overlay::QualityPanel:
        return i18n::requiredFormat(textCatalog,
                                    i18n::TuiMessageId::ShellHintPipeline,
                                    {{"toggleState", "unbound"}, {"toggleKey", ""}, {"closeKey", "Esc"}});
      case Overlay::OutputDevices:
      case Overlay::PresentationPanel:
      {
        auto const id =
          overlay == Overlay::OutputDevices ? i18n::TuiMessageId::ShellHintOutput : i18n::TuiMessageId::ShellHintViews;
        return i18n::requiredFormat(
          textCatalog,
          id,
          {{"toggleState", "unbound"}, {"toggleKey", ""}, {"selectKey", "Enter"}, {"closeKey", "Esc"}});
      }
      case Overlay::GoTo: return std::string{i18n::requiredText(textCatalog, i18n::TuiMessageId::GoToHint)};
    }

    return {};
  }

  bool ShellInteractionModel::isInputActive() const noexcept
  {
    return _inputMode != ShellInputMode::None;
  }

  ShellInputMode ShellInteractionModel::inputMode() const noexcept
  {
    return _inputMode;
  }

  ShellInputDraft ShellInteractionModel::inputSnapshot() const
  {
    return {.text = _input.value(), .syntax = _filterSyntax};
  }

  bool ShellInteractionModel::tryEditInput(ftxui::Event const& event)
  {
    auto const previous = _input.cursor();
    bool const edited = _input.tryApplyEvent(event);

    if (edited || _input.cursor() != previous)
    {
      clearCommandCompletion();
    }

    if (edited)
    {
      markInputEdited();
    }

    return edited;
  }

  void ShellInteractionModel::loadInput(ShellInputDraft draft, InputState const state)
  {
    _input.reset(std::move(draft.text));
    _filterSyntax = draft.syntax;
    _inputState = state;
    clearCommandCompletion();
  }

  void ShellInteractionModel::markInputEdited()
  {
    if (_filterSyntax == uimodel::TrackFilterSyntax::Expression && utility::trim(_input.value()).empty())
    {
      _filterSyntax = uimodel::TrackFilterSyntax::Auto;
    }

    _inputState = InputState::Edited;
    _optHistoryIndex.reset();
  }

  bool ShellInteractionModel::tryMoveInputCursor(std::int32_t const column)
  {
    if (!_input.tryMoveToCell(column))
    {
      return false;
    }

    clearCommandCompletion();
    return true;
  }

  void ShellInteractionModel::rememberInput()
  {
    if (_input.empty())
    {
      return;
    }

    constexpr std::size_t kHistoryLimit = 50;
    auto& entries = _inputMode == ShellInputMode::Command ? _commandHistory : _filterHistory;
    auto draft = inputSnapshot();
    std::erase(entries, draft);
    entries.push_back(std::move(draft));

    if (entries.size() > kHistoryLimit)
    {
      entries.erase(entries.begin());
    }
  }

  bool ShellInteractionModel::tryMoveInputHistory(std::int32_t const delta)
  {
    auto const& entries = _inputMode == ShellInputMode::Command ? _commandHistory : _filterHistory;

    if (entries.empty() || (delta >= 0 && !_optHistoryIndex))
    {
      return false;
    }

    if (!_optHistoryIndex)
    {
      _historyDraft = inputSnapshot();
      _optHistoryIndex = entries.size();
    }

    auto const next = std::clamp(
      static_cast<std::int64_t>(*_optHistoryIndex) + delta, std::int64_t{0}, static_cast<std::int64_t>(entries.size()));

    if (std::cmp_equal(next, *_optHistoryIndex))
    {
      return false;
    }

    _optHistoryIndex = static_cast<std::size_t>(next);
    loadInput(*_optHistoryIndex == entries.size() ? _historyDraft : entries[*_optHistoryIndex], InputState::Edited);
    return true;
  }

  bool ShellInteractionModel::shouldApplyFilterOnEnter() const noexcept
  {
    return _inputState != InputState::Prefilled || isCompletionNavigated();
  }

  std::optional<CommandCompletionResult> const& ShellInteractionModel::commandCompletion() const noexcept
  {
    return _completion.result();
  }

  CommandCompletionItem const* ShellInteractionModel::selectedCommandCompletion() const noexcept
  {
    auto const& result = commandCompletion();
    return result ? &result->items[static_cast<std::size_t>(commandCompletionSelection())] : nullptr;
  }

  bool ShellInteractionModel::isCommandPrefixSelected() const noexcept
  {
    auto const* item = selectedCommandCompletion();
    return item != nullptr && std::holds_alternative<std::reference_wrapper<CommandPrefixSpec const>>(item->command);
  }

  std::int32_t ShellInteractionModel::commandCompletionSelection() const noexcept
  {
    return _completion.selection();
  }

  Overlay ShellInteractionModel::overlay() const noexcept
  {
    return _overlay;
  }

  void ShellInteractionModel::toggleDetail() noexcept
  {
    _detailVisible = !_detailVisible;

    if (!_detailVisible && isDetailFocused())
    {
      focusTracks();
    }

    resetDetailScroll();
  }

  void ShellInteractionModel::focusDetail() noexcept
  {
    _detailVisible = true;
    _workspaceFocus = WorkspaceFocus::Detail;
    _detailSections.revealSelected = true;
  }

  void ShellInteractionModel::resetDetailScroll() noexcept
  {
    _detailScroll = 0;
    _detailSections.revealSelected = false;
  }

  void ShellInteractionModel::scrollDetail(std::int32_t const delta, std::int32_t const lastRow)
  {
    _detailScroll = static_cast<std::int32_t>(
      std::clamp<std::int64_t>(static_cast<std::int64_t>(_detailScroll) + delta, 0, std::max(0, lastRow)));
  }

  void ShellInteractionModel::scrollOverlay(std::int32_t const delta, std::int32_t const lastRow)
  {
    auto const maxRow = std::max(0, lastRow);
    // An overlay can lose rows between input events.
    auto const currentRow = std::clamp(_overlayScroll, 0, maxRow);
    _overlayScroll =
      static_cast<std::int32_t>(std::clamp<std::int64_t>(static_cast<std::int64_t>(currentRow) + delta, 0, maxRow));
  }

  void ShellInteractionModel::beginInput(ShellInputMode const mode, std::optional<ShellInputDraft> optDraft)
  {
    if (_overlay == Overlay::GoTo)
    {
      closeOverlay();
    }

    _inputMode = mode;
    _optHistoryIndex.reset();
    _historyDraft = {};
    auto const state = optDraft ? InputState::Prefilled : InputState::Fresh;
    loadInput(std::move(optDraft).value_or(ShellInputDraft{}), state);
  }

  void ShellInteractionModel::closeInput()
  {
    _inputMode = ShellInputMode::None;
    loadInput({}, InputState::Fresh);
  }

  void ShellInteractionModel::updateCommandCompletion(CommandCompletionResponse response)
  {
    _completion.update(std::move(response));
  }

  bool ShellInteractionModel::tryMoveCommandCompletion(std::int32_t const delta)
  {
    return _completion.tryMoveSelection(delta);
  }

  bool ShellInteractionModel::tryMoveCommandCompletionByPage(std::int32_t const delta)
  {
    return _completion.tryMoveSelectionByPage(delta);
  }

  bool ShellInteractionModel::tryApplyCommandCompletion()
  {
    if (!_completion.tryApplyTo(_input))
    {
      return false;
    }

    markInputEdited();
    return true;
  }

  void ShellInteractionModel::clearCommandCompletion()
  {
    _completion.clear();
  }

  void ShellInteractionModel::openOverlay(Overlay overlay) noexcept
  {
    _listSearch.clear();
    _overlay = overlay;
    _overlayScroll = 0;
  }

  void ShellInteractionModel::closeOverlay() noexcept
  {
    _listSearch.clear();
    _overlay = Overlay::None;
  }
} // namespace ao::tui
