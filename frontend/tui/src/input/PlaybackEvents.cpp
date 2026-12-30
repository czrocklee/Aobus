// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/command/Command.h"
#include "tui/command/CommandCompletionResult.h"
#include "tui/command/GoToMenu.h"
#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/playback/PlaybackPanel.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/PlaybackMode.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/playback/PlaybackCommands.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/uimodel/library/track/TrackNavigation.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>
#include <ao/uimodel/playback/seek/PlaybackPositionInteraction.h>

#include <ftxui/component/mouse.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace ao::tui
{
  void EventController::revealCurrentTrack()
  {
    _playback.commands().revealPublishedTrack();
  }

  std::string EventController::commandNavigationHint() const
  {
    auto const& completion = _shell.commandCompletion();

    if (_shell.inputMode() != ShellInputMode::Command || !completion)
    {
      return {};
    }

    auto const& item = completion->items[static_cast<std::size_t>(_shell.commandCompletionSelection())];
    auto const* alias = std::get_if<std::reference_wrapper<CommandAliasSpec const>>(&item.command);

    if (alias == nullptr)
    {
      return {};
    }

    if (auto const optAction = goToMetadata(alias->get().action); optAction)
    {
      if (auto const subject = metadataSubject(*optAction);
          std::holds_alternative<std::monostate>(subject.target(optAction->field)))
      {
        return optAction->unavailableReason(_library.textCatalog(), subject);
      }
    }

    return {};
  }

  uimodel::TrackNavigationSubject EventController::metadataSubject(GoToMetadata const target) const
  {
    return target.focused ? _library.focusedNavigationSubject()
                          : _library.navigationSubject(_playback.snapshot().transport.nowPlaying);
  }

  void EventController::navigateMetadata(GoToMetadata const target, uimodel::TrackNavigationSubject const& subject)
  {
    auto const& catalog = _library.textCatalog();
    auto const destination = subject.target(target.field);

    if (std::holds_alternative<std::monostate>(destination))
    {
      postActivityNotification(rt::NotificationSeverity::Info, target.unavailableReason(catalog, subject));
      return;
    }

    auto const byArtist = std::holds_alternative<uimodel::FilterByArtist>(destination);
    auto const res = byArtist ? _library.navigateToArtist(subject.artist)
                              : _library.revealTrackGroup(subject.trackId, std::get<rt::BuiltinPreset>(destination));

    if (!res)
    {
      APP_LOG_ERROR("Failed to navigate TUI track metadata: {}", res.error().message);
      auto const reason = byArtist && res.error().code == Error::Code::FormatRejected
                            ? i18n::TuiMessageId::GoToArtistFilterFailed
                            : i18n::TuiMessageId::GoToUnavailable;
      postActivityNotification(rt::NotificationSeverity::Warning, std::string{i18n::requiredText(catalog, reason)});
      return;
    }

    leaveNavigation();
    _shell.focusTracks();
  }

  bool EventController::tryPlaySelectedTrack()
  {
    if (auto const* track = _library.selectedTrackRow();
        track != nullptr && _playback.commands().startFromView(_library.activeViewId(), track->id))
    {
      return true;
    }

    postActivityNotification(
      rt::NotificationSeverity::Warning,
      std::string{i18n::requiredText(_library.textCatalog(), i18n::SharedMessageId::PlaybackStartFailed)});
    return false;
  }

  void EventController::reportPlaybackControlUnavailable()
  {
    postActivityNotification(
      rt::NotificationSeverity::Warning,
      std::string{i18n::requiredText(_library.textCatalog(), i18n::SharedMessageId::PlaybackControlUnavailable)});
  }

  void EventController::executePlaybackCommand(uimodel::PlaybackCommand const command)
  {
    // The start callback reports its own admission failure, distinct from an unavailable control.
    if (!_playbackActions.isEnabled(command))
    {
      if (command != uimodel::PlaybackCommand::Stop)
      {
        reportPlaybackControlUnavailable();
      }

      return;
    }

    if (_playbackActions.tryExecute(command) &&
        (command == uimodel::PlaybackCommand::ToggleShuffle || command == uimodel::PlaybackCommand::CycleRepeat))
    {
      auto const& state = _playback.snapshot().succession;
      auto repeat = std::string_view{"off"};

      switch (state.repeat)
      {
        case rt::RepeatMode::Off: break;
        case rt::RepeatMode::All: repeat = "all"; break;
        case rt::RepeatMode::One: repeat = "one"; break;
      }

      postActivityNotification(
        rt::NotificationSeverity::Info,
        i18n::requiredFormat(_library.textCatalog(),
                             i18n::SharedMessageId::PlaybackModes,
                             {{"shuffle", state.shuffle == rt::ShuffleMode::On ? "on" : "off"}, {"repeat", repeat}}));
    }
  }

  std::optional<bool> EventController::handleSeekRailPress(ftxui::Mouse const& mouse, bool const modalInputActive)
  {
    if (modalInputActive || !contains(_hitRegions.seekRailBox, mouse.x, mouse.y))
    {
      return std::nullopt;
    }

    syncSeekSlider();

    if (!_seekSlider.tryBeginPointerInteraction())
    {
      return false;
    }

    _workspaceGesture = SeekRailDrag{};
    applySeekUpdate(_seekSlider.valueChanged(seekRailElapsed(mouse.x)));
    return true;
  }

  bool EventController::tryHandlePlaybackMetadataPress(ftxui::Mouse const& mouse)
  {
    auto const& metadata = _hitRegions.playbackMetadata;
    auto const titleHit = containsMouse(metadata.title, mouse);
    auto const artistHit = containsMouse(metadata.artist, mouse);
    auto const albumHit = containsMouse(metadata.album, mouse);

    if (!titleHit && !artistHit && !albumHit)
    {
      return false;
    }

    // A playback update must repaint before its new subject owns these cells.
    if (metadata.nowPlaying != _playback.snapshot().transport.nowPlaying)
    {
      return true;
    }

    if (titleHit)
    {
      revealCurrentTrack();
      return true;
    }

    auto const subject = _library.navigationSubject(metadata.nowPlaying);

    if (albumHit ? subject.album == metadata.nowPlaying.album : subject.artist == metadata.nowPlaying.artist)
    {
      navigateMetadata({.field = albumHit ? rt::TrackField::Album : rt::TrackField::Artist, .focused = false}, subject);
    }

    return true;
  }

  bool EventController::tryHandlePlaybackModePress(ftxui::Mouse const& mouse)
  {
    if (!containsMouse(_hitRegions.playbackModeBox, mouse))
    {
      return false;
    }

    if (!_playbackActions.isEnabled(uimodel::PlaybackCommand::ToggleShuffle) ||
        !_playbackActions.isEnabled(uimodel::PlaybackCommand::CycleRepeat))
    {
      reportPlaybackControlUnavailable();
      return true;
    }

    auto const& current = _playback.snapshot().succession;

    if (auto const optPreset = playbackModePreset(current.shuffle, current.repeat); optPreset)
    {
      _playback.commands().setPlaybackMode(optPreset->next.shuffle, optPreset->next.repeat);
    }

    return true;
  }

  void EventController::syncSeekSlider()
  {
    auto const& state = _playback.snapshot().transport;
    _seekSlider.applyViewState(state.duration, state.duration > std::chrono::milliseconds{0}, state.occurrenceId);
  }

  std::chrono::milliseconds EventController::seekRailElapsed(std::int32_t const column) const
  {
    auto const duration = _seekSlider.duration();

    if (duration <= std::chrono::milliseconds{0})
    {
      return std::chrono::milliseconds{0};
    }

    auto const& seekRailBox = _hitRegions.seekRailBox;
    auto const railColumns = std::max(1, seekRailBox.x_max - seekRailBox.x_min + 1);
    auto const denominator = std::max(1, railColumns - 1);
    auto const relativeColumn = std::clamp(column - seekRailBox.x_min, 0, denominator);
    auto const fraction = static_cast<double>(relativeColumn) / static_cast<double>(denominator);
    auto const elapsed =
      static_cast<std::chrono::milliseconds::rep>(std::llround(static_cast<double>(duration.count()) * fraction));
    return std::chrono::milliseconds{elapsed};
  }

  void EventController::applySeekUpdate(uimodel::SeekSliderUpdate const& update)
  {
    switch (update.action)
    {
      case uimodel::SeekSliderAction::None: return;
      case uimodel::SeekSliderAction::Preview: _seekViewModel.seekPreview(update.occurrenceId, update.elapsed); return;
      case uimodel::SeekSliderAction::Commit: _seekViewModel.seekFinal(update.occurrenceId, update.elapsed); return;
    }
  }
} // namespace ao::tui
