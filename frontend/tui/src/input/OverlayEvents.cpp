// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/command/GoToMenu.h"
#include "tui/command/GoToMenuHitRegions.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListChooserRowHitRegion.h"
#include "tui/list/ListChooserRows.h"
#include "tui/playback/OutputDeviceController.h"
#include "tui/playback/OutputDeviceRowHitRegion.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/track/PresentationRowHitRegion.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/uimodel/playback/output/OutputDeviceViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    bool matchesOutputDeviceRow(uimodel::OutputDeviceRow const& row, OutputDeviceRowHitRegion const& hitRegion)
    {
      return row.kind == hitRegion.kind && row.backendId == hitRegion.backendId && row.deviceId == hitRegion.deviceId &&
             row.profileId == hitRegion.profileId &&
             row.optRoutingPolicySelection == hitRegion.optRoutingPolicySelection;
    }
  } // namespace

  GoToMenuState EventController::goToMenuState() const
  {
    auto state = _goTo;

    if (auto const& transport = _playback.snapshot().transport;
        state.occurrenceId != transport.occurrenceId || state.nowPlaying.trackId != transport.nowPlaying.trackId ||
        state.sourceListId != transport.nowPlaying.sourceListId)
    {
      state.nowPlaying = {};
      state.nowPlayingStale = true;
    }

    if (state.focused.trackId != _library.focusedTrackId())
    {
      state.focused = {};
      state.focusedStale = true;
    }

    state.canGoBack = _library.canNavigateBack();
    state.canGoForward = _library.canNavigateForward();
    return state;
  }

  void EventController::toggleQualityPanel()
  {
    if (_shell.overlay() == Overlay::QualityPanel)
    {
      closeOverlay();
      postActivityNotification(
        rt::NotificationSeverity::Info,
        std::string{i18n::requiredText(_library.textCatalog(), i18n::TuiMessageId::PipelineClosed)});
      return;
    }

    openOverlay(Overlay::QualityPanel);
  }

  void EventController::toggleOutputDevices()
  {
    if (_shell.overlay() == Overlay::OutputDevices)
    {
      closeOverlay();
      postActivityNotification(
        rt::NotificationSeverity::Info,
        std::string{i18n::requiredText(_library.textCatalog(), i18n::TuiMessageId::OutputClosed)});
      return;
    }

    _outputDevices.prepareToOpen();
    openOverlay(Overlay::OutputDevices);
  }

  void EventController::togglePresentationPanel()
  {
    if (_shell.overlay() == Overlay::PresentationPanel)
    {
      closeOverlay();
      postActivityNotification(
        rt::NotificationSeverity::Info,
        std::string{i18n::requiredText(_library.textCatalog(), i18n::TuiMessageId::ViewsClosed)});
      return;
    }

    openOverlay(Overlay::PresentationPanel);
  }

  void EventController::toggleNotificationCenter()
  {
    if (_shell.overlay() == Overlay::Notifications)
    {
      closeOverlay();
      postActivityNotification(
        rt::NotificationSeverity::Info,
        std::string{i18n::requiredText(_library.textCatalog(), i18n::TuiMessageId::NotificationsClosed)});
      return;
    }

    if (auto const& view = _activityStatusViewModel.viewState();
        view.compact.kind == uimodel::ActivityStatusKind::Idle && !uimodel::hasDetailContent(view.detail))
    {
      return;
    }

    _notificationCenter = {};
    openOverlay(Overlay::Notifications);
  }

  void EventController::selectOutputDevice()
  {
    if (_outputDevices.activateSelected() == OutputDeviceActivation::DeviceSelected)
    {
      closeOverlay();
    }
  }

  void EventController::finishPresentationSelection(PresentationSelectionResult res)
  {
    if (!res)
    {
      postActivityNotification(res.error().severity, std::move(res.error().message));
    }
    else if (_shell.overlay() == Overlay::PresentationPanel)
    {
      closeOverlay();
    }
  }

  void EventController::activateGoTo(CommandAction const action, GoToMenuState const* const painted)
  {
    if (auto const state = goToMenuState();
        (painted != nullptr && *painted != state) || !canActivateGoTo(state, action))
    {
      return;
    }

    if (action == CommandAction::RevealCurrentTrack && !_library.isTrackInLibrary(_goTo.nowPlaying.trackId))
    {
      _goTo.nowPlaying = {};
      return;
    }

    if (auto const optMetadata = goToMetadata(action); optMetadata)
    {
      auto& captured = optMetadata->focused ? _goTo.focused : _goTo.nowPlaying;
      auto const subject = metadataSubject(*optMetadata);

      if (captured != subject)
      {
        captured = {};
        return;
      }

      closeOverlay();
      navigateMetadata(*optMetadata, subject);
      return;
    }

    closeOverlay();
    runCommand({.action = action});
  }

  bool EventController::tryHandleGoToEvent(ftxui::Event const& event)
  {
    auto const commands = goToCommands();

    for (auto const& command : commands)
    {
      if (event == ftxui::Event::Character(command.goToKey))
      {
        activateGoTo(command.action);
        return true;
      }
    }

    if (auto const optDelta = listNavigationDelta(event, static_cast<std::int32_t>(commands.size()), true); optDelta)
    {
      _shell.scrollOverlay(*optDelta, static_cast<std::int32_t>(commands.size()) - 1);
    }
    else if (event == ftxui::Event::Return)
    {
      activateGoTo(commands[_shell.overlayScroll()].action);
    }
    else
    {
      // An unmatched suffix cancels this menu without becoming a workspace key.
      closeOverlay();
    }

    return true;
  }

  bool EventController::tryHandleListChooserPress(ftxui::Mouse const& mouse)
  {
    auto const hit = std::ranges::find_if(
      _hitRegions.listChooserRows, [&](ListChooserRowHitRegion const& row) { return containsMouse(row.box, mouse); });

    if (hit == _hitRegions.listChooserRows.end())
    {
      return false;
    }

    auto const& chooserRows = _library.chooserRows();
    auto const& entries = chooserRows.entries();
    auto const entry = std::ranges::find(entries, hit->id, &ListChooserEntry::id);

    if (entry == entries.end())
    {
      return true;
    }

    auto const index = static_cast<std::int32_t>(entry - entries.begin());

    if (_shell.listSearch().matches(chooserRows.labels()[index]))
    {
      _library.selectListRow(index);
      openSelectedList();
    }

    return true;
  }

  void EventController::openSelectedList()
  {
    auto const& entries = _library.chooserRows().entries();

    if (entries.empty())
    {
      return;
    }

    if (auto const res = _library.openList(entries[_library.selectedList()].id); !res)
    {
      postActivityNotification(
        rt::NotificationSeverity::Warning,
        i18n::requiredFormat(
          _library.textCatalog(), i18n::SharedMessageId::NavigationOpenFailed, {{"detail", res.error().message}}));
      return;
    }

    closeOverlay();
    _shell.focusTracks();
  }

  bool EventController::tryHandlePresentationPress(ftxui::Mouse const& mouse)
  {
    auto const hit =
      std::ranges::find_if(_hitRegions.presentationRows,
                           [&](PresentationRowHitRegion const& row) { return contains(row.box, mouse.x, mouse.y); });

    if (hit == _hitRegions.presentationRows.end())
    {
      return false;
    }

    auto const& entries = _library.presentationEntries();

    if (hit->rowIndex < 0 || static_cast<std::size_t>(hit->rowIndex) >= entries.size())
    {
      return true;
    }

    if (auto const& entry = entries[hit->rowIndex];
        entry.id != hit->presentationId || !_shell.listSearch().matches(entry.label))
    {
      return true;
    }

    if (_library.trySetSelectedPresentation(hit->rowIndex))
    {
      finishPresentationSelection(_library.selectSelectedPresentation());
    }

    return true;
  }

  bool EventController::tryHandleGoToPress(ftxui::Mouse const& mouse, GoToMenuHitRegions const& hitRegions)
  {
    if (containsMouse(hitRegions.cancelBox, mouse))
    {
      closeOverlay();
      return true;
    }

    auto const hit = std::ranges::find_if(
      hitRegions.rows, [&](GoToMenuRowHitRegion const& row) { return containsMouse(row.box, mouse); });

    if (hit == hitRegions.rows.end())
    {
      return false;
    }

    activateGoTo(hit->action, &hitRegions.state);
    return true;
  }

  bool EventController::tryHandleOverlayPress(ftxui::Mouse const& mouse)
  {
    if (_shell.overlay() == Overlay::GoTo)
    {
      return tryHandleGoToPress(mouse, _hitRegions.goToMenu);
    }

    if (_shell.overlay() == Overlay::ListChooser)
    {
      return tryHandleListChooserPress(mouse);
    }

    if (_shell.overlay() == Overlay::PresentationPanel)
    {
      return tryHandlePresentationPress(mouse);
    }

    if (_shell.overlay() == Overlay::Notifications)
    {
      _notificationCenter.dismissAt(_activityStatusViewModel, mouse.x, mouse.y);
      return true;
    }

    auto const& viewportBox = _hitRegions.overlayPanel.navigationBox;

    if (_shell.overlay() != Overlay::OutputDevices ||
        (!viewportBox.IsEmpty() && !contains(viewportBox, mouse.x, mouse.y)))
    {
      return false;
    }

    auto const hitRegionIt = std::ranges::find_if(
      _hitRegions.outputDeviceRows,
      [&](OutputDeviceRowHitRegion const& hitRegion)
      { return contains(hitRegion.box, mouse.x, mouse.y) || contains(hitRegion.secondaryBox, mouse.x, mouse.y); });

    if (hitRegionIt != _hitRegions.outputDeviceRows.end())
    {
      if (hitRegionIt->rowIndex < 0 ||
          static_cast<std::size_t>(hitRegionIt->rowIndex) >= _outputDevices.viewState().rows.size())
      {
        return true;
      }

      auto const& row = _outputDevices.viewState().rows[static_cast<std::size_t>(hitRegionIt->rowIndex)];

      if (!matchesOutputDeviceRow(row, *hitRegionIt))
      {
        return true;
      }

      if (_outputDevices.activateRow(hitRegionIt->rowIndex) == OutputDeviceActivation::DeviceSelected)
      {
        closeOverlay();
      }

      return true;
    }

    return false;
  }

  bool EventController::tryHandleListSearchEvent(ftxui::Event const& event)
  {
    if (_shell.isInputActive() ||
        (_shell.overlay() != Overlay::PresentationPanel && _shell.overlay() != Overlay::ListChooser))
    {
      return false;
    }

    if (!_shell.listSearch().tryHandleEvent(event))
    {
      return false;
    }

    tryMoveOverlaySelection(0);
    return true;
  }

  bool EventController::tryMoveOverlaySelection(std::int32_t const delta)
  {
    if (_shell.overlay() == Overlay::ListChooser)
    {
      auto const optTarget =
        _shell.listSearch().selection(_library.chooserRows().labels(), _library.selectedList(), delta);

      if (!optTarget)
      {
        return false;
      }

      _library.selectListRow(*optTarget);
      return true;
    }

    auto labels = std::vector<std::string>{};

    for (auto const& entry : _library.presentationEntries())
    {
      labels.push_back(entry.label);
    }

    auto const selected = _library.selectedPresentation();
    auto const optTarget = _shell.listSearch().selection(labels, selected, delta);

    if (!optTarget)
    {
      return false;
    }

    _library.movePresentationSelection(*optTarget - selected);

    return true;
  }

  bool EventController::tryHandleOverlayNavigation(ftxui::Event const& event)
  {
    auto const overlay = _shell.overlay();

    if (!isModalOverlay(overlay))
    {
      return false;
    }

    auto const picker =
      overlay == Overlay::ListChooser || overlay == Overlay::PresentationPanel || overlay == Overlay::OutputDevices;
    auto pageRows = navigationPageRows(picker || overlay == Overlay::Help ? _hitRegions.overlayPanel.navigationBox
                                                                          : _hitRegions.overlayPanel.box);

    if (overlay == Overlay::Notifications)
    {
      pageRows = navigationPageRows(_notificationCenter.viewport());
    }
    else if (overlay == Overlay::OutputDevices)
    {
      auto const visibleRows = std::ranges::count_if(
        _hitRegions.outputDeviceRows, [](OutputDeviceRowHitRegion const& row) { return !row.box.IsEmpty(); });

      if (visibleRows > 0)
      {
        pageRows = static_cast<std::int32_t>(visibleRows);
      }
    }

    auto const optDelta = listNavigationDelta(event, pageRows, true);

    if (!optDelta)
    {
      return false;
    }

    switch (overlay)
    {
      case Overlay::ListChooser:
      case Overlay::PresentationPanel: tryMoveOverlaySelection(*optDelta); break;
      case Overlay::OutputDevices: _outputDevices.tryMoveSelection(*optDelta); break;
      case Overlay::Notifications:
        if (event == ftxui::Event::PageUp || event == ftxui::Event::PageDown || event == ftxui::Event::Home ||
            event == ftxui::Event::End)
        {
          _notificationCenter.scroll(*optDelta);
        }
        else
        {
          _notificationCenter.moveFocus(*optDelta);
        }

        break;
      case Overlay::Help:
      case Overlay::QualityPanel:
        _shell.scrollOverlay(
          *optDelta, _hitRegions.overlayPanel.contentBox.y_max - _hitRegions.overlayPanel.contentBox.y_min);
        break;
      case Overlay::GoTo:
      case Overlay::None: return false;
    }

    return true;
  }

  bool EventController::tryHandleOverlayActivation(ftxui::Event const& event)
  {
    if (event == ftxui::Event::Return)
    {
      switch (_shell.overlay())
      {
        case Overlay::ListChooser:
          if (tryMoveOverlaySelection(0))
          {
            openSelectedList();
          }

          return true;
        case Overlay::PresentationPanel:
          if (tryMoveOverlaySelection(0))
          {
            finishPresentationSelection(_library.selectSelectedPresentation());
          }

          return true;
        case Overlay::OutputDevices: selectOutputDevice(); return true;
        default: break;
      }
    }

    if (_shell.overlay() == Overlay::ListChooser && !_shell.listSearch().isActive() && tryHandleListCreation(event))
    {
      return true;
    }

    if (_shell.overlay() == Overlay::Notifications && event == ftxui::Event::Character("x"))
    {
      _notificationCenter.dismissFocused(_activityStatusViewModel);
      return true;
    }

    return false;
  }

  bool EventController::tryHandleOverlayEvent(ftxui::Event const& event)
  {
    // Workspace sidebars leave the keys to the track table.
    if (!isModalOverlay(_shell.overlay()))
    {
      return false;
    }

    if (_shell.overlay() == Overlay::GoTo)
    {
      return tryHandleGoToEvent(event);
    }

    if (tryHandleOverlayNavigation(event) || tryHandleOverlayActivation(event))
    {
      return true;
    }

    auto const optAction = _keymapPlan.actionFor(event);

    switch (_shell.overlay())
    {
      case Overlay::ListChooser:
        if (optAction == KeyAction::ToggleLists)
        {
          toggleLists();
        }
        else if (optAction == KeyAction::TogglePinnedLists)
        {
          togglePinnedLists();
        }

        break;
      case Overlay::QualityPanel:
        if (optAction == KeyAction::ToggleAudioPipeline)
        {
          toggleQualityPanel();
        }

        break;
      case Overlay::OutputDevices:
        if (optAction == KeyAction::ToggleOutputDevices)
        {
          toggleOutputDevices();
        }

        break;
      case Overlay::PresentationPanel:
        if (optAction == KeyAction::TogglePresentations)
        {
          togglePresentationPanel();
        }

        break;
      case Overlay::Notifications:
        if (optAction == KeyAction::ToggleNotifications)
        {
          toggleNotificationCenter();
        }

        break;
      case Overlay::Help:
        if (optAction == KeyAction::ShowHelp)
        {
          runCommand({.action = CommandAction::CloseOverlay});
        }

        break;
      case Overlay::GoTo:
      case Overlay::None: break;
    }

    if (optAction && isPlaybackControl(*optAction))
    {
      executeKeyAction(*optAction);
    }

    return true;
  }

  void EventController::openOverlay(Overlay const overlay)
  {
    cancelWorkspaceGestures();
    _lastClickedTrack = kInvalidTrackId;
    _qualityHoverVisible = false;
    _hoveredButton = HoveredButton::None;

    if (overlay == Overlay::GoTo)
    {
      auto const& transport = _playback.snapshot().transport;
      _goTo.occurrenceId = transport.occurrenceId;
      _goTo.sourceListId = transport.nowPlaying.sourceListId;
      _goTo.nowPlaying = _library.navigationSubject(transport.nowPlaying);
      _goTo.focused = _goTo.nowPlaying.canRevealTrack() && _goTo.nowPlaying.trackId == _library.focusedTrackId()
                        ? _goTo.nowPlaying
                        : _library.focusedNavigationSubject();
    }

    _shell.openOverlay(overlay);
  }

  void EventController::closeOverlay()
  {
    cancelWorkspaceGestures();
    _qualityHoverVisible = false;
    _hoveredButton = HoveredButton::None;
    _shell.closeOverlay();
  }
} // namespace ao::tui
