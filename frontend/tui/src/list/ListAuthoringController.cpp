// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/list/ListAuthoringController.h"

#include "tui/list/ListAuthoringState.h"
#include "tui/list/SmartListEditor.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Executor.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationService.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/QueryExpressionCompleter.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/rt/source/TrackSource.h>
#include <ao/rt/source/TrackSourceCache.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/list/ListActions.h>
#include <ao/uimodel/library/list/ListAuthoring.h>
#include <ao/uimodel/library/list/SmartListEditing.h>

#include <ftxui/component/app.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <memory>
#include <optional>
#include <source_location>
#include <stop_token>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    using i18n::SharedMessageId;

    constexpr auto kPreviewDebounceInterval = std::chrono::milliseconds{200};

    ListId adjacentParent(rt::LibrarySnapshot const& snapshot, SmartListEditor const& editor, bool const next)
    {
      auto const ids = uimodel::smartListParentIds(snapshot.lists(), editor.editListId());
      auto const current = std::ranges::find(ids, editor.parentListId());

      if (current == ids.end())
      {
        return kInvalidListId;
      }

      if (next)
      {
        auto const following = std::next(current);
        return following == ids.end() ? ids.front() : *following;
      }

      return current == ids.begin() ? ids.back() : *std::prev(current);
    }

    std::vector<std::string> samplePreviewTracks(rt::LibrarySnapshot const& snapshot,
                                                 rt::TrackSource const& source,
                                                 i18n::MessageCatalog const& textCatalog)
    {
      auto const count = source.size();
      auto tracks = std::vector<std::string>{};
      tracks.reserve(std::min(count, uimodel::kSmartListPreviewLimit));

      // A deletion can reach the snapshot before its ID leaves the source.
      for (std::size_t index = 0; index < count && tracks.size() < uimodel::kSmartListPreviewLimit; ++index)
      {
        if (auto const optRow = snapshot.trackRow(source.trackIdAt(index), rt::TrackRowPathMode::Omit); optRow)
        {
          tracks.push_back(
            uimodel::formatSmartListPreviewTrackLabel(textCatalog, optRow->title, optRow->artist, optRow->album));
        }
      }

      return tracks;
    }
  } // namespace

  ListAuthoringController::State::State(async::Runtime& runtimeIn,
                                        uimodel::LibraryEditing editingIn,
                                        rt::TrackSourceCache& sourcesIn,
                                        rt::CompletionService& completionIn,
                                        rt::NotificationService& notificationsIn,
                                        i18n::MessageCatalog const& textCatalogIn,
                                        Outputs outputsIn)
    : runtime{runtimeIn}
    , editing{editingIn}
    , sources{sourcesIn}
    , completion{completionIn}
    , notifications{notificationsIn}
    , textCatalog{textCatalogIn}
    , outputs{std::move(outputsIn)}
  {
  }

  void ListAuthoringController::State::expectCallbackExecutor(std::source_location const location) const
  {
    AO_EXPECTS_AT(location,
                  runtime.callbackExecutor().isCurrent(),
                  "TUI List authoring bookkeeping must run on the callback executor");
  }

  void ListAuthoringController::State::post(rt::NotificationSeverity const severity, std::string message)
  {
    notifications.post(severity, std::move(message), rt::NotificationLifetime::transient());
  }

  void ListAuthoringController::State::postText(rt::NotificationSeverity const severity, SharedMessageId const id)
  {
    post(severity, std::string{i18n::requiredText(textCatalog, id)});
  }

  void ListAuthoringController::State::requestRefresh() const
  {
    if (outputs.requestRefresh)
    {
      outputs.requestRefresh();
    }
  }

  bool ListAuthoringController::State::canOpen() const noexcept
  {
    return !retired && !optEditor && !optDeleteConfirmation && !optMembership && !submissionPending;
  }

  void ListAuthoringController::State::cancelPreview()
  {
    ++previewGeneration;
    previewTask.reset();
    previewRetry.reset();
  }

  void ListAuthoringController::State::refreshPreview()
  {
    previewRetry.reset();

    if (!optEditor)
    {
      return;
    }

    auto& editor = *optEditor;
    auto const draft = editor.draft();
    auto sourceRes = sources.acquire(rt::SourceSpec{
      .baseListId = rt::resolveParentSourceId(draft.parentId),
      .filterExpression = draft.expression,
    });
    auto const& library = editing.library();
    auto const snapshot = library.snapshot();
    auto optParent = uimodel::smartListParent(snapshot, draft.parentId, draft.listId);
    auto input = uimodel::SmartListPreviewState{
      .name = draft.name,
      .localExpression = draft.expression,
      .isAllTracks = rt::isVirtualListId(draft.parentId),
    };

    if (!optParent)
    {
      input.errorMessage = i18n::requiredText(textCatalog, SharedMessageId::ListParentUnavailable);

      if (auto optNode = snapshot.listNode(draft.parentId); optNode)
      {
        optParent.emplace().name = std::move(optNode->name);
      }
    }
    else if (!sourceRes)
    {
      input.errorMessage = sourceRes.error().message;
    }
    else if ((!input.isAllTracks || !draft.expression.empty()) &&
             snapshot.revision() > library.changes().appliedRevision())
    {
      // Parent definitions and track metadata can reach storage before cached membership changes.
      input.errorMessage = i18n::requiredText(textCatalog, SharedMessageId::LibraryBusyTryAgain);
      previewRetry = library.changes().onChanged([this](rt::LibraryChangeSet const&) { refreshPreview(); });
    }
    else if (editor.mode() != ListEditorMode::NewPlaylist || !draft.expression.empty())
    {
      input.hasPreviewSource = true;
      input.matchCount = sourceRes->source().size();
    }

    auto const optError = input.hasPreviewSource ? sources.sourceError(*sourceRes) : std::nullopt;

    if (optError)
    {
      input.hasError = true;
      input.errorMessage = optError->message;
    }

    auto tracks = std::vector<std::string>{};

    if (input.hasPreviewSource && !uimodel::isSmartListLocalFilterRejected(draft.expression, input.hasError))
    {
      tracks = samplePreviewTracks(snapshot, sourceRes->source(), textCatalog);
    }

    // The ad-hoc cache is weak. Keep the previous lease through acquire so an unchanged filter can reuse it.
    optPreviewSource.reset();

    if (input.hasPreviewSource && !draft.expression.empty())
    {
      optPreviewSource.emplace(std::move(*sourceRes));
    }

    input.optSampleCount = tracks.size();
    editor.applyPreview(uimodel::makeSmartListEditorViewState(textCatalog, input),
                        std::move(tracks),
                        std::move(optParent).value_or(uimodel::SmartListParent{}));
    requestRefresh();
  }

  void ListAuthoringController::State::closeEditor()
  {
    cancelPreview();
    optPreviewSource.reset();
    optEditor.reset();
  }

  void ListAuthoringController::State::settleSubmission()
  {
    submissionPending = false;

    if (outputs.notifySubmittedWriteSettled)
    {
      outputs.notifySubmittedWriteSettled();
    }
  }

  bool ListAuthoringController::State::tryOpenNew(ListEditorMode const mode,
                                                  ListId const targetListId,
                                                  std::string expression)
  {
    expectCallbackExecutor();

    if (!canOpen())
    {
      return false;
    }

    auto baseline = rt::ListDraft{};
    baseline.parentId = uimodel::parentForNewSmartList(targetListId);
    baseline.expression = std::move(expression);
    installEditor(mode, std::move(baseline));
    return true;
  }

  void ListAuthoringController::State::installEditor(ListEditorMode const mode, rt::ListDraft baseline)
  {
    auto completionProvider = SmartListEditor::CompletionProvider{
      [completion = &completion](std::string_view const text, std::size_t const cursor)
      { return rt::QueryExpressionCompleter{*completion}.complete(text, cursor); }};

    optRenderedSize.reset();
    auto& editor = optEditor.emplace(textCatalog, mode, std::move(baseline), std::move(completionProvider));

    if (optMembership)
    {
      editor.setPlaylistSelection(optMembership->panel.selectionLabel);
    }

    refreshPreview();
  }

  void ListAuthoringController::State::completeSave(ListEditorMode const mode,
                                                    bool const cancelled,
                                                    Result<ListId> saveRes,
                                                    std::exception_ptr unexpected)
  {
    expectCallbackExecutor();

    // Bookkeeping clears before anything that can throw, so a failing
    // presentation cannot leave exit waiting for a write that already landed.
    settleSubmission();

    if (unexpected)
    {
      AO_FATAL_EXCEPTION(std::move(unexpected), "TUI List authoring save");
    }

    if (mode == ListEditorMode::NewPlaylist && !cancelled && saveRes && outputs.pinPlaylistOrder)
    {
      outputs.pinPlaylistOrder(*saveRes);
    }

    if (retired)
    {
      return;
    }

    if (cancelled)
    {
      presentSaveCancelled();
      return;
    }

    if (!saveRes)
    {
      presentFailure(saveRes.error().message);
      return;
    }

    presentSaved(mode, *saveRes);
  }

  void ListAuthoringController::State::presentSaveCancelled()
  {
    if (optEditor)
    {
      // The write never landed, so the draft stays exactly as it was and a
      // retry needs nothing more than the ordinary Save key.
      optEditor->setStatus(
        ListEditorStatus::Ready, std::string{i18n::requiredText(textCatalog, SharedMessageId::EditorOpenUnavailable)});
      requestRefresh();
      return;
    }

    postText(rt::NotificationSeverity::Warning, SharedMessageId::EditorOpenUnavailable);
  }

  void ListAuthoringController::State::presentFailure(std::string diagnostic)
  {
    if (optEditor)
    {
      // A failed save leaves the draft intact and a retry available, unlike
      // a track session, whose binding must be reloaded first.
      optEditor->setStatus(ListEditorStatus::Ready, std::move(diagnostic));
      requestRefresh();
      return;
    }

    post(rt::NotificationSeverity::Error, std::move(diagnostic));
  }

  void ListAuthoringController::State::presentSaved(ListEditorMode const mode, ListId const listId)
  {
    closeEditor();

    // A new List is shown at once, as the GTK sidebar selects it: the
    // created List on screen is the save's confirmation. An edit keeps the
    // workspace where the user was maintaining it.
    if (mode != ListEditorMode::Edit && outputs.openCreatedList)
    {
      outputs.openCreatedList(listId);
    }

    requestRefresh();
  }

  ListAuthoringController::ListAuthoringController(async::Runtime& runtime,
                                                   uimodel::LibraryEditing editing,
                                                   rt::TrackSourceCache& sources,
                                                   rt::CompletionService& completion,
                                                   rt::NotificationService& notifications,
                                                   i18n::MessageCatalog const& textCatalog,
                                                   Outputs outputs)
    : _statePtr{
        std::make_shared<State>(runtime, editing, sources, completion, notifications, textCatalog, std::move(outputs)),
      }
  {
  }

  ListAuthoringController::~ListAuthoringController()
  {
    // A submitted write keeps the shared State alive past this owner, so the
    // destructor drops the surfaces, preview work and borrowed callbacks
    // without dispatching or calling presentation code.
    _statePtr->retired = true;
    _statePtr->cancelPreview();
    _statePtr->optPreviewSource.reset();
    _statePtr->optEditor.reset();
    _statePtr->optDeleteConfirmation.reset();
    ++_statePtr->deleteGeneration;
    _statePtr->outputs = Outputs{};
  }

  bool ListAuthoringController::tryOpenNew(ListId const targetListId, std::string expression)
  {
    return _statePtr->tryOpenNew(ListEditorMode::New, targetListId, std::move(expression));
  }

  bool ListAuthoringController::tryOpenNewPlaylist(ListId const targetListId)
  {
    return _statePtr->tryOpenNew(ListEditorMode::NewPlaylist, targetListId, {});
  }

  bool ListAuthoringController::tryOpenEdit(ListId const targetListId)
  {
    auto& state = *_statePtr;
    state.expectCallbackExecutor();

    if (!state.canOpen())
    {
      return false;
    }

    auto const actions = uimodel::describeListActions(targetListId, false);

    if (!actions.canEdit)
    {
      state.postText(rt::NotificationSeverity::Warning, SharedMessageId::ListVirtualTarget);
      return false;
    }

    auto const snapshot = state.editing.library().snapshot();

    if (auto const optNode = snapshot.listNode(targetListId); optNode)
    {
      auto baseline = rt::ListDraft{};
      baseline.parentId = optNode->parentId;
      baseline.listId = targetListId;
      baseline.name = optNode->name;
      baseline.description = optNode->description;
      baseline.expression = optNode->expression;
      state.installEditor(ListEditorMode::Edit, std::move(baseline));
      return true;
    }

    state.postText(rt::NotificationSeverity::Warning, SharedMessageId::ListOpenUnavailable);
    return false;
  }

  SmartListEditor const* ListAuthoringController::activeEditor() const noexcept
  {
    return _statePtr->optEditor ? &*_statePtr->optEditor : nullptr;
  }

  ListDeleteConfirmation const* ListAuthoringController::activeDeleteConfirmation() const noexcept
  {
    return _statePtr->optDeleteConfirmation ? &*_statePtr->optDeleteConfirmation : nullptr;
  }

  ftxui::Element ListAuthoringController::activeModal(std::int32_t const terminalColumns,
                                                      std::int32_t const terminalRows) const
  {
    _statePtr->optRenderedSize = TerminalSize{.columns = terminalColumns, .rows = terminalRows};

    if (auto const* const panel = _statePtr->activePlaylistPanel(); panel != nullptr)
    {
      return panel->render(_statePtr->textCatalog, terminalColumns, terminalRows);
    }

    if (auto const* const editor = activeEditor(); editor != nullptr)
    {
      return editor->renderModal(terminalColumns, terminalRows);
    }

    if (auto const* const confirmation = activeDeleteConfirmation(); confirmation != nullptr)
    {
      return renderDeleteConfirmation(*confirmation, terminalColumns, terminalRows);
    }

    _statePtr->optRenderedSize.reset();
    return nullptr;
  }

  bool ListAuthoringController::isActive() const noexcept
  {
    return _statePtr->optEditor || _statePtr->optDeleteConfirmation || _statePtr->activePlaylistPanel() != nullptr;
  }

  bool ListAuthoringController::hasPendingSubmission() const noexcept
  {
    return _statePtr->submissionPending;
  }

  bool ListAuthoringController::tryHandleEvent(ftxui::Event const& event)
  {
    auto& state = *_statePtr;
    state.expectCallbackExecutor();

    if (!isActive())
    {
      return false;
    }

    auto const* panel = state.activePlaylistPanel();
    auto const editorPopup =
      state.optEditor && (state.optEditor->hasCompletion() || state.optEditor->isConfirmingDiscard());
    auto const activation =
      event.is_mouse() || event == ftxui::Event::CtrlS ||
      (event == ftxui::Event::Return && (panel != nullptr || state.optDeleteConfirmation || editorPopup)) ||
      (panel != nullptr && event == ftxui::Event::Character('o')) ||
      (state.optDeleteConfirmation && event == ftxui::Event::Character(' '));

    // FTXUI samples the paint size after building the component tree. The terminal can resize back before input.
    if (activation &&
        ((state.outputs.terminalSize && state.optRenderedSize != state.outputs.terminalSize()) ||
         (event.screen_ != nullptr &&
          state.optRenderedSize != TerminalSize{.columns = event.screen_->dimx(), .rows = event.screen_->dimy()})))
    {
      state.optRenderedSize.reset();
      state.requestRefresh();
      return true;
    }

    if (panel != nullptr)
    {
      handleMembershipEvent(event);
      return true;
    }

    if (state.optEditor)
    {
      std::ignore = state.optEditor->tryHandleEvent(event);
      serviceRequest();
      // An open editor answers for everything the terminal delivers, so the
      // workspace behind it never sees a key it would act on.
      return true;
    }

    if (state.optDeleteConfirmation)
    {
      handleDeleteConfirmationEvent(event);
      return true;
    }

    return false;
  }

  void ListAuthoringController::retire()
  {
    auto& state = *_statePtr;
    state.expectCallbackExecutor();

    state.retired = true;

    if (state.optEditor)
    {
      state.closeEditor();
    }

    state.optDeleteConfirmation.reset();

    if (!state.submissionPending)
    {
      state.optMembership.reset();
    }

    ++state.deleteGeneration;
  }

  async::Task<void> ListAuthoringController::runSaveAsync(std::shared_ptr<State> const statePtr,
                                                          ListEditorMode const mode,
                                                          async::Task<Result<ListId>> submission)
  {
    auto saveRes = Result<ListId>{};
    auto unexpected = std::exception_ptr{};
    bool cancelled = false;

    try
    {
      // State shares the event thread with TUI dispatch.
      co_await statePtr->runtime.resumeOnCallbackExecutorAsync();
      saveRes = co_await std::move(submission);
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
    statePtr->completeSave(mode, cancelled, std::move(saveRes), unexpected);
  }

  async::Task<void> ListAuthoringController::runPreviewDebounceAsync(async::Runtime* const runtime,
                                                                     std::shared_ptr<State> const statePtr,
                                                                     std::uint64_t const generation,
                                                                     std::stop_token const stopToken)
  {
    co_await runtime->sleepForAsync(kPreviewDebounceInterval, stopToken);
    co_await runtime->resumeOnCallbackExecutorAsync(stopToken);

    // A newer edit, a submission, or a closure already replaced this
    // generation, so its preview describes a draft nobody is looking at.
    if (generation != statePtr->previewGeneration || !statePtr->optEditor || statePtr->retired)
    {
      co_return;
    }

    statePtr->refreshPreview();
  }

  void ListAuthoringController::serviceRequest()
  {
    auto& state = *_statePtr;

    if (!state.optEditor)
    {
      return;
    }

    switch (auto const request = state.optEditor->takeRequest(); request)
    {
      case ListEditorRequest::None: return;
      case ListEditorRequest::Close:
        state.optMembership.reset();
        state.closeEditor();
        state.requestRefresh();
        return;
      case ListEditorRequest::Submit: submit(); return;
      case ListEditorRequest::PreviewChanged: schedulePreview(); return;
      case ListEditorRequest::PreviousParent:
      case ListEditorRequest::NextParent:
      {
        auto& editor = *state.optEditor;
        state.cancelPreview();
        editor.selectParent(
          adjacentParent(state.editing.library().snapshot(), editor, request == ListEditorRequest::NextParent));
        state.refreshPreview();
        return;
      }
    }
  }

  void ListAuthoringController::submit()
  {
    auto& state = *_statePtr;

    if (!state.optEditor || state.submissionPending)
    {
      return;
    }

    auto& editor = *state.optEditor;
    state.cancelPreview();

    // A fast Ctrl-S can beat the 200 ms debounce, so the last preview that
    // landed may judge older text in either direction. Recompute it from the
    // draft being saved before the gate decides, so the gate and the visible
    // state describe the same text; a refused save leaves the draft's own
    // diagnostic on screen.
    state.refreshPreview();

    if (!editor.viewState().canSubmit)
    {
      return;
    }

    if (state.optMembership)
    {
      submitMembership(false);
      return;
    }

    // The task is built here, from the draft the editor just reported, so
    // the coroutine that awaits it never has to reach for an editor that the
    // editor's own closure may already have released.
    auto const mode = editor.mode();
    auto submission = uimodel::saveListAsync(state.editing, editor.draft());
    editor.setStatus(ListEditorStatus::Submitting);
    state.submissionPending = true;
    state.requestRefresh();
    state.runtime.spawnLogged(runSaveAsync(_statePtr, mode, std::move(submission)), "TUI List authoring save");
  }

  void ListAuthoringController::schedulePreview()
  {
    auto& state = *_statePtr;

    state.cancelPreview();
    auto const generation = state.previewGeneration;
    state.previewTask = state.runtime.spawnCancellable(
      [runtime = &state.runtime, statePtr = _statePtr, generation](std::stop_token const stopToken)
      { return runPreviewDebounceAsync(runtime, statePtr, generation, stopToken); },
      "TUI List authoring preview");
  }
} // namespace ao::tui
