// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/library/LibraryController.h"
#include "tui/shell/ShellInputDraft.h"
#include "tui/shell/ShellText.h"
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <memory>
#include <string_view>
#include <utility>

namespace ao::tui
{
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

  Result<std::string_view> LibraryController::filterForNewList() const
  {
    if (!_filterDraftPending && isFilterTargetCurrent(_loadedProjectionPtr))
    {
      if (!_filterError.empty())
      {
        return makeFailure(Error::Code::InvalidState, _filterError);
      }

      if (!_committedFilter.empty())
      {
        return _committedFilter;
      }
    }

    return makeFailure(Error::Code::InvalidState, chromeText(_textCatalog, i18n::TuiMessageId::ListFilterRequired));
  }

  Result<ShellInputDraft> LibraryController::beginFilterEdit()
  {
    auto const workspace = _workspace.snapshot();
    auto const projectionRes = _views.findTrackListProjection(_activeViewId);

    if (!projectionRes || workspace.activeViewId != _activeViewId)
    {
      auto const message = workspace.activeViewId == rt::kInvalidViewId
                             ? i18n::SharedMessageId::LibraryNoActiveTrackView
                             : i18n::SharedMessageId::EditorOpenUnavailable;
      return makeFailure(Error::Code::InvalidState, chromeText(_textCatalog, message));
    }

    if (_loadedProjectionPtr.lock() != *projectionRes)
    {
      if (auto const res = attachView(_activeViewId); !res)
      {
        return makeFailure(res.error());
      }

      publishSelection();

      // Selection observers can synchronously replace the filter or close the view.
      if (auto const currentProjectionRes = _views.findTrackListProjection(_activeViewId);
          workspace.focusGeneration != focusGeneration() || !currentProjectionRes ||
          *currentProjectionRes != *projectionRes)
      {
        return makeFailure(
          Error::Code::InvalidState, chromeText(_textCatalog, i18n::SharedMessageId::EditorOpenUnavailable));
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

  Result<> LibraryController::applyFilter()
  {
    if (_activeViewId == rt::kInvalidViewId)
    {
      return makeFailure(
        Error::Code::InvalidState, chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoActiveTrackView));
    }

    auto const previousProjectionRes = _views.findTrackListProjection(_activeViewId);
    auto const previousTrackId = focusedTrackId();
    auto resolved = uimodel::resolveTrackFilter(_filterDraft.text, _filterDraft.syntax);
    auto const filterRes = _views.setFilter(_activeViewId, std::move(resolved.expression));

    if (!filterRes)
    {
      _filterError = i18n::requiredFormat(
        _textCatalog, i18n::SharedMessageId::TrackFilterError, {{"diagnostic", filterRes.error().message}});
      return makeFailure(filterRes.error());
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

  void LibraryController::syncFilter(rt::TrackListViewState const& state, rt::TrackListProjection const& projection)
  {
    if (_filterDraftPending)
    {
      return;
    }

    _committedFilter = state.filterExpression;
    _filterError.clear();

    if (state.optFilterError)
    {
      _filterError = i18n::requiredFormat(
        _textCatalog, i18n::SharedMessageId::TrackFilterError, {{"diagnostic", state.optFilterError->message}});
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
} // namespace ao::tui
