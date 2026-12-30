// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Subscription.h>
#include <ao/async/Task.h>
#include <ao/compat/MoveOnlyFunction.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/uimodel/library/LibraryEditing.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ao::rt
{
  class LibrarySnapshot;
  class TextOrderingPolicy;
}

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::uimodel
{
  using TrackMetadataSubmitResult = rt::AuthoringResult<rt::UpdateTrackMetadataReply>;
  using TrackTagSubmitResult = rt::AuthoringResult<rt::EditTrackTagsReply>;
  using TrackPropertiesSubmitResult = rt::AuthoringResult<rt::UpdateTrackPropertiesReply>;

  enum class TrackPropertiesCommitState : std::uint8_t
  {
    Accepted,
    Busy,
    Stale,
    Unavailable,
  };

  /// Only a Busy refusal depends on whether the draft is still bound; an accepted write stays accepted.
  TrackPropertiesCommitState projectTrackPropertiesCommitState(rt::AuthoringStatus status,
                                                               bool bindingCurrent) noexcept;

  /**
   * Platform-neutral lifetime for one stable set of authoring targets.
   *
   * The session owns the runtime binding and becomes stale on maintenance,
   * runtime replacement, or any intervening effective library commit. A stale
   * session never silently rebinds its draft to newer projection state.
   * Await submissions on the library's callback executor, where invalidation
   * also runs. The returned tasks retain the session state, but the command
   * owner is borrowed and must outlive them.
   */
  class [[nodiscard]] TrackAuthoringSession final
  {
  public:
    static Result<TrackAuthoringSession> begin(LibraryEditing editing, std::span<TrackId const> targetIds);
    /// Binds and validates against one caller-owned baseline snapshot without retaining it.
    static Result<TrackAuthoringSession> begin(LibraryEditing editing,
                                               std::span<TrackId const> targetIds,
                                               rt::LibrarySnapshot const& snapshot);

    ~TrackAuthoringSession();

    TrackAuthoringSession(TrackAuthoringSession const&) = delete;
    TrackAuthoringSession& operator=(TrackAuthoringSession const&) = delete;
    TrackAuthoringSession(TrackAuthoringSession&&) noexcept;
    TrackAuthoringSession& operator=(TrackAuthoringSession&&) = delete;

    bool isCurrent() const noexcept;
    std::span<TrackId const> targetIds() const noexcept;
    std::uint64_t boundRevision() const noexcept;
    async::Subscription onInvalidated(compat::MoveOnlyFunction<void()> handler) const;

    async::Task<Result<TrackMetadataSubmitResult>> submitMetadataAsync(rt::MetadataPatch patch);
    async::Task<Result<TrackTagSubmitResult>> submitTagsAsync(std::vector<std::string> tagsToAdd,
                                                              std::vector<std::string> tagsToRemove);
    async::Task<Result<TrackPropertiesSubmitResult>> submitPropertiesAsync(rt::TrackPropertiesPatch patch);

  private:
    struct State;
    explicit TrackAuthoringSession(std::shared_ptr<State> statePtr);

    std::shared_ptr<State> _statePtr;
  };

  enum class ListMembershipOperation : std::uint8_t
  {
    Add,
    Remove,
  };

  struct WritableTagListTarget final
  {
    ListId listId = kInvalidListId;
    std::string name{};
    std::string tag{};

    bool operator==(WritableTagListTarget const&) const = default;
  };

  std::vector<WritableTagListTarget> writableTagListTargets(std::span<rt::ListNode const> lists,
                                                            rt::TextOrderingPolicy const* textOrderingPolicy = nullptr);

  struct ListMembershipMenuItem final
  {
    ListId listId = kInvalidListId;
    std::string label{};
  };

  struct ListMembershipMenu final
  {
    std::vector<ListMembershipMenuItem> addTargets{};
    std::optional<ListMembershipMenuItem> optRemoveFromCurrent{};
  };

  /// Menus that distinguish Add to another writable List from Remove from the current one.
  ListMembershipMenu listMembershipMenu(i18n::MessageCatalog const& textCatalog,
                                        std::span<WritableTagListTarget const> targets,
                                        ListId activeListId);

  struct ListMembershipEditResult final
  {
    rt::AuthoringStatus status = rt::AuthoringStatus::NoOp;
    ListId listId = kInvalidListId;
    ListMembershipOperation operation = ListMembershipOperation::Add;
    std::string listName{};
    std::string tag{};
    std::size_t targetTrackCount = 0;
    std::size_t changedTrackCount = 0;
    std::size_t forgottenPositionCount = 0;

    bool operator==(ListMembershipEditResult const&) const = default;
  };

  std::string formatListMembershipEditNotification(i18n::MessageCatalog const& textCatalog,
                                                   ListMembershipEditResult const& result);

  // A busy library warns briefly, a rejected edit stays in history, and an
  // applied or no-op edit informs briefly.
  struct ListMembershipEditNotification final
  {
    rt::NotificationSeverity severity = rt::NotificationSeverity::Info;
    rt::NotificationLifetime lifetime = rt::NotificationLifetime::transient();
    std::string text{};

    bool operator==(ListMembershipEditNotification const&) const = default;
  };

  ListMembershipEditNotification listMembershipEditNotification(i18n::MessageCatalog const& textCatalog,
                                                                ListMembershipEditResult const& result);

  /**
   * Revision-bound membership editing for one stable target set.
   *
   * Submitted operations retain the session State, but the command owner
   * remains borrowed and must outlive every such operation.
   */
  class [[nodiscard]] ListMembershipAuthoringSession final
  {
  public:
    static Result<ListMembershipAuthoringSession> begin(LibraryEditing editing, std::span<TrackId const> trackIds);
    /// Binds to the revision used for the membership choices without retaining the snapshot.
    static Result<ListMembershipAuthoringSession> begin(LibraryEditing editing,
                                                        std::span<TrackId const> trackIds,
                                                        rt::LibrarySnapshot const& snapshot);

    ~ListMembershipAuthoringSession();

    ListMembershipAuthoringSession(ListMembershipAuthoringSession const&) = delete;
    ListMembershipAuthoringSession& operator=(ListMembershipAuthoringSession const&) = delete;
    ListMembershipAuthoringSession(ListMembershipAuthoringSession&&) noexcept;
    ListMembershipAuthoringSession& operator=(ListMembershipAuthoringSession&&) = delete;

    std::span<TrackId const> targetIds() const noexcept;
    async::Task<Result<ListMembershipEditResult>> addToListAsync(ListId listId);
    async::Task<Result<ListMembershipEditResult>> removeFromListAsync(ListId listId);

  private:
    struct State;
    explicit ListMembershipAuthoringSession(std::shared_ptr<State> statePtr);

    std::shared_ptr<State> _statePtr;
  };
} // namespace ao::uimodel
