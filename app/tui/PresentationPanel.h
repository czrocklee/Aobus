// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "TrackPresentationNavigation.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackPresentation.h>

#include <ftxui/screen/box.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::tui
{
  class KeymapPlan;
  class ListSearch;

  inline constexpr std::int32_t kPresentationPanelColumns = 48;
  inline constexpr std::int32_t kPresentationPanelListRows = 10;
  inline constexpr std::int32_t kPresentationPanelChromeRows = 6;
  inline constexpr std::int32_t kPresentationPanelRows = kPresentationPanelListRows + kPresentationPanelChromeRows;

  struct PresentationRowHitRegion final
  {
    std::int32_t rowIndex = -1;
    ftxui::Box box{};
    rt::TrackPresetId presentationId = rt::BuiltinPreset::Library;
  };

  std::int32_t presentationPanelColumns(i18n::MessageCatalog const& textCatalog,
                                        std::vector<TrackPresentationNavEntry> const& items,
                                        rt::TrackPresetId const& activePreset,
                                        KeymapPlan const& keymapPlan,
                                        std::int32_t terminalColumns);
  ftxui::Element presentationPanel(i18n::MessageCatalog const& textCatalog,
                                   std::vector<TrackPresentationNavEntry> const& items,
                                   rt::TrackPresetId const& activePreset,
                                   std::int32_t selectedIndex,
                                   KeymapPlan const& keymapPlan,
                                   std::vector<PresentationRowHitRegion>* rowHitRegions = nullptr,
                                   std::int32_t columns = 0,
                                   ListSearch const* search = nullptr,
                                   ftxui::Box* viewportBox = nullptr);
} // namespace ao::tui
