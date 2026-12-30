// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/library/LibraryController.h"

#include "tui/library/LibraryTrackRows.h"
#include "tui/shell/ShellText.h"
#include "tui/track/TrackSection.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/ScopedTimer.h>
#include <ao/rt/TrackField.h>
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
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackGroupHeadingPresentation.h>
#include <ao/utility/StrongTypeFormatter.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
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
      return chromeText(_textCatalog, i18n::SharedMessageId::LibraryFilterInvalid);
    }

    if (auto const stateRes = _views.findTrackListState(_activeViewId); stateRes && !stateRes->filterExpression.empty())
    {
      return chromeText(_textCatalog, i18n::SharedMessageId::LibraryFilterEmpty);
    }

    if (_currentListId == rt::kAllTracksListId)
    {
      return i18n::requiredFormat(_textCatalog, i18n::TuiMessageId::LibraryEmptyScan, {{"command", ":scan"}});
    }

    return chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoTracksFound);
  }

  std::string LibraryController::currentListTitle() const
  {
    if (_currentListId == rt::kAllTracksListId)
    {
      return std::string{i18n::requiredText(_textCatalog, i18n::SharedMessageId::LibraryAllTracks)};
    }

    auto const optNode = _library.snapshot().listNode(_currentListId);

    if (!optNode)
    {
      return {};
    }

    return optNode->name.empty()
             ? std::string{i18n::requiredText(_textCatalog, i18n::SharedMessageId::LibraryUnnamedList)}
             : optNode->name;
  }

  void LibraryController::setTextCatalog(i18n::MessageCatalog textCatalog)
  {
    auto const focused = focusedTrackId();
    _textCatalog = std::move(textCatalog);
    refreshPresentationNavigation();
    refreshNavigationTree();

    if (auto const res = refreshActiveView(); !res)
    {
      _viewSyncError = i18n::requiredFormat(
        _textCatalog, i18n::SharedMessageId::NavigationSyncFailed, {{"detail", res.error().message}});
      return;
    }

    std::ignore = trySetSelectedTrackById(focused);
    reconcileMarks();
    publishSelection();
  }

  void LibraryController::reloadActiveList()
  {
    _trackRows.evictAll();
    refreshActiveList();
  }

  Result<LibraryController::TrackItemsSnapshot> LibraryController::materializeView(rt::TrackListViewState const& state)
  {
    auto const timer = rt::ScopedTimer{"LibraryController::materializeView"};
    auto const foundProjectionRes = _views.findTrackListProjection(state.id);

    if (!foundProjectionRes)
    {
      return makeFailure(foundProjectionRes.error());
    }

    if (*foundProjectionRes == nullptr)
    {
      return makeFailure(Error::Code::InvalidState, "TUI track view has no projection");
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

  LibraryController::TrackItemsSnapshot LibraryController::materializeUpdatedView(rt::TrackListViewState const& state)
  {
    auto snapshotRes = materializeView(state);

    // A successful ViewService mutation guarantees that the view still owns a projection.
    AO_INVARIANT(snapshotRes, "TUI could not materialize updated view {}: {}", state.id, snapshotRes.error().message);
    return std::move(*snapshotRes);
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
      return makeFailure(stateRes.error());
    }

    if (stateRes->listId != rt::kAllTracksListId && !_library.snapshot().listNode(stateRes->listId))
    {
      return makeFailure(Error::Code::NotFound, "TUI track view refers to an unavailable library list");
    }

    auto snapshotRes = materializeView(*stateRes);

    if (!snapshotRes)
    {
      return makeFailure(snapshotRes.error());
    }

    installRows(*stateRes, std::move(*snapshotRes));

    // Marks stay for the caller to reconcile: a running visual range is derived
    // from the focused row, and the focus this view keeps is only restored once
    // the caller has decided which track it follows.
    return {};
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
      _committedFilter.clear();
      _filterDraft = {};
      _filterDraftPending = false;
      _filterError.clear();
      _viewSyncError = i18n::requiredFormat(
        _textCatalog, i18n::SharedMessageId::NavigationSyncFailed, {{"detail", fallbackRes.error().message}});
    }

    publishSelection();
  }

  Result<LibraryController::PreparedView> LibraryController::prepareView(rt::ViewId const viewId)
  {
    auto stateRes = _views.findTrackListState(viewId);

    if (!stateRes)
    {
      return makeFailure(stateRes.error());
    }

    auto snapshotRes = materializeView(*stateRes);

    if (!snapshotRes)
    {
      return makeFailure(snapshotRes.error());
    }

    if (stateRes->listId != rt::kAllTracksListId && !_library.snapshot().listNode(stateRes->listId))
    {
      return makeFailure(Error::Code::NotFound, "TUI track view refers to an unavailable library list");
    }

    return PreparedView{.state = std::move(*stateRes), .rows = std::move(*snapshotRes)};
  }

  void LibraryController::installView(PreparedView view)
  {
    _viewSyncError.clear();
    _activeViewId = view.state.id;
    _currentListId = view.state.listId;
    refreshPresentationNavigation();
    _filterDraftPending = false;
    installRows(view.state, std::move(view.rows));
  }

  Result<> LibraryController::attachView(rt::ViewId const viewId)
  {
    auto viewRes = prepareView(viewId);

    if (!viewRes)
    {
      return makeFailure(viewRes.error());
    }

    auto const sameView = viewId == _activeViewId;
    auto const previousTrackId = sameView ? focusedTrackId() : kInvalidTrackId;
    installView(std::move(*viewRes));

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
      return makeFailure(Error::Code::InvalidState, "TUI workspace active view is not open");
    }

    if (auto const attachedRes = attachView(workspace.activeViewId); !attachedRes)
    {
      return makeFailure(attachedRes.error());
    }

    return true;
  }
} // namespace ao::tui
