// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/ListAuthoringState.h"
#include "tui/shell/Render.h"
#include <ao/Contract.h>
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/OperationCancelled.h>
#include <ao/async/Runtime.h>
#include <ao/async/Task.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/ListNode.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/library/list/ListActions.h>
#include <ao/uimodel/library/list/ListAuthoring.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui
{
  namespace
  {
    using i18n::MessageId;

    /// Removed Lists a delete confirmation names before counting the rest.
    constexpr std::size_t kDeleteEntryRowLimit = 6;
    /// Referencing Lists the tag warning names before counting the rest.
    constexpr std::size_t kReferenceNameLimit = 2;
    /// Column budget for one referenced List name inside the tag warning.
    constexpr std::int32_t kReferenceNameColumns = 24;

    bool hasListChildren(rt::LibrarySnapshot const& snapshot, ListId const listId)
    {
      return std::ranges::any_of(
        snapshot.lists(), [listId](rt::ListNode const& node) { return node.parentId == listId; });
    }

    /// Appends @p value wrapped to @p columns, one element per row, keeping
    /// the shared text's own line breaks and blank lines, so the modal can
    /// count exactly the rows it lays out.
    void appendWrappedRows(ftxui::Elements& body,
                           std::string_view const value,
                           std::int32_t const columns,
                           ftxui::Decorator const& decorator = ftxui::nothing)
    {
      for (auto const& row : wrapCellText(value, std::max(1, columns)))
      {
        body.push_back(ftxui::text(row) | decorator);
      }
    }
  } // namespace

  void ListAuthoringController::State::presentDeletePreview(Result<rt::DeleteListSubtreeReply> previewRes)
  {
    expectCallbackExecutor();
    AO_INVARIANT(optDeleteConfirmation, "A landing List deletion preview must have its confirmation");
    AO_INVARIANT(!previewRes->deletedLists.empty(), "A successful List deletion preview must contain its root List");

    auto const& preview = previewRes->deletedLists.front();
    auto& confirmation = *optDeleteConfirmation;

    if (confirmation.includeDescendants)
    {
      confirmation.deletedListNames.reserve(previewRes->deletedLists.size());

      for (auto const& list : previewRes->deletedLists)
      {
        confirmation.deletedListNames.push_back(list.name);
      }
    }
    else
    {
      confirmation.question = uimodel::formatListDeletionQuestion(textCatalog, preview);
    }

    if (auto const& optImpact = preview.optTagImpact; optImpact)
    {
      // The warning names a bounded window of references and counts the
      // rest; the renderer then wraps it and counts the rows it takes.
      auto references = std::string{};
      auto const referenceCount = optImpact->otherListReferences.size();

      for (std::size_t index = 0; index < referenceCount; ++index)
      {
        if (!references.empty())
        {
          references.append(", ");
        }

        if (index >= kReferenceNameLimit)
        {
          references.append(i18n::requiredFormat(
            textCatalog, MessageId::TuiListDeleteMore, {{"count", referenceCount - kReferenceNameLimit}}));
          break;
        }

        references.append(ellipsizeToCellWidth(optImpact->otherListReferences[index].name, kReferenceNameColumns));
      }

      auto cleanup = uimodel::describeListDeletionCleanup(textCatalog, *optImpact, references);
      confirmation.tagImpactQuestion = std::move(cleanup.question);
      confirmation.tagReferencesWarning = std::move(cleanup.referencesWarning);
    }

    // The question can be answered only once this filled state has been
    // drawn; the renderer arms the keys.
    confirmation.previewReady = true;
    confirmationKeysReady = false;
    requestRefresh();
  }

  void ListAuthoringController::State::completeDeletion(bool const cancelled,
                                                        Result<rt::DeleteListSubtreeReply> deleteRes,
                                                        std::exception_ptr unexpected)
  {
    expectCallbackExecutor();

    settleSubmission();

    if (unexpected)
    {
      AO_FATAL_EXCEPTION(std::move(unexpected), "TUI List deletion");
    }

    if (retired)
    {
      return;
    }

    if (cancelled)
    {
      if (optDeleteConfirmation)
      {
        // The deletion never landed, so the question returns to its
        // answerable state rather than claiming anything was removed.
        optDeleteConfirmation->deleting = false;
        postText(rt::NotificationSeverity::Warning, MessageId::TuiListDeleteCancelled);
        requestRefresh();
      }

      return;
    }

    optDeleteConfirmation.reset();

    if (!deleteRes)
    {
      post(rt::NotificationSeverity::Error, deleteRes.error().message);
      requestRefresh();
      return;
    }

    // The published change set retires the deleted List's presentation
    // entry and rebuilds navigation; nothing else is claimed here.
    requestRefresh();
  }

  bool ListAuthoringController::tryDelete(ListId const targetListId)
  {
    auto& state = *_statePtr;
    state.expectCallbackExecutor();

    if (state.retired || state.optEditor || state.optDeleteConfirmation || state.submissionPending)
    {
      return false;
    }

    auto const snapshot = state.editing.library().snapshot();
    auto const actions = uimodel::describeListActions(targetListId, hasListChildren(snapshot, targetListId));

    if (!actions.canDelete && !actions.canDeleteSubtree)
    {
      state.postText(rt::NotificationSeverity::Warning, MessageId::TuiListVirtualTarget);
      return false;
    }

    // A List with descendants is deleted as its subtree; the preview and the
    // confirmation both describe exactly that scope.
    auto const includeDescendants = actions.canDeleteSubtree;
    auto previewTask = uimodel::previewListDeletionAsync(state.editing, targetListId, includeDescendants);

    // The confirmation owns input from this moment, not from the preview's
    // arrival: a key typed while the runtime is still answering can neither
    // reach the workspace behind it nor confirm a question nobody has seen.
    auto confirmation = ListDeleteConfirmation{};
    confirmation.listId = targetListId;
    confirmation.includeDescendants = includeDescendants;
    confirmation.title = i18n::requiredText(state.textCatalog, uimodel::listDeletionLabels(includeDescendants).title);
    state.optDeleteConfirmation.emplace(std::move(confirmation));
    // A new question starts unarmed for keys and pointer alike: nothing
    // drawn for an earlier question can answer this one.
    state.confirmationKeysReady = false;
    state.confirmationMouseReady = false;
    state.confirmationMouseBindings.clear();
    auto const generation = ++state.deleteGeneration;
    state.runtime.spawnLogged(
      runDeletePreviewAsync(_statePtr, generation, std::move(previewTask)), "TUI List deletion preview");
    state.requestRefresh();
    return true;
  }

  async::Task<void> ListAuthoringController::runDeletePreviewAsync(
    std::shared_ptr<State> const statePtr,
    std::uint64_t const generation,
    async::Task<Result<rt::DeleteListSubtreeReply>> preview)
  {
    auto previewRes = Result<rt::DeleteListSubtreeReply>{};
    auto unexpected = std::exception_ptr{};
    bool cancelled = false;

    try
    {
      co_await statePtr->runtime.resumeOnCallbackExecutorAsync();
      previewRes = co_await std::move(preview);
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

    if (unexpected)
    {
      AO_FATAL_EXCEPTION(std::move(unexpected), "TUI List deletion preview");
    }

    // A retired controller, a cancelled or replaced confirmation, and a
    // cancelled preview all leave nothing waiting for this answer.
    if (statePtr->retired || generation != statePtr->deleteGeneration || !statePtr->optDeleteConfirmation)
    {
      co_return;
    }

    if (cancelled || !previewRes)
    {
      // Nothing can be asked without a preview, so the waiting question
      // closes; a runtime failure reports its own wording.
      statePtr->optDeleteConfirmation.reset();

      if (!cancelled)
      {
        statePtr->post(rt::NotificationSeverity::Error, previewRes.error().message);
      }

      statePtr->requestRefresh();
      co_return;
    }

    statePtr->presentDeletePreview(std::move(previewRes));
  }

  async::Task<void> ListAuthoringController::runDeleteAsync(std::shared_ptr<State> const statePtr,
                                                            async::Task<Result<rt::DeleteListSubtreeReply>> deletion)
  {
    auto deleteRes = Result<rt::DeleteListSubtreeReply>{};
    auto unexpected = std::exception_ptr{};
    bool cancelled = false;

    try
    {
      co_await statePtr->runtime.resumeOnCallbackExecutorAsync();
      deleteRes = co_await std::move(deletion);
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
    statePtr->completeDeletion(cancelled, std::move(deleteRes), unexpected);
  }

  void ListAuthoringController::handleDeleteConfirmationEvent(ftxui::Event const& event)
  {
    auto& state = *_statePtr;

    // The caller routes here only while a confirmation exists, but the flow
    // owns its own guard so a raced reset cannot dereference absence.
    if (!state.optDeleteConfirmation)
    {
      return;
    }

    auto& confirmation = *state.optDeleteConfirmation;

    // A deletion in flight cannot be confirmed twice or cancelled, so the
    // question stays visible and inert until its result arrives.
    if (confirmation.deleting)
    {
      return;
    }

    if (event.is_mouse())
    {
      auto mouseEvent = event;
      auto const& mouse = mouseEvent.mouse();

      if (!isLeftPress(mouse) || !std::exchange(state.confirmationMouseReady, false))
      {
        return;
      }

      if (auto const optEvent = state.confirmationMouseBindings.eventAt(mouse); optEvent)
      {
        state.confirmationMouseBindings.clear();
        handleDeleteConfirmationEvent(*optEvent);
      }

      return;
    }

    state.confirmationMouseReady = false;

    if (event == ftxui::Event::Escape)
    {
      // Cancelling while the preview runs leaves its late answer unmatched.
      state.optDeleteConfirmation.reset();
      ++state.deleteGeneration;
      state.requestRefresh();
      return;
    }

    // Only Escape answers a question that is still being prepared, and only a
    // question already drawn in full can be confirmed or toggled.
    if (!confirmation.previewReady || !state.confirmationKeysReady)
    {
      return;
    }

    if (event == ftxui::Event::Return)
    {
      auto const listId = confirmation.listId;
      auto const includeDescendants = confirmation.includeDescendants;
      auto options = rt::DeleteListOptions{};
      options.removeWritableTagFromTracks = confirmation.removeWritableTag;

      // The task is built before the in-flight flag is armed, so a refused
      // spawn can never leave a pending write nobody settles.
      auto deletion = uimodel::deleteListAsync(state.editing, listId, includeDescendants, options);
      confirmation.deleting = true;
      state.submissionPending = true;
      state.requestRefresh();
      state.runtime.spawnLogged(runDeleteAsync(_statePtr, std::move(deletion)), "TUI List deletion");
      return;
    }

    if (event == ftxui::Event::Character(" "))
    {
      if (!confirmation.tagImpactQuestion.empty())
      {
        confirmation.removeWritableTag = !confirmation.removeWritableTag;
        state.requestRefresh();
      }

      return;
    }
  }

  std::string ListAuthoringController::buildSubtreeEntries(ListDeleteConfirmation const& confirmation,
                                                           std::ptrdiff_t const entryBudget,
                                                           std::int32_t const entryColumns) const
  {
    using i18n::MessageId;

    auto const& state = *_statePtr;

    // The subtree question names its entries inside the shared pattern, so
    // the modal owns how many fit: a bounded leading window, one localized
    // count line for the rest, and never more rows than the terminal can
    // hold together with the question and its footer.
    auto const budget = static_cast<std::size_t>(std::max<std::ptrdiff_t>(1, entryBudget));
    auto visible = std::min(confirmation.deletedListNames.size(), kDeleteEntryRowLimit);
    auto hidden = confirmation.deletedListNames.size() - visible;

    if (auto const entryRows = visible + (hidden > 0 ? 1 : 0); entryRows > budget)
    {
      auto const excess = entryRows - budget;
      visible = visible > excess ? visible - excess : 0;
      hidden = confirmation.deletedListNames.size() - visible;
    }

    auto entries = std::string{};

    for (std::size_t index = 0; index < visible; ++index)
    {
      if (!entries.empty())
      {
        entries.append("\n");
      }

      entries.append("• ").append(ellipsizeToCellWidth(confirmation.deletedListNames[index], entryColumns));
    }

    if (hidden > 0)
    {
      if (!entries.empty())
      {
        entries.append("\n");
      }

      entries.append(i18n::requiredFormat(state.textCatalog, MessageId::TuiListDeleteMore, {{"count", hidden}}));
    }

    return entries;
  }

  ftxui::Elements ListAuthoringController::renderDeleteQuestion(ListDeleteConfirmation const& confirmation,
                                                                std::int32_t const columns,
                                                                std::int32_t const rowBudget) const
  {
    using namespace ftxui;

    auto& state = *_statePtr;
    auto rows = Elements{};

    if (!confirmation.previewReady)
    {
      // The runtime is still answering, and the question has nothing
      // truthful to say about the scope yet.
      rows.push_back(text(kCellEllipsis) | style::muted());
      return rows;
    }

    // The tag offer and the reference warning are laid out first, because the
    // subtree entries are the part a short terminal can afford to shorten.
    auto tagRows = Elements{};

    if (!confirmation.tagImpactQuestion.empty())
    {
      auto const marker = std::string{confirmation.removeWritableTag ? "[x] " : "[ ] "};
      auto const markerColumns = cellWidth(marker);
      auto const lines = wrapCellText(confirmation.tagImpactQuestion, std::max(1, columns - markerColumns));
      tagRows.push_back(text(""));

      for (std::size_t index = 0; index < lines.size(); ++index)
      {
        tagRows.push_back(hbox({
          text(index == 0 ? marker : std::string(static_cast<std::size_t>(markerColumns), ' ')) | bold,
          text(lines[index]),
        }));
      }
    }

    if (!confirmation.tagReferencesWarning.empty())
    {
      tagRows.push_back(text(""));
      appendWrappedRows(tagRows, confirmation.tagReferencesWarning, columns, style::warning());
    }

    if (confirmation.includeDescendants)
    {
      auto const questionFor = [&](std::string const& entries)
      {
        return uimodel::formatListSubtreeDeletionQuestion(
          state.textCatalog, confirmation.deletedListNames.size(), entries);
      };

      // The shared pattern's own lines around its entries, measured with one
      // empty entry row standing in for the list.
      auto const surroundingRows = static_cast<std::int32_t>(wrapCellText(questionFor({}), columns).size()) - 1;
      auto const entryBudget = rowBudget - surroundingRows - static_cast<std::int32_t>(tagRows.size());
      appendWrappedRows(rows, questionFor(buildSubtreeEntries(confirmation, entryBudget, columns - 2)), columns);
    }
    else
    {
      appendWrappedRows(rows, confirmation.question, columns);
    }

    for (auto& rowPtr : tagRows)
    {
      rows.push_back(std::move(rowPtr));
    }

    return rows;
  }

  ftxui::Element ListAuthoringController::renderDeleteConfirmation(ListDeleteConfirmation const& confirmation,
                                                                   std::int32_t const terminalColumns,
                                                                   std::int32_t const terminalRows) const
  {
    using namespace ftxui;

    auto& state = *_statePtr;
    state.confirmationMouseBindings.clear();
    state.confirmationMouseReady = true;
    // Drawing the filled question is what makes it answerable by key.
    state.confirmationKeysReady = confirmation.previewReady;

    // The popover keeps one cleared cell around itself, the same halo the
    // command palette uses, so the workspace's borders never join its own.
    auto const panelColumns = std::max(1, std::min(terminalColumns - 2, std::clamp(terminalColumns - 4, 60, 80)));
    auto const bodyColumns = std::max(1, style::popupPanelBodyColumns(panelColumns));
    auto const availableRows = std::max(1, terminalRows - 2);
    // Border, the spacer above the footer, and the footer itself.
    constexpr std::int32_t kChromeRows = 4;

    auto questionRows = renderDeleteQuestion(confirmation, bodyColumns, availableRows - kChromeRows);
    auto footer = Elements{};

    if (confirmation.deleting)
    {
      footer.push_back(text(i18n::requiredText(state.textCatalog, MessageId::TuiListStatusDeleting)) | bold);
    }
    else
    {
      if (confirmation.previewReady)
      {
        // The destructive answer carries the danger color, and Escape is named
        // for what it does: nothing is deleted.
        footer.push_back(state.confirmationMouseBindings.bind(
          style::shortcutChip("Enter",
                              i18n::requiredText(state.textCatalog,
                                                 uimodel::listDeletionLabels(confirmation.includeDescendants).action)) |
            style::danger(),
          Event::Return));
        footer.push_back(style::mutedSeparator());

        if (!confirmation.tagImpactQuestion.empty())
        {
          footer.push_back(state.confirmationMouseBindings.bind(
            style::shortcutChip("Space", i18n::requiredText(state.textCatalog, MessageId::TuiEditorHintToggle)),
            Event::Character(" ")));
          footer.push_back(style::mutedSeparator());
        }
      }

      footer.push_back(state.confirmationMouseBindings.bind(
        style::shortcutChip("Esc", i18n::requiredText(state.textCatalog, MessageId::TuiEditorHintCancel)),
        Event::Escape));
    }

    // The question shrinks before the footer does, so the answer keys stay
    // on screen even when a tiny terminal cannot show the whole question.
    auto panelPtr = style::popupPanel(confirmation.title,
                                      vbox({
                                        vbox(std::move(questionRows)) | yframe | yflex_shrink,
                                        text(""),
                                        hbox(std::move(footer)),
                                      })) |
                    size(WIDTH, EQUAL, panelColumns) | size(HEIGHT, LESS_THAN, availableRows);

    return centerPopover(std::move(panelPtr));
  }
} // namespace ao::tui
