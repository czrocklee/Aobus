// SPDX-License-Identifier: MIT

#pragma once

#include <ao/rt/PlaybackState.h>

#include <ftxui/screen/box.hpp>

namespace ao::tui
{
  struct PlaybackMetadataHitRegions final
  {
    rt::NowPlayingInfo nowPlaying{};
    ftxui::Box title = {.x_max = -1, .y_max = -1};
    ftxui::Box artist = {.x_max = -1, .y_max = -1};
    ftxui::Box album = {.x_max = -1, .y_max = -1};
  };
} // namespace ao::tui
