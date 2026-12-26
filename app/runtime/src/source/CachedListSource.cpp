// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "runtime/source/CachedListSource.h"

#include "runtime/source/ListOrderSource.h"
#include "runtime/source/SmartListSource.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/rt/TrackEditScript.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceDelta.h>
#include <ao/utility/StrongTypeFormatter.h>

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

namespace ao::rt
{
  std::optional<Error> trackSourceError(TrackSource const& source)
  {
    if (auto const* smartSource = dynamic_cast<SmartListSource const*>(&source); smartSource != nullptr)
    {
      if (auto const optError = smartSource->error(); optError)
      {
        return optError;
      }

      return trackSourceError(smartSource->source());
    }

    if (auto const* cachedSource = dynamic_cast<CachedListSource const*>(&source); cachedSource != nullptr)
    {
      return cachedSource->sourceError();
    }

    return std::nullopt;
  }

  CachedListSource::CachedListSource(std::uint64_t const initialRevision,
                                     CachedListSourceDefinition definition,
                                     std::unique_ptr<ListOrderSource> implementationPtr)
    : _initialRevision{initialRevision}
    , _definition{std::move(definition)}
    , _implementationPtr{std::move(implementationPtr)}
    , _lastPublishedSize{_implementationPtr ? _implementationPtr->size() : 0}
  {
    AO_EXPECTS(_implementationPtr != nullptr, "Cached list source requires an implementation");

    subscribeToImplementation();
  }

  CachedListSource::~CachedListSource()
  {
    _implementationSubscription.reset();
    _implementationPtr.reset();
  }

  void CachedListSource::rebind(CachedListSourceDefinition definition,
                                std::unique_ptr<ListOrderSource> implementationPtr)
  {
    AO_EXPECTS(implementationPtr != nullptr, "Cached list source rebind requires an implementation");
    AO_EXPECTS(state() != TrackSourceState::Invalidated, "Cannot rebind an invalidated cached list source");

    auto const previousSize = _lastPublishedSize;
    _implementationSubscription.reset();
    _implementationPtr.reset();
    _definition = std::move(definition);
    _implementationPtr = std::move(implementationPtr);
    _lastPublishedSize = _implementationPtr->size();
    subscribeToImplementation();

    std::ignore = tryPublishDelta(SourceReset{}, previousSize);
  }

  std::optional<Error> CachedListSource::sourceError() const
  {
    auto const* const filterSource = dynamic_cast<SmartListSource const*>(&_implementationPtr->filteredParent());

    AO_INVARIANT(filterSource != nullptr, "Cached List implementation must contain its filter source");

    if (auto const optError = filterSource->error(); optError)
    {
      auto error = *optError;
      error.message = std::format("List {} stored filter: {}", _definition.listId, error.message);
      return error;
    }

    return trackSourceError(filterSource->source());
  }

  bool CachedListSource::trySynchronizeOrderDefinition(CachedListSourceDefinition const& definition)
  {
    auto actualDefinition = _definition;
    auto const orderTrackIds = _implementationPtr->orderTrackIds();
    actualDefinition.orderTrackIds.assign(orderTrackIds.begin(), orderTrackIds.end());

    if (actualDefinition != definition)
    {
      return false;
    }

    _definition = definition;
    return true;
  }

  void CachedListSource::semanticInvalidate()
  {
    if (state() == TrackSourceState::Invalidated)
    {
      return;
    }

    _implementationSubscription.reset();
    invalidate();
  }

  void CachedListSource::applyOrderEditScript(std::uint64_t const revision, delta::RegularTrackEditScript const& script)
  {
    // A first acquisition after commit but before or during publication already read the edited ranks.
    if (revision == _initialRevision)
    {
      return;
    }

    _implementationPtr->applyOrderEditScript(script);
    syncOrderDefinition(*_implementationPtr);
  }

  std::size_t CachedListSource::size() const
  {
    return _implementationPtr->size();
  }

  TrackId CachedListSource::trackIdAt(std::size_t const index) const
  {
    return _implementationPtr->trackIdAt(index);
  }

  std::optional<std::size_t> CachedListSource::indexOf(TrackId const id) const
  {
    return _implementationPtr->indexOf(id);
  }

  void CachedListSource::discardSnapshot() noexcept
  {
    _implementationSubscription.reset();
    _implementationPtr->invalidateFromOwner();
    _lastPublishedSize = 0;
  }

  void CachedListSource::syncOrderDefinition(ListOrderSource const& source)
  {
    auto const orderTrackIds = source.orderTrackIds();
    _definition.orderTrackIds.assign(orderTrackIds.begin(), orderTrackIds.end());
  }

  void CachedListSource::subscribeToImplementation()
  {
    _implementationSubscription =
      _implementationPtr->subscribe([this](TrackSourceDelta const& batch) { handleImplementationBatch(batch); });
  }

  void CachedListSource::handleImplementationBatch(TrackSourceDelta const& batch)
  {
    if (std::holds_alternative<SourceInvalidated>(batch))
    {
      semanticInvalidate();
      return;
    }

    auto forwarded = batch;
    auto const previousSize = _lastPublishedSize;
    _lastPublishedSize = _implementationPtr->size();

    std::ignore = tryPublishDelta(std::move(forwarded), previousSize);
  }
} // namespace ao::rt
