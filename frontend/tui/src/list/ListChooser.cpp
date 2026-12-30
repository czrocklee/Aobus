// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/list/ListChooser.h"

#include "tui/command/Command.h"
#include "tui/common/AnchoredOverlay.h"
#include "tui/common/ListSearch.h"
#include "tui/common/SelectableList.h"
#include "tui/common/Style.h"
#include "tui/common/TextCell.h"
#include "tui/input/Keymap.h"
#include "tui/list/ListChooserRowHitRegion.h"
#include "tui/list/ListChooserRows.h"
#include "tui/shell/ShellInteractionModel.h"
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui
{
  ListChooserLayout listChooserLayout(i18n::MessageCatalog const& textCatalog,
                                      std::vector<std::string> const& labels,
                                      KeymapPlan const& keymapPlan,
                                      std::int32_t const terminalColumns)
  {
    auto hint = listCreationHint(textCatalog, keymapPlan);
    auto const hintColumns = cellWidth(hint);
    auto contentColumns = std::max({
      cellWidth(overlayLabel(textCatalog, Overlay::ListChooser)),
      cellWidth(i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryNoListsFound)),
      cellWidth(overlayHint(textCatalog, keymapPlan, Overlay::ListChooser)),
      hintColumns,
    });

    for (auto const& label : labels)
    {
      contentColumns = std::max(contentColumns, cellWidth(label));
    }

    auto const availableColumns = terminalColumns > 0 ? std::max(1, terminalColumns - kAnchoredOverlayHaloColumns) : 0;
    auto const columns = style::popupPanelColumnsForContent(contentColumns, availableColumns);
    auto const bodyColumns = style::popupPanelBodyColumns(columns);

    if (hintColumns > bodyColumns)
    {
      hint = listCreationHint(textCatalog, keymapPlan, bodyColumns);
    }

    constexpr std::int32_t kChromeRows = 5; // Two borders, search, separator, and navigation hints.
    auto creationHints = wrapCellText(hint, bodyColumns);
    auto const listRows = std::max(1, static_cast<std::int32_t>(labels.size()));
    auto const hintRows = std::max(1, static_cast<std::int32_t>(creationHints.size()));
    return {
      .columns = columns,
      .rows = std::min(kListChooserRows, listRows + kChromeRows + hintRows),
      .creationHints = std::move(creationHints),
    };
  }

  ftxui::Element listChooserPane(i18n::MessageCatalog const& textCatalog,
                                 ListChooserRows const& chooserRows,
                                 std::int32_t const selected,
                                 KeymapPlan const& keymapPlan,
                                 ListChooserLayout const& layout,
                                 ListSearch const& search,
                                 std::vector<ListChooserRowHitRegion>& rowHitRegions,
                                 ftxui::Box& viewportBox)
  {
    using namespace ftxui;
    auto const& labels = chooserRows.labels();
    auto const& items = chooserRows.entries();

    auto rows = std::vector<SelectableListRow>{};
    rows.reserve(labels.size());
    rowHitRegions.clear();
    rowHitRegions.reserve(labels.size());
    std::int32_t focusRow = 0;

    for (std::size_t index = 0; index < labels.size(); ++index)
    {
      if (!search.matches(labels[index]))
      {
        continue;
      }

      auto const selectedRow = std::cmp_equal(index, selected);

      if (selectedRow)
      {
        focusRow = static_cast<std::int32_t>(rows.size());
      }

      rowHitRegions.push_back({.id = items[index].id});
      rows.push_back(
        {.elementPtr = text(labels[index]) | flex, .selected = selectedRow, .box = &rowHitRegions.back().box});
    }

    auto creationHints = Elements{};

    if (!search.isActive())
    {
      for (auto const& line : layout.creationHints)
      {
        creationHints.push_back(style::panelBody(style::panelFooterHint(line)));
      }
    }

    return style::titledPanel(
             overlayLabel(textCatalog, Overlay::ListChooser),
             vbox({
               style::panelBody(search.render(textCatalog)),
               (labels.empty() ? style::panelBody : style::scrollablePanelBody)(selectableList(
                 std::move(rows),
                 SelectableListOptions{
                   .focusRow = focusRow,
                   .emptyText = search.isActive()
                                  ? i18n::requiredText(textCatalog, i18n::TuiMessageId::ListSearchEmpty)
                                  : i18n::requiredText(textCatalog, i18n::SharedMessageId::LibraryNoListsFound),
                   .framed = !labels.empty(),
                   .horizontalScroll = false,
                   .scrollIndicator = !labels.empty(),
                   .flex = !labels.empty(),
                   .centerEmpty = labels.empty(),
                   .viewportBox = &viewportBox,
                 })),
               style::panelBody(separator()),
               vbox(std::move(creationHints)),
               style::panelBody(style::panelFooterHint(
                 search.isActive() ? std::string{i18n::requiredText(textCatalog, i18n::TuiMessageId::ListSearchHint)}
                                   : overlayHint(textCatalog, keymapPlan, Overlay::ListChooser))),
             })) |
           size(WIDTH, EQUAL, layout.columns);
  }
} // namespace ao::tui
