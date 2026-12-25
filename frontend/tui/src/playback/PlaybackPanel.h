// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/rt/PlaybackMode.h>
#include <ao/uimodel/playback/soul/AobusSoulViewModel.h>

#include <ftxui/screen/box.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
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
  struct PlaybackSuccessionSnapshot;
} // namespace ao::rt

namespace ao::uimodel
{
  struct OutputDeviceViewState;
} // namespace ao::uimodel

namespace ao::tui
{
  struct PlaybackMetadataHitRegions;

  struct PlaybackBarViewState final
  {
    rt::PlaybackTransportSnapshot const* playbackState = nullptr;
    rt::PlaybackSuccessionSnapshot const* succession = nullptr;
    std::chrono::milliseconds displayElapsed{};
    std::chrono::milliseconds animationElapsed{};
    uimodel::AobusSoulVisualFrame soulVisual{};
    uimodel::OutputDeviceViewState const* outputView = nullptr;
    ftxui::Box* outputDeviceBox = nullptr;
    ftxui::Box* soulButtonBox = nullptr;
    ftxui::Box* seekRailBox = nullptr;
    ftxui::Box* volumeBox = nullptr;
    ftxui::Box* playbackModeBox = nullptr;
    PlaybackMetadataHitRegions* metadataHitRegions = nullptr;
    bool outputDeviceHovered = false;
    bool playbackModeHovered = false;
    bool titleHovered = false;
    bool artistHovered = false;
    bool albumHovered = false;
    std::int32_t terminalColumns = 0;
  };

  struct PlaybackModeChoice final
  {
    rt::ShuffleMode shuffle = rt::ShuffleMode::Off;
    rt::RepeatMode repeat = rt::RepeatMode::Off;
  };

  struct PlaybackModePreset final
  {
    std::string_view code;
    std::string_view labelSelector;
    PlaybackModeChoice next;
  };

  std::optional<PlaybackModePreset> playbackModePreset(rt::ShuffleMode shuffle, rt::RepeatMode repeat);
  PlaybackModeChoice nextPlaybackMode(rt::ShuffleMode shuffle, rt::RepeatMode repeat);

  std::int32_t playbackBarRows(std::int32_t terminalRows) noexcept;
  ftxui::Element playbackBar(i18n::MessageCatalog const& textCatalog, PlaybackBarViewState const& view);
} // namespace ao::tui
