// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/uimodel/playback/command/PlaybackCommandText.h>

#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/uimodel/playback/command/PlaybackCommand.h>

#include <string_view>

namespace ao::uimodel
{
  std::string_view transportControlLabel(i18n::MessageCatalog const& catalog, PlaybackCommand const command) noexcept
  {
    using i18n::requiredText;
    using i18n::SharedMessageId;

    switch (command)
    {
      case PlaybackCommand::Play:
      case PlaybackCommand::PlayPause: return requiredText(catalog, SharedMessageId::PlaybackControlPlay);
      case PlaybackCommand::Pause: return requiredText(catalog, SharedMessageId::PlaybackControlPause);
      case PlaybackCommand::Stop: return requiredText(catalog, SharedMessageId::PlaybackControlStop);
      case PlaybackCommand::Next: return requiredText(catalog, SharedMessageId::PlaybackControlNextTrack);
      case PlaybackCommand::Previous: return requiredText(catalog, SharedMessageId::PlaybackControlPreviousTrack);
      case PlaybackCommand::ToggleShuffle: return requiredText(catalog, SharedMessageId::PlaybackControlShuffle);
      case PlaybackCommand::CycleRepeat: return requiredText(catalog, SharedMessageId::PlaybackControlRepeat);
    }

    return {};
  }

  std::string_view playbackActionLabel(i18n::MessageCatalog const& catalog, PlaybackCommand const command) noexcept
  {
    using i18n::requiredText;
    using i18n::SharedMessageId;

    switch (command)
    {
      case PlaybackCommand::Play: return requiredText(catalog, SharedMessageId::PlaybackControlPlay);
      case PlaybackCommand::Pause: return requiredText(catalog, SharedMessageId::PlaybackControlPause);
      case PlaybackCommand::PlayPause: return requiredText(catalog, SharedMessageId::PlaybackActionPlayPause);
      case PlaybackCommand::Stop: return requiredText(catalog, SharedMessageId::PlaybackControlStop);
      case PlaybackCommand::Next: return requiredText(catalog, SharedMessageId::PlaybackActionNext);
      case PlaybackCommand::Previous: return requiredText(catalog, SharedMessageId::PlaybackActionPrevious);
      case PlaybackCommand::ToggleShuffle: return requiredText(catalog, SharedMessageId::PlaybackActionToggleShuffle);
      case PlaybackCommand::CycleRepeat: return requiredText(catalog, SharedMessageId::PlaybackActionCycleRepeat);
    }

    return {};
  }
} // namespace ao::uimodel
