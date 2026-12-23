// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/command/Command.h"
#include "tui/common/MouseBindings.h"
#include <ao/rt/PlaybackState.h>

#include <ftxui/screen/box.hpp>

#include <list>

namespace ao::tui
{
  struct GoToMenuState final
  {
    rt::NowPlayingInfo nowPlaying{};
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
