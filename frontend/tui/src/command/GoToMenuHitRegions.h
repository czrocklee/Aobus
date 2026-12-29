// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/command/Command.h"
#include "tui/common/MouseBindings.h"
#include <ao/CoreIds.h>
#include <ao/rt/PlaybackState.h>
#include <ao/uimodel/library/track/TrackNavigation.h>

#include <ftxui/screen/box.hpp>

#include <list>

namespace ao::tui
{
  struct GoToMenuState final
  {
    rt::PlaybackOccurrenceId occurrenceId{};
    ListId sourceListId = kInvalidListId;
    uimodel::TrackNavigationSubject nowPlaying{};
    uimodel::TrackNavigationSubject focused{};
    bool nowPlayingStale = false;
    bool focusedStale = false;
    bool canGoBack = false;
    bool canGoForward = false;

    bool operator==(GoToMenuState const&) const = default;
  };

  struct GoToMenuRowHitRegion final
  {
    CommandAction action = CommandAction::RevealCurrentTrack;
    ftxui::Box box = kEmptyMouseBox;
  };

  struct GoToMenuHitRegions final
  {
    GoToMenuState state{};
    std::list<GoToMenuRowHitRegion> rows{};
    ftxui::Box cancelBox = kEmptyMouseBox;
  };
} // namespace ao::tui
