// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

namespace ao::gtk::layout
{
  std::int32_t coverArtSideForWidth(std::int32_t width, std::int32_t targetSize);

  constexpr std::int32_t kDefaultCoverArtTargetSize = 250;
} // namespace ao::gtk::layout
