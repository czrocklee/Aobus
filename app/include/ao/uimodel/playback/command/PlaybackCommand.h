// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ao::uimodel
{
  enum class PlaybackCommand : std::uint8_t
  {
    Play,
    Pause,
    PlayPause,
    Stop,
    Next,
    Previous,
    ToggleShuffle,
    CycleRepeat,
  };

  /** The spelling every shell accepts; the `playback.*` action ids carry the same one after their category. */
  constexpr std::string_view playbackCommandId(PlaybackCommand const command) noexcept
  {
    switch (command)
    {
      case PlaybackCommand::Play: return "play";
      case PlaybackCommand::Pause: return "pause";
      case PlaybackCommand::PlayPause: return "playPause";
      case PlaybackCommand::Stop: return "stop";
      case PlaybackCommand::Next: return "next";
      case PlaybackCommand::Previous: return "previous";
      case PlaybackCommand::ToggleShuffle: return "toggleShuffle";
      case PlaybackCommand::CycleRepeat: return "cycleRepeat";
    }

    return {};
  }

  std::optional<PlaybackCommand> playbackCommandFor(std::string_view id) noexcept;

  /// Every command id, for a descriptor that offers the whole transport.
  std::vector<std::string> playbackCommandIds();

  /// Every command, for a shell registering the whole transport.
  std::span<PlaybackCommand const> playbackCommands() noexcept;

  /** The `playback.<playbackCommandId>` action id every shell registers @p command under. */
  std::string playbackCommandActionId(PlaybackCommand command);
} // namespace ao::uimodel
