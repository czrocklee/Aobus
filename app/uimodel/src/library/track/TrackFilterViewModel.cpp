// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/uimodel/library/track/TrackFilter.h>
#include <ao/uimodel/library/track/TrackFilterView.h>

#include <functional>
#include <string>
#include <utility>

namespace ao::uimodel
{
  TrackFilterViewModel::TrackFilterViewModel(rt::ViewService& viewService,
                                             rt::WorkspaceService& workspaceService,
                                             i18n::MessageCatalog textCatalog,
                                             std::function<void(TrackFilterViewState const&)> onRender)
    : _viewService{viewService}
    , _workspaceService{workspaceService}
    , _textCatalog{std::move(textCatalog)}
    , _onRender{std::move(onRender)}
  {
    _projectionSub = _viewService.onProjectionChanged(
      [this](rt::TrackListProjectionChanged const& changed)
      {
        if (changed.viewId == _viewId)
        {
          syncCommittedFilter();
        }
      });
    _filterErrorSub = _viewService.onFilterErrorChanged(
      [this](rt::ViewService::FilterErrorChanged const& changed)
      {
        if (changed.viewId == _viewId)
        {
          syncCommittedFilter();
        }
      });
    _focusSub = _workspaceService.onChanged(
      [this](rt::WorkspaceChanged const& changed)
      {
        if (changed.snapshot.focusGeneration > _focusGeneration)
        {
          handleFocusedViewChanged(changed.snapshot);
        }
      });

    handleFocusedViewChanged(_workspaceService.snapshot());
  }

  void TrackFilterViewModel::editFilter(std::string const& rawText)
  {
    _entryText = rawText;
    _resolvedExpression = resolveTrackFilter(rawText).expression;
    _optFilterError.reset();
    _draftPending = true;
    refresh();
  }

  void TrackFilterViewModel::commitDraft()
  {
    if (_draftPending && _viewId != rt::kInvalidViewId && _workspaceService.focusGeneration() == _focusGeneration)
    {
      submitResolvedFilter();
    }
  }

  void TrackFilterViewModel::updateFilter(std::string const& rawText)
  {
    if (_workspaceService.focusGeneration() != _focusGeneration)
    {
      return;
    }

    _entryText = rawText;

    if (_viewId == rt::kInvalidViewId)
    {
      _draftPending = false;
      refresh();
      return;
    }

    _draftPending = true;
    _resolvedExpression = resolveTrackFilter(rawText).expression;
    submitResolvedFilter();
  }

  void TrackFilterViewModel::submitResolvedFilter()
  {
    auto const res = _viewService.setFilter(_viewId, _resolvedExpression);

    if (!res)
    {
      _optFilterError = res.error();
    }
    else
    {
      _draftPending = false;
      _optFilterError = _viewService.trackListState(_viewId).optFilterError;
    }

    refresh();
  }

  void TrackFilterViewModel::handleFocusedViewChanged(rt::WorkspaceSnapshot const& snapshot)
  {
    auto const viewId = snapshot.activeViewId;
    _focusGeneration = snapshot.focusGeneration;
    _draftPending = false;

    if (viewId != rt::kInvalidViewId)
    {
      // The workspace observer can name a view that has already been destroyed.
      if (auto const foundRes = _viewService.findTrackListState(viewId); foundRes)
      {
        _viewId = viewId;
        _entryText = foundRes->filterExpression;
        _resolvedExpression = foundRes->filterExpression;
        _optFilterError = foundRes->optFilterError;
        refresh();
        return;
      }
    }

    _viewId = rt::kInvalidViewId;
    _entryText.clear();
    _resolvedExpression.clear();
    _optFilterError.reset();
    refresh();
  }

  void TrackFilterViewModel::syncCommittedFilter()
  {
    if (_draftPending)
    {
      return;
    }

    // Queued notices can be superseded or repeat a synchronous local render.
    auto const stateRes = _viewService.findTrackListState(_viewId);

    if (!stateRes)
    {
      return;
    }

    auto const errorChanged = _optFilterError.has_value() != stateRes->optFilterError.has_value() ||
                              (_optFilterError && stateRes->optFilterError &&
                               (_optFilterError->code != stateRes->optFilterError->code ||
                                _optFilterError->message != stateRes->optFilterError->message));

    if (_resolvedExpression == stateRes->filterExpression && !errorChanged)
    {
      return;
    }

    if (_resolvedExpression != stateRes->filterExpression)
    {
      _entryText = stateRes->filterExpression;
      _resolvedExpression = stateRes->filterExpression;
    }

    _optFilterError = stateRes->optFilterError;
    refresh();
  }

  void TrackFilterViewModel::refresh()
  {
    auto view = TrackFilterViewState{};
    view.enabled = _viewId != rt::kInvalidViewId;

    if (view.enabled)
    {
      view.entryText = _entryText;
      view.resolvedExpression = _resolvedExpression;

      if (_optFilterError)
      {
        view.hasError = true;
        view.tooltip = i18n::requiredFormat(
          _textCatalog, i18n::SharedMessageId::TrackFilterError, {{"diagnostic", _optFilterError->message}});
      }

      view.canCreateSmartList = !_draftPending && !view.resolvedExpression.empty() && !view.hasError;
    }

    if (_onRender)
    {
      _onRender(view);
    }
  }
} // namespace ao::uimodel
