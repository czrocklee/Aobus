// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/common/SelectionNavigation.h"
#include "tui/library/LibraryController.h"
#include "tui/library/LibraryTrackRows.h"
#include "tui/shell/ShellText.h"
#include "tui/track/TrackSection.h"
#include "tui/track/TrackSelection.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/Log.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/library/detail/TrackCredits.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    // A set of ids, such as the marks, is resolved by index lookups while it is
    // few against the view; from this share of its rows up, one pass over the
    // view is cheaper.
    constexpr std::size_t kIdShareForViewScan = 8;
  } // namespace

  std::vector<TrackId> LibraryController::selectedTrackIds() const
  {
    auto ids = std::vector<TrackId>{};

    if (_markedIds.empty())
    {
      if (auto const id = focusedTrackId(); id != kInvalidTrackId)
      {
        ids.push_back(id);
      }

      return ids;
    }

    ids.reserve(_markedIds.size());

    if (_markedIds.size() * kIdShareForViewScan < _trackRows.size())
    {
      auto indexedIds = std::vector<std::pair<std::size_t, TrackId>>{};
      indexedIds.reserve(_markedIds.size());
      auto const projectionPtr = _loadedProjectionPtr.lock();

      for (auto const id : _markedIds)
      {
        if (auto const optIndex = rowIndexOf(id, projectionPtr.get()); optIndex)
        {
          indexedIds.emplace_back(*optIndex, id);
        }
      }

      std::ranges::sort(indexedIds);
      std::ranges::transform(indexedIds, std::back_inserter(ids), &std::pair<std::size_t, TrackId>::second);
      return ids;
    }

    for (auto const id : _trackRows.ids())
    {
      if (_markedIds.contains(id))
      {
        ids.push_back(id);
      }
    }

    return ids;
  }

  TrackSelection LibraryController::trackSelection() const
  {
    auto selection = TrackSelection{.ids = selectedTrackIds()};

    if (!_markedIds.empty())
    {
      selection.scope =
        _markedIds.contains(focusedTrackId()) ? TrackSelectionScope::Marked : TrackSelectionScope::MarkedWithoutFocus;
    }

    return selection;
  }

  rt::TrackRow const* LibraryController::selectedTrackRow() const
  {
    if (_selectedTrack < 0)
    {
      return nullptr;
    }

    return _trackRows.findRow(static_cast<std::size_t>(_selectedTrack));
  }

  uimodel::TrackCreditSections const& LibraryController::focusedCredits() const
  {
    auto const trackId = focusedTrackId();

    if (_focusedCreditsPopulated && _focusedCreditsTrackId == trackId &&
        _focusedCreditsLibraryRevision == _observedLibraryRevision)
    {
      return _focusedCredits;
    }

    _focusedCredits = {};
    _focusedCreditsTrackId = trackId;

    if (trackId != kInvalidTrackId)
    {
      auto const snapshot = _library.snapshot();

      if (auto const sectionsRes = uimodel::loadTrackCreditsEditorBaseline(snapshot, std::span{&trackId, 1});
          sectionsRes)
      {
        _focusedCredits = *sectionsRes;
      }

      _observedLibraryRevision = std::max(_observedLibraryRevision, snapshot.revision());
    }

    _focusedCreditsLibraryRevision = _observedLibraryRevision;
    _focusedCreditsPopulated = true;
    return _focusedCredits;
  }

  void LibraryController::moveTrackSelection(std::int32_t const delta)
  {
    _selectedTrack = moveSelection(_selectedTrack, delta, _trackRows.size());
    afterFocusMove();
  }

  void LibraryController::setSelectedTrackIndex(std::int32_t const index)
  {
    _selectedTrack = moveSelection(index, 0, _trackRows.size());
    afterFocusMove();
  }

  void LibraryController::toggleFocusedMark()
  {
    auto const trackId = focusedTrackId();

    if (trackId == kInvalidTrackId)
    {
      return;
    }

    // A running visual range would recompute the mark set on the next motion and
    // discard this toggle, so committing the range first keeps both edits.
    endVisualSelection();

    if (!_markedIds.insert(trackId).second)
    {
      _markedIds.erase(trackId);
    }

    publishSelection();
  }

  void LibraryController::toggleVisualSelection()
  {
    auto const focusId = focusedTrackId();

    if (focusId == kInvalidTrackId)
    {
      return;
    }

    if (_optVisualAnchor)
    {
      commitVisualSelection();
      return;
    }

    _visualBaseIds = _markedIds;
    _optVisualAnchor = focusId;
    applyVisualRange();
    publishSelection();
  }

  void LibraryController::cancelVisualSelection()
  {
    if (!_optVisualAnchor)
    {
      return;
    }

    _markedIds = std::move(_visualBaseIds);
    endVisualSelection();
    publishSelection();
  }

  void LibraryController::commitVisualSelection()
  {
    if (!_optVisualAnchor)
    {
      return;
    }

    // The range stays in the mark set, where any later edit treats it exactly
    // like marks made one at a time.
    endVisualSelection();
    publishSelection();
  }

  void LibraryController::markAllTracks()
  {
    endVisualSelection();
    _markedIds.clear();
    _markedIds.reserve(_trackRows.size());
    _markedIds.insert(_trackRows.ids().begin(), _trackRows.ids().end());

    publishSelection();
  }

  void LibraryController::clearMarks()
  {
    clearMarkState();
    publishSelection();
  }

  std::string LibraryController::jumpToAdjacentSection(std::int32_t const delta)
  {
    if (_sections.empty())
    {
      return chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoSections);
    }

    auto optContainingSection = std::optional<std::int32_t>{};
    auto optPreviousSection = std::optional<std::int32_t>{};
    auto optNextSection = std::optional<std::int32_t>{};
    auto const selected = static_cast<std::size_t>(std::max(0, _selectedTrack));

    for (std::size_t index = 0; index < _sections.size(); ++index)
    {
      auto const& section = _sections[index];

      if (selected >= section.rowBegin && selected < section.rowBegin + section.rowCount)
      {
        optContainingSection = static_cast<std::int32_t>(index);
        break;
      }

      if (selected >= section.rowBegin)
      {
        optPreviousSection = static_cast<std::int32_t>(index);
        continue;
      }

      optNextSection = static_cast<std::int32_t>(index);
      break;
    }

    auto const nextSection = [&]
    {
      if (optContainingSection)
      {
        return moveSelection(*optContainingSection, delta, _sections.size());
      }

      if (delta > 0)
      {
        return optNextSection.value_or(optPreviousSection.value_or(0));
      }

      if (delta < 0)
      {
        return optPreviousSection.value_or(optNextSection.value_or(0));
      }

      return optPreviousSection.value_or(optNextSection.value_or(0));
    }();

    if (optContainingSection && nextSection == *optContainingSection)
    {
      auto const& section = _sections[static_cast<std::size_t>(nextSection)];
      return librarySection(_textCatalog, trackSectionDisplayName(_textCatalog, section));
    }

    return selectSection(nextSection);
  }

  std::string LibraryController::selectSection(std::int32_t const sectionIndex)
  {
    if (sectionIndex < 0 || static_cast<std::size_t>(sectionIndex) >= _sections.size())
    {
      return chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoSectionSelected);
    }

    auto const& section = _sections[static_cast<std::size_t>(sectionIndex)];
    std::size_t const lastTrackIndex = _trackRows.empty() ? 0 : _trackRows.size() - 1;
    _selectedTrack = static_cast<std::int32_t>(std::min(section.rowBegin, lastTrackIndex));
    afterFocusMove();
    return librarySection(_textCatalog, trackSectionDisplayName(_textCatalog, section));
  }

  bool LibraryController::trySetSelectedTrackById(TrackId const trackId)
  {
    if (trackId == kInvalidTrackId)
    {
      return false;
    }

    if (auto const optIndex = rowIndexOf(trackId); optIndex)
    {
      _selectedTrack = static_cast<std::int32_t>(*optIndex);
      return true;
    }

    return false;
  }

  TrackId LibraryController::focusedTrackId() const noexcept
  {
    return _selectedTrack < 0 ? kInvalidTrackId : _trackRows.idAt(static_cast<std::size_t>(_selectedTrack));
  }

  void LibraryController::invalidateFocusedCredits() noexcept
  {
    _focusedCreditsPopulated = false;
    _focusedCredits = {};
  }

  std::optional<std::size_t> LibraryController::rowIndexOf(TrackId const trackId) const
  {
    return rowIndexOf(trackId, _loadedProjectionPtr.lock().get());
  }

  std::optional<std::size_t> LibraryController::rowIndexOf(TrackId const trackId,
                                                           rt::TrackListProjection const* const projection) const
  {
    if (projection == nullptr)
    {
      return _trackRows.indexOf(trackId);
    }

    auto const optIndex = projection->indexOf(trackId);

    if (_loadedOrderIsProjection && !_loadedRowsDirty)
    {
      // The installed order is the projection's own, so its index is exact,
      // including for an id the view does not hold.
      return optIndex;
    }

    // LibraryTrackRows checks the projection's index against the installed
    // order before trusting it.
    return _trackRows.indexOf(trackId, optIndex);
  }

  bool LibraryController::containsTrackId(TrackId const trackId) const
  {
    return rowIndexOf(trackId).has_value();
  }

  void LibraryController::clearMarkState()
  {
    endVisualSelection();
    _markedIds.clear();
  }

  void LibraryController::reconcileMarks()
  {
    _markedIds = liveSubset(_markedIds);

    if (!_optVisualAnchor)
    {
      return;
    }

    if (!containsTrackId(*_optVisualAnchor))
    {
      // A range without its anchor cannot be extended or cancelled coherently,
      // so the selection ends and the rows it had already reached stay marked.
      endVisualSelection();
      return;
    }

    _visualBaseIds = liveSubset(_visualBaseIds);

    // The range is defined by row order, so a rematerialized view has to derive
    // it again; keeping the previous ids would show a range that is no longer
    // contiguous until the next motion snapped it back.
    applyVisualRange();
  }

  std::unordered_set<TrackId> LibraryController::liveSubset(std::unordered_set<TrackId> const& ids) const
  {
    auto live = std::unordered_set<TrackId>{};

    if (ids.empty() || _trackRows.empty())
    {
      return live;
    }

    live.reserve(std::min(ids.size(), _trackRows.size()));

    if (ids.size() * kIdShareForViewScan < _trackRows.size())
    {
      auto const projectionPtr = _loadedProjectionPtr.lock();

      for (auto const id : ids)
      {
        if (rowIndexOf(id, projectionPtr.get()))
        {
          live.insert(id);
        }
      }

      return live;
    }

    for (auto const id : _trackRows.ids())
    {
      if (ids.contains(id))
      {
        live.insert(id);
      }
    }

    return live;
  }

  void LibraryController::applyVisualRange()
  {
    if (!_optVisualAnchor || _trackRows.empty())
    {
      return;
    }

    auto const optAnchor = rowIndexOf(*_optVisualAnchor);

    if (!optAnchor)
    {
      return;
    }

    // Only the anchor has to be located: the focus is already a row index, and
    // this runs on every step of a held motion key.
    auto const anchor = *optAnchor;
    auto const focus = clampSelection(static_cast<std::size_t>(std::max(0, _selectedTrack)), _trackRows.size());
    auto const begin = std::min(anchor, focus);
    auto const end = std::max(anchor, focus);

    _markedIds = _visualBaseIds;
    _markedIds.reserve(_visualBaseIds.size() + (end - begin) + 1);

    for (auto index = begin; index <= end; ++index)
    {
      _markedIds.insert(_trackRows.idAt(index));
    }
  }

  void LibraryController::endVisualSelection()
  {
    _optVisualAnchor.reset();
    _visualBaseIds.clear();
  }

  void LibraryController::publishSelection()
  {
    if (auto const available = hasFocusedTrack(); std::exchange(_trackCursorAvailable, available) != available)
    {
      _trackCursorAvailableSignal.emit(available);
    }

    if (_activeViewId == rt::kInvalidViewId)
    {
      return;
    }

    if (auto res = _views.setSelection(_activeViewId, selectedTrackIds()); !res)
    {
      APP_LOG_ERROR("Failed to publish TUI selection: {}", res.error().message);
    }

    focusActiveView();
  }

  void LibraryController::publishFocusMove()
  {
    // Marked ids are focus-independent, so moving the cursor can only change the
    // effective selection while nothing is marked. Republishing a select-all set
    // on every cursor step would rebuild and re-emit the whole list.
    if (_markedIds.empty())
    {
      publishSelection();
      return;
    }

    if (_activeViewId == rt::kInvalidViewId)
    {
      return;
    }

    focusActiveView();
  }

  void LibraryController::afterFocusMove()
  {
    if (_focusedCreditsTrackId != focusedTrackId())
    {
      invalidateFocusedCredits();
    }

    if (_optVisualAnchor)
    {
      applyVisualRange();
      publishSelection();
      return;
    }

    publishFocusMove();
  }

  void LibraryController::focusActiveView()
  {
    if (auto const focusedRes = _workspace.focusView(_activeViewId); !focusedRes)
    {
      APP_LOG_ERROR("Failed to focus TUI track view: {}", focusedRes.error().message);
    }
  }

  void LibraryController::restoreSelection(TrackId const previousTrackId)
  {
    if (!trySetSelectedTrackById(previousTrackId))
    {
      _selectedTrack = moveSelection(_selectedTrack, 0, _trackRows.size());
    }

    reconcileMarks();
  }
} // namespace ao::tui
