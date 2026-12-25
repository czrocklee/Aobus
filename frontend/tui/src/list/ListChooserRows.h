// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/uimodel/library/list/ListTreeProjection.h>

#include <string>
#include <vector>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::tui
{
  struct ListChooserEntry final
  {
    ListId id{};
    std::string label{};
    std::string detail{};
  };

  /// Builds chooser rows from a complete tree projection whose row names are already normalized.
  std::vector<ListChooserEntry> makeListChooserEntries(i18n::MessageCatalog const& textCatalog,
                                                       uimodel::ListTreeProjection const& projection);
  /// Chooser rows with the display label of each row at the same index.
  class ListChooserRows final
  {
  public:
    ListChooserRows() = default;
    explicit ListChooserRows(std::vector<ListChooserEntry> entries);

    std::vector<ListChooserEntry> const& entries() const noexcept { return _entries; }
    std::vector<std::string> const& labels() const noexcept { return _labels; }

  private:
    std::vector<ListChooserEntry> _entries{};
    std::vector<std::string> _labels{};
  };
} // namespace ao::tui
