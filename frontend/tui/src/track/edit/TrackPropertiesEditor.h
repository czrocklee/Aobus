// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include "tui/common/MouseBindings.h"
#include "tui/track/TrackSelection.h"
#include "tui/track/edit/TrackCreditsEditor.h"
#include "tui/track/edit/TrackMetadataEditor.h"
#include "tui/track/edit/TrackTagEditor.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/rt/TrackMutation.h>
#include <ao/uimodel/library/property/TrackPropertiesFormModel.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/screen/box.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace ftxui
{
  class Node;
  using Element = std::shared_ptr<Node>;
} // namespace ftxui

namespace ao::tui
{
  /**
   * @brief One captured edit target, named well enough to review before saving.
   *
   * The identity is copied out of the preparing snapshot so the editor holds no
   * library row, borrowed field value, or live selection span for as long as it
   * is open.
   */
  struct TrackEditorTarget final
  {
    TrackId id = kInvalidTrackId;
    std::string title{};
    std::string path{};
  };

  struct TrackEditorPreparation final
  {
    std::vector<TrackEditorTarget> targets{};
    TrackSelectionScope scope = TrackSelectionScope::Focused;
    /// Captured count and aggregate fields; tags-only preparation omits the fields, not the count.
    uimodel::TrackPropertiesFormModel baseline;
    /// Per-tag counts on the captured tracks: tag and how many tracks carry it.
    std::vector<std::pair<std::string, std::size_t>> tagCounts{};
    /// Tags the library knows that no captured track carries, most frequent first.
    std::vector<std::string> tagSuggestions{};
  };

  enum class TrackEditorMode : std::uint8_t
  {
    Properties,
    Tags,
  };

  enum class TrackEditorTab : std::uint8_t
  {
    Metadata,
    Tags,
    Properties,
    Tracks,
  };

  enum class TrackEditorStatus : std::uint8_t
  {
    /// A valid draft can be submitted through the retained session.
    Ready,
    /// A submission is in flight; repeated Apply and close are consumed.
    Submitting,
    /// The session was invalidated; the draft survives but cannot be written.
    Stale,
    /// A submission failed; the draft survives and a coherent reload must precede another attempt.
    Failed,
  };

  /// What the editor asked its owner for, taken exactly once.
  enum class TrackEditorRequest : std::uint8_t
  {
    None,
    Close,
    Apply,
    Reload,
  };

  /// What a submission would write, in the terms the footer reports it.
  struct TrackEditorPatchSummary final
  {
    std::size_t fieldCount = 0;
    std::size_t clearCount = 0;
    std::size_t tagAddCount = 0;
    std::size_t tagRemoveCount = 0;

    bool operator==(TrackEditorPatchSummary const&) const = default;
  };

  class TrackPropertiesEditor final
  {
  public:
    using CompletionProvider = TrackMetadataEditor::CompletionProvider;

    TrackPropertiesEditor(i18n::MessageCatalog textCatalog,
                          TrackEditorPreparation preparation,
                          CompletionProvider completionProvider = {},
                          TrackEditorMode mode = TrackEditorMode::Properties,
                          TrackCreditsEditor::CompletionProvider creditCompletionProvider = {});

    std::size_t targetCount() const noexcept { return _metadataEditor.targetCount(); }
    /// The captured targets, in the order they will be written.
    std::vector<TrackEditorTarget> const& targets() const noexcept { return _targets; }
    TrackSelection selection() const;
    TrackEditorMode mode() const noexcept { return _mode; }
    TrackEditorTab tab() const noexcept { return _tab; }
    bool isDirty() const noexcept;
    bool isEditingCredits() const noexcept { return _metadataEditor.isEditingCredits(); }
    /// Whether a dirty Escape or reload is waiting for the user to confirm losing the draft.
    bool isConfirmingDiscard() const noexcept { return _confirmingDiscard; }
    bool isConfirmingReload() const noexcept { return _confirmingReload; }

    TrackEditorStatus status() const noexcept { return _status; }
    std::string const& diagnostic() const noexcept { return _diagnostic; }
    /// Moves to @p status, replacing any diagnostic the previous status displayed.
    void setStatus(TrackEditorStatus status, std::string diagnostic = {});

    /// Consumes the pending owner request; a second call reports None.
    TrackEditorRequest takeRequest() noexcept;

    bool canApply() const noexcept;
    /// What the included fields and tag edits would write, for the footer's save summary.
    TrackEditorPatchSummary patchSummary() const noexcept;
    /// Tag additions/removals in both modes, plus metadata edits in Properties mode.
    rt::TrackPropertiesPatch buildPatch() const;

    /// Consumes @p event; an active editor answers for every key the terminal delivers.
    bool tryHandleEvent(ftxui::Event const& event);
    ftxui::Element renderModal(std::int32_t terminalColumns, std::int32_t terminalRows) const;

  private:
    static constexpr std::int32_t kMinModalColumns = 80;
    static constexpr std::int32_t kTagPopoverColumns = 66;
    static constexpr std::int32_t kTagPopoverRows = 20;
    /// Terminal lines one target occupies: its title, then its path.
    static constexpr std::int32_t kTargetRowLines = 2;

    bool tryHandleTagPopoverEvent(ftxui::Event const& event);
    void handleTagPopoverMouse(ftxui::Mouse const& mouse);
    ftxui::Element renderProperties(std::int32_t columns) const;
    ftxui::Element renderTagPopover(std::int32_t terminalColumns, std::int32_t terminalRows) const;
    ftxui::Element renderTagPopoverFooter(std::int32_t columns, std::int32_t availableRows) const;
    void handleMouse(ftxui::Mouse const& mouse);
    void handleTargetEvent(ftxui::Event const& event);
    void scrollTargets(std::int32_t delta);
    void selectTab(TrackEditorTab tab);
    void cycleTab(std::int32_t delta);
    std::vector<TrackEditorTab> availableTabs() const;
    bool tryHandleConfirmationEvent(ftxui::Event const& event);
    bool tryHandleHiddenBatchClear(ftxui::Event const& event);
    bool hasTracksTab() const noexcept { return targetCount() > 1; }
    ftxui::Element renderTargetSummary(std::int32_t columns) const;
    ftxui::Element renderTabStrip() const;
    ftxui::Element renderTargetBody() const;
    ftxui::Element renderFooter() const;
    ftxui::Element renderMetadataClearAction(std::vector<ftxui::Element>& inlineChips) const;
    ftxui::Element renderSaveSummary() const;

    i18n::MessageCatalog _textCatalog;
    std::vector<TrackEditorTarget> _targets{};
    TrackSelectionScope _scope;
    TrackMetadataEditor _metadataEditor;
    TrackTagEditor _tagEditor;
    TrackEditorMode _mode = TrackEditorMode::Properties;
    bool _tagQueryFocused = false;
    mutable ftxui::Box _tagPopoverBox = kEmptyMouseBox;
    TrackEditorTab _tab = TrackEditorTab::Metadata;
    std::size_t _tracksRow = 0;
    mutable ftxui::Box _targetViewport = kEmptyMouseBox;
    TrackEditorStatus _status = TrackEditorStatus::Ready;
    TrackEditorRequest _request = TrackEditorRequest::None;
    std::string _diagnostic{};
    bool _confirmingDiscard = false;
    bool _confirmingReload = false;
    mutable bool _mouseReady = false;
    mutable MouseBindings _mouseBindings;
    mutable std::vector<ftxui::Box> _tabBoxes;
    mutable ftxui::Box _bodyBox = kEmptyMouseBox;
    mutable TrackEditorTab _renderedTab = TrackEditorTab::Metadata;
  };
} // namespace ao::tui
