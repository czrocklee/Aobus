// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/common/TextCell.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListAuthoringState.h"
#include "tui/list/PlaylistPanel.h"
#include "tui/list/SmartListEditor.h"
#include "tui/shell/ShellText.h"
#include "tui/track/TrackSelection.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/WritableTagList.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryAuthoring.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/list/ListActions.h>
#include <ao/uimodel/library/list/ListAuthoring.h>
#include <ao/uimodel/library/list/SmartListEditing.h>
#include <ao/uimodel/library/track/ListMembershipChoices.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>
#include <ao/utility/UnicodeText.h>

#include <ftxui/component/event.hpp>

#include <algorithm>
#include <array>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace ao::tui
{
  namespace
  {
    using i18n::SharedMessageId;
    using i18n::TuiMessageId;
    using uimodel::ListMembershipAuthoringSession;
    using uimodel::ListMembershipEditResult;
    using uimodel::ListMembershipOperation;

    std::optional<uimodel::WritableTagListTarget> playlistTarget(rt::LibrarySnapshot const& snapshot, ListId const id)
    {
      auto optNode = snapshot.listNode(id);

      if (!optNode)
      {
        return std::nullopt;
      }

      auto optTag = rt::writableTagForListExpression(optNode->expression);

      if (!optTag)
      {
        return std::nullopt;
      }

      return uimodel::WritableTagListTarget{.listId = id, .name = std::move(optNode->name), .tag = std::move(*optTag)};
    }

    std::optional<rt::ListSelectionCount> currentMembership(rt::LibrarySnapshot const& snapshot,
                                                            uimodel::WritableTagListTarget const& target,
                                                            std::span<TrackId const> ids)
    {
      if (playlistTarget(snapshot, target.listId) != target)
      {
        return std::nullopt;
      }

      return snapshot.selectionListCounts(ids, std::array{target.listId}).front();
    }

    std::string addReceipt(i18n::MessageCatalog const& catalog,
                           ListMembershipEditResult const& result,
                           std::optional<rt::ListSelectionCount> const& optCount)
    {
      auto message =
        result.changedTrackCount == 0
          ? std::string{i18n::requiredText(catalog, SharedMessageId::PlaylistAlreadyTagged)}
          : i18n::requiredFormat(catalog, SharedMessageId::PlaylistTagsAdded, {{"count", result.changedTrackCount}});
      message += ' ';

      if (optCount)
      {
        message += i18n::requiredFormat(catalog,
                                        SharedMessageId::PlaylistMembershipNow,
                                        {{"members", optCount->members}, {"total", result.targetTrackCount}});
      }
      else
      {
        message += i18n::requiredText(catalog, SharedMessageId::PlaylistMembershipUnknown);
      }

      return message;
    }

    std::string selectionLabel(i18n::MessageCatalog const& catalog,
                               rt::LibrarySnapshot const& snapshot,
                               TrackSelection const& selection)
    {
      auto label = i18n::requiredFormat(catalog, SharedMessageId::TrackCount, {{"count", selection.ids.size()}});

      if (selection.ids.size() == 1)
      {
        if (auto const optRow = snapshot.trackRow(selection.ids.front(), rt::TrackRowPathMode::IfUntitled); optRow)
        {
          auto const id = selection.scope == TrackSelectionScope::Focused ? TuiMessageId::EditorFocusedTrack
                                                                          : TuiMessageId::EditorMarkedTrack;
          auto const title = optRow->title.empty() ? trackDisplayTitle(catalog, *optRow)
                                                   : uimodel::formatSmartListPreviewTrackLabel(
                                                       catalog, optRow->title, optRow->artist, optRow->album);
          label = i18n::requiredFormat(catalog, id, {{"title", flattenCellText(title)}});
        }
      }

      if (selection.scope == TrackSelectionScope::MarkedWithoutFocus)
      {
        label += " · ";
        label += i18n::requiredText(catalog, TuiMessageId::EditorFocusExcluded);
      }

      return label;
    }
  } // namespace

  std::string ListAuthoringController::membershipHint(ListMembershipOperation const operation,
                                                      ListId const sourceListId,
                                                      bool const hasSelection) const
  {
    auto const& state = *_statePtr;

    if (operation == ListMembershipOperation::Remove &&
        !playlistTarget(state.editing.library().snapshot(), sourceListId))
    {
      return std::string{i18n::requiredText(state.textCatalog, SharedMessageId::PlaylistRemoveUnavailable)};
    }

    return hasSelection ? std::string{}
                        : std::string{i18n::requiredText(state.textCatalog, SharedMessageId::TrackNoSelection)};
  }

  bool ListAuthoringController::tryOpenMembership(ListMembershipOperation const operation,
                                                  ListId const sourceListId,
                                                  TrackSelection selection)
  {
    auto& state = *_statePtr;
    state.expectCallbackExecutor();

    if (!state.canOpen())
    {
      return false;
    }

    if (selection.ids.empty())
    {
      state.post(rt::NotificationSeverity::Warning, membershipHint(operation, sourceListId, false));
      return false;
    }

    auto const& library = state.editing.library();
    auto const snapshot = library.snapshot();

    if (snapshot.revision() != library.changes().appliedRevision())
    {
      state.postText(rt::NotificationSeverity::Warning, SharedMessageId::LibraryBusyTryAgain);
      return false;
    }

    auto panel = PlaylistPanel{};
    panel.trackCount = selection.ids.size();
    panel.selectionLabel = selectionLabel(state.textCatalog, snapshot, selection);
    panel.removing = operation == ListMembershipOperation::Remove;

    if (panel.removing)
    {
      auto optTarget = playlistTarget(snapshot, sourceListId);

      if (!optTarget)
      {
        state.postText(rt::NotificationSeverity::Warning, SharedMessageId::PlaylistRemoveUnavailable);
        return false;
      }

      panel.target = std::move(*optTarget);
      panel.shared = uimodel::isSharedMembershipTag(snapshot, sourceListId, panel.target.tag);
      panel.show(PlaylistPage::Confirm);
    }
    else
    {
      auto const* ordering = state.outputs.textOrderingPolicy ? state.outputs.textOrderingPolicy() : nullptr;
      auto choicesRes = uimodel::listMembershipChoices(snapshot, selection.ids, ordering);

      if (!choicesRes)
      {
        state.post(rt::NotificationSeverity::Error, std::move(choicesRes.error().message));
        return false;
      }

      panel.choices = std::move(*choicesRes);
    }

    state.optMembership.emplace(State::Membership{
      .panel = std::move(panel),
      .selection = std::move(selection),
      .sourceId = sourceListId,
      .revision = snapshot.revision(),
    });
    state.requestRefresh();
    return true;
  }

  PlaylistPanel const* ListAuthoringController::State::activePlaylistPanel() const noexcept
  {
    if (retired || !optMembership || (optEditor && optMembership->panel.page != PlaylistPage::Confirm))
    {
      return nullptr;
    }

    return &optMembership->panel;
  }

  void ListAuthoringController::handleMembershipEvent(ftxui::Event const& event)
  {
    auto& state = *_statePtr;

    if (!state.optMembership)
    {
      return;
    }

    auto& flow = *state.optMembership;

    switch (auto& panel = flow.panel; panel.handle(event))
    {
      case PlaylistRequest::None: break;
      case PlaylistRequest::Cancel:
        if (state.optEditor)
        {
          state.optRenderedSize.reset();
          panel.show(PlaylistPage::Choose);
        }
        else
        {
          state.optMembership.reset();
        }

        break;
      case PlaylistRequest::Create:
      {
        auto draft = rt::ListDraft{};
        draft.parentId = uimodel::parentForNewSmartList(flow.sourceId);
        panel.choices.clear();
        state.installEditor(ListEditorMode::NewPlaylist, std::move(draft));
        return;
      }
      case PlaylistRequest::Choose:
        panel.target = std::move(panel.choices.at(panel.selected).target);
        panel.choices.clear();
        submitMembership(false);
        return;
      case PlaylistRequest::Submit: submitMembership(true); return;
      case PlaylistRequest::Open:
      {
        auto const listId = panel.target.listId;
        auto tracks = std::move(flow.selection.ids);
        state.optMembership.reset();

        if (state.outputs.openPlaylist)
        {
          if (auto const openRes = state.outputs.openPlaylist(listId, tracks); !openRes)
          {
            state.post(
              rt::NotificationSeverity::Warning,
              i18n::requiredFormat(
                state.textCatalog, SharedMessageId::NavigationOpenFailed, {{"detail", openRes.error().message}}));
          }
        }

        break;
      }
    }

    state.requestRefresh();
  }

  void ListAuthoringController::State::membershipFailure(std::string message)
  {
    if (!optMembership)
    {
      return;
    }

    auto& flow = *optMembership;
    auto& panel = flow.panel;

    if (optEditor && !panel.created)
    {
      panel.show(PlaylistPage::Choose);
      presentFailure(std::move(message));
      return;
    }

    auto const snapshot = editing.library().snapshot();
    panel.selectionLabel = selectionLabel(textCatalog, snapshot, flow.selection);

    auto const optCount = currentMembership(snapshot, panel.target, flow.selection.ids);

    if (optCount && (panel.removing ? optCount->members : optCount->inParent) == flow.selection.ids.size())
    {
      flow.revision = snapshot.revision();
      panel.shared = uimodel::isSharedMembershipTag(snapshot, panel.target.listId, panel.target.tag);
      panel.message = std::move(message);
      panel.show(PlaylistPage::Retry);
    }
    else
    {
      panel.message = i18n::requiredText(textCatalog, SharedMessageId::PlaylistSelectionChanged);
      panel.show(PlaylistPage::Failed);
    }

    requestRefresh();
  }

  bool ListAuthoringController::State::tryPrepareMembership(Membership& flow,
                                                            bool const confirmed,
                                                            rt::LibrarySnapshot const& snapshot)
  {
    auto& panel = flow.panel;
    auto const stale =
      panel.removing ? SharedMessageId::ListMembershipRemoveStale : SharedMessageId::ListMembershipAddStale;
    auto const fail = [&](i18n::MessageRef const id)
    {
      membershipFailure(std::string{i18n::requiredText(textCatalog, id)});
      return false;
    };

    if (snapshot.revision() != editing.library().changes().appliedRevision())
    {
      return fail(SharedMessageId::LibraryBusyTryAgain);
    }

    if (flow.revision != snapshot.revision())
    {
      if (optEditor)
      {
        flow.revision = snapshot.revision();
        panel.selectionLabel = selectionLabel(textCatalog, snapshot, flow.selection);
        optEditor->setPlaylistSelection(panel.selectionLabel);
      }

      return fail(stale);
    }

    if (optEditor)
    {
      auto const draft = optEditor->draft();
      auto optTag = rt::writableTagForListExpression(draft.expression);
      auto nameRes = utility::normalizeUtf8Nfc(draft.name);

      if (!optTag || !nameRes)
      {
        return fail(SharedMessageId::EditorOpenUnavailable);
      }

      if (!uimodel::isSelectionInListScope(snapshot, draft.parentId, flow.selection.ids))
      {
        return fail(SharedMessageId::PlaylistOutsideParent);
      }

      panel.target = {.name = std::move(*nameRes), .tag = std::move(*optTag)};
    }
    else if (playlistTarget(snapshot, panel.target.listId) != panel.target ||
             (panel.removing && !uimodel::isSelectionInListScope(snapshot, panel.target.listId, flow.selection.ids)))
    {
      return fail(stale);
    }

    if (!confirmed)
    {
      panel.shared = uimodel::isSharedMembershipTag(snapshot, panel.target.listId, panel.target.tag);

      if (panel.shared || std::ranges::contains(panel.listsWithoutTagPreview, panel.target.listId))
      {
        panel.show(PlaylistPage::Confirm);
        requestRefresh();
        return false;
      }
    }

    return true;
  }

  void ListAuthoringController::submitMembership(bool const confirmed)
  {
    auto& state = *_statePtr;

    if (!state.optMembership)
    {
      return;
    }

    auto& flow = *state.optMembership;
    auto const snapshot = state.editing.library().snapshot();

    if (!state.tryPrepareMembership(flow, confirmed, snapshot))
    {
      return;
    }

    auto& panel = flow.panel;
    auto sessionRes = ListMembershipAuthoringSession::begin(state.editing, flow.selection.ids, snapshot);

    if (!sessionRes)
    {
      auto const id = sessionRes.error().code == Error::Code::NotFound ? SharedMessageId::EditorOpenIncomplete
                                                                       : SharedMessageId::EditorOpenUnavailable;
      state.membershipFailure(std::string{i18n::requiredText(state.textCatalog, id)});
      return;
    }

    auto submission = async::Task<Result<ListMembershipEditResult>>{};

    if (state.optEditor)
    {
      auto& editor = *state.optEditor;
      submission = state.createAndAddAsync(editor.draft());
      editor.setStatus(ListEditorStatus::Submitting);
    }
    else
    {
      submission = panel.removing ? sessionRes->removeFromListAsync(panel.target.listId)
                                  : sessionRes->addToListAsync(panel.target.listId);
    }

    panel.show(PlaylistPage::Saving);
    state.submissionPending = true;
    state.requestRefresh();
    state.runtime.spawnLogged(State::runMembershipAsync(_statePtr, std::move(submission)), "TUI Playlist membership");
  }

  async::Task<Result<ListMembershipEditResult>> ListAuthoringController::State::createAndAddAsync(rt::ListDraft draft)
  {
    auto createdRes = co_await uimodel::saveListAsync(editing, std::move(draft));
    co_await runtime.resumeOnCallbackExecutorAsync();

    if (!createdRes)
    {
      co_return makeFailure(std::move(createdRes.error()));
    }

    if (outputs.pinPlaylistOrder)
    {
      outputs.pinPlaylistOrder(*createdRes);
    }

    if (!optMembership)
    {
      co_return ListMembershipEditResult{.status = rt::AuthoringStatus::Unavailable};
    }

    auto& flow = *optMembership;
    flow.panel.created = true;
    flow.panel.target.listId = *createdRes;

    // Creation advances the revision. Rebind the original tracks, never the live cursor,
    // and require a fresh decision if any other write changed the confirmed scope.
    auto add = async::Task<Result<ListMembershipEditResult>>{};
    {
      auto const snapshot = editing.library().snapshot();

      if (snapshot.revision() != flow.revision + 1 || playlistTarget(snapshot, *createdRes) != flow.panel.target)
      {
        co_return ListMembershipEditResult{.status = rt::AuthoringStatus::Stale};
      }

      auto sessionRes = ListMembershipAuthoringSession::begin(editing, flow.selection.ids, snapshot);

      if (!sessionRes)
      {
        co_return ListMembershipEditResult{.status = rt::AuthoringStatus::Unavailable};
      }

      add = sessionRes->addToListAsync(*createdRes);
    }

    co_return co_await std::move(add);
  }

  async::Task<void> ListAuthoringController::State::runMembershipAsync(
    std::shared_ptr<State> const statePtr,
    async::Task<Result<ListMembershipEditResult>> submission)
  {
    auto editRes = Result<ListMembershipEditResult>{};
    auto unexpected = std::exception_ptr{};
    bool cancelled = false;

    try
    {
      co_await statePtr->runtime.resumeOnCallbackExecutorAsync();
      editRes = co_await std::move(submission);
    }
    catch (std::exception const& error)
    {
      if (async::isOperationCancelled(error))
      {
        cancelled = true;
      }
      else
      {
        unexpected = std::current_exception();
      }
    }
    catch (...)
    {
      unexpected = std::current_exception();
    }

    co_await statePtr->runtime.resumeOnCallbackExecutorAsync();
    statePtr->settleSubmission();

    if (unexpected)
    {
      AO_FATAL_EXCEPTION(std::move(unexpected), "TUI Playlist membership");
    }

    if (statePtr->retired || !statePtr->optMembership)
    {
      statePtr->optMembership.reset();
      co_return;
    }

    auto& flow = *statePtr->optMembership;

    if (cancelled)
    {
      editRes->status = rt::AuthoringStatus::Unavailable;
      editRes->operation = flow.panel.removing ? ListMembershipOperation::Remove : ListMembershipOperation::Add;
    }

    statePtr->completeMembership(flow, std::move(editRes));
  }

  void ListAuthoringController::State::completeMembership(Membership& flow, Result<ListMembershipEditResult> editRes)
  {
    expectCallbackExecutor();

    auto& panel = flow.panel;

    if (panel.created && optEditor)
    {
      closeEditor();
    }

    if (!editRes)
    {
      membershipFailure(std::move(editRes.error().message));
      return;
    }

    if (editRes->status != rt::AuthoringStatus::Applied && editRes->status != rt::AuthoringStatus::NoOp)
    {
      membershipFailure(uimodel::formatListMembershipEditNotification(textCatalog, *editRes));
      return;
    }

    if (panel.removing)
    {
      auto notification = uimodel::listMembershipEditNotification(textCatalog, *editRes);
      optMembership.reset();
      notifications.post(notification.severity, std::move(notification.text), notification.lifetime);
    }
    else
    {
      // Adding the tag can itself make a track stop matching an ancestor's filter.
      auto const optCount = currentMembership(editing.library().snapshot(), panel.target, flow.selection.ids);
      panel.message = addReceipt(textCatalog, *editRes, optCount);
      panel.canOpen = optCount && optCount->members != 0;
      panel.show(PlaylistPage::Added);
    }

    requestRefresh();
  }
} // namespace ao::tui
