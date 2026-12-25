// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>

#include <cstdint>
#include <memory>
#include <string_view>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::rt
{
  struct PlaybackTransportSnapshot;
} // namespace ao::rt

namespace ao::uimodel
{
  enum class AudioQualityCategory : std::uint8_t;
}

namespace ao::tui
{
  class KeymapPlan;

  struct QualityIndicatorStyle final
  {
    std::string_view symbol;
    uimodel::AobusSoulRgb color;
  };

  QualityIndicatorStyle qualityIndicatorStyle(uimodel::AudioQualityCategory category);

  struct QualityPanelView final
  {
    ftxui::Element elementPtr;
    std::int32_t columns = 0;
  };

  QualityPanelView qualityPanel(i18n::MessageCatalog const& textCatalog,
                                rt::PlaybackTransportSnapshot const& state,
                                KeymapPlan const& keymapPlan,
                                std::int32_t terminalColumns);
} // namespace ao::tui
