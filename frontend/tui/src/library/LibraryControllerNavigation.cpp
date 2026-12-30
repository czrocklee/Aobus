// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/library/LibraryController.h"
#include "tui/library/LibraryTrackRows.h"
#include "tui/list/ListChooserRows.h"
#include "tui/list/ListNavigationModel.h"
#include "tui/shell/ShellText.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/uimodel/library/list/ListTreeProjection.h>
#include <ao/uimodel/library/track/ListMembershipChoices.h>
#include <ao/uimodel/library/track/TrackNavigation.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <ranges>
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
    void normalizeListTreeNames(i18n::MessageCatalog const& textCatalog, uimodel::ListTreeProjection& tree)
    {
      for (auto& [id, row] : tree.rowsById)
      {
        std::ignore = id;

        if (row.name.empty())
        {
          row.name = i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryUnnamedList);
        }
      }
    }

    std::int32_t chooserRowIndex(ListChooserRows const& rows, ListId const id)
    {
      auto const& entries = rows.entries();
      auto const it = std::ranges::find(entries, id, &ListChooserEntry::id);
      return it == entries.end() ? 0 : static_cast<std::int32_t>(it - entries.begin());
    }
  } // namespace

  bool LibraryController::isTrackInLibrary(TrackId const trackId) const
  {
    return trackId != kInvalidTrackId && _library.snapshot().containsTrack(trackId);
  }

  Result<std::string> LibraryController::revealTrack(TrackId const trackId,
                                                     rt::ViewId const preferredViewId,
                                                     ListId const preferredListId)
  {
    if (trackId == kInvalidTrackId)
    {
      return makeFailure(
        Error::Code::InvalidInput, chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoCurrentTrack));
    }

    if (!isTrackInLibrary(trackId))
    {
      return makeFailure(
        Error::Code::NotFound, chromeText(_textCatalog, i18n::SharedMessageId::LibraryCurrentTrackNotInView));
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
      return makeFailure(formatNavigationFailedError(targetRes.error()));
    }

    if (auto res = syncRevealView(*targetRes); !res)
    {
      recoverWorkspaceView();
      return makeFailure(formatNavigationFailedError(res.error()));
    }

    return revealLoadedTrack(trackId);
  }

  Result<std::string> LibraryController::revealPlayingTrack(TrackId const trackId, ListId const sourceListId)
  {
    if (trackId == kInvalidTrackId)
    {
      return makeFailure(
        Error::Code::InvalidInput, chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoCurrentTrack));
    }

    auto const previousActiveView = _workspace.snapshot().activeViewId;

    // Before publication the source can still admit a deleted track and commit a history step.
    if (auto const snapshot = _library.snapshot();
        snapshot.revision() > _library.changes().appliedRevision() && !snapshot.containsTrack(trackId))
    {
      if (previousActiveView == _activeViewId && containsTrackId(trackId) && refreshKeepingSelection())
      {
        publishSelection();
      }

      return makeFailure(
        Error::Code::NotFound, chromeText(_textCatalog, i18n::SharedMessageId::LibraryCurrentTrackNotInView));
    }

    auto const targetRes = _workspace.navigateToTrackSource(
      trackId, sourceListId, [this](ListId const listId) { return presentationForList(listId); });

    if (!targetRes)
    {
      // A rejected workspace command did not navigate or replace any rows.
      if (_workspace.snapshot().activeViewId != _activeViewId)
      {
        recoverWorkspaceView();
      }

      if (targetRes.error().code == Error::Code::NotFound && !isTrackInLibrary(trackId))
      {
        return makeFailure(targetRes.error().code,
                           chromeText(_textCatalog, i18n::SharedMessageId::LibraryCurrentTrackNotInView),
                           targetRes.error().location);
      }

      return makeFailure(formatNavigationFailedError(targetRes.error()));
    }

    if (auto const res = syncRevealView(*targetRes); !res)
    {
      recoverFailedReveal(previousActiveView, *targetRes);
      return makeFailure(formatNavigationFailedError(res.error()));
    }

    return revealLoadedTrack(trackId);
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

    return finishNavigation(_workspace.snapshot().activeViewId);
  }

  uimodel::TrackNavigationSubject LibraryController::focusedNavigationSubject() const
  {
    return uimodel::trackNavigationSubject(_library.snapshot(), focusedTrackId());
  }

  uimodel::TrackNavigationSubject LibraryController::navigationSubject(rt::NowPlayingInfo const& playing) const
  {
    return uimodel::trackNavigationSubject(_library.snapshot(), playing);
  }

  Result<> LibraryController::navigateToArtist(std::string_view const artist)
  {
    auto expression = uimodel::artistNavigationFilter(artist);

    if (expression.empty())
    {
      return makeFailure(Error::Code::FormatRejected, "Cannot build a valid artist filter");
    }

    return navigateFromActiveView({
      .target = rt::FilteredListTarget{.listId = rt::kAllTracksListId, .filterExpression = std::move(expression)},
    });
  }

  Result<> LibraryController::revealTrackGroup(TrackId const trackId, rt::BuiltinPreset const preset)
  {
    if (!isTrackInLibrary(trackId))
    {
      return makeFailure(Error::Code::NotFound, "Cannot reveal an unavailable track's group");
    }

    return navigateFromActiveView(
      {
        .target = rt::GlobalViewKind::AllTracks,
        .optPresentation =
          rt::NavigationPresentation{
            .mode = rt::NavigationPresentationMode::Override,
            .spec = rt::builtinTrackPresentationPreset(preset).spec,
          },
      },
      trackId);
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
      return makeFailure(Error::Code::NotFound, "List is no longer available");
    }

    if (auto const res = navigateToList(id); !res)
    {
      if (_workspace.snapshot().activeViewId != _activeViewId)
      {
        recoverWorkspaceView();
      }

      return makeFailure(res.error());
    }

    publishSelection();
    return true;
  }

  Result<> LibraryController::openPlaylist(rt::TrackSourceCache& sources,
                                           ListId const listId,
                                           std::span<TrackId const> const trackIds)
  {
    auto const sourceRes = sources.acquire(listId);
    auto const snapshot = _library.snapshot();

    if (snapshot.revision() != _library.changes().appliedRevision())
    {
      return makeFailure(
        Error::Code::ResourceBusy, chromeText(_textCatalog, i18n::SharedMessageId::LibraryBusyTryAgain));
    }

    auto const optList = snapshot.listNode(listId);

    if (!optList || !rt::writableTagForListExpression(optList->expression) || !sourceRes ||
        sources.sourceError(*sourceRes))
    {
      return makeFailure(
        Error::Code::NotFound, chromeText(_textCatalog, i18n::SharedMessageId::ListOrderListUnavailable));
    }

    auto const member = [&](TrackId const id) { return sourceRes->source().indexOf(id).has_value(); };

    if (std::ranges::none_of(trackIds, member))
    {
      return makeFailure(Error::Code::NotFound, chromeText(_textCatalog, i18n::SharedMessageId::NoMatchingTracks));
    }

    auto destination = PreparedView{};
    auto survivors = std::vector<TrackId>{};
    std::int32_t focus = 0;
    auto const prepare = [&](rt::ViewId const id) -> Result<>
    {
      auto viewRes = prepareView(id);

      if (!viewRes)
      {
        return makeFailure(viewRes.error());
      }

      destination = std::move(*viewRes);
      auto const& rows = destination.rows;

      if (rows.matchesProjection)
      {
        auto const visible = [&](TrackId const trackId) { return rows.projectionPtr->indexOf(trackId).has_value(); };
        survivors = trackIds | std::views::filter(visible) | std::ranges::to<std::vector>();
      }
      else
      {
        auto const visible = std::unordered_set<TrackId>{rows.trackIds.begin(), rows.trackIds.end()};
        std::ranges::copy_if(
          trackIds, std::back_inserter(survivors), [&](TrackId const trackId) { return visible.contains(trackId); });
      }

      if (survivors.empty())
      {
        return makeFailure(Error::Code::NotFound, chromeText(_textCatalog, i18n::SharedMessageId::NoMatchingTracks));
      }

      focus = static_cast<std::int32_t>(std::ranges::find(rows.trackIds, survivors.front()) - rows.trackIds.begin());

      // A new predicate can still match every selected track without being a Playlist.
      if (auto const current = _library.snapshot(); current.revision() != snapshot.revision())
      {
        if (auto const optCurrent = current.listNode(listId);
            !optCurrent || optCurrent->expression != optList->expression || optCurrent->parentId != optList->parentId ||
            !uimodel::isSelectionInListScope(current, listId, survivors))
        {
          return makeFailure(
            Error::Code::ResourceBusy, chromeText(_textCatalog, i18n::SharedMessageId::LibraryBusyTryAgain));
        }
      }

      return {};
    };

    if (auto const res = _workspace.navigateToList(listId, presentationForList(listId), prepare); !res)
    {
      return makeFailure(res.error());
    }

    installView(std::move(destination));
    clearMarkState();
    _selectedTrack = focus;
    _markedIds.reserve(survivors.size());
    _markedIds.insert(survivors.begin(), survivors.end());
    _navigation.clearSearch();
    _navigation.reveal(listId);
    revealActiveList();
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

  Result<std::string> LibraryController::revealLoadedTrack(TrackId const trackId)
  {
    endVisualSelection();
    auto const found = trySetSelectedTrackById(trackId);
    publishSelection();

    if (!found)
    {
      return makeFailure(
        Error::Code::NotFound, chromeText(_textCatalog, i18n::SharedMessageId::LibraryCurrentTrackNotInView));
    }

    return libraryRevealedTrack(
      _textCatalog, trackDisplayTitle(_textCatalog, _trackRows[static_cast<std::size_t>(_selectedTrack)]));
  }

  void LibraryController::refreshNavigationTree()
  {
    auto const snapshot = _library.snapshot();
    auto const selectedId = _chooserRows.entries().empty() ? _currentListId : _chooserRows.entries()[_selectedList].id;
    auto tree = uimodel::buildListTreeProjection(_textCatalog, snapshot.lists());
    normalizeListTreeNames(_textCatalog, tree);
    _chooserRows = ListChooserRows{makeListChooserEntries(_textCatalog, tree)};
    _selectedList = chooserRowIndex(_chooserRows, selectedId);
    _navigation.setTree(std::move(tree), _currentListId);
  }

  Error LibraryController::formatNavigationFailedError(Error const& error) const
  {
    return makeError(
      error.code,
      i18n::requiredFormat(_textCatalog, i18n::SharedMessageId::NavigationFailed, {{"detail", error.message}}),
      error.location);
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
      return makeFailure(projectionRes.error());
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

  void LibraryController::recoverFailedReveal(rt::ViewId const previousView, rt::ViewId const destination)
  {
    if (destination != previousView && _workspace.snapshot().activeViewId == destination && _workspace.canGoBack())
    {
      std::ignore = _workspace.goBack();
    }

    recoverWorkspaceView();
  }

  Result<> LibraryController::navigateToList(ListId const listId)
  {
    auto const navigationRes = _workspace.navigateToList(listId, presentationForList(listId), {});

    if (!navigationRes)
    {
      return makeFailure(navigationRes.error());
    }

    return attachView(*navigationRes);
  }

  Result<> LibraryController::navigateFromActiveView(rt::NavigationRequest const& request, TrackId const target)
  {
    auto const navigationRes = _workspace.navigate(request);

    if (!navigationRes)
    {
      return makeFailure(navigationRes.error());
    }

    return finishNavigation(*navigationRes, target);
  }

  Result<> LibraryController::finishNavigation(rt::ViewId const viewId, TrackId const target)
  {
    endVisualSelection();

    if (auto const attachedRes = attachView(viewId); !attachedRes)
    {
      return attachedRes;
    }

    auto const found = target == kInvalidTrackId || trySetSelectedTrackById(target);
    publishSelection();

    if (!found)
    {
      return makeFailure(Error::Code::NotFound, "Cannot locate the track in the grouped view");
    }

    return {};
  }
} // namespace ao::tui
