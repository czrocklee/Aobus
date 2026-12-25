// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryScanController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListOrderController.h"
#include "tui/list/SmartListEditor.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/status/StatusActionHitRegion.h"
#include "tui/track/edit/TrackEditController.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace ao::tui
{
  void EventController::editSelectedTrackProperties(TrackEditorMode const mode)
  {
    if (!_trackEdit.tryOpen(_library.trackSelection(), mode))
    {
      return;
    }

    // Both editor modes consume every event, so cancel pending workspace
    // gestures and overlays before handing input to the editor.
    cancelTransientInteractions();
    // The editor captured the range the moment it opened. Leaving the range
    // armed would let the next motion key after the modal closes reshape the
    // marks the user comes back to, and a library change under the modal would
    // re-derive it against rows the edit itself reordered.
    _library.commitVisualSelection();
    _shell.closeInput();
  }

  ListId EventController::listAuthoringTargetId() const
  {
    // The docked Lists pane names its own cursor while it owns focus; every
    // other focus drafts against the List the workspace is actually showing.
    // The chooser overlay is modal, so no list command can run while it is
    // open, and its highlighted entry is not the docked tree's cursor anyway.
    if (_shell.isNavigationFocused())
    {
      return _library.navigation().cursor();
    }

    return _library.currentListId();
  }

  void EventController::openListAuthoring(ListEditorMode const mode)
  {
    auto const targetId = listAuthoringTargetId();
    auto const opened =
      mode == ListEditorMode::New ? _listAuthoring.tryOpenNew(targetId) : _listAuthoring.tryOpenEdit(targetId);

    if (!opened)
    {
      return;
    }

    // The editor captured its target the moment it opened, so the same entry
    // protocol as the track editors applies: retire transient gestures, commit
    // a running visual range, and take the shell's text input away.
    cancelTransientInteractions();
    _library.commitVisualSelection();
    _shell.closeInput();
  }

  void EventController::deleteList()
  {
    if (!_listAuthoring.tryDelete(listAuthoringTargetId()))
    {
      return;
    }

    // The confirmation owns input from this moment, while the runtime preview
    // fills it, so this is the one entry transition: gestures retire and the
    // running visual range commits exactly as the definition editors' entry
    // does, because the deletion reorders rows beneath a mark set that must
    // not keep reshaping.
    cancelTransientInteractions();
    _library.commitVisualSelection();
    _shell.closeInput();
  }

  void EventController::applyListOrderCommand(ListOrderCommand const command)
  {
    _listOrder.apply(command, _library.activeViewId(), _library.selectedTrackIds());
  }

  void EventController::executeKeyAction(KeyAction const action)
  {
    if (auto const optCommandAction = commandActionForKeyAction(action); optCommandAction)
    {
      runCommand(Command{.action = *optCommandAction});
      return;
    }

    using enum KeyAction;

    switch (action)
    {
      case BeginPanelResize: beginKeyboardPanelResize(); break;
      case SwitchWorkspaceFocus: switchWorkspaceFocus(); break;
      case FocusDetails:
        leaveNavigation();
        cancelTransientInteractions();
        _shell.focusDetail();
        break;
      case OpenCommandPalette: openInput(ShellInputMode::Command); break;
      case OpenQuickFilter: openInput(ShellInputMode::QuickFilter); break;
      case PreviousRow: _library.moveTrackSelection(-1); break;
      case NextRow: _library.moveTrackSelection(1); break;
      case PreviousSection: _library.jumpToAdjacentSection(-1); break;
      case NextSection: _library.jumpToAdjacentSection(1); break;
      case SeekBackward: _seekViewModel.seekBy(-std::chrono::seconds{_preferences.seekSeconds}); break;
      case SeekForward: _seekViewModel.seekBy(std::chrono::seconds{_preferences.seekSeconds}); break;
      case VolumeDown:
      case VolumeUp:
      {
        auto const step = static_cast<float>(_preferences.volumePercent) / 100.0F;
        _volumeViewModel.adjustVolume(action == VolumeUp ? step : -step);
        break;
      }
      case Quit:
      case TogglePinnedLists:
      case ToggleLists:
      case ToggleDetails:
      case ToggleAudioPipeline:
      case ToggleOutputDevices:
      case TogglePresentations:
      case ToggleNotifications:
      case ShowHelp:
      case OpenGoTo:
      case OpenCurrentArtist:
      case OpenCurrentAlbum:
      case WorkspaceBack:
      case WorkspaceForward:
      case RevealCurrentTrack:
      case EditQuickFilter:
      case ClearFilter:
      case Reload:
      case Scan:
      case ScanCancel:
      case SelectToggle:
      case SelectVisual:
      case SelectAll:
      case SelectClear:
      case OrderMoveUp:
      case OrderMoveDown:
      case OrderMoveToTop:
      case OrderMoveToBottom:
      case EditTags:
      case EditProperties:
      case OpenSettings:
      case PlaySelection:
      case ToggleMute:
      case PlaybackPlayPause:
      case PlaybackPrevious:
      case PlaybackNext:
      case PlaybackShuffle:
      case PlaybackRepeat:
      case PlaybackStop: AO_FATAL("Command-backed TUI key action was not mapped");
      case Count: break;
    }
  }

  void EventController::runCommand(Command const& command)
  {
    switch (command.action)
    {
      case CommandAction::EditQuickFilter:
        if (auto draftRes = _library.beginFilterEdit(); draftRes)
        {
          openInput(ShellInputMode::QuickFilter, std::move(*draftRes));
        }
        else
        {
          postActivityNotification(rt::NotificationSeverity::Warning, draftRes.error().message);
        }

        break;
      case CommandAction::QuickFilter:
        leaveNavigation();
        applyFilter({.text = command.argument});
        break;
      case CommandAction::TogglePinnedLists: togglePinnedLists(); break;
      case CommandAction::OpenLists: toggleLists(); break;
      case CommandAction::OpenDetail: toggleDetailPanel(); break;
      case CommandAction::OpenQuality: toggleQualityPanel(); break;
      case CommandAction::OpenOutputDevices: toggleOutputDevices(); break;
      case CommandAction::OpenPresentationPanel: togglePresentationPanel(); break;
      case CommandAction::OpenNotifications: toggleNotificationCenter(); break;
      case CommandAction::CloseOverlay:
        if (_shell.overlay() != Overlay::None)
        {
          closeOverlay();
          postActivityNotification(
            rt::NotificationSeverity::Info,
            std::string{i18n::requiredText(_library.textCatalog(), i18n::TuiMessageId::OverlayClosed)});
        }

        break;
      case CommandAction::ShowHelp: openOverlay(Overlay::Help); break;
      case CommandAction::OpenGoTo: openOverlay(Overlay::GoTo); break;
      case CommandAction::RevealCurrentTrack: revealCurrentTrack(); break;
      case CommandAction::OpenCurrentArtist: navigateCurrentMetadata(false); break;
      case CommandAction::OpenCurrentAlbum: navigateCurrentMetadata(true); break;
      case CommandAction::SetPresentation:
        finishPresentationSelection(_library.setPresentationKey(command.argument));
        break;
      case CommandAction::SortColumn: applyColumnSort(command.argument); break;
      case CommandAction::ClearFilter: applyFilter(ShellInputDraft{}); break;
      case CommandAction::Reload: _library.reloadActiveList(); break;
      case CommandAction::Scan: _libraryScan.start(); break;
      case CommandAction::ScanCancel: _libraryScan.cancel(); break;
      case CommandAction::SelectToggle: _library.toggleFocusedMark(); break;
      case CommandAction::SelectVisual: _library.toggleVisualSelection(); break;
      case CommandAction::SelectAll: _library.markAllTracks(); break;
      case CommandAction::SelectClear: _library.clearMarks(); break;
      case CommandAction::OrderMoveUp: applyListOrderCommand(ListOrderCommand::MoveUp); break;
      case CommandAction::OrderMoveDown: applyListOrderCommand(ListOrderCommand::MoveDown); break;
      case CommandAction::OrderMoveToTop: applyListOrderCommand(ListOrderCommand::MoveToTop); break;
      case CommandAction::OrderMoveToBottom: applyListOrderCommand(ListOrderCommand::MoveToBottom); break;
      case CommandAction::OrderReset: applyListOrderCommand(ListOrderCommand::Reset); break;
      case CommandAction::EditProperties: editSelectedTrackProperties(TrackEditorMode::Properties); break;
      case CommandAction::EditTags: editSelectedTrackProperties(TrackEditorMode::Tags); break;
      case CommandAction::CreateList: openListAuthoring(ListEditorMode::New); break;
      case CommandAction::EditList: openListAuthoring(ListEditorMode::Edit); break;
      case CommandAction::DeleteList: deleteList(); break;
      case CommandAction::OpenSettings:
        cancelTransientInteractions();
        _library.commitVisualSelection();
        _shell.closeInput();
        _settings.open();
        break;
      case CommandAction::Play: std::ignore = tryPlaySelectedTrack(); break;
      case CommandAction::TogglePlayback: executePlaybackCommand(uimodel::PlaybackCommand::PlayPause); break;
      case CommandAction::Stop: executePlaybackCommand(uimodel::PlaybackCommand::Stop); break;
      case CommandAction::Previous: executePlaybackCommand(uimodel::PlaybackCommand::Previous); break;
      case CommandAction::Next: executePlaybackCommand(uimodel::PlaybackCommand::Next); break;
      case CommandAction::Shuffle: executePlaybackCommand(uimodel::PlaybackCommand::ToggleShuffle); break;
      case CommandAction::Repeat: executePlaybackCommand(uimodel::PlaybackCommand::CycleRepeat); break;
      case CommandAction::ToggleMute: _volumeViewModel.toggleMuted(); break;
      case CommandAction::Back:
      case CommandAction::Forward:
        if (!_library.navigateHistory(command.action == CommandAction::Forward))
        {
          postActivityNotification(rt::NotificationSeverity::Info,
                                   std::string{i18n::requiredText(
                                     _library.textCatalog(), i18n::SharedMessageId::WorkspaceHistoryUnavailable)});
        }
        else
        {
          leaveNavigation();
        }

        break;
      case CommandAction::Quit: _requestExit(); break;
    }
  }

  void EventController::postActivityNotification(rt::NotificationSeverity const severity, std::string message)
  {
    auto const lifetime = severity == rt::NotificationSeverity::Info ? rt::NotificationLifetime::transient()
                                                                     : rt::NotificationLifetime::history();
    _notifications.post(
      rt::NotificationRequest{.severity = severity, .message = std::move(message), .lifetime = lifetime});
  }

  std::optional<bool> EventController::handleButtonPress(ftxui::Mouse const& mouse)
  {
    if (!isModalOverlay(_shell.overlay()))
    {
      if (tryHandlePlaybackMetadataPress(mouse))
      {
        return true;
      }

      if (_library.isVisualSelectionActive() && containsMouse(_hitRegions.cancelSelectionBox, mouse))
      {
        _library.cancelVisualSelection();
        return true;
      }

      if (tryHandlePlaybackModePress(mouse))
      {
        return true;
      }

      auto const hit =
        std::ranges::find_if(_hitRegions.statusActions,
                             [&](StatusActionHitRegion const& region) { return containsMouse(region.box, mouse); });

      if (hit != _hitRegions.statusActions.end())
      {
        auto const filterAction = hit->action == KeyAction::EditQuickFilter || hit->action == KeyAction::ClearFilter;

        if (!filterAction || _library.isFilterTargetCurrent(_hitRegions.statusFilterProjectionPtr))
        {
          executeKeyAction(hit->action);
        }

        return true;
      }

      if (contains(_hitRegions.volumeBox, mouse.x, mouse.y))
      {
        runCommand(Command{.action = CommandAction::ToggleMute});
        return true;
      }
    }

    if (contains(_hitRegions.settingsButtonBox, mouse.x, mouse.y))
    {
      runCommand(Command{.action = CommandAction::OpenSettings});
      return true;
    }

    if (contains(_hitRegions.outputDeviceButtonBox, mouse.x, mouse.y))
    {
      toggleOutputDevices();
      return true;
    }

    if (contains(_hitRegions.soulButtonBox, mouse.x, mouse.y))
    {
      executePlaybackCommand(uimodel::PlaybackCommand::PlayPause);
      return true;
    }

    if (contains(_hitRegions.libraryButtonBox, mouse.x, mouse.y))
    {
      toggleLists();
      return true;
    }

    if (contains(_hitRegions.presentationButtonBox, mouse.x, mouse.y))
    {
      togglePresentationPanel();
      return true;
    }

    if (contains(_hitRegions.activityStatusBox, mouse.x, mouse.y))
    {
      auto const& view = _activityStatusViewModel.viewState();

      if (uimodel::hasDetailContent(view.detail) || view.compact.hasDetails)
      {
        toggleNotificationCenter();
        return true;
      }

      if (view.compact.dismissible)
      {
        _activityStatusViewModel.dismissCompact();
        return true;
      }

      return true;
    }

    return std::nullopt;
  }
} // namespace ao::tui
