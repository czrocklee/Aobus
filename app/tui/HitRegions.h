// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include "CompletionHitRegions.h"
#include "GoToMenuHitRegions.h"
#include "LibraryRowHitRegion.h"
#include "MouseBindings.h"
#include "NavigationGeometry.h"
#include "NavigationHitRegions.h"
#include "OutputDeviceRowHitRegion.h"
#include "PlaybackMetadataHitRegions.h"
#include "PresentationRowHitRegion.h"
#include "StatusActionHitRegion.h"
#include "TrackTableHitRegions.h"
#include <ao/CoreIds.h>

#include <ftxui/screen/box.hpp>

#include <array>
#include <cstdint>
#include <list>
#include <memory>
#include <vector>

namespace ao::rt
{
  class TrackListProjection;
}

namespace ao::tui
{
  bool hasCoverIntersection(ftxui::Box const& cover, ftxui::Box const& foreground);

  enum class HoveredButton : std::uint8_t
  {
    None,
    Library,
    NavigationToggle,
    DetailToggle,
    OutputDevice,
    PlaybackMode,
    PlaybackTitle,
    PlaybackArtist,
    PlaybackAlbum,
    Soul,
    Presentation,
    ActivityStatus,
    Settings,
  };

  struct HitTestContext final
  {
    bool isTextInputActive = false;
    bool isOverlayActive = false;
  };

  struct ButtonHitTestResult final
  {
    HoveredButton hoveredButton = HoveredButton::None;
    bool isQualityHoverVisible = false;
  };

  bool hasHitArea(ftxui::Box const& box);
  bool contains(ftxui::Box const& box, std::int32_t column, std::int32_t row);

  struct HitRegions final
  {
    ftxui::Box coverBox{};
    ftxui::Box qualityHoverBox = kEmptyMouseBox;
    ftxui::Box soulButtonBox{};
    ftxui::Box outputDeviceButtonBox{};
    ftxui::Box libraryButtonBox = kEmptyMouseBox;
    ftxui::Box presentationButtonBox{};
    ftxui::Box activityStatusBox{};
    ftxui::Box settingsButtonBox{};
    ftxui::Box cancelSelectionBox = kEmptyMouseBox;
    ftxui::Box seekRailBox{};
    ftxui::Box volumeBox{};
    ftxui::Box playbackModeBox = kEmptyMouseBox;
    PlaybackMetadataHitRegions playbackMetadata{};
    GoToMenuHitRegions goToMenu{};
    GoToMenuHitRegions goToStatus{};
    ftxui::Box navigationPinBox = kEmptyMouseBox;
    ftxui::Box navigationDividerBox = kEmptyMouseBox;
    ftxui::Box navigationSearchBox = kEmptyMouseBox;
    NavigationGeometry navigationLayout{};
    NavigationHitRegions navigation{};
    PanelMouseRegions detailPanel{};
    TrackId detailTrack = kInvalidTrackId;
    std::array<ftxui::Box, 2> detailSectionBoxes{kEmptyMouseBox, kEmptyMouseBox};
    ftxui::Box detailToggleBox = kEmptyMouseBox;
    ftxui::Box detailDividerBox = kEmptyMouseBox;
    PanelMouseRegions overlayPanel{};
    PanelMouseRegions inputPanel{};
    CompletionHitRegions completion{};
    ftxui::Box trackTableBox = kEmptyMouseBox;
    /// Materialized rows that supplied the painted section and resize targets.
    std::uint64_t trackTableRevision = 0;

    std::weak_ptr<rt::TrackListProjection const> statusFilterProjectionPtr;
    std::list<StatusActionHitRegion> statusActions{};
    std::vector<TrackRowHitRegion> trackRows{};
    std::vector<OutputDeviceRowHitRegion> outputDeviceRows{};
    std::vector<LibraryRowHitRegion> libraryRows{};
    std::vector<PresentationRowHitRegion> presentationRows{};
    std::vector<TrackColumnResizeHandle> trackColumnResizeHandles{};
    std::vector<TrackSectionRowHitRegion> trackSectionRows{};

    void clearFrameLocalRows();
    ButtonHitTestResult hitTestButton(std::int32_t column, std::int32_t row, HitTestContext context = {}) const;
  };
} // namespace ao::tui
