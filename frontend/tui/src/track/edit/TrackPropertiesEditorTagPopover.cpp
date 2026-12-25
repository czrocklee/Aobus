// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/common/MouseBindings.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/shell/Render.h"
#include "tui/track/edit/TrackPropertiesEditor.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>

#include <ftxui/component/event.hpp>
#include <ftxui/component/mouse.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    using i18n::SharedMessageId;
    using i18n::TuiMessageId;

    std::int32_t requiredRows(ftxui::Element const& elementPtr)
    {
      elementPtr->ComputeRequirement();
      return elementPtr->requirement().min_y;
    }
  } // namespace

  bool TrackPropertiesEditor::tryHandleTagPopoverEvent(ftxui::Event const& event)
  {
    using namespace ftxui;

    if (event.is_mouse())
    {
      auto mouseEvent = event;

      if (auto const& mouse = mouseEvent.mouse();
          (isLeftPress(mouse) || mouseWheelDirection(mouse) != 0) && std::exchange(_mouseReady, false))
      {
        handleTagPopoverMouse(mouseEvent.mouse());
      }

      return true;
    }

    _mouseReady = false;

    if (event == Event::Escape)
    {
      _request = TrackEditorRequest::Close;
      return true;
    }

    if (event == Event::CtrlR)
    {
      if (_status == TrackEditorStatus::Stale || _status == TrackEditorStatus::Failed)
      {
        _request = TrackEditorRequest::Reload;
      }

      return true;
    }

    if (_status != TrackEditorStatus::Ready)
    {
      return true;
    }

    _diagnostic.clear();

    if (event == Event::Return || event == Event::CtrlS)
    {
      if (_tagQueryFocused && _tagEditor.hasNewTagOffer())
      {
        _tagEditor.createTagFromQuery();
      }
      else if (_tagEditor.isCreatingTag())
      {
        _tagEditor.activateFocusedTag();
      }

      if (canApply())
      {
        _request = TrackEditorRequest::Apply;
      }
      else if (!isDirty())
      {
        _request = TrackEditorRequest::Close;
      }

      return true;
    }

    if (event == Event::Tab || event == Event::TabReverse)
    {
      _tagQueryFocused = !_tagQueryFocused;
      return true;
    }

    if (event == Event::ArrowUp || event == Event::ArrowDown || event == Event::PageUp || event == Event::PageDown)
    {
      _tagQueryFocused = false;
    }
    else if (event == Event::Character(' ') && !_tagQueryFocused)
    {
      _tagEditor.activateFocusedTag();
      return true;
    }
    else if (event.is_character() || event == Event::Backspace || event == Event::Delete)
    {
      _tagQueryFocused = true;
    }

    _tagEditor.handleEvent(event);
    return true;
  }

  void TrackPropertiesEditor::handleTagPopoverMouse(ftxui::Mouse const& mouse)
  {
    using namespace ftxui;

    if (isLeftPress(mouse) && !containsMouse(_tagPopoverBox, mouse))
    {
      _request = TrackEditorRequest::Close;
      return;
    }

    if (auto const optEvent = _mouseBindings.eventAt(mouse); optEvent)
    {
      if (*optEvent == Event::Character(' '))
      {
        _tagQueryFocused = false;
      }

      tryHandleTagPopoverEvent(*optEvent);
      return;
    }

    if (_status != TrackEditorStatus::Ready || !containsMouse(_bodyBox, mouse))
    {
      return;
    }

    if (auto const wheel = mouseWheelDirection(mouse); wheel != 0)
    {
      tryHandleTagPopoverEvent(wheel < 0 ? Event::ArrowUp : Event::ArrowDown);
      return;
    }

    if (isLeftPress(mouse))
    {
      _tagQueryFocused = _tagEditor.isQueryHit(mouse);
      _tagEditor.handleEvent(Event::Mouse("", mouse));
    }
  }

  ftxui::Element TrackPropertiesEditor::renderTagPopover(std::int32_t const terminalColumns,
                                                         std::int32_t const terminalRows) const
  {
    using namespace ftxui;
    _mouseBindings.clear();
    _bodyBox = kEmptyMouseBox;
    _mouseReady = true;
    constexpr std::int32_t kHalo = 2;
    constexpr std::int32_t kQueryDividerAndResultRows = 3;
    auto const preferredRows = std::clamp(_tagEditor.visibleRowCount() + 10, 14, kTagPopoverRows);
    auto const hasDiagnostic = _status == TrackEditorStatus::Ready && !_diagnostic.empty();
    auto const compact = hasDiagnostic && terminalRows < preferredRows + kHalo;
    auto const halo = compact ? 0 : kHalo;
    auto const columns = std::clamp(terminalColumns - halo, 1, kTagPopoverColumns);
    auto const availableRows = std::clamp(terminalRows - halo, 1, preferredRows);
    auto const title =
      i18n::requiredFormat(_textCatalog, SharedMessageId::TrackTagsSelectedTitle, {{"count", targetCount()}});
    auto rows = Elements{};

    if (!compact)
    {
      rows.push_back(style::panelBody(text(title) | style::accent() | xflex));
    }

    auto const bodyColumns = style::popupPanelBodyColumns(columns);
    auto summaryPtr = renderTargetSummary(bodyColumns);
    auto const contentRows = availableRows - (compact ? 2 : 3) - requiredRows(summaryPtr);
    auto diagnostic = hasDiagnostic ? wrapCellText(_diagnostic, bodyColumns) : std::vector<std::string>{};
    auto footerPtr = renderTagPopoverFooter(
      bodyColumns, contentRows - static_cast<std::int32_t>(diagnostic.size()) - kQueryDividerAndResultRows);
    auto const remainingRows = contentRows - requiredRows(footerPtr);
    auto const maxDiagnosticRows = static_cast<std::size_t>(std::max(0, remainingRows - 1));

    if (diagnostic.size() > maxDiagnosticRows)
    {
      diagnostic = maxDiagnosticRows == 0 ? std::vector<std::string>{}
                                          : wrapCellText(_diagnostic, bodyColumns, {.maxLines = maxDiagnosticRows});
    }

    auto const bodyRows = remainingRows - static_cast<std::int32_t>(diagnostic.size());
    auto const showSeparators = bodyRows >= kQueryDividerAndResultRows + 2;

    rows.push_back(style::panelBody(std::move(summaryPtr)));

    if (showSeparators)
    {
      rows.push_back(style::panelBody(separator()));
    }

    if (_status == TrackEditorStatus::Stale || _status == TrackEditorStatus::Failed)
    {
      auto const message = _status == TrackEditorStatus::Stale
                             ? i18n::requiredText(_textCatalog, TuiMessageId::EditorStatusStale)
                             : _diagnostic;
      rows.push_back(style::panelBody(paragraph(message) | style::danger() | yframe) | flex);
    }
    else
    {
      auto bodyPtr = _tagEditor.render(_tagQueryFocused, bodyColumns, showSeparators ? bodyRows - 2 : bodyRows);
      rows.push_back(style::scrollablePanelBody(std::move(bodyPtr)) | reflect(_bodyBox));
    }

    if (showSeparators)
    {
      rows.push_back(style::panelBody(separator()));
    }

    for (auto const& line : diagnostic)
    {
      rows.push_back(style::panelBody(text(line) | style::warning()));
    }

    rows.push_back(style::panelBody(std::move(footerPtr)));
    auto panelPtr = compact ? style::titledPanel(title, vbox(std::move(rows))) : vbox(std::move(rows)) | border;
    panelPtr =
      std::move(panelPtr) | reflect(_tagPopoverBox) | size(WIDTH, EQUAL, columns) | size(HEIGHT, EQUAL, availableRows);
    return compact ? std::move(panelPtr) | clear_under | center : centerPopover(std::move(panelPtr));
  }

  ftxui::Element TrackPropertiesEditor::renderTagPopoverFooter(std::int32_t const columns,
                                                               std::int32_t const availableRows) const
  {
    using namespace ftxui;

    auto const hint = [&](std::string_view key, i18n::MessageRef const label, Event event)
    {
      return _mouseBindings.bind(style::shortcutChip(key,
                                                     ellipsizeToCellWidth(i18n::requiredText(_textCatalog, label),
                                                                          std::max(0, columns - cellWidth(key) - 1))),
                                 std::move(event));
    };

    if (_status == TrackEditorStatus::Submitting)
    {
      return text(ellipsizeToCellWidth(
               i18n::requiredText(_textCatalog, SharedMessageId::EditorStatusSubmitting), columns)) |
             bold;
    }

    auto const cancelLabel =
      isDirty() || _tagEditor.hasNewTagOffer() ? SharedMessageId::SettingsActionDiscard : SharedMessageId::CommonClose;

    if (_status != TrackEditorStatus::Ready)
    {
      return vbox({
        hbox({filler(), hint("Ctrl-R", TuiMessageId::EditorHintReload, Event::CtrlR)}),
        hbox({filler(), hint("Esc", cancelLabel, Event::Escape)}),
      });
    }

    auto const pairedHints = [columns](Element firstPtr, Element secondPtr)
    {
      auto rowPtr = hbox({filler(), firstPtr, style::mutedSeparator(), secondPtr});
      rowPtr->ComputeRequirement();

      if (rowPtr->requirement().min_x <= columns)
      {
        return rowPtr;
      }

      return vbox({hbox({filler(), std::move(firstPtr)}), hbox({filler(), std::move(secondPtr)})});
    };

    auto const createsTag = _tagQueryFocused ? _tagEditor.hasNewTagOffer() : _tagEditor.isCreatingTag();
    auto const applyLabel =
      createsTag ? i18n::MessageRef{TuiMessageId::TagPopoverAddApply} : SharedMessageId::CommonApply;
    auto const actionsPtr =
      pairedHints(hint("Enter", applyLabel, Event::Return), hint("Esc", cancelLabel, Event::Escape));

    auto arrowsPtr = hbox({
      _mouseBindings.bind(text("↑ ") | style::accent(), Event::ArrowUp),
      hint("↓", TuiMessageId::EditorHintSelect, Event::ArrowDown),
    });
    auto const toggleLabel = _tagEditor.isCreatingTag() ? TuiMessageId::EditorHintAdd : TuiMessageId::EditorHintToggle;
    auto navigationPtr = _tagQueryFocused
                           ? hbox({filler(), std::move(arrowsPtr)})
                           : pairedHints(std::move(arrowsPtr), hint("Space", toggleLabel, Event::Character(' ')));
    auto const footerPtr = vbox({std::move(navigationPtr), actionsPtr});
    return requiredRows(footerPtr) <= availableRows ? footerPtr : actionsPtr;
  }
} // namespace ao::tui
