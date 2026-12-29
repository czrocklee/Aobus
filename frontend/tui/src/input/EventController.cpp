// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/input/EventController.h"

#include "tui/command/Command.h"
#include "tui/command/GoToMenu.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/SelectionNavigation.h"
#include "tui/input/HitRegions.h"
#include "tui/input/Keymap.h"
#include "tui/library/LibraryController.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/playback/OutputDeviceController.h"
#include "tui/preference/SettingsEditor.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/track/TrackSection.h"
#include "tui/track/edit/TrackEditController.h"
#include <ao/CoreIds.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/playback/PlaybackEvents.h>
#include <ao/rt/playback/PlaybackService.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>

#include <cstdint>
#include <optional>
#include <utility>
#include <variant>

namespace ao::tui
{
  namespace
  {
    bool isPopoverOverlay(Overlay const overlay)
    {
      switch (overlay)
      {
        case Overlay::QualityPanel:
        case Overlay::OutputDevices:
        case Overlay::PresentationPanel:
        case Overlay::Notifications:
        case Overlay::Help:
        case Overlay::ListChooser:
        case Overlay::GoTo: return true;
        case Overlay::None: return false;
      }

      return false;
    }

    bool isOverlayActive(Overlay const overlay) noexcept
    {
      return overlay != Overlay::None;
    }
  } // namespace

  EventController::EventController(ShellInteractionModel& shell,
                                   LibraryController& library,
                                   async::Runtime& asyncRuntime,
                                   rt::PlaybackService& playback,
                                   KeymapPlan const& keymapPlan,
                                   EventControllerBindings bindings)
    : _shell{shell}
    , _library{library}
    , _keymapPlan{keymapPlan}
    , _asyncRuntime{asyncRuntime}
    , _playback{playback}
    , _playbackActions{_playback, [this] { return tryPlaySelectedTrack(); }}
    , _seekViewModel{_playback, {}}
    , _volumeViewModel{_playback}
    , _outputDevices{bindings.outputDevices}
    , _hitRegions{bindings.hitRegions}
    , _trackColumnLayouts{bindings.trackColumnLayouts}
    , _trackColumnResizePreview{bindings.trackColumnResizePreview}
    , _activityStatusViewModel{bindings.activityStatusViewModel}
    , _notifications{bindings.notifications}
    , _libraryScan{bindings.libraryScan}
    , _listOrder{bindings.listOrder}
    , _trackEdit{bindings.trackEdit}
    , _listAuthoring{bindings.listAuthoring}
    , _settings{bindings.settings}
    , _preferences{bindings.preferences}
    , _requestRefresh{std::move(bindings.requestRefresh)}
    , _requestExit{std::move(bindings.requestExit)}
    , _isExitWaiting{std::move(bindings.isExitWaiting)}
    , _commandCompletionCallback{std::move(bindings.commandCompletionCallback)}
    , _filterCompletionCallback{std::move(bindings.filterCompletionCallback)}
    , _requestLayoutCheckpoint{std::move(bindings.requestLayoutCheckpoint)}
  {
    _playbackActions.setSelectionAvailable(_library.hasFocusedTrack());
    _trackCursorSub = _library.signalTrackCursorAvailable().connect(
      [this](bool const available) { _playbackActions.setSelectionAvailable(available); });
    _revealSub = _playback.events().onRevealTrackRequested(
      [this](rt::PlaybackRevealTrackRequest const& request)
      {
        auto res = request.fromPlaybackSource
                     ? _library.revealPlayingTrack(request.trackId, request.preferredListId)
                     : _library.revealTrack(request.trackId, request.preferredViewId, request.preferredListId);

        if (!res)
        {
          auto const severity =
            request.trackId == kInvalidTrackId ? rt::NotificationSeverity::Info : rt::NotificationSeverity::Warning;
          postActivityNotification(severity, std::move(res.error().message));
          return;
        }

        postActivityNotification(rt::NotificationSeverity::Info, std::move(*res));
        leaveNavigation();
      });
  }

  bool EventController::tryHandleEvent(ftxui::Event const& event)
  {
    syncWorkspaceGeometry();

    if (hasWorkspaceGesture() && (_settings.isActive() || _trackEdit.isActive() || _listAuthoring.isActive() ||
                                  _shell.isInputActive() || isModalOverlay(_shell.overlay())))
    {
      cancelWorkspaceGestures();
    }

    if (event == ftxui::Event::CtrlC)
    {
      _requestExit();
      return true;
    }

    if (event == ftxui::Event::Custom)
    {
      return false;
    }

    if (!event.is_mouse())
    {
      _lastClickedTrack = kInvalidTrackId;
    }

    // Waiting for a submitted write swallows ordinary input; only the Ctrl-C
    // above can stop the wait.
    if (isExitWaiting())
    {
      return true;
    }

    if (event.is_mouse() && !_preferences.mouseEnabled)
    {
      return true;
    }

    if (event.is_mouse())
    {
      auto mouseEvent = event;
      _optLastMouse = mouseEvent.mouse();
    }

    // An open editor owns the whole surface, including keys and mouse events
    // it has no use for, so nothing behind it can act on stale geometry.
    if (_settings.tryHandleEvent(event) || _trackEdit.tryHandleEvent(event) || _listAuthoring.tryHandleEvent(event))
    {
      return true;
    }

    if (tryHandleKeyboardPanelResize(event))
    {
      return true;
    }

    dismissStaleCompletion();

    if (event.is_mouse())
    {
      auto mouseEvent = event;

      if (tryHandleListSearchEvent(event))
      {
        return true;
      }

      return tryHandleMouse(mouseEvent.mouse());
    }

    if (_shell.isInputActive())
    {
      return tryHandleCommandEvent(event);
    }

    if (std::holds_alternative<PanelResizeInteraction>(_workspaceGesture))
    {
      // Pointer resize owns motion/release; ordinary keys act after rollback.
      // Escape only cancels, so it cannot also clear the workspace selection.
      cancelWorkspaceGestures();

      if (event == ftxui::Event::Escape)
      {
        return true;
      }
    }

    if (tryHandlePanelResizeKey(event))
    {
      return true;
    }

    if (tryHandleListSearchEvent(event))
    {
      return true;
    }

    if (tryHandleDetailEvent(event) || tryHandleNavigationEvent(event))
    {
      return true;
    }

    // Escape is protocol-owned before any overlay sees it, so rebinding cannot
    // strand the user inside a modal surface. A running visual selection is the
    // innermost transient state of the workspace, so it wins whenever the
    // workspace is still drivable; a modal overlay took the keys that grow the
    // selection, so it is closed first and the selection survives.
    if (event == ftxui::Event::Escape)
    {
      if (!isModalOverlay(_shell.overlay()) && _library.isVisualSelectionActive())
      {
        _library.cancelVisualSelection();
        return true;
      }

      runCommand({.action = CommandAction::CloseOverlay});
      return true;
    }

    // A modal overlay answers everything, so reaching the workspace below means
    // the open overlay left this key alone.
    if (isOverlayActive(_shell.overlay()) && tryHandleOverlayEvent(event))
    {
      return true;
    }

    return tryHandleRootEvent(event);
  }

  bool EventController::tryRetireHover()
  {
    // Layout changes may retire hover, but must not resurrect a keyboard-cancelled
    // interaction or take pointer ownership from an active drag.
    if (!_optLastMouse || hasWorkspaceGesture() || (_hoveredButton == HoveredButton::None && !_qualityHoverVisible))
    {
      return false;
    }

    auto const hit = _hitRegions.hitTestButton(
      _optLastMouse->x,
      _optLastMouse->y,
      {
        .isTextInputActive = _shell.isInputActive() || _settings.isActive() || _trackEdit.isActive() ||
                             _listAuthoring.isActive() || !_preferences.mouseEnabled || isExitWaiting(),
        .isOverlayActive = isOverlayActive(_shell.overlay()),
      });

    if (hit.hoveredButton != _hoveredButton || hit.isQualityHoverVisible != _qualityHoverVisible)
    {
      _hoveredButton = HoveredButton::None;
      _qualityHoverVisible = false;
      return true;
    }

    return false;
  }

  void EventController::cancelTransientInteractions()
  {
    if (_shell.overlay() == Overlay::GoTo)
    {
      _shell.closeOverlay();
    }

    _lastClickedTrack = kInvalidTrackId;
    _navigationScrollbarDrag = false;
    cancelFilterDebounce();
    dismissCompletion();
    cancelWorkspaceGestures();
    _qualityHoverVisible = false;
    _hoveredButton = HoveredButton::None;
  }

  void EventController::toggleDetailPanel()
  {
    cancelWorkspaceGestures();
    _lastClickedTrack = kInvalidTrackId;
    _qualityHoverVisible = false;
    _shell.toggleDetail();
    _hoveredButton = HoveredButton::None;
    _hitRegions.detailToggleBox = kEmptyMouseBox;
    _hitRegions.detailDividerBox = kEmptyMouseBox;
    _hitRegions.detailPanel = {};
  }

  bool EventController::tryHandleMouse(ftxui::Mouse const& mouse)
  {
    auto const modalInputActive = _shell.isInputActive() || isModalOverlay(_shell.overlay());

    // A gesture aimed at the workspace cannot be finished across a surface that
    // took the workspace away, whichever of the two arrived first.
    if (modalInputActive && hasWorkspaceGesture())
    {
      cancelWorkspaceGestures();
      return false;
    }

    if (_shell.isInputActive())
    {
      return tryHandleInputMouse(mouse);
    }

    // An admitted gesture owns pointer motion and release across workspace panes.
    if (auto const optHandled = handleActiveMouseDrag(mouse); optHandled)
    {
      return *optHandled;
    }

    if (tryBeginPanelResize(mouse))
    {
      return true;
    }

    if (auto const optHandled = tryHandleNavigationMouse(mouse); optHandled)
    {
      return *optHandled;
    }

    if (auto const optHandled = tryHandleDetailMouse(mouse); optHandled)
    {
      return *optHandled;
    }

    if (auto const wheel = mouseWheelDirection(mouse); wheel != 0)
    {
      return tryHandleMouseWheel(mouse, wheel);
    }

    if (mouse.motion == ftxui::Mouse::Moved)
    {
      return tryHandleMouseMove(mouse);
    }

    if (mouse.button != ftxui::Mouse::Left || mouse.motion != ftxui::Mouse::Pressed)
    {
      return false;
    }

    if (_shell.overlay() == Overlay::GoTo &&
        (tryHandleGoToPress(mouse, _hitRegions.goToStatus) || _hitRegions.overlayPanel.box.IsEmpty()))
    {
      return true;
    }

    if (isOverlayActive(_shell.overlay()) && containsMouse(_hitRegions.overlayPanel.box, mouse))
    {
      _lastClickedTrack = kInvalidTrackId;
      tryHandleOverlayPress(mouse);
      return true;
    }

    if (isPopoverOverlay(_shell.overlay()) && !_hitRegions.overlayPanel.box.IsEmpty())
    {
      _lastClickedTrack = kInvalidTrackId;
      closeOverlay();
      return true;
    }

    if (auto const optHandled = handleSeekRailPress(mouse, modalInputActive); optHandled)
    {
      _lastClickedTrack = kInvalidTrackId;
      return *optHandled;
    }

    if (isLeftPress(mouse) && containsMouse(_hitRegions.trackTableBox, mouse))
    {
      leaveNavigation();
      _shell.focusTracks();
    }

    if (auto const optHandled = handleColumnResizePress(mouse); optHandled)
    {
      _lastClickedTrack = kInvalidTrackId;
      return *optHandled;
    }

    if (tryHandleColumnSortPress(mouse))
    {
      _lastClickedTrack = kInvalidTrackId;
      return true;
    }

    if (auto const optHandled = handleScrollbarPress(mouse); optHandled)
    {
      _lastClickedTrack = kInvalidTrackId;
      return *optHandled;
    }

    if (auto const optHandled = handleSectionPress(mouse); optHandled)
    {
      _lastClickedTrack = kInvalidTrackId;
      return *optHandled;
    }

    if (auto const optHandled = handleButtonPress(mouse); optHandled)
    {
      _lastClickedTrack = kInvalidTrackId;
      return *optHandled;
    }

    if (tryHandleOverlayPress(mouse))
    {
      return true;
    }

    return !isModalOverlay(_shell.overlay()) && tryHandleTrackPress(mouse);
  }

  std::optional<bool> EventController::handleActiveMouseDrag(ftxui::Mouse const& mouse)
  {
    if (std::holds_alternative<PanelResizeInteraction>(_workspaceGesture))
    {
      return tryHandlePanelResizeDrag(mouse);
    }

    if (std::holds_alternative<SeekRailDrag>(_workspaceGesture))
    {
      if (mouse.motion == ftxui::Mouse::Moved || mouse.motion == ftxui::Mouse::Released)
      {
        syncSeekSlider();
        auto const elapsed = seekRailElapsed(mouse.x);
        auto const update = mouse.motion == ftxui::Mouse::Released ? _seekSlider.endPointerInteraction(elapsed)
                                                                   : _seekSlider.valueChanged(elapsed);
        applySeekUpdate(update);

        if (mouse.motion == ftxui::Mouse::Released)
        {
          _workspaceGesture = std::monostate{};
        }

        return true;
      }

      // An intervening press abandons the preview instead of settling it with a Final.
      _workspaceGesture = std::monostate{};
      _seekSlider.reset();
      _seekViewModel.cancelPointerSeek();
    }

    if (std::holds_alternative<TrackScrollbarDrag>(_workspaceGesture))
    {
      if (mouse.motion == ftxui::Mouse::Moved || mouse.motion == ftxui::Mouse::Released)
      {
        auto const handled = trySelectTrackFromScrollbar(mouse.y);

        if (mouse.motion == ftxui::Mouse::Released)
        {
          _workspaceGesture = std::monostate{};
        }

        return handled;
      }

      _workspaceGesture = std::monostate{};
    }

    if (std::holds_alternative<TrackColumnResizeDrag>(_workspaceGesture))
    {
      return tryHandleTrackColumnResizeDrag(mouse);
    }

    return std::nullopt;
  }

  bool EventController::tryHandleMouseWheel(ftxui::Mouse const& mouse, std::int32_t const wheel)
  {
    _lastClickedTrack = kInvalidTrackId;

    if (containsMouse(_hitRegions.overlayPanel.box, mouse))
    {
      switch (_shell.overlay())
      {
        case Overlay::GoTo: _shell.scrollOverlay(wheel, static_cast<std::int32_t>(goToCommands().size()) - 1); break;
        case Overlay::ListChooser:
        case Overlay::PresentationPanel: tryMoveOverlaySelection(wheel); break;
        case Overlay::OutputDevices: _outputDevices.tryMoveSelection(wheel); break;
        case Overlay::Notifications: _notificationCenter.scroll(wheel * _preferences.wheelStep); break;
        case Overlay::QualityPanel:
        case Overlay::Help:
          _shell.scrollOverlay(wheel * _preferences.wheelStep,
                               _hitRegions.overlayPanel.contentBox.y_max - _hitRegions.overlayPanel.contentBox.y_min);
          break;
        case Overlay::None: return false;
      }

      return true;
    }

    if (isModalOverlay(_shell.overlay()))
    {
      return false;
    }

    if (contains(_hitRegions.volumeBox, mouse.x, mouse.y))
    {
      executeKeyAction(wheel < 0 ? KeyAction::VolumeUp : KeyAction::VolumeDown);
      return true;
    }

    if (contains(_hitRegions.trackTableBox, mouse.x, mouse.y))
    {
      _library.moveTrackSelection(wheel * _preferences.wheelStep);
      return true;
    }

    return false;
  }

  bool EventController::tryHandleMouseMove(ftxui::Mouse const& mouse)
  {
    auto const buttonHit = _hitRegions.hitTestButton(mouse.x,
                                                     mouse.y,
                                                     HitTestContext{
                                                       .isTextInputActive = _shell.isInputActive(),
                                                       .isOverlayActive = isOverlayActive(_shell.overlay()),
                                                     });
    bool handled = false;

    if (_hoveredButton != buttonHit.hoveredButton)
    {
      _hoveredButton = buttonHit.hoveredButton;
      handled = true;
    }

    if (_qualityHoverVisible != buttonHit.isQualityHoverVisible)
    {
      _qualityHoverVisible = buttonHit.isQualityHoverVisible;
      handled = true;
    }

    return handled;
  }

  bool EventController::tryHandleRootEvent(ftxui::Event const& event)
  {
    auto viewport = _hitRegions.trackTableBox;

    if (!viewport.IsEmpty())
    {
      ++viewport.y_min;
    }

    if (auto optDelta = listNavigationDelta(event, navigationPageRows(viewport)); optDelta)
    {
      if (event == ftxui::Event::PageUp || event == ftxui::Event::PageDown)
      {
        auto const selected = _library.selectedTrack();
        auto const visual = trackVisualRow(selected, _library.sections());
        auto const target = trackIndexForVisualRow(visual + *optDelta, _library.tracks().size(), _library.sections());
        _library.moveTrackSelection(target - selected);
      }
      else
      {
        _library.moveTrackSelection(*optDelta);
      }

      return true;
    }

    if (auto const optAction = _keymapPlan.actionFor(event); optAction)
    {
      executeKeyAction(*optAction);
      return true;
    }

    return false;
  }

  bool EventController::hasWorkspaceGesture() const noexcept
  {
    return _navigationScrollbarDrag || !std::holds_alternative<std::monostate>(_workspaceGesture);
  }

  void EventController::cancelWorkspaceGestures()
  {
    syncSeekSlider();
    _navigationScrollbarDrag = false;

    if (std::holds_alternative<SeekRailDrag>(_workspaceGesture) && _seekSlider.hasPendingFinalSeek())
    {
      applySeekUpdate(_seekSlider.endPointerInteraction(_playback.snapshot().transport.elapsed));
    }

    if (std::holds_alternative<PanelResizeInteraction>(_workspaceGesture))
    {
      _hoveredButton = HoveredButton::None;
    }

    _seekSlider.reset();
    _workspaceGesture = std::monostate{};
    _trackColumnResizePreview = {};
  }
} // namespace ao::tui
