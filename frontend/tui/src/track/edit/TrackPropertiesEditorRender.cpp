// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/common/MouseBindings.h"
#include "tui/common/SelectableList.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/track/TrackSelection.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>

#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    using i18n::SharedMessageId;
    using i18n::TuiMessageId;

    std::string countedText(i18n::MessageCatalog const& textCatalog, SharedMessageId const id, std::size_t const count)
    {
      return i18n::requiredFormat(textCatalog, id, {{"count", count}});
    }
  } // namespace

  ftxui::Element TrackPropertiesEditor::renderProperties(std::int32_t const columns) const
  {
    using namespace ftxui;

    auto const title = targetCount() == 1
                         ? std::string{i18n::requiredText(_textCatalog, SharedMessageId::EditorTitle)}
                         : countedText(_textCatalog, SharedMessageId::EditorTitleMultiple, targetCount());

    _mouseBindings.clear();
    _renderedTab = _tab;
    _mouseReady = true;
    auto header = Elements{text(title) | bold};

    if (isDirty())
    {
      header.push_back(text(" "));
      header.push_back(renderSaveSummary());
    }

    header.push_back(filler());
    header.push_back(_mouseBindings.bind(text(" × "), Event::Escape));

    auto const bodyColumns = style::popupPanelBodyColumns(columns);
    auto bodyPtr = [&]
    {
      switch (_tab)
      {
        case TrackEditorTab::Tags: return _tagEditor.render(true, bodyColumns);
        case TrackEditorTab::Properties: return _metadataEditor.renderProperties();
        case TrackEditorTab::Tracks: return renderTargetBody();
        case TrackEditorTab::Metadata: break;
      }

      return _metadataEditor.render();
    }();

    return vbox({
             style::panelBody(hbox(std::move(header))),
             style::panelBody(renderTargetSummary(bodyColumns)),
             style::panelBody(renderTabStrip()),
             style::panelBody(separator()),
             style::scrollablePanelBody(std::move(bodyPtr)) | ftxui::reflect(_bodyBox),
             style::panelBody(separator()),
             style::panelBody(renderFooter()),
           }) |
           border;
  }

  ftxui::Element TrackPropertiesEditor::renderModal(std::int32_t const terminalColumns,
                                                    std::int32_t const terminalRows) const
  {
    using namespace ftxui;

    if (_mode == TrackEditorMode::Tags)
    {
      return renderTagPopover(terminalColumns, terminalRows);
    }

    // A terminal narrower or shorter than the preferred box gets the whole of
    // itself instead, which is what makes 80x24 a full-surface presentation.
    auto const modalCols = std::min(terminalColumns, std::clamp(terminalColumns - 4, kMinModalColumns, 100));
    auto const modalRows = std::min(terminalRows, std::clamp(terminalRows - 2, 24, 30));

    auto boxPtr =
      renderProperties(modalCols) | size(WIDTH, EQUAL, modalCols) | size(HEIGHT, EQUAL, modalRows) | clear_under;

    if (modalCols >= terminalColumns && modalRows >= terminalRows)
    {
      return boxPtr;
    }

    return vbox({
      filler(),
      hbox({
        filler(),
        std::move(boxPtr),
        filler(),
      }),
      filler(),
    });
  }

  ftxui::Element TrackPropertiesEditor::renderTargetSummary(std::int32_t const columns) const
  {
    using namespace ftxui;

    auto const single = targetCount() == 1;
    auto const id =
      _scope == TrackSelectionScope::Focused ? TuiMessageId::EditorFocusedTrack : TuiMessageId::EditorMarkedTrack;
    auto const label = single
                         ? i18n::requiredFormat(_textCatalog, id, {{"title", flattenCellText(_targets.front().title)}})
                         : std::string{i18n::requiredText(_textCatalog, TuiMessageId::EditorMarkedTracks)};

    if (_scope == TrackSelectionScope::MarkedWithoutFocus)
    {
      auto const excluded = i18n::requiredText(_textCatalog, TuiMessageId::EditorFocusExcluded);

      if (cellWidth(label) + 3 + cellWidth(excluded) <= columns)
      {
        return hbox({text(label), style::mutedSeparator(), text(excluded) | style::warning()});
      }

      if (!single)
      {
        auto lines = Elements{};

        for (auto const& line : wrapCellText(excluded, columns, {.maxLines = 2}))
        {
          lines.push_back(text(line));
        }

        return vbox(std::move(lines)) | style::warning();
      }
    }

    return text(ellipsizeToCellWidth(label, columns));
  }

  ftxui::Element TrackPropertiesEditor::renderTabStrip() const
  {
    using namespace ftxui;

    auto parts = Elements{};

    _tabBoxes.assign(availableTabs().size(), kEmptyMouseBox);

    auto const appendTab = [&](TrackEditorTab const tab, i18n::MessageRef const id)
    {
      if (!parts.empty())
      {
        parts.push_back(style::mutedSeparator("│"));
      }

      auto labelPtr = text(" " + std::string{i18n::requiredText(_textCatalog, id)} + " ");

      if (tab != _tab)
      {
        parts.push_back(std::move(labelPtr) | ftxui::reflect(_tabBoxes[static_cast<std::size_t>(tab)]));
        return;
      }

      // Reverse video pins no palette slot, so which page is open survives a
      // monochrome terminal and any theme.
      parts.push_back(std::move(labelPtr) | inverted | bold | ftxui::reflect(_tabBoxes[static_cast<std::size_t>(tab)]));
    };

    appendTab(TrackEditorTab::Metadata, SharedMessageId::TrackMetadataHeading);
    appendTab(TrackEditorTab::Tags, SharedMessageId::TrackFieldTags);
    appendTab(TrackEditorTab::Properties, TuiMessageId::EditorTabProperties);

    if (hasTracksTab())
    {
      appendTab(TrackEditorTab::Tracks, TuiMessageId::EditorTabTracks);
    }

    return hbox(std::move(parts));
  }

  ftxui::Element TrackPropertiesEditor::renderTargetBody() const
  {
    using namespace ftxui;

    auto rows = std::vector<SelectableListRow>{};
    rows.reserve(_targets.size());

    for (auto const& target : _targets)
    {
      rows.push_back(SelectableListRow{
        .elementPtr = vbox({
          text(target.title),
          hbox({text("  "), text(target.path)}),
        }),
      });
    }

    // The focus row is a line coordinate, and each target draws a title line
    // plus a path line, so the target index has to be scaled or the second
    // half of a large capture can never be scrolled into view.
    return selectableList(std::move(rows),
                          SelectableListOptions{
                            .focusRow = static_cast<std::int32_t>(_tracksRow) * kTargetRowLines,
                            .horizontalScroll = false,
                            .flex = true,
                            .viewportBox = &_targetViewport,
                          });
  }

  ftxui::Element TrackPropertiesEditor::renderFooter() const
  {
    using namespace ftxui;

    if (_confirmingReload)
    {
      return vbox({
        paragraph(i18n::requiredText(_textCatalog, TuiMessageId::EditorReloadPrompt)) | style::warning(),
        hbox({
          _mouseBindings.bind(text(" [Enter] "), Event::Return),
          _mouseBindings.bind(text(" [Esc] "), Event::Escape),
        }),
      });
    }

    if (_confirmingDiscard)
    {
      return vbox({
        paragraph(i18n::requiredText(_textCatalog, TuiMessageId::EditorDiscardPrompt)) | style::warning(),
        hbox({
          _mouseBindings.bind(text(" [Enter] "), Event::Return),
          _mouseBindings.bind(text(" [Esc] "), Event::Escape),
        }),
      });
    }

    if (_status == TrackEditorStatus::Submitting)
    {
      return text(i18n::requiredText(_textCatalog, SharedMessageId::EditorStatusSubmitting)) | bold;
    }

    if (_status != TrackEditorStatus::Ready)
    {
      auto const message = _status == TrackEditorStatus::Stale
                             ? i18n::requiredText(_textCatalog, TuiMessageId::EditorStatusStale)
                             : _diagnostic;
      return vbox({
        paragraph(message) | style::danger(),
        hbox({
          _mouseBindings.bind(
            style::shortcutChip("Ctrl-R", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintReload)),
            Event::CtrlR),
          style::mutedSeparator(),
          _mouseBindings.bind(
            style::shortcutChip("Esc", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintClose)), Event::Escape),
        }),
      });
    }

    if (isEditingCredits())
    {
      return paragraph(countedText(_textCatalog, SharedMessageId::EditorAppliesToAll, targetCount()));
    }

    auto const makeRow = [](Elements chips) -> Element
    {
      if (chips.empty())
      {
        return text("");
      }

      auto withSeparators = Elements{};

      for (std::size_t i = 0; i < chips.size(); ++i)
      {
        if (i > 0)
        {
          withSeparators.push_back(style::mutedSeparator());
        }

        withSeparators.push_back(std::move(chips[i]));
      }

      return hbox(std::move(withSeparators));
    };

    auto row1Chips = Elements{};
    auto row2Chips = Elements{};
    auto clearActionPtr = Element{};

    if (_tab == TrackEditorTab::Metadata)
    {
      row1Chips.push_back(_mouseBindings.bind(
        style::shortcutChip("Ctrl-O", i18n::requiredText(_textCatalog, SharedMessageId::TrackCreditsHeading)),
        Event::CtrlO));

      if (_metadataEditor.hasCompletion())
      {
        row1Chips.push_back(
          style::shortcutChip("Up/Down", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintSelect)));
        row1Chips.push_back(_mouseBindings.bind(
          style::shortcutChip("Enter", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintAccept)),
          Event::Return));
        // Escape closes the popup here and leaves the editor open, so naming
        // it "close" would promise the wrong exit.
        row2Chips.push_back(_mouseBindings.bind(
          style::shortcutChip("Esc", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintDismiss)),
          Event::Escape));
      }
      else
      {
        clearActionPtr = renderMetadataClearAction(row1Chips);
        row1Chips.push_back(_mouseBindings.bind(
          style::shortcutChip("Ctrl-G", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintRestore)),
          Event::CtrlG));

        if (_metadataEditor.supportsCompletion())
        {
          row1Chips.push_back(_mouseBindings.bind(
            style::shortcutChip("Ctrl-N", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintComplete)),
            Event::CtrlN));
        }

        row2Chips.push_back(_mouseBindings.bind(
          style::shortcutChip("Tab", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintPage)), Event::Tab));
        row2Chips.push_back(_mouseBindings.bind(
          style::shortcutChip("Esc", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintClose)), Event::Escape));
      }
    }
    else if (_tab == TrackEditorTab::Tags)
    {
      row1Chips.push_back(
        style::shortcutChip("Up/Down", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintSelect)));
      // The trailing row creates a tag rather than cycling one, so naming the
      // key "toggle" there would describe something the row cannot do.
      row1Chips.push_back(_mouseBindings.bind(
        style::shortcutChip(
          "Enter",
          i18n::requiredText(
            _textCatalog, _tagEditor.isCreatingTag() ? TuiMessageId::EditorHintAdd : TuiMessageId::EditorHintToggle)),
        Event::Return));
      row1Chips.push_back(_mouseBindings.bind(
        style::shortcutChip("Ctrl-G", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintRestore)),
        Event::CtrlG));
      row2Chips.push_back(_mouseBindings.bind(
        style::shortcutChip("Tab", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintPage)), Event::Tab));
      row2Chips.push_back(_mouseBindings.bind(
        style::shortcutChip("Esc", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintClose)), Event::Escape));
    }
    else
    {
      row2Chips.push_back(_mouseBindings.bind(
        style::shortcutChip("Tab", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintPage)), Event::Tab));
      row2Chips.push_back(_mouseBindings.bind(
        style::shortcutChip("Esc", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintClose)), Event::Escape));
    }

    auto applyPtr = _mouseBindings.bind(
      style::shortcutChip("Ctrl-S", countedText(_textCatalog, SharedMessageId::EditorApplyAction, targetCount())),
      Event::CtrlS);
    row2Chips.push_back(canApply() ? std::move(applyPtr) : std::move(applyPtr) | dim);

    if (!_diagnostic.empty())
    {
      return vbox({
        paragraph(_diagnostic) | style::warning(),
        makeRow(std::move(row2Chips)),
      });
    }

    if (clearActionPtr)
    {
      return vbox({makeRow(std::move(row1Chips)), std::move(clearActionPtr), makeRow(std::move(row2Chips))});
    }

    if (row1Chips.empty())
    {
      return makeRow(std::move(row2Chips));
    }

    return vbox({
      makeRow(std::move(row1Chips)),
      makeRow(std::move(row2Chips)),
    });
  }

  ftxui::Element TrackPropertiesEditor::renderMetadataClearAction(std::vector<ftxui::Element>& inlineChips) const
  {
    using namespace ftxui;

    if (!_diagnostic.empty())
    {
      return {};
    }

    if (!hasTracksTab())
    {
      inlineChips.push_back(_mouseBindings.bind(
        style::shortcutChip("Ctrl-D", i18n::requiredText(_textCatalog, TuiMessageId::EditorHintClear)), Event::CtrlD));
      return {};
    }

    auto const optLabel = _metadataEditor.focusedClearLabel();

    if (!optLabel)
    {
      return {};
    }

    // Keep the scoped label on its own line so it does not crowd out Restore or Complete.
    return _mouseBindings.bind(hbox({text("Ctrl-D ") | style::accent(), paragraph(*optLabel) | flex}), Event::CtrlD);
  }

  ftxui::Element TrackPropertiesEditor::renderSaveSummary() const
  {
    using namespace ftxui;

    auto const summary = patchSummary();
    auto parts = Elements{};

    if (summary.fieldCount > 0)
    {
      parts.push_back(text(countedText(_textCatalog, SharedMessageId::EditorSummaryFields, summary.fieldCount)));
    }

    if (summary.clearCount > 0)
    {
      if (!parts.empty())
      {
        parts.push_back(style::mutedSeparator());
      }

      parts.push_back(text(countedText(_textCatalog, SharedMessageId::EditorSummaryClears, summary.clearCount)) |
                      style::warning());
    }

    if (summary.tagAddCount > 0)
    {
      if (!parts.empty())
      {
        parts.push_back(style::mutedSeparator());
      }

      parts.push_back(text(
        i18n::requiredFormat(_textCatalog, SharedMessageId::EditorSummaryTagsAdd, {{"count", summary.tagAddCount}})));
    }

    if (summary.tagRemoveCount > 0)
    {
      if (!parts.empty())
      {
        parts.push_back(style::mutedSeparator());
      }

      parts.push_back(text(i18n::requiredFormat(
        _textCatalog, SharedMessageId::EditorSummaryTagsRemove, {{"count", summary.tagRemoveCount}})));
    }

    if (targetCount() > 1 && !parts.empty())
    {
      parts.push_back(style::mutedSeparator());
      parts.push_back(text(countedText(_textCatalog, SharedMessageId::EditorSummaryTargets, targetCount())));
    }

    return hbox(std::move(parts));
  }
} // namespace ao::tui
