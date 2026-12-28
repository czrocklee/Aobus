// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "playback/PlaybackTimeControl.h"

#include "playback/PlaybackFrameTime.h"
#include <ao/rt/playback/PlaybackService.h>
#include <ao/uimodel/playback/seek/PlaybackPosition.h>
#include <ao/uimodel/playback/seek/PlaybackPositionInteraction.h>

#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Windows.Foundation.h>

#include <chrono>
#include <memory>
#include <optional>
#include <utility>

namespace ao::winui
{
  PlaybackTimeControl::PlaybackTimeControl(PlaybackTimeControlConfig config, ao::rt::PlaybackService& playback)
    : _text{std::move(config.text)}, _mode{config.mode}, _loaded{_text.IsLoaded()}
  {
    _loadedRevoker = _text.Loaded(
      winrt::auto_revoke,
      [this](winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&)
      {
        _loaded = true;
        renderCurrentState();
        updateRenderingRegistration();
      });
    _unloadedRevoker = _text.Unloaded(
      winrt::auto_revoke,
      [this](winrt::Windows::Foundation::IInspectable const&, winrt::Microsoft::UI::Xaml::RoutedEventArgs const&)
      {
        _loaded = false;
        _renderingRevoker.revoke();
      });

    _viewModelPtr = std::make_unique<uimodel::PlaybackPositionViewModel>(
      playback, [this](uimodel::PlaybackPositionViewState const& state) { applyState(state); });
  }

  PlaybackTimeControl::~PlaybackTimeControl()
  {
    stop();
  }

  void PlaybackTimeControl::stop() noexcept
  {
    _viewModelPtr.reset();
    _renderingRevoker.revoke();
    _interpolator.reset();
    _state = {};
    _dirty = true;
    _lastElapsed = std::chrono::seconds{0};
    _optLastDuration.reset();
  }

  void PlaybackTimeControl::resetPresentation()
  {
    if (_text)
    {
      _text.Text(winrt::to_hstring(uimodel::describeTimeTemplate(_mode)));
    }
  }

  void PlaybackTimeControl::applyState(uimodel::PlaybackPositionViewState const& state)
  {
    _state = state;

    if (!state.hasTrack)
    {
      _interpolator.reset();
      _dirty = true;
    }
    else if (!state.isPreviewing)
    {
      _interpolator.updateState(state.elapsed, state.duration, state.isPlaying);
    }

    renderCurrentState();
    updateRenderingRegistration();
  }

  void PlaybackTimeControl::updateRenderingRegistration()
  {
    auto const shouldRender =
      _mode != uimodel::PlaybackTimeMode::Duration && _loaded && !_state.isPreviewing && _interpolator.isPlaying();

    if (!shouldRender)
    {
      _renderingRevoker.revoke();
    }
    else if (!_renderingRevoker)
    {
      _renderingRevoker = winrt::Microsoft::UI::Xaml::Media::CompositionTarget::Rendering(
        winrt::auto_revoke,
        [this](winrt::Windows::Foundation::IInspectable const&, winrt::Windows::Foundation::IInspectable const&)
        { renderFrame(); });
    }
  }

  void PlaybackTimeControl::renderFrame()
  {
    if (!_loaded || _state.isPreviewing)
    {
      updateRenderingRegistration();
      return;
    }

    renderCurrentState();
  }

  void PlaybackTimeControl::renderCurrentState()
  {
    if (!_state.hasTrack)
    {
      resetPresentation();
      return;
    }

    auto const elapsed = _state.isPreviewing ? _state.elapsed : _interpolator.interpolateElapsed(playbackFrameTime());
    updateText(elapsed, _interpolator.lastDuration());
  }

  void PlaybackTimeControl::updateText(std::chrono::milliseconds const elapsed,
                                       std::chrono::milliseconds const duration)
  {
    auto const coarseElapsed = std::chrono::duration_cast<std::chrono::seconds>(elapsed);
    // A known subsecond total renders as 0:00, not the unknown-duration marker.
    auto const optCoarseDuration = duration > std::chrono::milliseconds{0}
                                     ? std::optional{std::chrono::duration_cast<std::chrono::seconds>(duration)}
                                     : std::nullopt;

    switch (_mode)
    {
      case uimodel::PlaybackTimeMode::Elapsed:
        if (!_dirty && coarseElapsed == _lastElapsed)
        {
          return;
        }

        break;
      case uimodel::PlaybackTimeMode::Duration:
        if (!_dirty && optCoarseDuration == _optLastDuration)
        {
          return;
        }

        break;
      case uimodel::PlaybackTimeMode::Combined:
      default:
        if (!_dirty && coarseElapsed == _lastElapsed && optCoarseDuration == _optLastDuration)
        {
          return;
        }

        break;
    }

    _lastElapsed = coarseElapsed;
    _optLastDuration = optCoarseDuration;
    _dirty = false;
    _text.Text(winrt::to_hstring(uimodel::formatPlaybackTime(_mode, elapsed, duration)));
  }
} // namespace ao::winui
