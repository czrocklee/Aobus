// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "tui/image/CoverArt.h"
#include "tui/playback/SoulButton.h"
#include "tui/track/TrackTable.h"
#include <ao/CoreIds.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::rt
{
  class PlaybackService;
  struct TrackRow;
}

namespace ao::uimodel
{
  class ActivityStatusViewModel;
  class PlaybackPositionInterpolator;
  class TrackColumnLayouts;
}

namespace ao::tui
{
  class CoverArtLoader;
  class EventController;
  class ExitController;
  class FrameTimer;
  class KeymapPlan;
  class LibraryController;
  class ListAuthoringController;
  class OutputDeviceController;
  class SettingsEditor;
  class ShellInteractionModel;
  class TrackEditController;
  struct GoToMenuState;
  struct HitRegions;
  struct Preferences;
  struct TrackColumnResizePreview;
  enum class HoveredButton : std::uint8_t;

  namespace detail
  {
    struct AppFrameRenderer final
    {
      FrameTimer& frameTimer;
      i18n::MessageCatalog const& textCatalog;
      LibraryController& library;
      ShellInteractionModel& shell;
      KeymapPlan const& keymapPlan;
      rt::PlaybackService& playback;
      OutputDeviceController& outputDevices;
      uimodel::ActivityStatusViewModel& activityStatusViewModel;
      EventController& events;
      TrackEditController& trackEdit;
      ListAuthoringController& listAuthoring;
      SettingsEditor& settings;
      Preferences const& preferences;
      ExitController& exitController;
      HitRegions& hitRegions;
      uimodel::TrackColumnLayouts& trackColumnLayouts;
      TrackColumnResizePreview& trackColumnResizePreview;
      uimodel::PlaybackPositionInterpolator& playbackClock;
      std::optional<std::chrono::milliseconds>& optPreviewElapsed;
      CoverArtLoader& coverArt;
      CoverArtDeliveryMode const& coverArtMode;
      std::int32_t coverColumns = kCoverArtDefaultColumns;
      std::atomic_bool& soulSettling;
      SoulAnimationClock soulClock{};
      // Reuse the dock's last rendered sample for title updates between draws.
      std::chrono::milliseconds soulTransientElapsed{};
      ListId observedList = kInvalidListId;
      TrackId observedDetailTrack = kInvalidTrackId;
      // Row-text cache for the track table, invalidated by the row revision,
      // the projected column layout, or the catalog locale changing.
      TrackTableRowTextCache trackRowTextCache{};

      ftxui::Element activeModal(std::int32_t columns, std::int32_t rows) const;
      // When an editor or pending exit owns the detail cells, skip cover requests and erase any Kitty image there.
      bool isDetailArtworkSuppressed() const;
      void syncNavigationList();
      void addDetailPane(ftxui::Element& mainContentPtr,
                         rt::TrackRow const* track,
                         ftxui::Element coverPtr,
                         std::int32_t columns,
                         bool suspended);
      void addNavigationPane(ftxui::Element& mainContentPtr, bool navigationSuspended);
      ftxui::Element workspacePanel(ftxui::Element tableElementPtr,
                                    std::string_view presentationTitle,
                                    HoveredButton hoveredButton);
      ftxui::Element renderStatusBar(std::int32_t terminalColumns,
                                     HoveredButton hoveredButton,
                                     GoToMenuState const& goToState);
      ftxui::Element operator()();
    };
  } // namespace detail
} // namespace ao::tui
