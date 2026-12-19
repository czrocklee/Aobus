// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/playback/output/VolumeViewModel.h>

#include <ao/Contract.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/playback/PlaybackService.h>
#include <ao/rt/playback/PlaybackSnapshot.h>
#include <ao/uimodel/playback/output/PlaybackOutputText.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <utility>

namespace ao::uimodel
{
  VolumeViewModel::VolumeViewModel(rt::PlaybackService& playback)
    : _playback{playback}, _commands{playback.commands()}
  {
  }

  VolumeViewModel::VolumeViewModel(rt::PlaybackService& playback,
                                   i18n::MessageCatalog const& textCatalog,
                                   std::function<void(VolumeViewState const&)> onRender)
    : VolumeViewModel{playback}
  {
    AO_EXPECTS(onRender, "A presenting VolumeViewModel requires a render callback");
    _optTextCatalog = textCatalog;
    _onRender = std::move(onRender);
    _snapshotSub = _playback.events().onSnapshot(
      [this](rt::PlaybackSnapshot const& snapshot)
      {
        if (snapshot.transport.volume != _lastVolume)
        {
          render(snapshot.transport.volume);
        }
      });
    render(_playback.snapshot().transport.volume);
  }

  void VolumeViewModel::handleVolumeChanged(float volume)
  {
    _commands.setVolume(volume);
  }

  void VolumeViewModel::handleMutedChanged(bool muted)
  {
    _commands.setMuted(muted);
  }

  void VolumeViewModel::toggleMuted()
  {
    _commands.setMuted(!_playback.snapshot().transport.volume.muted);
  }

  void VolumeViewModel::adjustVolume(float const delta)
  {
    auto const volume = _playback.snapshot().transport.volume;
    auto const newVolume = std::clamp(volume.level + delta, 0.0F, 1.0F);

    if (volume.muted && newVolume > volume.level)
    {
      _commands.setMuted(false);
    }

    _commands.setVolume(newVolume);
  }

  void VolumeViewModel::render(rt::VolumeState const& volume)
  {
    AO_INVARIANT(_optTextCatalog && _onRender, "Volume presentation requires a text catalog and render callback");
    _lastVolume = volume;

    auto const view = VolumeViewState{
      .visible = volume.available,
      .volume = volume.level,
      .isHardwareAssisted = volume.hardwareAssisted,
      .muted = volume.muted,
      .indicatorKind = resolveIndicatorKind(volume.level, volume.muted),
      .tooltip = volumeTooltip(*_optTextCatalog,
                               static_cast<std::int32_t>(std::round(volume.level * 100.0F)),
                               volume.muted,
                               volume.hardwareAssisted),
    };

    _onRender(view);
  }

  VolumeIndicatorKind VolumeViewModel::resolveIndicatorKind(float const volume, bool const muted) noexcept
  {
    if (muted || volume <= 0.0F)
    {
      return VolumeIndicatorKind::Muted;
    }

    constexpr float kLowVolumeThreshold = 0.33F;
    constexpr float kMediumVolumeThreshold = 0.66F;

    if (volume <= kLowVolumeThreshold)
    {
      return VolumeIndicatorKind::Low;
    }

    if (volume <= kMediumVolumeThreshold)
    {
      return VolumeIndicatorKind::Medium;
    }

    return VolumeIndicatorKind::High;
  }
} // namespace ao::uimodel
