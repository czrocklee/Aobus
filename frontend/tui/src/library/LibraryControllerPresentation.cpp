// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/common/SelectionNavigation.h"
#include "tui/library/LibraryController.h"
#include "tui/shell/ShellText.h"
#include "tui/track/TrackPresentationNavigation.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/Log.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/uimodel/library/presentation/ListPresentations.h>
#include <ao/uimodel/library/presentation/TrackColumnLayouts.h>
#include <ao/uimodel/library/presentation/TrackPresentationPickerViewModel.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui
{
  rt::TrackPresentationSpec const& LibraryController::activePresentation() const
  {
    if (auto const* presentation = _views.findTrackListPresentation(_activeViewId); presentation != nullptr)
    {
      return *presentation;
    }

    return rt::builtinTrackPresentationPreset(rt::BuiltinPreset::Library).spec;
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

  PresentationSelectionResult LibraryController::setPresentation(rt::TrackPresetId const id)
  {
    return applyPresentation(id);
  }

  PresentationSelectionResult LibraryController::setPresentationKey(std::string_view const key)
  {
    if (key == "auto")
    {
      return applyPresentation(std::nullopt);
    }

    if (auto const optId = rt::parseTrackPresetId(key); optId)
    {
      return setPresentation(*optId);
    }

    return std::unexpected{PresentationSelectionError{.message = libraryUnknownView(_textCatalog, key)}};
  }

  PresentationSelectionResult LibraryController::selectSelectedPresentation()
  {
    if (_presentationEntries.empty())
    {
      return std::unexpected{PresentationSelectionError{
        .message = chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoViewsAvailable),
      }};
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
    using i18n::SharedMessageId;

    auto const viewId = _activeViewId;
    auto const* presentation = _views.findTrackListPresentation(viewId);

    if (presentation == nullptr)
    {
      return makeFailure(
        Error::Code::InvalidState, chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoActiveTrackView));
    }

    if (_workspace.snapshot().activeViewId != viewId)
    {
      return makeFailure(
        Error::Code::InvalidState, chromeText(_textCatalog, i18n::SharedMessageId::LibraryPresentationViewChanged));
    }

    auto const optColumn = rt::trackFieldFromId(columnId);

    if (!optColumn || !std::ranges::contains(sortableTrackColumns(), *optColumn))
    {
      return makeFailure(
        Error::Code::InvalidInput,
        i18n::requiredFormat(_textCatalog, SharedMessageId::TrackSortColumnUnavailable, {{"column", columnId}}));
    }

    auto const previousTrackId = focusedTrackId();

    if (auto const res = _views.setColumnSort(viewId, presentation->nextColumnSort(*optColumn)); !res)
    {
      return makeFailure(
        res.error().code,
        i18n::requiredFormat(_textCatalog, SharedMessageId::TrackSortFailed, {{"detail", res.error().message}}),
        res.error().location);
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

  PresentationSelectionResult LibraryController::applyPresentation(std::optional<rt::TrackPresetId> const optId)
  {
    if (_activeViewId == rt::kInvalidViewId)
    {
      return std::unexpected{PresentationSelectionError{
        .message = chromeText(_textCatalog, i18n::SharedMessageId::LibraryNoActiveTrackView),
      }};
    }

    if (_workspace.snapshot().activeViewId != _activeViewId)
    {
      return std::unexpected{PresentationSelectionError{
        .message = chromeText(_textCatalog, i18n::SharedMessageId::LibraryPresentationViewChanged),
        .severity = rt::NotificationSeverity::Warning,
      }};
    }

    auto const id = optId ? *optId : _listPresentations.recommendationForList(_currentListId, _library).presetId;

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
        .message = chromeText(_textCatalog, i18n::SharedMessageId::LibraryPresentationApplyFailed),
        .severity = rt::NotificationSeverity::Warning,
      }};
    }

    auto const state = _views.trackListState(_activeViewId);
    installRows(state, materializeUpdatedView(state));
    syncSelectedPresentation();

    if (optId)
    {
      _listPresentations.setPresentationIdForList(_currentListId, id);
    }
    else
    {
      _listPresentations.clearPresentationForList(_currentListId);
    }

    restoreSelection(previousTrackId);
    publishSelection();
    return libraryView(
      _textCatalog,
      optId ? rt::trackPresetKey(id) : chromeText(_textCatalog, i18n::SharedMessageId::TrackPresentationAuto));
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

  rt::TrackPresentationSpec LibraryController::presentationForList(ListId const listId) const
  {
    return _listPresentations.presentationForList(listId, _library);
  }
} // namespace ao::tui
