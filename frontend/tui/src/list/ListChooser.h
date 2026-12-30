// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/list/ListChooserRowHitRegion.h"
#include "tui/list/ListChooserRows.h"

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  class KeymapPlan;
  class ListSearch;

  inline constexpr std::int32_t kListChooserRows = 14;

  struct ListChooserLayout final
  {
    std::int32_t columns;
    std::int32_t rows;
    std::vector<std::string> creationHints;
  };

  ListChooserLayout listChooserLayout(i18n::MessageCatalog const& textCatalog,
                                      std::vector<std::string> const& labels,
                                      KeymapPlan const& keymapPlan,
                                      std::int32_t terminalColumns);
  ftxui::Element listChooserPane(i18n::MessageCatalog const& textCatalog,
                                 ListChooserRows const& rows,
                                 std::int32_t selected,
                                 KeymapPlan const& keymapPlan,
                                 ListChooserLayout const& layout,
                                 ListSearch const& search,
                                 std::vector<ListChooserRowHitRegion>& rowHitRegions,
                                 ftxui::Box& viewportBox);
} // namespace ao::tui
