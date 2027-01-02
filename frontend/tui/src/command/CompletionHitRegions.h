// SPDX-License-Identifier: MIT

#pragma once

#include "tui/common/MouseBindings.h"

#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace ao::tui
{
  struct CompletionHitRegions final
  {
    std::string draft{};
    std::size_t cursor = 0;
    ftxui::Box listBox = kEmptyMouseBox;
    ftxui::Box inputBox = kEmptyMouseBox;
    ftxui::Box inputOrigin = kEmptyMouseBox;
    std::size_t replaceBegin = 0;
    std::size_t replaceEnd = 0;
    std::vector<std::string> insertions{};
    std::vector<ftxui::Box> rows{};
  };
} // namespace ao::tui
