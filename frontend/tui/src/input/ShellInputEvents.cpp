// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/command/CommandCompletion.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/CommandPalettePanel.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <utility>

namespace ao::tui
{
  namespace
  {
    constexpr auto kFilterDebounceInterval = std::chrono::milliseconds{200};

    async::Task<void> waitForFilterDebounceAsync(async::Runtime* const runtime,
                                                 auto const apply,
                                                 std::stop_token const stopToken)
    {
      co_await runtime->sleepForAsync(kFilterDebounceInterval, stopToken);
      co_await runtime->resumeOnCallbackExecutorAsync(stopToken);
      apply();
    }

    bool isFilterCompletion(CommandCompletionSource const source) noexcept
    {
      return source == CommandCompletionSource::Quick || source == CommandCompletionSource::Expression;
    }
  } // namespace

  QuickFilterPanelState EventController::quickFilterPanelState() const
  {
    auto state =
      QuickFilterPanelState{.canSubmit = _shell.inputMode() == ShellInputMode::QuickFilter && isFilterFocusCurrent()};

    if (state.canSubmit && !_shell.isInputFresh())
    {
      state.filterError = _library.filterErrorFor(_shell.inputDraft(), _shell.filterSyntax());
    }

    return state;
  }

  bool EventController::tryMarkCompletionReady() noexcept
  {
    // Queued input must not accept a row before the frame that presents it.
    return _shell.commandCompletionSource() == CommandCompletionSource::Quick && _shell.isCommandCompletionPending() &&
           !std::exchange(_quickRefreshDue, true);
  }

  void EventController::prepareCompletionFrame()
  {
    dismissStaleCompletion();

    if (std::exchange(_quickRefreshDue, false) && _shell.commandCompletionSource() == CommandCompletionSource::Quick &&
        _shell.isCommandCompletionPending())
    {
      refreshCommandCompletion();
    }
  }

  bool EventController::tryInvalidateCompletion()
  {
    auto const source = _shell.commandCompletionSource();

    if (!isFilterCompletion(source))
    {
      return false;
    }

    // Expression completion would rebuild the synchronous vocabulary during library publication.
    if (source == CommandCompletionSource::Quick && isFilterFocusCurrent())
    {
      if (_shell.inputMode() == ShellInputMode::QuickFilter && _shell.inputField().cursor() == 0)
      {
        return false;
      }

      refreshCommandCompletion();
    }
    else
    {
      dismissCompletion();
    }

    return true;
  }

  void EventController::applyFilter(ShellInputDraft draft, bool const reportError)
  {
    _library.setFilterDraft(std::move(draft));

    if (auto res = _library.applyFilter(); !res)
    {
      APP_LOG_ERROR("Failed to apply TUI filter: {}", res.error().message);

      if (reportError)
      {
        postActivityNotification(
          rt::NotificationSeverity::Error,
          i18n::requiredFormat(
            _library.textCatalog(), i18n::SharedMessageId::FilterFailed, {{"detail", res.error().message}}));
      }

      return;
    }

    if (reportError && !_library.filterError().empty())
    {
      postActivityNotification(rt::NotificationSeverity::Warning, _library.filterError());
    }
  }

  void EventController::openInput(ShellInputMode const mode, std::optional<ShellInputDraft> optDraft)
  {
    if (mode == ShellInputMode::QuickFilter)
    {
      leaveNavigation();
      _filterFocusGeneration = _library.focusGeneration();
    }

    _quickRefreshDue = false;
    cancelWorkspaceGestures();
    _hoveredButton = HoveredButton::None;
    _shell.beginInput(mode, std::move(optDraft));
    refreshCommandCompletion();
  }

  void EventController::inputEdited()
  {
    if (_shell.inputMode() == ShellInputMode::QuickFilter)
    {
      // Only an edit, not a caret move or completion refresh, can rebind a draft after a focus change.
      cancelFilterDebounce();
      _filterFocusGeneration = _library.focusGeneration();
      auto const apply = [this, generation = _filterDebounceGeneration] { applyPendingFilter(generation); };
      _filterDebounceTask =
        _asyncRuntime.spawnCancellable([runtime = &_asyncRuntime, apply](std::stop_token const stopToken)
                                       { return waitForFilterDebounceAsync(runtime, apply, stopToken); },
                                       "TUI Quick-filter debounce");
    }

    refreshCommandCompletion();
  }

  bool EventController::isFilterFocusCurrent() const
  {
    return _filterFocusGeneration == _library.focusGeneration();
  }

  void EventController::refreshCommandCompletion()
  {
    auto const mode = _shell.inputMode();
    bool const slash = mode == ShellInputMode::QuickFilter;
    auto const canComplete = slash ? _filterCompletionCallback && isFilterFocusCurrent()
                                   : mode == ShellInputMode::Command && _commandCompletionCallback;

    if (!canComplete)
    {
      dismissCompletion();
      return;
    }

    auto const cursor = _shell.inputField().cursor();
    auto response = slash ? queryFilterDraft(_shell.inputDraft(),
                                             cursor,
                                             _filterCompletionCallback,
                                             kInputCompletionResultLimit,
                                             _quickRefreshDue,
                                             _shell.filterSyntax())
                          : _commandCompletionCallback(_shell.inputDraft(), cursor, _quickRefreshDue);

    if (!slash && isFilterCompletion(response.source))
    {
      _filterFocusGeneration = _library.focusGeneration();
    }

    _shell.updateCommandCompletion(std::move(response));
  }

  void EventController::dismissCompletion()
  {
    _quickRefreshDue = false;
    _shell.clearCommandCompletion();
  }

  void EventController::dismissStaleCompletion()
  {
    // The shell clears completion on draft, caret or mode changes. Workspace focus can change independently.
    if (isFilterCompletion(_shell.commandCompletionSource()) && !isFilterFocusCurrent())
    {
      dismissCompletion();
    }
  }

  void EventController::cancelFilterDebounce() noexcept
  {
    _filterDebounceTask.reset();
    ++_filterDebounceGeneration;
  }

  void EventController::applyPendingFilter(std::uint64_t const generation)
  {
    if (generation != _filterDebounceGeneration || _shell.inputMode() != ShellInputMode::QuickFilter ||
        !isFilterFocusCurrent() || !_shell.isInputTouched())
    {
      return;
    }

    applyFilter(_shell.inputSnapshot(), false);
    // Unlike input events, executor callbacks do not invalidate FTXUI's frame.
    _requestRefresh();
  }

  void EventController::closeQuickFilter(bool const acceptCompletion)
  {
    cancelFilterDebounce();

    auto const applyDraft = acceptCompletion ? _shell.shouldApplyFilterOnEnter() : _shell.isInputTouched();

    if (!isFilterFocusCurrent() || !applyDraft)
    {
      _shell.closeInput();
      return;
    }

    if (acceptCompletion)
    {
      _shell.tryApplyCommandCompletion();
    }

    applyFilter(_shell.inputSnapshot());
    _shell.rememberInput();
    _shell.closeInput();
  }

  bool EventController::tryHandleInputMouse(ftxui::Mouse const& mouse)
  {
    if (mouse.motion == ftxui::Mouse::Moved)
    {
      return tryHandleMouseMove(mouse);
    }

    if (auto const& inputHit = _hitRegions.completion; isLeftPress(mouse) && containsMouse(inputHit.inputBox, mouse))
    {
      if (inputHit.draft == _shell.inputDraft() && inputHit.cursor == _shell.inputField().cursor() &&
          _shell.tryMoveInputCursor(mouse.x - inputHit.inputOrigin.x_min))
      {
        refreshCommandCompletion();
      }

      return true;
    }

    if (!containsMouse(_hitRegions.inputPanel.box, mouse))
    {
      if (isLeftPress(mouse) && !_hitRegions.inputPanel.box.IsEmpty())
      {
        _qualityHoverVisible = false;
        return tryHandleCommandEvent(ftxui::Event::Escape);
      }

      return false;
    }

    if (auto const wheel = mouseWheelDirection(mouse); wheel != 0)
    {
      _shell.tryMoveCommandCompletionByPage(wheel);
      return true;
    }

    if (!isLeftPress(mouse))
    {
      return false;
    }

    auto const& hit = _hitRegions.completion;
    auto const& optCompletion = _shell.commandCompletion();
    auto const optRow = mouseRowAt(hit.rows, mouse);

    if (!optRow || !optCompletion || hit.draft != _shell.inputDraft() || hit.cursor != _shell.inputField().cursor() ||
        hit.replaceBegin != optCompletion->replaceBegin || hit.replaceEnd != optCompletion->replaceEnd ||
        *optRow >= optCompletion->items.size() || *optRow >= hit.insertions.size() ||
        hit.insertions[*optRow] != optCompletion->items[*optRow].completion.insertText)
    {
      return true;
    }

    _shell.tryMoveCommandCompletion(static_cast<std::int32_t>(*optRow) - _shell.commandCompletionSelection());
    return tryHandleCommandEvent(_shell.inputMode() == ShellInputMode::Command ? ftxui::Event::Return
                                                                               : ftxui::Event::Tab);
  }

  void EventController::submitCommandInput()
  {
    if (_shell.inputMode() == ShellInputMode::QuickFilter)
    {
      closeQuickFilter(true);
      return;
    }

    auto optCommand = parseCommand(_shell.inputDraft());
    auto acceptCompletion = !optCommand || _shell.isCompletionNavigated();

    if (!acceptCompletion && optCommand && optCommand->action == CommandAction::SortColumn &&
        _shell.commandCompletion())
    {
      // A typed eligible ID wins over the implicit selection, but not over explicit navigation.
      auto const optColumn = rt::trackFieldFromId(optCommand->argument);
      acceptCompletion = !optColumn || !std::ranges::contains(_library.sortableTrackColumns(), *optColumn);
    }

    auto const prefixSelected = acceptCompletion && _shell.isCommandPrefixSelected();

    if (acceptCompletion && _shell.tryApplyCommandCompletion())
    {
      optCommand = prefixSelected ? std::nullopt : parseCommand(_shell.inputDraft());

      if (!optCommand)
      {
        refreshCommandCompletion();
        return;
      }
    }

    if (!optCommand)
    {
      if (_shell.inputDraft().empty())
      {
        _shell.closeInput();
      }
      else
      {
        postActivityNotification(
          rt::NotificationSeverity::Warning,
          i18n::requiredFormat(
            _library.textCatalog(), i18n::TuiMessageId::UnknownCommand, {{"command", _shell.inputDraft()}}));
      }

      return;
    }

    _shell.rememberInput();
    _shell.closeInput();
    runCommand(*optCommand);
  }

  bool EventController::tryHandleCommandEvent(ftxui::Event const& event)
  {
    if (event == ftxui::Event::Escape)
    {
      if (_shell.inputMode() == ShellInputMode::QuickFilter)
      {
        closeQuickFilter(false);
      }
      else
      {
        cancelFilterDebounce();
        _shell.closeInput();
      }

      return true;
    }

    if (event == ftxui::Event::Return)
    {
      submitCommandInput();
      return true;
    }

    if (event == ftxui::Event::Tab)
    {
      if (_shell.tryApplyCommandCompletion())
      {
        inputEdited();
      }

      return true;
    }

    if (event == ftxui::Event::ArrowUp)
    {
      _shell.tryMoveCommandCompletion(-1);
      return true;
    }

    if (event == ftxui::Event::ArrowDown)
    {
      _shell.tryMoveCommandCompletion(1);
      return true;
    }

    if (event == ftxui::Event::PageUp || event == ftxui::Event::PageDown)
    {
      _shell.tryMoveCommandCompletionByPage(
        listNavigationDelta(event, navigationPageRows(_hitRegions.completion.listBox)).value_or(0));
      return true;
    }

    if (event == ftxui::Event::CtrlP || event == ftxui::Event::CtrlN)
    {
      if (_shell.tryMoveInputHistory(event == ftxui::Event::CtrlP ? -1 : 1))
      {
        inputEdited();
      }

      return true;
    }

    if (auto const previousCursor = _shell.inputField().cursor(); _shell.tryEditInput(event))
    {
      inputEdited();
    }
    else if (previousCursor != _shell.inputField().cursor())
    {
      refreshCommandCompletion();
    }

    return true;
  }
} // namespace ao::tui
