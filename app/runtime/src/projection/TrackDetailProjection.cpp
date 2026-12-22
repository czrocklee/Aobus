// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2025 Aobus Contributors
#include <ao/rt/projection/TrackDetailProjection.h>

#include "runtime/TrackFieldReaderInternal.h"
#include <ao/CoreIds.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/FileManifestStore.h>
#include <ao/library/MusicLibrary.h>
#include <ao/library/TrackLayout.h>
#include <ao/library/TrackStore.h>
#include <ao/library/TrackView.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackFieldValue.h>
#include <ao/rt/ViewIds.h>
#include <ao/rt/ViewService.h>
#include <ao/rt/WorkspaceService.h>
#include <ao/rt/WorkspaceSnapshot.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/projection/TrackDetailSnapshot.h>
#include <ao/utility/VariantVisitor.h>

#include <boost/unordered/unordered_flat_set.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace ao::rt
{
  namespace
  {
    SelectionKind selectionKindFromCount(std::size_t count)
    {
      if (count == 0)
      {
        return SelectionKind::None;
      }

      if (count == 1)
      {
        return SelectionKind::Single;
      }

      return SelectionKind::Multiple;
    }

    bool hasCommonTrack(std::span<TrackId const> smaller, std::span<TrackId const> larger)
    {
      if (smaller.size() > larger.size())
      {
        std::swap(smaller, larger);
      }

      // The usual single-track edit needs no index. Bound the linear scans on
      // small sets and index the smaller side of a batch/selection intersection.
      constexpr std::size_t kLinearScanLimit = 8;

      if (smaller.size() <= kLinearScanLimit)
      {
        return std::ranges::any_of(smaller, [larger](TrackId id) { return std::ranges::contains(larger, id); });
      }

      auto const ids = boost::unordered_flat_set<TrackId, std::hash<TrackId>>{smaller.begin(), smaller.end()};
      return std::ranges::any_of(larger, [&ids](TrackId id) { return ids.contains(id); });
    }

    template<typename T>
    void addAggregateValue(AggregateValue<T>& aggregate, T value)
    {
      if (aggregate.mixed)
      {
        return;
      }

      if (!aggregate.optValue)
      {
        aggregate.optValue = std::move(value);
        return;
      }

      if (*aggregate.optValue != value)
      {
        aggregate.optValue.reset();
        aggregate.mixed = true;
      }
    }

    std::vector<library::Credit> resolveCreditSection(std::span<library::TrackCreditEntry const> entries,
                                                      library::CreditKind const kind,
                                                      library::DictionaryStore const& dictionary)
    {
      auto credits = std::vector<library::Credit>{};
      credits.reserve(entries.size());

      for (auto const& entry : entries)
      {
        credits.push_back(library::Credit{
          .name = std::string{dictionary.getOrDefault(entry.nameId)},
          .kind = kind,
          .role = std::string{dictionary.getOrDefault(entry.roleId)},
        });
      }

      return credits;
    }

    struct CreditAggregationState final
    {
      bool engaged = false;
      bool mixed = false;
      std::vector<library::TrackCreditEntry> common{};
    };

    // Compare full ordered physical sections before resolving owning text.
    // A difference in roles, duplicates or nonfirst entries is also mixed.
    void aggregateCreditSection(std::span<library::TrackCreditEntry const> entries, CreditAggregationState& state)
    {
      if (state.mixed)
      {
        return;
      }

      if (!state.engaged)
      {
        state.engaged = true;
        state.common.assign(entries.begin(), entries.end());
        return;
      }

      auto const sameEntries = entries.size() == state.common.size() &&
                               std::ranges::equal(entries,
                                                  state.common,
                                                  [](auto const& lhs, auto const& rhs)
                                                  { return lhs.nameId == rhs.nameId && lhs.roleId == rhs.roleId; });

      if (!sameEntries)
      {
        state.mixed = true;
        state.common.clear();
      }
    }

    struct CustomAggregationState final
    {
      std::size_t presentCount = 0;
      std::optional<std::string> optFirstValue{};
      bool mixed = false;
    };

    void aggregateFields(library::TrackView const& view,
                         library::DictionaryStore const& dictionary,
                         library::FileManifestStore::Reader const* manifestReader,
                         std::array<AggregateValue<TrackFieldRawValue>, kTrackFieldCount>& fieldAggregates)
    {
      for (auto const& def : trackFieldDefinitions())
      {
        if (def.synthetic || def.category == TrackFieldCategory::Tag)
        {
          continue;
        }

        auto& aggregate = trackFieldArrayAt(fieldAggregates, def.field);

        if (aggregate.mixed)
        {
          continue;
        }

        addAggregateValue(aggregate, readTrackFieldRawValue(def.field, view, dictionary, manifestReader));
      }
    }

    void aggregateCustom(library::TrackView const& view,
                         library::DictionaryStore const& dictionary,
                         std::map<std::string, CustomAggregationState>& customAggregates)
    {
      for (auto const& [dictionaryId, value] : view.customMetadata())
      {
        auto const key = std::string{dictionary.getOrDefault(dictionaryId)};

        if (key.empty())
        {
          continue;
        }

        auto& state = customAggregates[key];
        state.presentCount++;

        if (!state.optFirstValue)
        {
          state.optFirstValue = std::string{value};
        }
        else if (value != *state.optFirstValue)
        {
          state.mixed = true;
        }
      }
    }

    void populateSingleSnapshot(TrackDetailSnapshot& snapshot,
                                library::TrackView const& view,
                                library::DictionaryStore const& dictionary,
                                library::FileManifestStore::Reader const* manifestReader)
    {
      for (auto const& definition : trackFieldDefinitions())
      {
        if (definition.synthetic || definition.category == TrackFieldCategory::Tag)
        {
          continue;
        }

        trackFieldArrayAt(snapshot.fields, definition.field).optValue =
          readTrackFieldRawValue(definition.field, view, dictionary, manifestReader);
      }

      for (std::size_t kindIndex = 0; kindIndex < library::kCreditKindCount; ++kindIndex)
      {
        auto const kind = static_cast<library::CreditKind>(kindIndex);
        snapshot.credits[kindIndex].optValue = resolveCreditSection(view.performance().credits(kind), kind, dictionary);
      }

      for (auto const& [dictionaryId, value] : view.customMetadata())
      {
        auto const key = std::string{dictionary.getOrDefault(dictionaryId)};

        if (!key.empty())
        {
          snapshot.customMetadata.push_back(CustomMetadataItem{
            .key = key,
            .value = {.optValue = std::string{value}},
            .presentOnAll = true,
            .presentOnAny = true,
          });
        }
      }

      std::ranges::sort(snapshot.customMetadata, {}, &CustomMetadataItem::key);

      if (auto const optPrimary = view.coverArt().primary(); optPrimary)
      {
        snapshot.singleCoverArtId = optPrimary->resourceId;
      }

      snapshot.optSegment = view.property().segment();
      snapshot.commonTagIds.assign(view.tags().begin(), view.tags().end());
    }
  } // namespace

  struct TrackDetailProjection::Impl final
  {
    ViewService& views;
    library::MusicLibrary const& library;

    std::shared_ptr<TrackDetailSnapshot const> snapshotPtr;
    async::Signal<TrackDetailSnapshot const&> changedSignal;
    async::Subscription focusSub;
    async::Subscription selectionSub;
    async::Subscription viewDestroyedSub;
    async::Subscription tracksMutatedSub;
    ViewId trackedViewId = rt::kInvalidViewId;

    Impl(ViewService& views, library::MusicLibrary const& library)
      : views{views}, library{library}
    {
    }
  };

  TrackDetailProjection::TrackDetailProjection(DetailTarget target,
                                               ViewService& views,
                                               library::MusicLibrary const& library,
                                               WorkspaceService& workspace,
                                               LibraryChanges const& changes)
    : _implPtr{std::make_unique<Impl>(views, library)}
  {
    auto const readInitialSnapshot = utility::makeVisitor(
      [this, &views, &workspace](FocusedViewTarget)
      {
        auto const id = workspace.snapshot().activeViewId;
        _implPtr->trackedViewId = id;
        return id == kInvalidViewId ? TrackDetailSnapshot{} : buildSnapshot(views.trackListState(id).selection);
      },
      [this, &views](ExplicitViewTarget const& view)
      {
        _implPtr->trackedViewId = view.viewId;
        auto const stateRes = views.findTrackListState(view.viewId);
        return stateRes ? buildSnapshot(stateRes->selection) : TrackDetailSnapshot{};
      },
      [this](ExplicitSelectionTarget const& selection) { return buildSnapshot(selection.trackIds); });
    _implPtr->snapshotPtr = std::make_shared<TrackDetailSnapshot const>(std::visit(readInitialSnapshot, target));

    if (std::holds_alternative<FocusedViewTarget>(target))
    {
      _implPtr->focusSub = workspace.onChanged([this](WorkspaceChanged const& changed)
                                               { handleFocusedViewChanged(changed.snapshot.activeViewId); });
    }

    _implPtr->viewDestroyedSub =
      views.onViewDestroyed([this](ViewService::ViewDestroyed const& event) { handleViewDestroyed(event.viewId); });
    _implPtr->selectionSub = views.onSelectionChanged([this](ViewService::SelectionChanged const& event)
                                                      { handleSelectionChanged(event.viewId, event.selection); });

    _implPtr->tracksMutatedSub =
      changes.onChanged([this](LibraryChangeSet const& changeSet) { handleLibraryChanged(changeSet); });
  }

  TrackDetailProjection::~TrackDetailProjection() = default;

  TrackDetailSnapshot TrackDetailProjection::snapshot() const
  {
    return *_implPtr->snapshotPtr;
  }

  async::Subscription TrackDetailProjection::subscribe(
    compat::MoveOnlyFunction<void(TrackDetailSnapshot const&)> handler)
  {
    auto const handlerPtr = std::make_shared<decltype(handler)>(std::move(handler));
    auto subscription = _implPtr->changedSignal.connect(
      [this, handlerPtr](TrackDetailSnapshot const& updated)
      {
        // A nested refresh has already delivered its replacement to the remaining observers.
        if (_implPtr->snapshotPtr.get() == &updated)
        {
          (*handlerPtr)(updated);
        }
      });
    auto const initialPtr = _implPtr->snapshotPtr;
    (*handlerPtr)(*initialPtr);
    return subscription;
  }

  void TrackDetailProjection::handleFocusedViewChanged(ViewId const viewId)
  {
    if (viewId == _implPtr->trackedViewId)
    {
      return;
    }

    _implPtr->trackedViewId = viewId;

    // A queued focus notice may name a retired view; its selection is empty.
    refreshSnapshot(_implPtr->views.selectedTrackIds(viewId));
  }

  void TrackDetailProjection::handleViewDestroyed(ViewId const viewId)
  {
    if (viewId != _implPtr->trackedViewId)
    {
      return;
    }

    _implPtr->trackedViewId = rt::kInvalidViewId;
    refreshSnapshot({});
  }

  void TrackDetailProjection::handleSelectionChanged(ViewId const viewId, std::span<TrackId const> const ids)
  {
    if (viewId != _implPtr->trackedViewId)
    {
      return;
    }

    refreshSnapshot(ids);
  }

  void TrackDetailProjection::handleLibraryChanged(LibraryChangeSet const& changeSet)
  {
    auto const& selected = _implPtr->snapshotPtr->trackIds;

    if (selected.empty())
    {
      return;
    }

    if (changeSet.libraryReset || hasCommonTrack(selected, changeSet.tracksInserted) ||
        hasCommonTrack(selected, changeSet.tracksDeleted) || hasCommonTrack(selected, changeSet.tracksMutated))
    {
      refreshSnapshot(selected);
    }
  }

  void TrackDetailProjection::refreshSnapshot(std::span<TrackId const> const ids)
  {
    // Keep the callback argument alive even if an observer refreshes or releases the projection.
    auto const nextPtr = std::make_shared<TrackDetailSnapshot const>(buildSnapshot(ids));
    _implPtr->snapshotPtr = nextPtr;
    _implPtr->changedSignal.emit(*nextPtr);
  }

  TrackDetailSnapshot TrackDetailProjection::buildSnapshot(std::span<TrackId const> ids) const
  {
    auto snap = TrackDetailSnapshot{
      .selectionKind = selectionKindFromCount(ids.size()),
      .trackIds = {ids.begin(), ids.end()},
    };

    auto const transaction = _implPtr->library.readTransaction();
    snap.libraryRevision = _implPtr->library.libraryRevision(transaction);

    if (ids.empty())
    {
      return snap;
    }

    auto const trackReader = _implPtr->library.tracks().reader(transaction);
    auto const manifestReader = _implPtr->library.manifest().reader(transaction);
    auto const& dictionary = _implPtr->library.dictionary();

    if (ids.size() == 1)
    {
      auto const optView = trackReader.get(ids.front(), library::TrackStore::Reader::LoadMode::Both);

      if (optView && optView->isHotValid() && optView->isColdValid())
      {
        populateSingleSnapshot(snap, *optView, dictionary, &manifestReader);
      }

      return snap;
    }

    auto customAggregates = std::map<std::string, CustomAggregationState>{};
    auto creditAggregates = std::array<CreditAggregationState, library::kCreditKindCount>{};
    std::size_t loadedCount = 0;

    for (auto const trackId : ids)
    {
      auto const optView = trackReader.get(trackId, library::TrackStore::Reader::LoadMode::Both);

      if (!optView || !optView->isHotValid() || !optView->isColdValid())
      {
        continue;
      }

      loadedCount++;
      aggregateFields(*optView, dictionary, &manifestReader, snap.fields);

      for (std::size_t kindIndex = 0; kindIndex < library::kCreditKindCount; ++kindIndex)
      {
        aggregateCreditSection(
          optView->performance().credits(static_cast<library::CreditKind>(kindIndex)), creditAggregates[kindIndex]);
      }

      aggregateCustom(*optView, dictionary, customAggregates);
    }

    for (std::size_t kindIndex = 0; kindIndex < library::kCreditKindCount; ++kindIndex)
    {
      auto const& state = creditAggregates[kindIndex];
      auto& section = snap.credits[kindIndex];
      section.mixed = state.mixed;

      if (state.engaged && !state.mixed)
      {
        section.optValue = resolveCreditSection(state.common, static_cast<library::CreditKind>(kindIndex), dictionary);
      }
    }

    for (auto const& [key, state] : customAggregates)
    {
      auto item = CustomMetadataItem{
        .key = key,
        .value = {.optValue = state.mixed ? std::nullopt : state.optFirstValue, .mixed = state.mixed},
        .presentOnAll = (state.presentCount == loadedCount),
        .presentOnAny = true,
      };
      snap.customMetadata.push_back(std::move(item));
    }

    return snap;
  }
} // namespace ao::rt
