// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Signal.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ao::uimodel
{
  TrackPropertiesCommitState projectTrackPropertiesCommitState(rt::AuthoringStatus const status,
                                                               bool const bindingCurrent) noexcept
  {
    switch (status)
    {
      case rt::AuthoringStatus::Applied:
      case rt::AuthoringStatus::NoOp: return TrackPropertiesCommitState::Accepted;
      case rt::AuthoringStatus::Busy:
        return bindingCurrent ? TrackPropertiesCommitState::Busy : TrackPropertiesCommitState::Stale;
      case rt::AuthoringStatus::Stale: return TrackPropertiesCommitState::Stale;
      case rt::AuthoringStatus::Unavailable: return TrackPropertiesCommitState::Unavailable;
    }

    AO_FATAL("Unknown track-authoring status");
  }

  struct TrackAuthoringSession::State final
  {
    State(LibraryEditing const editingValue, rt::BoundTrackTargets targetsValue)
      : editing{editingValue}, targets{std::move(targetsValue)}
    {
      auto const& library = editing.library();
      availabilitySubscription = library.onAuthoringAvailabilityChanged(
        [this](rt::LibraryAuthoringAvailability const& availability) { handleAvailability(availability); });
      handleAvailability(library.authoringAvailability());
    }

    bool isBindingCurrent() const { return targets.matches(editing.library().authoringAvailability()); }

    void invalidate(rt::AuthoringStatus const nextStatus)
    {
      if (!current)
      {
        return;
      }

      current = false;
      invalidStatus = nextStatus;
      invalidated.emit();
    }

    void handleAvailability(rt::LibraryAuthoringAvailability const& availability)
    {
      if (!current)
      {
        return;
      }

      if (!targets.matches(availability))
      {
        if (submitting)
        {
          maintenanceObservedDuringSubmission =
            maintenanceObservedDuringSubmission || availability.state == rt::LibraryAuthoringState::Maintenance;
          return;
        }

        invalidate(rt::AuthoringStatus::Stale);
      }
    }

    bool tryConsumeBindingInvalidationAfterSubmission()
    {
      auto const maintenanceObserved = std::exchange(maintenanceObservedDuringSubmission, false);
      return maintenanceObserved || !isBindingCurrent();
    }

    template<typename RuntimeResult, typename SubmitResult>
    Result<SubmitResult> finishSubmission(Result<RuntimeResult> runtimeRes)
    {
      if (!runtimeRes)
      {
        invalidate(tryConsumeBindingInvalidationAfterSubmission() ? rt::AuthoringStatus::Stale
                                                                  : rt::AuthoringStatus::Unavailable);
        return std::unexpected{runtimeRes.error()};
      }

      auto completed = std::move(*runtimeRes);
      auto result = SubmitResult{.status = completed.status, .reply = std::move(completed.reply)};

      switch (completed.status)
      {
        case rt::AuthoringStatus::Applied:
          AO_INVARIANT(completed.optNextTargets, "Applied authoring result did not return a next binding");

          targets = std::move(*completed.optNextTargets);
          break;
        case rt::AuthoringStatus::NoOp:
        case rt::AuthoringStatus::Busy: break;
        case rt::AuthoringStatus::Stale:
        case rt::AuthoringStatus::Unavailable: invalidate(rt::AuthoringStatus::Stale); break;
      }

      if (current && tryConsumeBindingInvalidationAfterSubmission())
      {
        invalidate(rt::AuthoringStatus::Stale);
      }

      return result;
    }

    void finishExceptionalSubmission() noexcept
    {
      try
      {
        invalidate(tryConsumeBindingInvalidationAfterSubmission() ? rt::AuthoringStatus::Stale
                                                                  : rt::AuthoringStatus::Unavailable);
      }
      catch (...)
      {
        AO_AUDITED_CATCH(PreservePrimaryException);
        // Preserve the submission exception; invalidate changes state before notification.
        return;
      }
    }

    template<typename RuntimeResult, typename SubmitResult, typename Operation>
    static async::Task<Result<SubmitResult>> runSubmissionAsync(std::shared_ptr<State> statePtr, Operation operation)
    {
      if (!statePtr->current)
      {
        co_return SubmitResult{.status = statePtr->invalidStatus};
      }

      if (statePtr->submitting)
      {
        co_return SubmitResult{.status = rt::AuthoringStatus::Busy};
      }

      statePtr->submitting = true;
      auto deferredException = std::exception_ptr{};

      try
      {
        auto runtimeRes = co_await std::invoke(std::move(operation), *statePtr);
        statePtr->submitting = false;
        co_return statePtr->finishSubmission<RuntimeResult, SubmitResult>(std::move(runtimeRes));
      }
      catch (...)
      {
        deferredException = std::current_exception();
        statePtr->submitting = false;
        statePtr->finishExceptionalSubmission();
        async::rethrowException(deferredException);
      }
    }

    LibraryEditing editing;
    rt::BoundTrackTargets targets;
    bool current = true;
    bool submitting = false;
    bool maintenanceObservedDuringSubmission = false;
    rt::AuthoringStatus invalidStatus = rt::AuthoringStatus::Unavailable;
    async::Subscription availabilitySubscription;
    mutable async::Signal<> invalidated;
  };

  Result<TrackAuthoringSession> TrackAuthoringSession::begin(LibraryEditing const editing,
                                                             std::span<TrackId const> targetIds)
  {
    auto targetsRes = editing.library().bindTrackTargets(targetIds);

    if (!targetsRes)
    {
      return std::unexpected{targetsRes.error()};
    }

    return TrackAuthoringSession{std::make_shared<State>(editing, std::move(*targetsRes))};
  }

  Result<TrackAuthoringSession> TrackAuthoringSession::begin(LibraryEditing const editing,
                                                             std::span<TrackId const> targetIds,
                                                             rt::LibrarySnapshot const& snapshot)
  {
    auto targetsRes = editing.library().bindTrackTargets(targetIds, snapshot);

    if (!targetsRes)
    {
      return std::unexpected{targetsRes.error()};
    }

    return TrackAuthoringSession{std::make_shared<State>(editing, std::move(*targetsRes))};
  }

  TrackAuthoringSession::TrackAuthoringSession(std::shared_ptr<State> statePtr)
    : _statePtr{std::move(statePtr)}
  {
  }

  TrackAuthoringSession::~TrackAuthoringSession() = default;

  TrackAuthoringSession::TrackAuthoringSession(TrackAuthoringSession&&) noexcept = default;

  bool TrackAuthoringSession::isCurrent() const noexcept
  {
    return _statePtr->current;
  }

  std::span<TrackId const> TrackAuthoringSession::targetIds() const noexcept
  {
    return _statePtr->targets.trackIds();
  }

  std::uint64_t TrackAuthoringSession::boundRevision() const noexcept
  {
    return _statePtr->targets.revision();
  }

  async::Subscription TrackAuthoringSession::onInvalidated(compat::MoveOnlyFunction<void()> handler) const
  {
    return _statePtr->invalidated.connect(std::move(handler));
  }

  async::Task<Result<TrackMetadataSubmitResult>> TrackAuthoringSession::submitMetadataAsync(rt::MetadataPatch patch)
  {
    return State::runSubmissionAsync<rt::TrackAuthoringResult<rt::UpdateTrackMetadataReply>, TrackMetadataSubmitResult>(
      _statePtr,
      [patch = std::move(patch)](State& state) mutable
      { return state.editing._commands.get().updateMetadataAsync(state.targets, std::move(patch)); });
  }

  async::Task<Result<TrackTagSubmitResult>> TrackAuthoringSession::submitTagsAsync(
    std::vector<std::string> tagsToAdd,
    std::vector<std::string> tagsToRemove)
  {
    return State::runSubmissionAsync<rt::TrackAuthoringResult<rt::EditTrackTagsReply>, TrackTagSubmitResult>(
      _statePtr,
      [tagsToAdd = std::move(tagsToAdd), tagsToRemove = std::move(tagsToRemove)](State& state) mutable
      {
        return state.editing._commands.get().editTagsAsync(
          state.targets, std::move(tagsToAdd), std::move(tagsToRemove));
      });
  }

  async::Task<Result<TrackPropertiesSubmitResult>> TrackAuthoringSession::submitPropertiesAsync(
    rt::TrackPropertiesPatch patch)
  {
    return State::runSubmissionAsync<rt::TrackAuthoringResult<rt::UpdateTrackPropertiesReply>,
                                     TrackPropertiesSubmitResult>(
      _statePtr,
      [patch = std::move(patch)](State& state) mutable
      { return state.editing._commands.get().updatePropertiesAsync(state.targets, std::move(patch)); });
  }
} // namespace ao::uimodel
