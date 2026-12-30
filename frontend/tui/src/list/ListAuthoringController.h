// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Task.h>
#include <ao/rt/ListMutation.h>
#include <ao/uimodel/library/LibraryEditing.h>
#include <ao/uimodel/library/track/TrackAuthoringSessions.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/node.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::async
{
  class Runtime;
}

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::rt
{
  class CompletionService;
  class NotificationService;
  class TextOrderingPolicy;
  class TrackSourceCache;
}

namespace ao::tui
{
  class SmartListEditor;
  struct TrackSelection;
  enum class ListEditorMode : std::uint8_t;

  struct ListDeleteConfirmation final
  {
    ListId listId = kInvalidListId;
    bool includeDescendants = false;
    std::string title{};
    /// The single-List question, localized; a subtree question is rendered
    /// from @ref deletedListNames instead.
    std::string question{};
    /// Every removed List's name, in deletion-preview order; the subtree
    /// question renders a bounded leading window of these.
    std::vector<std::string> deletedListNames{};
    /// The tag-removal offer; empty when the preview reported no writable membership tag.
    std::string tagImpactQuestion{};
    /// The shared warning about other Lists referencing that tag; empty when none do.
    std::string tagReferencesWarning{};
    /// Whether the user asked to also remove the writable tag from its tracks.
    bool removeWritableTag = false;
    /// The runtime preview landed and filled the question; until then only Escape answers.
    bool previewReady = false;
    /// A deletion was admitted and is settling; every further input is consumed.
    bool deleting = false;
  };

  /**
   * @brief Owns the terminal shell's single Saved-List authoring flow.
   *
   * Opening, preview recomputation, submission bookkeeping, and retirement all
   * run on the callback executor, the same serialized lane as TUI event
   * dispatch. The controller drafts one List definition at a time: `new` and
   * `edit` install a modal editor over a coherent snapshot read, while
   * `delete` installs its confirmation at once and fills the bounded question
   * when the runtime preview lands, so no input reaches the workspace between
   * the command and the answer.
   *
   * A submitted write outlives the surface that started it, which
   * is what lets exit wait for it: @ref hasPendingSubmission stays true until
   * the write settles, whether or not anything is still on screen.
   */
  class ListAuthoringController final
  {
  public:
    struct TerminalSize final
    {
      std::int32_t columns = 0;
      std::int32_t rows = 0;

      bool operator==(TerminalSize const&) const = default;
    };

    struct Outputs final
    {
      std::function<void()> requestRefresh;
      /// Reports one submitted write settling, for the graceful-exit gate.
      std::function<void()> notifySubmittedWriteSettled{};
      /// Runs on successful Playlist creation, even if graceful exit has retired the editor.
      std::function<void(ListId)> pinPlaylistOrder{};
      std::function<void(ListId)> openCreatedList{};
      std::function<Result<>(ListId, std::span<TrackId const>)> openPlaylist{};
      std::function<rt::TextOrderingPolicy const*()> textOrderingPolicy{};
      std::function<TerminalSize()> terminalSize{};
    };

    ListAuthoringController(async::Runtime& runtime,
                            uimodel::LibraryEditing editing,
                            rt::TrackSourceCache& sources,
                            rt::CompletionService& completion,
                            rt::NotificationService& notifications,
                            i18n::MessageCatalog const& textCatalog,
                            Outputs outputs);

    ListAuthoringController(ListAuthoringController const&) = delete;
    ListAuthoringController& operator=(ListAuthoringController const&) = delete;
    ListAuthoringController(ListAuthoringController&&) = delete;
    ListAuthoringController& operator=(ListAuthoringController&&) = delete;

    ~ListAuthoringController();

    /**
     * @brief Opens a new-List editor whose parent derives from @p targetListId.
     *
     * A virtual target parents at the library root. The initial expression
     * belongs to the clean draft, so dismissing it needs no confirmation.
     */
    bool tryOpenNew(ListId targetListId, std::string expression = {});
    bool tryOpenNewPlaylist(ListId targetListId);
    bool tryOpenMembership(uimodel::ListMembershipOperation operation, ListId sourceListId, TrackSelection selection);
    std::string membershipHint(uimodel::ListMembershipOperation operation,
                               ListId sourceListId,
                               bool hasSelection) const;

    bool tryOpenEdit(ListId targetListId);

    /**
     * @brief Starts the deletion flow for @p targetListId with a runtime preview.
     *
     * A virtual target is refused through the notification feed. The
     * confirmation surface is installed at once and owns input while the
     * preview runs; it can be confirmed only after the landed preview has
     * been rendered, so no keystroke typed before the question was visible
     * can answer it.
     */
    bool tryDelete(ListId targetListId);

    /// The editor to render and route input to, or null when none is installed.
    SmartListEditor const* activeEditor() const noexcept;
    /// The delete flow's confirmation, or null when no deletion is being confirmed.
    ListDeleteConfirmation const* activeDeleteConfirmation() const noexcept;
    /// The active surface's modal element, or null when nothing is on screen.
    ftxui::Element activeModal(std::int32_t terminalColumns, std::int32_t terminalRows) const;
    /// Whether any authoring surface is on screen and owns input.
    bool isActive() const noexcept;
    /// Whether a submitted write is still settling, surface visible or not.
    bool hasPendingSubmission() const noexcept;

    /// Routes @p event to the open surface; reports false when none is open.
    bool tryHandleEvent(ftxui::Event const& event);

    /// Closes any open surface without waiting for a submitted write to settle.
    void retire();

  private:
    struct State;

    static async::Task<void> runSaveAsync(std::shared_ptr<State> statePtr,
                                          ListEditorMode mode,
                                          async::Task<Result<ListId>> submission);
    static async::Task<void> runDeletePreviewAsync(std::shared_ptr<State> statePtr,
                                                   std::uint64_t generation,
                                                   async::Task<Result<rt::DeleteListSubtreeReply>> preview);
    static async::Task<void> runDeleteAsync(std::shared_ptr<State> statePtr,
                                            async::Task<Result<rt::DeleteListSubtreeReply>> deletion);
    static async::Task<void> runPreviewDebounceAsync(async::Runtime* runtime,
                                                     std::shared_ptr<State> statePtr,
                                                     std::uint64_t generation,
                                                     std::stop_token stopToken);

    /// Acts on whatever the editor asked for during the last event.
    void serviceRequest();
    void submit();
    void schedulePreview();
    void handleMembershipEvent(ftxui::Event const& event);
    void submitMembership(bool confirmed);
    void handleDeleteConfirmationEvent(ftxui::Event const& event);
    /// The bounded entry text of the subtree question: leading names, one
    /// localized count line for the rest, and never more rows than @p entryBudget.
    std::string buildSubtreeEntries(ListDeleteConfirmation const& confirmation,
                                    std::ptrdiff_t entryBudget,
                                    std::int32_t entryColumns) const;
    /// The confirmation's question, tag offer, and warning, wrapped to @p columns
    /// and shortened to @p rowBudget rows through the subtree entry window.
    ftxui::Elements renderDeleteQuestion(ListDeleteConfirmation const& confirmation,
                                         std::int32_t columns,
                                         std::int32_t rowBudget) const;
    ftxui::Element renderDeleteConfirmation(ListDeleteConfirmation const& confirmation,
                                            std::int32_t terminalColumns,
                                            std::int32_t terminalRows) const;

    std::shared_ptr<State> _statePtr;
  };
} // namespace ao::tui
