// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include "tui/list/ListChooserRows.h"

#include "tui/shell/ShellText.h"
#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/rt/VirtualListIds.h>
#include <ao/uimodel/library/list/ListTreeProjection.h>

#include <cstddef>
#include <format>
#include <ranges>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ao::tui
{
  namespace
  {
    struct PendingNavigationRow final
    {
      ListId id = kInvalidListId;
      std::size_t depth = 0;
    };

    void appendChooserEntry(std::vector<ListChooserEntry>& items,
                            i18n::MessageCatalog const& textCatalog,
                            uimodel::ListTreeProjectionRow const& row,
                            std::size_t const depth)
    {
      if (row.id == rt::kAllTracksListId)
      {
        items.push_back(ListChooserEntry{
          .id = row.id,
          .label = row.name,
          .detail = chromeText(textCatalog, i18n::TuiMessageId::LibraryDetail),
        });
        return;
      }

      auto label = std::string(depth * 2, ' ');
      label.append("[L]");
      label.push_back(' ');
      label.append(row.name);

      items.push_back(ListChooserEntry{
        .id = row.id,
        .label = std::move(label),
        .detail = row.localExpression.empty() ? std::string{} : std::format("[{}]", row.localExpression),
      });
    }

    std::vector<std::string> listChooserLabels(std::vector<ListChooserEntry> const& items)
    {
      auto labels = std::vector<std::string>{};
      labels.reserve(items.size());

      for (auto const& item : items)
      {
        labels.push_back(item.detail.empty() ? item.label : std::format("{} {}", item.label, item.detail));
      }

      return labels;
    }
  } // namespace

  std::vector<ListChooserEntry> makeListChooserEntries(i18n::MessageCatalog const& textCatalog,
                                                       uimodel::ListTreeProjection const& projection)
  {
    auto items = std::vector<ListChooserEntry>{};
    items.reserve(projection.rowsById.size());

    auto pending = std::vector<PendingNavigationRow>{};
    pending.reserve(projection.rowsById.size());

    for (auto const rootId : std::views::reverse(projection.rootIds))
    {
      pending.push_back(PendingNavigationRow{.id = rootId});
    }

    auto visited = std::set<ListId>{};

    while (!pending.empty())
    {
      auto const current = pending.back();
      pending.pop_back();

      if (!visited.insert(current.id).second)
      {
        continue;
      }

      auto const rowIt = projection.rowsById.find(current.id);

      if (rowIt == projection.rowsById.end())
      {
        continue;
      }

      auto const& row = rowIt->second;
      appendChooserEntry(items, textCatalog, row, current.depth);

      auto const childDepth = row.id == rt::kAllTracksListId ? current.depth : current.depth + 1;

      for (auto const childId : std::views::reverse(row.childIds))
      {
        pending.push_back(PendingNavigationRow{.id = childId, .depth = childDepth});
      }
    }

    return items;
  }

  ListChooserRows::ListChooserRows(std::vector<ListChooserEntry> entries)
    : _entries{std::move(entries)}, _labels{listChooserLabels(_entries)}
  {
  }
} // namespace ao::tui
