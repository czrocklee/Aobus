// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/common/CompletionPopup.h"
#include "tui/common/MouseBindings.h"
#include "tui/common/TextFieldModel.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/uimodel/library/list/SmartListEditing.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/screen/box.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::tui
{
  enum class ListEditorMode : std::uint8_t
  {
    New,
    NewPlaylist,
    Edit,
  };

  enum class ListEditorStatus : std::uint8_t
  {
    /// A valid draft can be submitted; a prior failure's diagnostic may still show.
    Ready,
    /// A submission is in flight; repeated submit and close are consumed.
    Submitting,
  };

  /// What the editor asked its owner for, taken exactly once.
  enum class ListEditorRequest : std::uint8_t
  {
    None,
    Close,
    Submit,
    PreviewChanged,
    PreviousParent,
    NextParent,
  };

  /**
   * @brief The centered modal Saved-List editor for one drafted definition.
   *
   * The editor owns the draft and routes input. The controller resolves the
   * parent and recomputes submission eligibility from a live track source.
   */
  class SmartListEditor final
  {
  public:
    using CompletionProvider = std::function<std::optional<rt::CompletionResult>(std::string_view, std::size_t)>;

    SmartListEditor(i18n::MessageCatalog textCatalog,
                    ListEditorMode mode,
                    rt::ListDraft baseline,
                    CompletionProvider completionProvider = {});

    ListEditorMode mode() const noexcept { return _mode; }
    void setPlaylistSelection(std::string label);
    ListId parentListId() const noexcept { return _parentId; }
    void selectParent(ListId id);
    ListId editListId() const noexcept { return _baseline.listId; }
    bool isDirty() const noexcept;
    /// The footer checks required fields even while the preview is debounced.
    bool canSubmit() const noexcept;
    bool hasCompletion() const noexcept { return _optActiveCompletion.has_value(); }

    ListEditorStatus status() const noexcept { return _status; }
    std::string const& diagnostic() const noexcept { return _diagnostic; }
    /// Moves to @p status, replacing any diagnostic the previous status displayed.
    void setStatus(ListEditorStatus status, std::string diagnostic = {});
    bool isConfirmingDiscard() const noexcept { return _confirmingDiscard; }

    /// Consumes the pending owner request; a second call reports None.
    ListEditorRequest takeRequest() noexcept;

    rt::ListDraft draft() const;

    uimodel::SmartListEditorViewState const& viewState() const noexcept { return _viewState; }
    std::vector<std::string> const& previewTracks() const noexcept { return _previewTracks; }
    void applyPreview(uimodel::SmartListEditorViewState viewState,
                      std::vector<std::string> previewTracks,
                      uimodel::SmartListParent parent = {});

    /// Consumes @p event; an active editor answers for every key the terminal delivers.
    bool tryHandleEvent(ftxui::Event const& event);
    ftxui::Element render() const;
    ftxui::Element renderModal(std::int32_t terminalColumns, std::int32_t terminalRows) const;

  private:
    static constexpr std::size_t kNameField = 0;
    static constexpr std::size_t kDescriptionField = 1;
    static constexpr std::size_t kExpressionField = 2;
    static constexpr std::size_t kParentField = kExpressionField + 1;
    static constexpr std::size_t kFieldCount = kParentField + 1;

    struct FieldRow final
    {
      i18n::SharedMessageId labelId;
      TextFieldModel input{};
      /// Muted guidance shown while the field is empty.
      std::optional<i18n::MessageRef> optPlaceholderId{};
    };

    bool needsMembershipTag() const noexcept;
    bool isPlaylistTargetVisible() const;
    std::string localExpression() const;
    void moveField(std::int32_t delta);
    /// The Inherited and Effective rows, shown only under a filtered parent,
    /// each held to one row of @p bodyColumns columns.
    ftxui::Element renderInheritedRows(std::int32_t bodyColumns) const;
    void noteFieldEdited();
    bool canComplete() const noexcept;
    void maybeTriggerCompletion(bool explicitRequest);
    bool tryHandleCompletionEvent(ftxui::Event const& event);
    void acceptSelectedCompletion();
    bool tryHandleDiscardConfirmation(ftxui::Event const& event);
    void closeCompletion();
    void handleFieldEvent(ftxui::Event const& event);
    void handleMouse(ftxui::Mouse const& mouse);
    std::int32_t labelColumns() const;

    ftxui::Element renderFieldRow(std::size_t index) const;
    ftxui::Element renderParentRow(std::int32_t bodyColumns) const;
    /// Renders the frame whose body fits @p bodyRows rows and whose wrapped
    /// footer text fits @p bodyColumns columns.
    ftxui::Element renderFrame(std::int32_t bodyRows, std::int32_t bodyColumns) const;
    /// The body shows every fixed row and as many preview tracks as @p rowBudget
    /// leaves, each single-row value held to @p bodyColumns columns.
    ftxui::Element renderBody(std::int32_t rowBudget, std::int32_t bodyColumns) const;
    ftxui::Element renderFooter(std::int32_t bodyColumns) const;
    /// The rows @ref renderFooter lays out at @p bodyColumns.
    std::int32_t footerRows(std::int32_t bodyColumns) const;
    /// The footer's wrapped notice: the discard prompt or the last diagnostic, empty when neither shows.
    std::string footerNotice() const;

    i18n::MessageCatalog _textCatalog;
    rt::ListDraft _baseline;
    ListEditorMode _mode = ListEditorMode::New;
    ListId _parentId;
    uimodel::SmartListParent _parent{};
    std::array<FieldRow, kParentField> _fields;
    bool _membershipTagEdited = false;
    std::string _playlistSelection{};
    std::size_t _focusedField = kNameField;
    CompletionProvider _completionProvider;
    std::optional<rt::CompletionResult> _optActiveCompletion{};
    CompletionPopupSelection _completionSelection{};
    uimodel::SmartListEditorViewState _viewState{};
    std::vector<std::string> _previewTracks{};
    ListEditorStatus _status = ListEditorStatus::Ready;
    ListEditorRequest _request = ListEditorRequest::None;
    std::string _diagnostic{};
    bool _confirmingDiscard = false;
    mutable bool _mouseReady = false;
    mutable ftxui::Box _bodyBox = kEmptyMouseBox;
    mutable ftxui::Box _playlistSelectionBox = kEmptyMouseBox;
    mutable MouseBindings _mouseBindings;
    mutable std::vector<ftxui::Box> _rowBoxes;
    mutable std::vector<ftxui::Box> _inputBoxes;
    mutable std::vector<ftxui::Box> _candidateBoxes;
  };
} // namespace ao::tui
