// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/common/MouseBindings.h"
#include "tui/input/EventController.h"
#include "tui/input/HitRegions.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInteractionModel.h"
#include "tui/track/TerminalTrackColumnProjection.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackTableHitRegions.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>

#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ao::tui
{
  namespace
  {
    bool containsTrackColumnResizeEdge(TrackColumnResizeHandle const& handle,
                                       std::int32_t const column,
                                       std::int32_t const row)
    {
      constexpr std::int32_t kResizeEdgeHitSlop = 1;
      // The visible rule sits after the cell's trailing gutter, so the edge
      // reaches it as well as the gutter.
      constexpr std::int32_t kResizeRuleOffset = 2;

      return hasHitArea(handle.box) && row >= handle.box.y_min && row <= handle.box.y_max &&
             column >= handle.box.x_max - kResizeEdgeHitSlop && column <= handle.box.x_max + kResizeRuleOffset;
    }

    bool containsTrackScrollbar(ftxui::Box const& tableBox, std::int32_t const column, std::int32_t const row)
    {
      constexpr std::int32_t kScrollbarHitSlop = 1;
      auto const bodyTop = tableBox.y_min + 1;

      return hasHitArea(tableBox) && column >= tableBox.x_max - kScrollbarHitSlop && column <= tableBox.x_max &&
             row >= bodyTop && row <= tableBox.y_max;
    }

    std::int32_t scrollbarTrackIndex(ftxui::Box const& tableBox,
                                     std::int32_t const row,
                                     std::size_t const trackCount,
                                     std::span<TrackSection const> const sections)
    {
      if (trackCount == 0)
      {
        return 0;
      }

      auto const bodyTop = tableBox.y_min + 1;
      auto const bodyBottom = tableBox.y_max;
      auto const bodyRows = std::max(1, bodyBottom - bodyTop + 1);
      auto const relativeRow = std::clamp(row - bodyTop, 0, bodyRows - 1);
      auto const maxVisualRows = std::min<std::size_t>(
        trackCount + sections.size() - 1, static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max()));
      auto const maxVisualRow = static_cast<std::int64_t>(maxVisualRows);
      auto const visualRow =
        bodyRows == 1
          ? std::int64_t{0}
          : ((static_cast<std::int64_t>(relativeRow) * maxVisualRow) + ((bodyRows - 1) / 2)) / (bodyRows - 1);
      return trackIndexForVisualRow(static_cast<std::int32_t>(visualRow), trackCount, sections);
    }
  } // namespace

  bool TrackColumnResizeTarget::matches(LibraryController const& library) const noexcept
  {
    return listId == library.currentListId() && rowsRevision == library.trackRowsRevision();
  }

  std::vector<uimodel::TrackColumnState> const& TrackColumnResizePreview::layoutFor(
    LibraryController const& library,
    uimodel::TrackColumnLayouts const& layouts) const noexcept
  {
    return target.matches(library) ? layout : layouts.layoutForList(library.currentListId());
  }

  void EventController::applyColumnSort(std::string_view const columnId)
  {
    if (auto res = _library.sortByColumn(columnId); !res)
    {
      postActivityNotification(rt::NotificationSeverity::Warning, std::move(res.error().message));
    }
  }

  void EventController::applyPaintedColumnSort(rt::TrackField const field, bool const ascending)
  {
    if (_library.activePresentation().nextColumnSort(field).ascending == ascending)
    {
      applyColumnSort(rt::trackFieldId(field));
    }
  }

  bool EventController::tryHandleTrackPress(ftxui::Mouse const& mouse)
  {
    for (auto const& hit : _hitRegions.trackRows)
    {
      if (!containsMouse(hit.box, mouse))
      {
        continue;
      }

      if (hit.rowIndex < 0 || _library.tracks().idAt(static_cast<std::size_t>(hit.rowIndex)) != hit.id)
      {
        _lastClickedTrack = kInvalidTrackId;
        return true;
      }

      if (mouse.shift && !_library.isVisualSelectionActive())
      {
        _library.toggleVisualSelection();
      }
      else if (!mouse.shift)
      {
        _library.commitVisualSelection();

        if (!mouse.control)
        {
          _library.clearMarks();
        }
      }

      _library.setSelectedTrackIndex(hit.rowIndex);

      if (mouse.control)
      {
        _library.toggleFocusedMark();
      }

      auto const now = std::chrono::steady_clock::now();
      auto const isDoubleClick = !mouse.control && !mouse.shift && _lastClickedTrack == hit.id &&
                                 _lastClickedList == _library.currentListId() &&
                                 now - _lastTrackClickedAt <= std::chrono::milliseconds{400};
      _lastClickedTrack = mouse.control || mouse.shift || isDoubleClick ? kInvalidTrackId : hit.id;
      _lastClickedList = _library.currentListId();
      _lastTrackClickedAt = now;

      if (isDoubleClick)
      {
        std::ignore = tryPlaySelectedTrack();
      }

      return true;
    }

    _lastClickedTrack = kInvalidTrackId;
    return false;
  }

  bool EventController::tryHandleTrackColumnResizeDrag(ftxui::Mouse const& mouse)
  {
    if (mouse.motion != ftxui::Mouse::Moved && mouse.motion != ftxui::Mouse::Released)
    {
      cancelColumnResize();
      return false;
    }

    AO_EXPECTS(std::holds_alternative<TrackColumnResizeDrag>(_workspaceGesture));
    auto& drag = std::get<TrackColumnResizeDrag>(_workspaceGesture);

    if (!drag.target.matches(_library))
    {
      cancelColumnResize();
      return false;
    }

    auto const handleIt =
      std::ranges::find(_hitRegions.trackColumnResizeHandles, drag.field, &TrackColumnResizeHandle::field);

    if (handleIt == _hitRegions.trackColumnResizeHandles.end())
    {
      cancelColumnResize();
      return false;
    }

    // The resize slop overlaps the cell; a stationary click there sorts, while motion keeps the resize gesture.
    if (drag.optSortClickY && (mouse.x != drag.startX || mouse.y != *drag.optSortClickY))
    {
      drag.optSortClickY.reset();
    }

    if (drag.optSortClickY)
    {
      if (mouse.motion == ftxui::Mouse::Released)
      {
        auto const field = drag.field;
        auto const ascending = drag.nextSortAscending;
        cancelColumnResize();

        if (_hitRegions.trackTableRevision == _library.trackRowsRevision() && containsMouse(handleIt->box, mouse) &&
            containsMouse(_hitRegions.trackTableBox, mouse))
        {
          applyPaintedColumnSort(field, ascending);
        }
      }

      return true;
    }

    auto const columns = drag.startColumns + mouse.x - drag.startX;
    auto const listId = drag.target.listId;
    _trackColumnResizePreview = {
      .target = drag.target,
      .layout = resizeTerminalTrackColumnLayout(_library.activePresentation(),
                                                _trackColumnLayouts.layoutForList(listId),
                                                drag.field,
                                                columns,
                                                handleIt->availableColumns),
    };

    if (mouse.motion == ftxui::Mouse::Released)
    {
      _trackColumnLayouts.updateLayout(listId, _trackColumnResizePreview.layout);
      cancelColumnResize();
    }

    return true;
  }

  std::optional<bool> EventController::handleColumnResizePress(ftxui::Mouse const& mouse)
  {
    if (isModalOverlay(_shell.overlay()))
    {
      return std::nullopt;
    }

    auto const handleIt = std::ranges::find_if(_hitRegions.trackColumnResizeHandles,
                                               [&](TrackColumnResizeHandle const& handle)
                                               { return containsTrackColumnResizeEdge(handle, mouse.x, mouse.y); });

    if (handleIt == _hitRegions.trackColumnResizeHandles.end())
    {
      return std::nullopt;
    }

    if (_hitRegions.trackTableRevision != _library.trackRowsRevision())
    {
      return true;
    }

    auto const canSort = rt::trackSortFieldForColumn(handleIt->field) && containsMouse(handleIt->box, mouse) &&
                         containsMouse(_hitRegions.trackTableBox, mouse);
    _trackColumnResizePreview = {};
    _workspaceGesture = TrackColumnResizeDrag{
      .field = handleIt->field,
      .startX = mouse.x,
      .optSortClickY = canSort ? std::optional<int>{mouse.y} : std::nullopt,
      .nextSortAscending = handleIt->nextSortAscending,
      .startColumns = handleIt->columns,
      .target = {.listId = _library.currentListId(), .rowsRevision = _hitRegions.trackTableRevision},
    };
    return true;
  }

  bool EventController::tryHandleColumnSortPress(ftxui::Mouse const& mouse)
  {
    if (isModalOverlay(_shell.overlay()) || !containsMouse(_hitRegions.trackTableBox, mouse))
    {
      return false;
    }

    auto const& headers = _hitRegions.trackColumnResizeHandles;
    auto const header = std::ranges::find_if(
      headers, [&](TrackColumnResizeHandle const& handle) { return containsMouse(handle.box, mouse); });

    if (header == headers.end() || !rt::trackSortFieldForColumn(header->field))
    {
      return false;
    }

    if (_hitRegions.trackTableRevision == _library.trackRowsRevision())
    {
      applyPaintedColumnSort(header->field, header->nextSortAscending);
    }

    return true;
  }

  std::optional<bool> EventController::handleScrollbarPress(ftxui::Mouse const& mouse)
  {
    if (isModalOverlay(_shell.overlay()) || !containsTrackScrollbar(_hitRegions.trackTableBox, mouse.x, mouse.y))
    {
      return std::nullopt;
    }

    _workspaceGesture = TrackScrollbarDrag{};

    if (!trySelectTrackFromScrollbar(mouse.y))
    {
      _workspaceGesture = std::monostate{};
      return false;
    }

    return true;
  }

  std::optional<bool> EventController::handleSectionPress(ftxui::Mouse const& mouse)
  {
    if (isModalOverlay(_shell.overlay()))
    {
      return std::nullopt;
    }

    auto const hitRegionIt = std::ranges::find_if(_hitRegions.trackSectionRows,
                                                  [&](TrackSectionRowHitRegion const& hitRegion)
                                                  { return contains(hitRegion.box, mouse.x, mouse.y); });

    if (hitRegionIt == _hitRegions.trackSectionRows.end())
    {
      return std::nullopt;
    }

    if (_hitRegions.trackTableRevision != _library.trackRowsRevision() || hitRegionIt->sectionIndex < 0 ||
        static_cast<std::size_t>(hitRegionIt->sectionIndex) >= _library.sections().size())
    {
      postActivityNotification(
        rt::NotificationSeverity::Warning,
        std::string{i18n::requiredText(_library.textCatalog(), i18n::TuiMessageId::SectionUnavailable)});
      return true;
    }

    _library.selectSection(hitRegionIt->sectionIndex);
    return true;
  }

  bool EventController::trySelectTrackFromScrollbar(std::int32_t const row)
  {
    if (_library.tracks().empty())
    {
      return false;
    }

    auto const target =
      scrollbarTrackIndex(_hitRegions.trackTableBox, row, _library.tracks().size(), _library.sections());
    _library.setSelectedTrackIndex(target);
    return true;
  }

  void EventController::cancelColumnResize()
  {
    _workspaceGesture = std::monostate{};
    _trackColumnResizePreview = {};
  }
} // namespace ao::tui
