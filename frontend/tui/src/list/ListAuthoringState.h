// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/common/MouseBindings.h"
#include "tui/list/ListAuthoringController.h"
#include "tui/list/SmartListEditor.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/async/Subscription.h>
#include <ao/i18n/MessageRef.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/NotificationState.h>
#include <ao/rt/source/TrackSourceLease.h>
#include <ao/uimodel/library/LibraryEditing.h>

#include <cstdint>
#include <exception>
#include <optional>
#include <source_location>
#include <string>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::rt
{
  class CompletionService;
  class NotificationService;
  class TrackSourceCache;
}

namespace ao::tui
{
  struct ListAuthoringController::State final
  {
    State(async::Runtime& runtimeIn,
          uimodel::LibraryEditing editingIn,
          rt::TrackSourceCache& sourcesIn,
          rt::CompletionService& completionIn,
          rt::NotificationService& notificationsIn,
          i18n::MessageCatalog const& textCatalogIn,
          Outputs outputsIn);

    void expectCallbackExecutor(std::source_location location = std::source_location::current()) const;
    void post(rt::NotificationSeverity severity, std::string message);
    void postText(rt::NotificationSeverity severity, i18n::SharedMessageId id);
    void requestRefresh() const;
    void cancelPreview();
    void refreshPreview();
    /// Takes the editor away, keeping a submitted write's settlement path intact.
    void closeEditor();
    void settleSubmission();
    bool tryOpenNew(ListEditorMode mode, ListId targetListId, std::string expression);
    void installEditor(ListEditorMode mode, rt::ListDraft baseline);
    /// Reports the terminal result of one submitted save, on the callback executor.
    void completeSave(ListEditorMode mode, bool cancelled, Result<ListId> saveRes, std::exception_ptr unexpected);
    void presentSaveCancelled();
    void presentFailure(std::string diagnostic);
    void presentSaved(ListEditorMode mode, ListId listId);
    void presentDeletePreview(Result<rt::DeleteListSubtreeReply> previewRes);
    /// Reports the terminal result of one submitted deletion, on the callback executor.
    void completeDeletion(bool cancelled, Result<rt::DeleteListSubtreeReply> deleteRes, std::exception_ptr unexpected);

    async::Runtime& runtime;
    uimodel::LibraryEditing editing;
    rt::TrackSourceCache& sources;
    rt::CompletionService& completion;
    rt::NotificationService& notifications;
    i18n::MessageCatalog const& textCatalog;
    Outputs outputs;
    std::optional<SmartListEditor> optEditor{};
    std::optional<ListDeleteConfirmation> optDeleteConfirmation{};
    bool submissionPending = false;
    std::uint64_t previewGeneration = 0;
    /// Names the deletion preview the open confirmation waits for; a
    /// cancelled or replaced confirmation leaves its late preview unmatched.
    std::uint64_t deleteGeneration = 0;
    async::TaskHandle previewTask{};
    async::Subscription previewRetry{};
    std::optional<rt::TrackSourceLease> optPreviewSource{};
    mutable MouseBindings confirmationMouseBindings;
    mutable bool confirmationMouseReady = false;
    /// Set once the filled question has been rendered, so a key typed before it was visible cannot confirm it.
    mutable bool confirmationKeysReady = false;
    bool retired = false;
  };
} // namespace ao::tui
