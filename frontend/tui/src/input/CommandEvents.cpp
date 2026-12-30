// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/GoToMenu.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryScanController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListChooserRows.h"
#include "tui/list/ListOrderController.h"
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
#include <ao/rt/NotificationIds.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/status/activity/ActivityStatusViewModel.h>
#include <ao/uimodel/status/activity/ActivityStatusViewState.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::tui
{
  namespace
  {
    uimodel::ListMembershipOperation membershipOperation(CommandAction const action)
    {
      return action == CommandAction::AddToPlaylist ? uimodel::ListMembershipOperation::Add
                                                    : uimodel::ListMembershipOperation::Remove;
    }
  } // namespace

  std::string EventController::commandHint() const
  {
    auto const* item = _shell.selectedCommandCompletion();

    if (_shell.inputMode() != ShellInputMode::Command || item == nullptr)
    {
      return {};
    }

    auto const* alias = std::get_if<std::reference_wrapper<CommandAliasSpec const>>(&item->command);

    if (alias == nullptr)
    {
      return {};
    }

    if (auto const action = alias->get().action; action == CommandAction::CreateListFromFilter)
    {
      if (auto filterRes = _library.filterForNewList(); !filterRes)
      {
        return std::move(filterRes.error().message);
      }
    }
    else if (action == CommandAction::AddToPlaylist || action == CommandAction::RemoveFromPlaylist)
    {
      return _listAuthoring.membershipHint(membershipOperation(action),
                                           _library.currentListId(),
                                           _library.hasFocusedTrack() || !_library.markedIds().empty());
    }
    else if (auto const optMetadata = goToMetadata(action); optMetadata)
    {
      if (auto const subject = metadataSubject(*optMetadata);
          std::holds_alternative<std::monostate>(subject.target(optMetadata->field)))
      {
        return optMetadata->unavailableReason(_library.textCatalog(), subject);
      }
    }

    return {};
  }

  void EventController::handOffInputToModal()
  {
    cancelTransientInteractions();
    // Row changes under the modal and motion after dismissal must not reshape the captured marks.
    _library.commitVisualSelection();
    _shell.closeInput();
  }

  void EventController::editSelectedTrackProperties(TrackEditorMode const mode)
  {
    if (_trackEdit.tryOpen(_library.trackSelection(), mode))
    {
      handOffInputToModal();
    }
  }

  bool EventController::tryHandleListCreation(ftxui::Event const& event)
  {
    if (auto const optAction = listCreationAction(_keymapPlan, event); optAction)
    {
      runCommand({.action = *optAction});
      return true;
    }

    return false;
  }

  ListId EventController::listAuthoringTargetId() const
  {
    if (_shell.overlay() == Overlay::ListChooser && !_library.chooserRows().entries().empty())
    {
      return _library.chooserRows().entries()[_library.selectedList()].id;
    }

    if (_shell.isNavigationFocused())
    {
      return _library.navigation().cursor();
    }

    return _library.currentListId();
  }

  void EventController::createList(CommandAction const action)
  {
    bool opened = false;

    if (action == CommandAction::CreateListFromFilter)
    {
      auto filterRes = _library.filterForNewList();

      if (!filterRes)
      {
        _notifications.createOrUpdate(rt::NotificationReportKey{"tui.list.from-filter"},
                                      {
                                        .severity = rt::NotificationSeverity::Warning,
                                        .message = std::move(filterRes.error().message),
                                        .lifetime = rt::NotificationLifetime::transient(),
                                      });
        return;
      }

      opened = _listAuthoring.tryOpenNew(_library.currentListId(), std::string{*filterRes});
    }
    else
    {
      auto const targetId = listAuthoringTargetId();
      opened = action == CommandAction::CreatePlaylist ? _listAuthoring.tryOpenNewPlaylist(targetId)
                                                       : _listAuthoring.tryOpenNew(targetId);
    }

    if (opened)
    {
      handOffInputToModal();

      if (_shell.overlay() == Overlay::ListChooser)
      {
        closeOverlay();
      }
    }
  }

  void EventController::editList()
  {
    if (_listAuthoring.tryOpenEdit(listAuthoringTargetId()))
    {
      handOffInputToModal();
    }
  }

  void EventController::deleteList()
  {
    if (_listAuthoring.tryDelete(listAuthoringTargetId()))
    {
      handOffInputToModal();
    }
  }

  void EventController::applyListOrderCommand(ListOrderCommand const command)
  {
    _listOrder.apply(command,
                     _library.activeViewId(),
                     command == ListOrderCommand::Reset ? std::vector<TrackId>{} : _library.selectedTrackIds());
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
      case CommandAction::OpenCurrentArtist:
      case CommandAction::OpenCurrentAlbum:
      case CommandAction::OpenCurrentComposer:
      case CommandAction::OpenCurrentWork:
      case CommandAction::OpenFocusedArtist:
      case CommandAction::OpenFocusedAlbum:
      case CommandAction::OpenFocusedComposer:
      case CommandAction::OpenFocusedWork:
      {
        auto const optMetadata = goToMetadata(command.action);
        AO_INVARIANT(optMetadata, "A metadata command must identify its subject and field");
        navigateMetadata(*optMetadata, metadataSubject(*optMetadata));
        break;
      }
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
      case CommandAction::CreateList:
      case CommandAction::CreateListFromFilter:
      case CommandAction::CreatePlaylist: createList(command.action); break;
      case CommandAction::AddToPlaylist:
      case CommandAction::RemoveFromPlaylist:
        if (_listAuthoring.tryOpenMembership(
              membershipOperation(command.action), _library.currentListId(), _library.trackSelection()))
        {
          handOffInputToModal();
        }

        break;
      case CommandAction::EditList: editList(); break;
      case CommandAction::DeleteList: deleteList(); break;
      case CommandAction::OpenSettings:
        handOffInputToModal();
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
