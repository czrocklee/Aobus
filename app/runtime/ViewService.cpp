// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/ViewService.h>

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/ChunkRunner.h>
#include <ao/async/Executor.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/ListStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/rt/PlaybackLaunchSpec.h>
#include <ao/rt/ScopedTimer.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewState.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/projection/TrackDetailProjection.h>
#include <ao/rt/projection/TrackListProjection.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/utility/StrongTypeFormatter.h>

#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ao::rt
{
  namespace
  {
    struct ViewEntry final
    {
      TrackListViewState state;
      std::uint64_t selectionGeneration = 0;
      TrackSourceLease baseSourceLease;
      TrackSourceLease activeSourceLease;
      std::shared_ptr<TrackListProjection> projectionPtr;
    };

    struct PreparedViewResources final
    {
      TrackSourceLease activeSourceLease;
      std::optional<Error> optFilterError;
      std::shared_ptr<TrackListProjection> projectionPtr;
    };

    Result<PreparedViewResources> prepareViewResources(
      ViewId const viewId,
      ListId const baseListId,
      TrackSourceLease const& baseSourceLease,
      std::string const& filterExpression,
      TrackPresentationSpec const& presentation,
      library::MusicLibrary const& library,
      TrackSourceCache& sources,
      TextOrderingPolicy const* textOrderingPolicy,
      std::shared_ptr<TextOrderingPolicy const> const& updatedPolicyPtr,
      async::ChunkRunner projectionChunks)
    {
      auto activeSourceLease = baseSourceLease;
      auto optFilterError = sources.sourceError(baseSourceLease);

      if (!filterExpression.empty())
      {
        auto sourceRes = sources.acquire(SourceSpec{.baseListId = baseListId, .filterExpression = filterExpression});

        if (!sourceRes)
        {
          return std::unexpected{sourceRes.error()};
        }

        activeSourceLease = std::move(*sourceRes);

        if (auto optQuickFilterError = sources.sourceError(activeSourceLease); optQuickFilterError)
        {
          optFilterError = std::move(optQuickFilterError);
        }
      }

      // Construct with the presentation already applied so the initial order
      // index is built once; setTextOrderingPolicy preserves ownership of an
      // updated policy without rebuilding because textOrderingPolicy already
      // points to it.
      auto projectionPtr = std::make_shared<TrackListProjection>(
        viewId, activeSourceLease, library, presentation, textOrderingPolicy, projectionChunks);

      if (updatedPolicyPtr)
      {
        projectionPtr->setTextOrderingPolicy(updatedPolicyPtr);
      }

      return PreparedViewResources{
        .activeSourceLease = std::move(activeSourceLease),
        .optFilterError = std::move(optFilterError),
        .projectionPtr = std::move(projectionPtr),
      };
    }

    std::unexpected<Error> missingViewError(ViewId const viewId)
    {
      return makeError(Error::Code::NotFound, std::format("View {} does not exist", viewId));
    }

    Result<> validateColumnSort(TrackPresentationSpec const& presentation)
    {
      if (presentation.optColumnSort && !trackSortFieldForColumn(presentation.optColumnSort->column))
      {
        return makeError(Error::Code::InvalidInput, "The track column does not support sorting");
      }

      return {};
    }

    bool isSameRecoverableError(std::optional<Error> const& first, std::optional<Error> const& second)
    {
      if (first.has_value() != second.has_value())
      {
        return false;
      }

      return !first || (first->code == second->code && first->message == second->message);
    }
  } // namespace

  struct ViewService::Impl final
  {
    std::uint64_t nextViewId = 1;
    std::unordered_map<ViewId, ViewEntry> views;

    async::Executor& executor;
    library::MusicLibrary const& library;
    TrackSourceCache& sources;
    TextOrderingPolicy const* textOrderingPolicy = nullptr;
    std::shared_ptr<TextOrderingPolicy const> updatedTextOrderingPolicyPtr;
    async::ChunkRunner projectionChunks{};

    Impl(async::Executor& exec,
         library::MusicLibrary const& lib,
         TrackSourceCache& sourceCache,
         LibraryChanges const& changes,
         TextOrderingPolicy const* orderingPolicy,
         async::ChunkRunner projectionChunksArg)
      : executor{exec}
      , library{lib}
      , sources{sourceCache}
      , textOrderingPolicy{orderingPolicy}
      , projectionChunks{projectionChunksArg}
    {
      libraryChangesSubscription = changes.onChanged([this](LibraryChangeSet const&) { refreshFilterErrors(); });
    }

    void ensureOnExecutor(std::source_location location = std::source_location::current()) const
    {
      AO_EXPECTS_AT(location, executor.isCurrent(), "ViewService invoked off the executor thread");
    }

    void refreshFilterErrors()
    {
      ensureOnExecutor();
      auto changedErrors = std::vector<ViewService::FilterErrorChanged>{};

      for (auto& [viewId, entry] : views)
      {
        auto optFilterError = sources.sourceError(entry.activeSourceLease);

        if (isSameRecoverableError(entry.state.optFilterError, optFilterError))
        {
          continue;
        }

        entry.state.optFilterError = optFilterError;
        changedErrors.push_back(
          ViewService::FilterErrorChanged{.viewId = viewId, .optFilterError = std::move(optFilterError)});
      }

      for (auto const& changed : changedErrors)
      {
        filterErrorChangedSignal.emit(changed);
      }
    }

    async::Signal<TrackListProjectionChanged const&> projectionChangedSignal;
    async::Signal<ViewService::PresentationChanged const&> presentationChangedSignal;
    async::Signal<std::uint64_t, ViewService::SelectionChanged const&> selectionChangedSignal;
    async::Signal<ViewService::ViewDestroyed const&> viewDestroyedSignal;
    async::Signal<ViewService::FilterErrorChanged const&> filterErrorChangedSignal;
    async::Subscription libraryChangesSubscription;
  };

  ViewService::ViewService(async::Executor& executor,
                           library::MusicLibrary const& library,
                           TrackSourceCache& sources,
                           LibraryChanges const& changes,
                           TextOrderingPolicy const* textOrderingPolicy,
                           async::ChunkRunner projectionChunks)
    : _implPtr{std::make_unique<Impl>(executor, library, sources, changes, textOrderingPolicy, projectionChunks)}
  {
  }

  ViewService::~ViewService() = default;

  async::Subscription ViewService::onProjectionChanged(
    compat::MoveOnlyFunction<void(TrackListProjectionChanged const&)> handler)
  {
    _implPtr->ensureOnExecutor();
    return _implPtr->projectionChangedSignal.connect(std::move(handler));
  }

  async::Subscription ViewService::onPresentationChanged(
    compat::MoveOnlyFunction<void(PresentationChanged const&)> handler)
  {
    _implPtr->ensureOnExecutor();
    return _implPtr->presentationChangedSignal.connect(std::move(handler));
  }

  async::Subscription ViewService::onSelectionChanged(compat::MoveOnlyFunction<void(SelectionChanged const&)> handler)
  {
    _implPtr->ensureOnExecutor();
    return _implPtr->selectionChangedSignal.connect(
      [this, handler = std::move(handler)](std::uint64_t generation, SelectionChanged const& changed) mutable
      {
        // An earlier observer can replace this view's selection or close the view.
        if (auto const it = _implPtr->views.find(changed.viewId);
            handler && it != _implPtr->views.end() && it->second.selectionGeneration == generation)
        {
          handler(changed);
        }
      });
  }

  async::Subscription ViewService::onViewDestroyed(compat::MoveOnlyFunction<void(ViewDestroyed const&)> handler)
  {
    _implPtr->ensureOnExecutor();
    return _implPtr->viewDestroyedSignal.connect(std::move(handler));
  }

  async::Subscription ViewService::onFilterErrorChanged(
    compat::MoveOnlyFunction<void(FilterErrorChanged const&)> handler)
  {
    _implPtr->ensureOnExecutor();
    return _implPtr->filterErrorChangedSignal.connect(std::move(handler));
  }

  Result<ViewId> ViewService::createView(TrackListViewConfig const& initial)
  {
    _implPtr->ensureOnExecutor();
    auto baseSourceRes = _implPtr->sources.acquire(initial.listId);

    if (!baseSourceRes)
    {
      return std::unexpected{baseSourceRes.error()};
    }

    auto const id = ViewId{_implPtr->nextViewId};
    auto const presentation = initial.optPresentation ? normalizeTrackPresentationSpec(*initial.optPresentation)
                                                      : defaultTrackPresentationSpec();

    if (auto res = validateColumnSort(presentation); !res)
    {
      return std::unexpected{res.error()};
    }

    auto resourcesRes = prepareViewResources(id,
                                             initial.listId,
                                             *baseSourceRes,
                                             initial.filterExpression,
                                             presentation,
                                             _implPtr->library,
                                             _implPtr->sources,
                                             _implPtr->textOrderingPolicy,
                                             _implPtr->updatedTextOrderingPolicyPtr,
                                             _implPtr->projectionChunks);

    if (!resourcesRes)
    {
      return std::unexpected{resourcesRes.error()};
    }

    auto state = TrackListViewState{
      .id = id,
      .listId = initial.listId,
      .filterExpression = initial.filterExpression,
      .presentation = presentation,
    };
    auto resources = std::move(*resourcesRes);
    auto entry = ViewEntry{
      .state = std::move(state),
      .baseSourceLease = std::move(*baseSourceRes),
      .activeSourceLease = std::move(resources.activeSourceLease),
      .projectionPtr = std::move(resources.projectionPtr),
    };
    entry.state.optFilterError = std::move(resources.optFilterError);
    _implPtr->views.emplace(id, std::move(entry));
    ++_implPtr->nextViewId;
    return id;
  }

  void ViewService::destroyView(ViewId viewId)
  {
    _implPtr->ensureOnExecutor();
    auto const it = _implPtr->views.find(viewId);
    AO_INVARIANT(it != _implPtr->views.end());
    _implPtr->views.erase(it);
    _implPtr->viewDestroyedSignal.emit(ViewDestroyed{.viewId = viewId});
  }

  Result<> ViewService::setFilter(ViewId const viewId, std::string filterExpression)
  {
    _implPtr->ensureOnExecutor();
    auto const timer = rt::ScopedTimer{"ViewService::setFilter"};
    auto const it = _implPtr->views.find(viewId);

    if (it == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    auto& entry = it->second;

    if (entry.state.filterExpression == filterExpression)
    {
      return {};
    }

    auto resourcesRes = prepareViewResources(viewId,
                                             entry.state.listId,
                                             entry.baseSourceLease,
                                             filterExpression,
                                             entry.state.presentation,
                                             _implPtr->library,
                                             _implPtr->sources,
                                             _implPtr->textOrderingPolicy,
                                             _implPtr->updatedTextOrderingPolicyPtr,
                                             _implPtr->projectionChunks);

    if (!resourcesRes)
    {
      return std::unexpected{resourcesRes.error()};
    }

    entry.projectionPtr = std::move(resourcesRes->projectionPtr);
    entry.activeSourceLease = std::move(resourcesRes->activeSourceLease);
    entry.state.optFilterError = std::move(resourcesRes->optFilterError);
    entry.state.filterExpression = std::move(filterExpression);

    try
    {
      _implPtr->projectionChangedSignal.post(
        _implPtr->executor, TrackListProjectionChanged{.viewId = viewId, .projectionPtr = entry.projectionPtr});
    }
    catch (...)
    {
      AO_FATAL_EXCEPTION(
        std::current_exception(), std::format("view projection observation admission for view {}", viewId));
    }

    return {};
  }

  Result<> ViewService::setColumnSort(ViewId const viewId, TrackColumnSort const sort)
  {
    auto const* current = findTrackListPresentation(viewId);

    if (current == nullptr)
    {
      return missingViewError(viewId);
    }

    auto presentation = *current;
    presentation.optColumnSort = sort;
    return setPresentation(viewId, presentation);
  }

  Result<> ViewService::setPresentation(ViewId viewId, TrackPresentationSpec const& presentation)
  {
    _implPtr->ensureOnExecutor();
    auto const it = _implPtr->views.find(viewId);

    if (it == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    if (auto res = validateColumnSort(presentation); !res)
    {
      return res;
    }

    auto spec = normalizeTrackPresentationSpec(presentation);
    auto& entry = it->second;

    if (entry.state.presentation == spec)
    {
      return {};
    }

    entry.state.presentation = spec;
    entry.projectionPtr->setPresentation(spec);

    try
    {
      _implPtr->presentationChangedSignal.post(
        _implPtr->executor, ViewService::PresentationChanged{.viewId = viewId, .presentation = std::move(spec)});
    }
    catch (...)
    {
      AO_FATAL_EXCEPTION(
        std::current_exception(), std::format("view presentation observation admission for view {}", viewId));
    }

    return {};
  }

  Result<> ViewService::setSelection(ViewId viewId, std::vector<TrackId> selection)
  {
    _implPtr->ensureOnExecutor();
    auto const it = _implPtr->views.find(viewId);

    if (it == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    auto const changed = SelectionChanged{.viewId = viewId, .selection = selection};
    it->second.state.selection = std::move(selection);
    _implPtr->selectionChangedSignal.emit(++it->second.selectionGeneration, changed);
    return {};
  }

  TrackId ViewService::firstVisibleSelectedTrack(ViewId const viewId) const
  {
    _implPtr->ensureOnExecutor();

    if (auto const it = _implPtr->views.find(viewId);
        it != _implPtr->views.end() && it->second.projectionPtr->size() > 0)
    {
      for (auto const id : it->second.state.selection)
      {
        if (it->second.projectionPtr->indexOf(id))
        {
          return id;
        }
      }
    }

    return kInvalidTrackId;
  }

  Result<PlaybackLaunchSpec> ViewService::capturePlaybackLaunchSpec(ViewId const viewId) const
  {
    _implPtr->ensureOnExecutor();
    auto const it = _implPtr->views.find(viewId);

    if (it == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    auto const& state = it->second.state;
    return PlaybackLaunchSpec{
      .sourceListId = state.listId,
      .quickFilterExpression = state.filterExpression,
      .order = TrackOrderSpec{.sortBy = state.presentation.effectiveSortBy()},
    };
  }

  TrackListViewState ViewService::trackListState(ViewId viewId) const
  {
    _implPtr->ensureOnExecutor();
    return _implPtr->views.at(viewId).state;
  }

  Result<TrackListViewState> ViewService::findTrackListState(ViewId const viewId) const
  {
    _implPtr->ensureOnExecutor();
    auto const iter = _implPtr->views.find(viewId);

    if (iter == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    return iter->second.state;
  }

  TrackPresentationSpec const* ViewService::findTrackListPresentation(ViewId const viewId) const noexcept
  {
    _implPtr->ensureOnExecutor();
    auto const iter = _implPtr->views.find(viewId);
    return iter == _implPtr->views.end() ? nullptr : &iter->second.state.presentation;
  }

  std::span<TrackId const> ViewService::selectedTrackIds(ViewId const viewId) const noexcept
  {
    _implPtr->ensureOnExecutor();
    auto const it = _implPtr->views.find(viewId);
    return it == _implPtr->views.end() ? std::span<TrackId const>{}
                                       : std::span<TrackId const>{it->second.state.selection};
  }

  std::chrono::milliseconds ViewService::selectionDuration(ViewId viewId) const
  {
    auto const selection = selectedTrackIds(viewId);

    if (selection.empty())
    {
      return std::chrono::milliseconds{0};
    }

    auto const transaction = _implPtr->library.readTransaction();
    auto const reader = _implPtr->library.tracks().reader(transaction);
    auto totalDuration = std::chrono::milliseconds{0};

    for (auto const trackId : selection)
    {
      if (auto const optView = reader.get(trackId, library::TrackStore::Reader::LoadMode::Cold);
          optView && optView->isColdValid())
      {
        totalDuration += optView->property().duration();
      }
    }

    return totalDuration;
  }

  Result<std::shared_ptr<TrackListProjection const>> ViewService::findTrackListProjection(ViewId const viewId) const
  {
    _implPtr->ensureOnExecutor();
    auto const iter = _implPtr->views.find(viewId);

    if (iter == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    return iter->second.projectionPtr;
  }

  std::unique_ptr<TrackListProjection> ViewService::createTransientTrackListProjection(
    TrackSourceLease sourceLease,
    TrackOrderSpec const& order) const
  {
    _implPtr->ensureOnExecutor();
    auto projectionPtr = std::make_unique<TrackListProjection>(kInvalidViewId,
                                                               std::move(sourceLease),
                                                               _implPtr->library,
                                                               TrackPresentationSpec{.sortBy = order.sortBy},
                                                               _implPtr->textOrderingPolicy,
                                                               _implPtr->projectionChunks);

    if (_implPtr->updatedTextOrderingPolicyPtr)
    {
      projectionPtr->setTextOrderingPolicy(_implPtr->updatedTextOrderingPolicyPtr);
    }

    return projectionPtr;
  }

  Result<bool> ViewService::listContainsTrack(ListId const listId, TrackId const trackId) const
  {
    _implPtr->ensureOnExecutor();
    auto sourceRes = _implPtr->sources.acquire(listId);

    if (!sourceRes)
    {
      return std::unexpected{sourceRes.error()};
    }

    if (auto const optError = _implPtr->sources.sourceError(*sourceRes); optError)
    {
      return std::unexpected{*optError};
    }

    return (*sourceRes)->indexOf(trackId).has_value();
  }

  Result<TrackSourceState> ViewService::listSourceState(ViewId const viewId) const
  {
    _implPtr->ensureOnExecutor();
    auto const iter = _implPtr->views.find(viewId);

    if (iter == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    return iter->second.baseSourceLease->state();
  }

  Result<std::vector<TrackId>> ViewService::listSourceTrackIds(ViewId const viewId) const
  {
    _implPtr->ensureOnExecutor();
    auto const iter = _implPtr->views.find(viewId);

    if (iter == _implPtr->views.end())
    {
      return missingViewError(viewId);
    }

    auto trackIdsRes = _implPtr->sources.orderableTrackIds(iter->second.baseSourceLease);

    if (!trackIdsRes)
    {
      return makeError(trackIdsRes.error().code, std::format("View {}: {}", viewId, trackIdsRes.error().message));
    }

    return trackIdsRes;
  }

  std::unique_ptr<TrackDetailProjection> ViewService::detailProjection(DetailTarget const& target,
                                                                       WorkspaceService& workspace,
                                                                       LibraryChanges const& changes)
  {
    _implPtr->ensureOnExecutor();
    return std::make_unique<TrackDetailProjection>(target, *this, _implPtr->library, workspace, changes);
  }

  void ViewService::setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const> policyPtr)
  {
    _implPtr->ensureOnExecutor();
    _implPtr->updatedTextOrderingPolicyPtr = std::move(policyPtr);
    _implPtr->textOrderingPolicy = _implPtr->updatedTextOrderingPolicyPtr.get();
    auto projections = std::vector<std::shared_ptr<TrackListProjection>>{};

    for (auto const& [id, entry] : _implPtr->views)
    {
      projections.push_back(entry.projectionPtr);
    }

    for (auto const& projectionPtr : projections)
    {
      projectionPtr->setTextOrderingPolicy(_implPtr->updatedTextOrderingPolicyPtr);
    }
  }
} // namespace ao::rt
