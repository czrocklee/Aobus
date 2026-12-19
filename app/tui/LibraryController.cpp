// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "LibraryController.h"

#include "LibraryNavigation.h"
#include "LibraryTrackRows.h"
#include "SelectionNavigation.h"
#include "ShellInputDraft.h"
#include "ShellText.h"
#include "TrackPresentationNavigation.h"
#include "TrackSection.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/ScopedTimer.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/library/detail/TrackCredits.h>
#include <ao/uimodel/library/list/ListTreeProjection.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackGroupHeadingPresentation.h>
#include <ao/uimodel/library/presentation/TrackPresentationPickerViewModel.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/utility/StrongTypeFormatter.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <memory>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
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

    void normalizeListTreeNames(i18n::MessageCatalog const& textCatalog, uimodel::ListTreeProjection& tree)
    {
      for (auto& [id, row] : tree.rowsById)
      {
        std::ignore = id;

        if (row.name.empty())
        {
          row.name = i18n::requiredText(textCatalog, i18n::MessageId::LibraryUnnamedList);
        }
      }
    }

    // Leaves out tracks @p library no longer holds and shrinks each section to
    // the rows it keeps, dropping sections left empty. Returns how many tracks
    // were left out.
    std::size_t dropAbsentTracks(rt::LibrarySnapshot const& library,
                                 std::vector<TrackId>& trackIds,
                                 std::vector<TrackSection>& sections)
    {
      // A commit that deleted none of the view's tracks allocates nothing.
      auto const firstAbsent =
        std::ranges::find_if(trackIds, [&library](TrackId const id) { return !library.containsTrack(id); });

      if (firstAbsent == trackIds.end())
      {
        return 0;
      }

      auto const rowCount = trackIds.size();
      auto const firstAbsentIndex = static_cast<std::size_t>(firstAbsent - trackIds.begin());
      // keptBefore[index] counts the kept rows in front of row index; every row
      // in front of the first absent one is kept. Only sections need it.
      auto keptBefore = std::vector<std::size_t>{};

      if (!sections.empty())
      {
        keptBefore.resize(rowCount + 1);
        std::iota(
          keptBefore.begin(), keptBefore.begin() + static_cast<std::ptrdiff_t>(firstAbsentIndex) + 1, std::size_t{0});
      }

      auto keptCount = firstAbsentIndex;

      for (auto index = firstAbsentIndex + 1; index < rowCount; ++index)
      {
        if (!keptBefore.empty())
        {
          keptBefore[index] = keptCount;
        }

        if (library.containsTrack(trackIds[index]))
        {
          trackIds[keptCount++] = trackIds[index];
        }
      }

      auto const droppedCount = rowCount - keptCount;
      trackIds.resize(keptCount);

      if (keptBefore.empty())
      {
        return droppedCount;
      }

      keptBefore.back() = keptCount;

      for (auto& section : sections)
      {
        auto const end = std::min(section.rowBegin + section.rowCount, rowCount);
        auto const begin = std::min(section.rowBegin, end);
        section.rowBegin = keptBefore[begin];
        section.rowCount = keptBefore[end] - keptBefore[begin];
      }

      std::erase_if(sections, [](TrackSection const& section) { return section.rowCount == 0; });
      return droppedCount;
    }

    std::int32_t chooserRowIndex(LibraryChooserRows const& rows, ListId const id)
    {
      auto const& entries = rows.entries();
      auto const it = std::ranges::find(entries, id, &LibraryNavEntry::id);
      return it == entries.end() ? 0 : static_cast<std::int32_t>(it - entries.begin());
    }
  } // namespace

  LibraryController::LibraryController(rt::Library const& library,
                                       rt::ViewService& views,
                                       rt::WorkspaceService& workspace,
                                       i18n::MessageCatalog textCatalog,
                                       uimodel::ListPresentations& listPresentations,
                                       uimodel::TrackColumnLayouts const& trackColumnLayouts)
    : _library{library}
    , _views{views}
    , _workspace{workspace}
    , _textCatalog{std::move(textCatalog)}
    , _listPresentations{listPresentations}
    , _trackColumnLayouts{trackColumnLayouts}
    , _trackRows{library}
  {
    auto const attachedRes = attachActiveWorkspaceView();

    if (!attachedRes)
    {
      APP_LOG_WARN("TUI: failed to attach the restored workspace view: {}", attachedRes.error().message);
    }

    if (!attachedRes || !*attachedRes)
    {
      auto const fallbackRes = navigateToList(rt::kAllTracksListId);

      if (!fallbackRes)
      {
        APP_LOG_ERROR("TUI could not open the default All Tracks view: {}", fallbackRes.error().message);
      }
    }

    publishSelection();
    refreshNavigationTree();
    _viewDestroyedSub = _views.onViewDestroyed([this](rt::ViewService::ViewDestroyed const& destroyed)
                                               { _filterInputs.erase(destroyed.viewId); });
    _customPresetsSub = _workspace.onChanged(
      [this](rt::WorkspaceChanged const& changed)
      {
        if (changed.cause == rt::WorkspaceChangeCause::Presets || changed.cause == rt::WorkspaceChangeCause::Restore)
        {
          refreshPresentationNavigation();
        }
      });
    _libraryChangesSub = _library.changes().onChanged(
      [this](rt::LibraryChangeSet const& changeSet)
      {
        _observedLibraryRevision = std::max(_observedLibraryRevision, changeSet.libraryRevision);
        invalidateFocusedCredits();

        // Only rows whose tracks changed are read again; the refresh below
        // reinstalls the order and sections without touching other cached rows.
        if (changeSet.libraryReset)
        {
          _trackRows.evictAll();
        }
        else
        {
          _trackRows.evict(changeSet.tracksInserted);
          _trackRows.evict(changeSet.tracksDeleted);
          _trackRows.evict(changeSet.tracksMutated);
        }

        refreshActiveList();

        if (changeSet.libraryReset || !changeSet.listsUpserted.empty() || !changeSet.listsDeleted.empty())
        {
          refreshNavigationTree();
        }
      });
  }

  std::uint64_t LibraryController::focusGeneration() const
  {
    return _workspace.focusGeneration();
  }

  std::string LibraryController::emptyStateText() const
  {
    if (!_viewSyncError.empty())
    {
      return _viewSyncError;
    }

    if (!_trackRows.empty())
    {
      return {};
    }

    if (!_filterError.empty())
    {
      return chromeText(_textCatalog, i18n::MessageId::TuiLibraryFilterInvalid);
    }

    if (auto const stateRes = _views.findTrackListState(_activeViewId); stateRes && !stateRes->filterExpression.empty())
    {
      return chromeText(_textCatalog, i18n::MessageId::TuiLibraryFilterEmpty);
    }

    if (_currentListId == rt::kAllTracksListId)
    {
      return i18n::requiredFormat(_textCatalog, i18n::MessageId::TuiLibraryEmptyScan, {{"command", ":scan"}});
    }

    return chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoTracksFound);
  }

  std::string LibraryController::currentListTitle() const
  {
    if (_currentListId == rt::kAllTracksListId)
    {
      return std::string{i18n::requiredText(_textCatalog, i18n::MessageId::LibraryAllTracks)};
    }

    auto const optNode = _library.snapshot().listNode(_currentListId);

    if (!optNode)
    {
      return {};
    }

    return optNode->name.empty() ? std::string{i18n::requiredText(_textCatalog, i18n::MessageId::LibraryUnnamedList)}
                                 : optNode->name;
  }

  rt::TrackPresentationSpec const& LibraryController::activePresentation() const
  {
    if (auto const* presentation = _views.findTrackListPresentation(_activeViewId); presentation != nullptr)
    {
      return *presentation;
    }

    return rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Library).spec;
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

  void LibraryController::setTextCatalog(i18n::MessageCatalog textCatalog)
  {
    auto const focused = focusedTrackId();
    _textCatalog = std::move(textCatalog);
    refreshPresentationNavigation();
    refreshNavigationTree();

    if (auto const res = refreshActiveView(); !res)
    {
      _viewSyncError =
        i18n::requiredFormat(_textCatalog, i18n::MessageId::TuiNavigationSyncFailed, {{"detail", res.error().message}});
      return;
    }

    std::ignore = trySetSelectedTrackById(focused);
    reconcileMarks();
    publishSelection();
  }

  std::string_view LibraryController::filterErrorFor(std::string_view const text,
                                                     uimodel::TrackFilterSyntax const syntax) const
  {
    if (_filterError.empty() || text != _filterDraft.text ||
        uimodel::classifyTrackFilter(text, syntax) != uimodel::classifyTrackFilter(text, _filterDraft.syntax))
    {
      return {};
    }

    return _filterError;
  }

  bool LibraryController::isFilterTargetCurrent(std::weak_ptr<rt::TrackListProjection const> const& targetPtr) const
  {
    auto const projectionPtr = targetPtr.lock();

    if (!projectionPtr || _workspace.snapshot().activeViewId != _activeViewId)
    {
      return false;
    }

    auto const currentProjectionRes = _views.findTrackListProjection(_activeViewId);
    return currentProjectionRes && *currentProjectionRes == projectionPtr;
  }

  Result<ShellInputDraft> LibraryController::beginFilterEdit()
  {
    auto const workspace = _workspace.snapshot();
    auto const projectionRes = _views.findTrackListProjection(_activeViewId);

    if (!projectionRes || workspace.activeViewId != _activeViewId)
    {
      auto const message = workspace.activeViewId == rt::kInvalidViewId ? i18n::MessageId::TuiLibraryNoActiveTrackView
                                                                        : i18n::MessageId::TuiEditorOpenUnavailable;
      return makeError(Error::Code::InvalidState, chromeText(_textCatalog, message));
    }

    if (_loadedProjectionPtr.lock() != *projectionRes)
    {
      if (auto const res = attachView(_activeViewId); !res)
      {
        return std::unexpected{res.error()};
      }

      publishSelection();

      // Selection observers can synchronously replace the filter or close the view.
      if (auto const currentProjectionRes = _views.findTrackListProjection(_activeViewId);
          workspace.focusGeneration != focusGeneration() || !currentProjectionRes ||
          *currentProjectionRes != *projectionRes)
      {
        return makeError(
          Error::Code::InvalidState, chromeText(_textCatalog, i18n::MessageId::TuiEditorOpenUnavailable));
      }
    }
    else if (_filterDraftPending)
    {
      _filterDraftPending = false;
      syncFilter(_views.trackListState(_activeViewId), **projectionRes);
    }

    return _filterDraft;
  }

  void LibraryController::setFilterDraft(ShellInputDraft draft)
  {
    _filterDraft = std::move(draft);
    _filterDraftPending = true;
    _filterError.clear();
  }

  void LibraryController::moveTrackSelection(std::int32_t const delta)
  {
    _selectedTrack = moveSelection(_selectedTrack, delta, _trackRows.size());
    afterFocusMove();
  }

  void LibraryController::movePresentationSelection(std::int32_t const delta)
  {
    _selectedPresentation = moveSelection(_selectedPresentation, delta, _presentationEntries.size());
  }

  bool LibraryController::trySetSelectedPresentation(std::int32_t const index)
  {
    if (index < 0 || static_cast<std::size_t>(index) >= _presentationEntries.size())
    {
      return false;
    }

    _selectedPresentation = index;
    return true;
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

  void LibraryController::focusActiveView()
  {
    if (auto const focusedRes = _workspace.focusView(_activeViewId); !focusedRes)
    {
      APP_LOG_ERROR("Failed to focus TUI track view: {}", focusedRes.error().message);
    }
  }

  Result<std::string> LibraryController::revealTrack(TrackId const trackId,
                                                     rt::ViewId const preferredViewId,
                                                     ListId const preferredListId)
  {
    if (trackId == kInvalidTrackId)
    {
      return makeError(Error::Code::InvalidInput, chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoCurrentTrack));
    }

    if (!_library.snapshot().containsTrack(trackId))
    {
      return makeError(
        Error::Code::NotFound, chromeText(_textCatalog, i18n::MessageId::TuiLibraryCurrentTrackNotInView));
    }

    if (containsTrackId(trackId))
    {
      return revealLoadedTrack(trackId);
    }

    auto target = rt::kInvalidViewId;
    auto const workspace = _workspace.snapshot();

    for (auto const viewId : workspace.openViews)
    {
      if (auto const stateRes = _views.findTrackListState(viewId);
          !stateRes || (viewId != preferredViewId && stateRes->listId != preferredListId))
      {
        continue;
      }

      if (auto const projectionRes = _views.findTrackListProjection(viewId);
          projectionRes && (*projectionRes)->indexOf(trackId))
      {
        target = viewId;

        if (viewId == preferredViewId)
        {
          break;
        }
      }
    }

    auto const targetRes = target != rt::kInvalidViewId
                             ? _workspace.navigateToOpenView(target)
                             : _workspace.navigateToTrackSource(
                                 trackId, rt::kAllTracksListId, [this](ListId id) { return presentationForList(id); });

    if (!targetRes)
    {
      return std::unexpected{formatNavigationFailedError(targetRes.error())};
    }

    if (auto res = syncRevealView(*targetRes); !res)
    {
      recoverWorkspaceView();
      return std::unexpected{formatNavigationFailedError(res.error())};
    }

    return revealLoadedTrack(trackId);
  }

  Result<std::string> LibraryController::revealPlayingTrack(TrackId const trackId, ListId const sourceListId)
  {
    if (trackId == kInvalidTrackId)
    {
      return makeError(Error::Code::InvalidInput, chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoCurrentTrack));
    }

    auto const previousActiveView = _workspace.snapshot().activeViewId;
    auto const targetRes = _workspace.navigateToTrackSource(
      trackId, sourceListId, [this](ListId const listId) { return presentationForList(listId); });

    if (!targetRes)
    {
      // A rejected workspace command did not navigate or replace any rows.
      if (_workspace.snapshot().activeViewId != _activeViewId)
      {
        recoverWorkspaceView();
      }

      if (targetRes.error().code == Error::Code::NotFound && !_library.snapshot().containsTrack(trackId))
      {
        return makeError(
          Error::Code::NotFound, chromeText(_textCatalog, i18n::MessageId::TuiLibraryCurrentTrackNotInView));
      }

      return std::unexpected{formatNavigationFailedError(targetRes.error())};
    }

    if (auto const res = syncRevealView(*targetRes); !res)
    {
      if (*targetRes != previousActiveView && _workspace.snapshot().activeViewId == *targetRes &&
          _workspace.canGoBack())
      {
        std::ignore = _workspace.goBack();
      }

      recoverWorkspaceView();
      return std::unexpected{formatNavigationFailedError(res.error())};
    }

    return revealLoadedTrack(trackId);
  }

  Result<> LibraryController::syncRevealView(rt::ViewId const viewId)
  {
    if (viewId != _activeViewId)
    {
      return attachView(viewId);
    }

    // A filter can replace the projection without replacing its view. A sort,
    // grouping or library change can instead mutate the loaded projection.
    auto const projectionRes = _views.findTrackListProjection(viewId);

    if (!projectionRes)
    {
      return std::unexpected{projectionRes.error()};
    }

    if (_loadedRowsDirty || _loadedProjectionPtr.lock() != *projectionRes)
    {
      auto const previousTrackId = focusedTrackId();

      if (auto res = refreshActiveView(); !res)
      {
        return res;
      }

      // Commit the existing range, not a new range in the new order.
      endVisualSelection();
      restoreSelection(previousTrackId);
      syncSelectedPresentation();
    }

    return {};
  }

  Result<std::string> LibraryController::revealLoadedTrack(TrackId const trackId)
  {
    endVisualSelection();
    auto const found = trySetSelectedTrackById(trackId);
    publishSelection();

    if (!found)
    {
      return makeError(
        Error::Code::NotFound, chromeText(_textCatalog, i18n::MessageId::TuiLibraryCurrentTrackNotInView));
    }

    return libraryRevealedTrack(
      _textCatalog, trackDisplayTitle(_textCatalog, _trackRows[static_cast<std::size_t>(_selectedTrack)]));
  }

  bool LibraryController::canNavigateBack() const
  {
    return _workspace.canGoBack();
  }

  bool LibraryController::canNavigateForward() const
  {
    return _workspace.canGoForward();
  }

  Result<> LibraryController::navigateHistory(bool const forward)
  {
    auto res = forward ? _workspace.goForward() : _workspace.goBack();

    if (!res)
    {
      return res;
    }

    commitVisualSelection();
    auto const attachedRes = attachView(_workspace.snapshot().activeViewId);

    if (attachedRes)
    {
      publishSelection();
    }

    return attachedRes;
  }

  Result<> LibraryController::navigateToArtist(std::string_view const artist)
  {
    auto expression = uimodel::trackFieldTextEqualityFilter(rt::TrackField::Artist, artist);

    if (expression.empty())
    {
      return makeError(Error::Code::InvalidInput, "Cannot navigate to an empty artist");
    }

    return navigateFromActiveView({
      .target = rt::FilteredListTarget{.listId = rt::kAllTracksListId, .filterExpression = std::move(expression)},
    });
  }

  Result<> LibraryController::revealAlbum(TrackId const trackId)
  {
    if (trackId == kInvalidTrackId || !_library.snapshot().containsTrack(trackId))
    {
      return makeError(Error::Code::NotFound, "Cannot reveal an unavailable track's album");
    }

    auto res = navigateFromActiveView({
      .target = rt::GlobalViewKind::AllTracks,
      .optPresentation =
        rt::NavigationPresentation{
          .mode = rt::NavigationPresentationMode::Override,
          .spec = rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Albums).spec,
        },
    });

    if (!res)
    {
      return res;
    }

    if (!trySetSelectedTrackById(trackId))
    {
      return makeError(Error::Code::NotFound, "Cannot locate the track in the albums view");
    }

    afterFocusMove();
    return {};
  }

  PresentationSelectionResult LibraryController::setPresentationKey(std::string_view const key)
  {
    if (auto const optId = rt::parseTrackPresetId(key); optId)
    {
      return setPresentation(*optId);
    }

    return std::unexpected{PresentationSelectionError{.message = libraryUnknownView(_textCatalog, key)}};
  }

  PresentationSelectionResult LibraryController::setPresentation(rt::TrackPresetId const id)
  {
    if (_activeViewId == rt::kInvalidViewId)
    {
      return std::unexpected{
        PresentationSelectionError{.message = chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoActiveTrackView)}};
    }

    if (_workspace.snapshot().activeViewId != _activeViewId)
    {
      return std::unexpected{PresentationSelectionError{
        .message = chromeText(_textCatalog, i18n::MessageId::TuiLibraryPresentationViewChanged),
        .severity = rt::NotificationSeverity::Warning,
      }};
    }

    if (auto eligibility = uimodel::trackPresentationEligibility(_textCatalog, _currentListId, id);
        !eligibility.enabled)
    {
      return std::unexpected{PresentationSelectionError{.message = std::move(eligibility.disabledReason)}};
    }

    auto const previousTrackId = focusedTrackId();

    if (auto const res = _workspace.setActivePresentation(id); !res)
    {
      auto const key = rt::trackPresetKey(id);
      // Both an unknown preset and a missing target view return NotFound.
      if (res.error().code == Error::Code::NotFound && _views.findTrackListPresentation(_activeViewId) != nullptr)
      {
        return std::unexpected{PresentationSelectionError{.message = libraryUnknownView(_textCatalog, key)}};
      }

      APP_LOG_WARN("TUI could not apply presentation '{}': {}", key, res.error().message);
      return std::unexpected{PresentationSelectionError{
        .message = chromeText(_textCatalog, i18n::MessageId::TuiLibraryPresentationApplyFailed),
        .severity = rt::NotificationSeverity::Warning,
      }};
    }

    auto const state = _views.trackListState(_activeViewId);
    installRows(state, materializeUpdatedView(state));
    syncSelectedPresentation();
    _listPresentations.setPresentationIdForList(_currentListId, id);

    restoreSelection(previousTrackId);
    publishSelection();
    return libraryView(_textCatalog, rt::trackPresetKey(id));
  }

  PresentationSelectionResult LibraryController::selectSelectedPresentation()
  {
    if (_presentationEntries.empty())
    {
      return std::unexpected{
        PresentationSelectionError{.message = chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoViewsAvailable)}};
    }

    auto const selectedIndex =
      clampSelection(static_cast<std::size_t>(std::max(0, _selectedPresentation)), _presentationEntries.size());
    return setPresentation(_presentationEntries[selectedIndex].id);
  }

  std::vector<rt::TrackField> LibraryController::sortableTrackColumns() const
  {
    auto const* presentation = _views.findTrackListPresentation(_activeViewId);

    if (presentation == nullptr)
    {
      return {};
    }

    auto columns =
      uimodel::visibleTrackFieldsInStoredLayout(*presentation, _trackColumnLayouts.layoutForList(_currentListId));
    std::erase_if(columns, [](rt::TrackField column) { return !rt::trackSortFieldForColumn(column); });
    return columns;
  }

  Result<> LibraryController::sortByColumn(std::string_view const columnId)
  {
    using i18n::MessageId;

    auto const viewId = _activeViewId;
    auto const* presentation = _views.findTrackListPresentation(viewId);

    if (presentation == nullptr)
    {
      return makeError(Error::Code::InvalidState, chromeText(_textCatalog, MessageId::TuiLibraryNoActiveTrackView));
    }

    if (_workspace.snapshot().activeViewId != viewId)
    {
      return makeError(
        Error::Code::InvalidState, chromeText(_textCatalog, MessageId::TuiLibraryPresentationViewChanged));
    }

    auto const optColumn = rt::trackFieldFromId(columnId);

    if (!optColumn || !std::ranges::contains(sortableTrackColumns(), *optColumn))
    {
      return makeError(
        Error::Code::InvalidInput,
        i18n::requiredFormat(_textCatalog, MessageId::TrackSortColumnUnavailable, {{"column", columnId}}));
    }

    auto const previousTrackId = focusedTrackId();

    if (auto const res = _views.setColumnSort(viewId, presentation->nextColumnSort(*optColumn)); !res)
    {
      return makeError(
        res.error().code,
        i18n::requiredFormat(_textCatalog, MessageId::TrackSortFailed, {{"detail", res.error().message}}));
    }

    if (auto const projectionRes = _views.findTrackListProjection(viewId);
        projectionRes && *projectionRes && _loadedProjectionPtr.lock() == *projectionRes && !_loadedRowsDirty)
    {
      // The projection changed only the header marker; the visual range still uses the same row coordinates.
      return {};
    }

    auto const state = _views.trackListState(viewId);
    // Keep the marked identities; the old range's bounds have no meaning in the new order.
    endVisualSelection();
    installRows(state, materializeUpdatedView(state));
    restoreSelection(previousTrackId);
    publishSelection();
    return {};
  }

  void LibraryController::selectListRow(std::int32_t const index)
  {
    _selectedList = std::clamp(index, 0, std::max(0, static_cast<std::int32_t>(_chooserRows.entries().size()) - 1));
  }

  void LibraryController::revealActiveList()
  {
    _selectedList = chooserRowIndex(_chooserRows, _currentListId);
  }

  void LibraryController::refreshNavigationTree()
  {
    auto const snapshot = _library.snapshot();
    auto const selectedId = _chooserRows.entries().empty() ? _currentListId : _chooserRows.entries()[_selectedList].id;
    auto tree = uimodel::buildListTreeProjection(_textCatalog, snapshot.lists());
    normalizeListTreeNames(_textCatalog, tree);
    _chooserRows = LibraryChooserRows{makeLibraryNavigation(_textCatalog, tree)};
    _selectedList = chooserRowIndex(_chooserRows, selectedId);
    _navigation.setTree(std::move(tree), _currentListId);
  }

  Result<bool> LibraryController::openList(ListId const id)
  {
    if (id == _currentListId && _activeViewId != rt::kInvalidViewId &&
        _workspace.snapshot().activeViewId == _activeViewId)
    {
      return false;
    }

    if (id != rt::kAllTracksListId && !_library.snapshot().listNode(id))
    {
      return makeError(Error::Code::NotFound, "List is no longer available");
    }

    if (auto const res = navigateToList(id); !res)
    {
      if (_workspace.snapshot().activeViewId != _activeViewId)
      {
        recoverWorkspaceView();
      }

      return std::unexpected{res.error()};
    }

    publishSelection();
    return true;
  }

  Error LibraryController::formatNavigationFailedError(Error const& error) const
  {
    return Error{
      .code = error.code,
      .message = i18n::requiredFormat(_textCatalog, i18n::MessageId::NavigationFailed, {{"detail", error.message}}),
    };
  }

  void LibraryController::recoverWorkspaceView(bool const tryKeepCurrentView)
  {
    // Navigation can commit before the TUI checks the destination's library rows.
    // Follow the actual workspace if possible, without consuming Back. If its
    // target vanished, the still-mounted view can keep its draft, cursor and marks.
    if (auto const active = _workspace.snapshot().activeViewId;
        active != _activeViewId && active != rt::kInvalidViewId && attachView(active))
    {
      publishSelection();
      return;
    }

    if (tryKeepCurrentView && refreshKeepingSelection() && _workspace.focusView(_activeViewId))
    {
      publishSelection();
      return;
    }

    if (auto const fallbackRes = navigateToList(rt::kAllTracksListId); !fallbackRes)
    {
      _loadedProjectionSub.reset();
      _loadedProjectionPtr.reset();
      _loadedOrderIsProjection = false;
      _loadedRowsDirty = false;
      _trackRows.clear();
      _sections.clear();
      ++_trackRowsRevision;
      clearMarkState();
      _activeViewId = rt::kInvalidViewId;
      _currentListId = kInvalidListId;
      _filterDraft = {};
      _filterDraftPending = false;
      _filterError.clear();
      _viewSyncError = i18n::requiredFormat(
        _textCatalog, i18n::MessageId::TuiNavigationSyncFailed, {{"detail", fallbackRes.error().message}});
    }

    publishSelection();
  }

  Result<> LibraryController::refreshKeepingSelection()
  {
    auto const previousTrackId = focusedTrackId();

    if (auto res = refreshActiveView(); !res)
    {
      return res;
    }

    restoreSelection(previousTrackId);
    return {};
  }

  void LibraryController::restoreSelection(TrackId const previousTrackId)
  {
    if (!trySetSelectedTrackById(previousTrackId))
    {
      _selectedTrack = moveSelection(_selectedTrack, 0, _trackRows.size());
    }

    reconcileMarks();
  }

  void LibraryController::reloadActiveList()
  {
    _trackRows.evictAll();
    refreshActiveList();
  }

  void LibraryController::refreshActiveList()
  {
    if (auto const res = refreshKeepingSelection(); !res)
    {
      recoverWorkspaceView(false);
    }
    else
    {
      publishSelection();
    }
  }

  Result<> LibraryController::applyFilter()
  {
    if (_activeViewId == rt::kInvalidViewId)
    {
      return makeError(
        Error::Code::InvalidState, chromeText(_textCatalog, i18n::MessageId::TuiLibraryNoActiveTrackView));
    }

    auto const previousProjectionRes = _views.findTrackListProjection(_activeViewId);
    auto const previousTrackId = focusedTrackId();
    auto resolved = uimodel::resolveTrackFilter(_filterDraft.text, _filterDraft.syntax);
    auto const filterRes = _views.setFilter(_activeViewId, std::move(resolved.expression));

    if (!filterRes)
    {
      _filterError = i18n::requiredFormat(
        _textCatalog, i18n::MessageId::TrackFilterError, {{"diagnostic", filterRes.error().message}});
      return std::unexpected{filterRes.error()};
    }

    auto const state = _views.trackListState(_activeViewId);
    auto snapshot = materializeUpdatedView(state);
    auto const sameFilter = previousProjectionRes && *previousProjectionRes == snapshot.projectionPtr;
    _filterDraftPending = false;

    if (state.filterExpression.empty() || _filterDraft.text == state.filterExpression)
    {
      _filterInputs.erase(_activeViewId);
    }
    else
    {
      if (resolved.mode == uimodel::TrackFilterMode::Expression)
      {
        _filterDraft.syntax = uimodel::TrackFilterSyntax::Expression;
      }

      _filterInputs.insert_or_assign(
        _activeViewId, FilterInput{.draft = _filterDraft, .projectionPtr = snapshot.projectionPtr});
    }

    installRows(state, std::move(snapshot));

    if (sameFilter)
    {
      // Even a no-op filter can drop rows deleted before library publication.
      restoreSelection(previousTrackId);
    }
    else
    {
      clearMarkState();
      _selectedTrack = 0;
    }

    publishSelection();
    return {};
  }

  void LibraryController::syncSelectedPresentation()
  {
    auto const* presentation = _views.findTrackListPresentation(_activeViewId);
    auto const it = presentation != nullptr
                      ? std::ranges::find(_presentationEntries, presentation->presetId, &TrackPresentationNavEntry::id)
                      : _presentationEntries.end();

    if (it == _presentationEntries.end())
    {
      _selectedPresentation = moveSelection(_selectedPresentation, 0, _presentationEntries.size());
      return;
    }

    _selectedPresentation = static_cast<std::int32_t>(std::distance(_presentationEntries.begin(), it));
  }

  void LibraryController::refreshPresentationNavigation()
  {
    _presentationEntries = makeTrackPresentationNavigation(
      _textCatalog, _currentListId, rt::builtinTrackPresentationPresets(), _workspace.customPresets());
    syncSelectedPresentation();
  }

  void LibraryController::syncFilter(rt::TrackListViewState const& state, rt::TrackListProjection const& projection)
  {
    if (_filterDraftPending)
    {
      return;
    }

    _filterError.clear();

    if (state.optFilterError)
    {
      _filterError = i18n::requiredFormat(
        _textCatalog, i18n::MessageId::TrackFilterError, {{"diagnostic", state.optFilterError->message}});
    }

    if (auto const it = _filterInputs.find(state.id); it != _filterInputs.end())
    {
      // setFilter replaces the projection on every expression change, even a change back.
      if (it->second.projectionPtr.lock().get() == &projection)
      {
        _filterDraft = it->second.draft;
        return;
      }

      _filterInputs.erase(it);
    }

    _filterDraft = {
      .text = state.filterExpression,
      .syntax =
        state.filterExpression.empty() ? uimodel::TrackFilterSyntax::Auto : uimodel::TrackFilterSyntax::Expression,
    };
  }

  LibraryController::TrackItemsSnapshot LibraryController::materializeUpdatedView(rt::TrackListViewState const& state)
  {
    auto snapshotRes = materializeView(state);

    // A successful ViewService mutation guarantees that the view still owns a projection.
    AO_INVARIANT(snapshotRes, "TUI could not materialize updated view {}: {}", state.id, snapshotRes.error().message);
    return std::move(*snapshotRes);
  }

  Result<LibraryController::TrackItemsSnapshot> LibraryController::materializeView(rt::TrackListViewState const& state)
  {
    auto const timer = rt::ScopedTimer{"LibraryController::materializeView"};
    auto const foundProjectionRes = _views.findTrackListProjection(state.id);

    if (!foundProjectionRes)
    {
      return std::unexpected{foundProjectionRes.error()};
    }

    if (*foundProjectionRes == nullptr)
    {
      return makeError(Error::Code::InvalidState, "TUI track view has no projection");
    }

    // The destination can belong to a different list than the one still on screen.
    auto const fields =
      uimodel::visibleTrackFieldsInStoredLayout(state.presentation, _trackColumnLayouts.layoutForList(state.listId));
    auto const pathMode = std::ranges::contains(fields, rt::TrackField::FilePath) ? rt::TrackRowPathMode::Resolve
                                                                                  : rt::TrackRowPathMode::IfUntitled;
    auto const& projectionPtr = *foundProjectionRes;
    auto const rowCount = projectionPtr->size();
    auto const groupCount = projectionPtr->groupCount();
    // Only the display order and the section headings are read here; a frame
    // reads the row data of the rows it shows through LibraryTrackRows.
    auto snapshot = TrackItemsSnapshot{.projectionPtr = projectionPtr, .pathMode = pathMode};
    snapshot.trackIds.resize(rowCount);

    for (std::size_t index = 0; index < rowCount; ++index)
    {
      snapshot.trackIds[index] = projectionPtr->trackIdAt(index);
    }

    snapshot.sections.reserve(groupCount);

    for (std::size_t groupIndex = 0; groupIndex < groupCount; ++groupIndex)
    {
      auto const group = projectionPtr->groupAt(groupIndex);

      if (group.rows.count == 0)
      {
        continue;
      }

      auto heading = uimodel::formatTrackGroupHeading(_textCatalog, group.heading);
      snapshot.sections.push_back(TrackSection{
        .rowBegin = group.rows.start,
        .rowCount = group.rows.count,
        .primaryText = std::move(heading.primaryText),
        .secondaryText = std::move(heading.secondaryText),
        .tertiaryText = std::move(heading.tertiaryText),
        .imageId = group.imageId,
      });
    }

    if (snapshot.trackIds.empty())
    {
      return snapshot;
    }

    // Projections reflect the revision their replica applied. A commit applied
    // after it can already have deleted some of this view's tracks; they are
    // left out now rather than shown without data until that publication.
    if (auto const library = _library.snapshot(); library.revision() > _library.changes().appliedRevision())
    {
      snapshot.matchesProjection = dropAbsentTracks(library, snapshot.trackIds, snapshot.sections) == 0;
    }

    return snapshot;
  }

  void LibraryController::installRows(rt::TrackListViewState const& state, TrackItemsSnapshot snapshot)
  {
    syncFilter(state, *snapshot.projectionPtr);

    if (_loadedProjectionPtr.lock() != snapshot.projectionPtr)
    {
      _loadedProjectionPtr = snapshot.projectionPtr;
      _loadedProjectionSub = snapshot.projectionPtr->subscribe([this](rt::TrackListProjectionDeltaBatch const&)
                                                               { _loadedRowsDirty = true; });
    }

    _trackRows.assign(std::move(snapshot.trackIds), snapshot.pathMode);
    _loadedOrderIsProjection = snapshot.matchesProjection;
    _sections = std::move(snapshot.sections);
    ++_trackRowsRevision;
    _loadedRowsDirty = false;
  }

  Result<> LibraryController::refreshActiveView()
  {
    invalidateFocusedCredits();
    auto const stateRes = _views.findTrackListState(_activeViewId);

    if (!stateRes)
    {
      return std::unexpected{stateRes.error()};
    }

    if (stateRes->listId != rt::kAllTracksListId && !_library.snapshot().listNode(stateRes->listId))
    {
      return makeError(Error::Code::NotFound, "TUI track view refers to an unavailable library list");
    }

    auto snapshotRes = materializeView(*stateRes);

    if (!snapshotRes)
    {
      return std::unexpected{snapshotRes.error()};
    }

    installRows(*stateRes, std::move(*snapshotRes));

    // Marks stay for the caller to reconcile: a running visual range is derived
    // from the focused row, and the focus this view keeps is only restored once
    // the caller has decided which track it follows.
    return {};
  }

  Result<> LibraryController::attachView(rt::ViewId const viewId)
  {
    auto const stateRes = _views.findTrackListState(viewId);

    if (!stateRes)
    {
      return std::unexpected{stateRes.error()};
    }

    auto snapshotRes = materializeView(*stateRes);

    if (!snapshotRes)
    {
      return std::unexpected{snapshotRes.error()};
    }

    if (stateRes->listId != rt::kAllTracksListId && !_library.snapshot().listNode(stateRes->listId))
    {
      return makeError(Error::Code::NotFound, "TUI track view refers to an unavailable library list");
    }

    auto const sameView = viewId == _activeViewId;
    auto const previousTrackId = sameView ? focusedTrackId() : kInvalidTrackId;
    _viewSyncError.clear();
    _activeViewId = viewId;
    _currentListId = stateRes->listId;
    refreshPresentationNavigation();
    _filterDraftPending = false;
    installRows(*stateRes, std::move(*snapshotRes));

    if (sameView)
    {
      restoreSelection(previousTrackId);
    }
    else
    {
      _selectedTrack = 0;
      clearMarkState();
    }

    return {};
  }

  Result<bool> LibraryController::attachActiveWorkspaceView()
  {
    auto const workspace = _workspace.snapshot();

    if (workspace.activeViewId == rt::kInvalidViewId)
    {
      return false;
    }

    if (!std::ranges::contains(workspace.openViews, workspace.activeViewId))
    {
      return makeError(Error::Code::InvalidState, "TUI workspace active view is not open");
    }

    if (auto const attachedRes = attachView(workspace.activeViewId); !attachedRes)
    {
      return std::unexpected{attachedRes.error()};
    }

    return true;
  }

  rt::TrackPresentationSpec LibraryController::presentationForList(ListId const listId) const
  {
    return _listPresentations.presentationForList(listId, _library);
  }

  Result<> LibraryController::navigateToList(ListId const listId)
  {
    auto navigationRes = Result<rt::ViewId>{};
    auto const presentation = rt::NavigationPresentation{
      .mode = rt::NavigationPresentationMode::NewViewDefault,
      .spec = presentationForList(listId),
    };

    if (listId == rt::kAllTracksListId)
    {
      navigationRes = _workspace.navigate({.target = rt::GlobalViewKind::AllTracks, .optPresentation = presentation});
    }
    else
    {
      navigationRes = _workspace.navigate({.target = listId, .optPresentation = presentation});
    }

    if (!navigationRes)
    {
      return std::unexpected{navigationRes.error()};
    }

    if (auto const attachedRes = attachView(*navigationRes); !attachedRes)
    {
      return std::unexpected{attachedRes.error()};
    }

    return {};
  }

  Result<> LibraryController::navigateFromActiveView(rt::NavigationRequest const& request)
  {
    auto const navigationRes = _workspace.navigate(request);

    if (!navigationRes)
    {
      return std::unexpected{navigationRes.error()};
    }

    commitVisualSelection();
    auto const attachedRes = attachView(*navigationRes);

    if (attachedRes)
    {
      publishSelection();
    }

    return attachedRes;
  }
} // namespace ao::tui
