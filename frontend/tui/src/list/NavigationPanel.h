// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/common/Style.h"
#include "tui/list/NavigationGeometry.h"
#include <ao/CoreIds.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  class ListNavigationModel;
  struct NavigationHitRegions;

  struct NavigationPanelOptions final
  {
    std::int32_t columns = kNavigationColumns;
    bool focused = false;
    std::string_view creationHint{};
    NavigationHitRegions* regions = nullptr;
  };

  /// Joins framed Lists and workspace panes using shared or separate borders.
  ftxui::Element dockNavigationPanel(ftxui::Element navigationPtr,
                                     ftxui::Element workspacePtr,
                                     std::int32_t navigationColumns,
                                     ftxui::Box* pinBox = nullptr,
                                     bool hovered = false,
                                     style::PanelDividerOptions options = {});

  ftxui::Element collapsedNavigationPanel(ftxui::Element workspacePtr,
                                          ftxui::Box& pinBox,
                                          bool hovered = false,
                                          bool revealOnHover = false,
                                          ftxui::Box* hoverBox = nullptr);

  ftxui::Element navigationPanel(i18n::MessageCatalog const& catalog,
                                 ListNavigationModel const& model,
                                 ListId activeList,
                                 NavigationPanelOptions options);
} // namespace ao::tui
