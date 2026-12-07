// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/i18n/MessageCatalog.h>
#include <ao/uimodel/library/list/ListTreeProjection.h>

#include <string>
#include <vector>

namespace ao::tui
{
  struct LibraryNavEntry final
  {
    ListId id{};
    std::string label{};
    std::string detail{};
  };

  /// Builds chooser rows from a complete tree projection whose row names are already normalized.
  std::vector<LibraryNavEntry> makeLibraryNavigation(i18n::MessageCatalog const& textCatalog,
                                                     uimodel::ListTreeProjection const& projection);
  /// Chooser rows with the display label of each row at the same index.
  class LibraryChooserRows final
  {
  public:
    LibraryChooserRows() = default;
    explicit LibraryChooserRows(std::vector<LibraryNavEntry> entries);

    std::vector<LibraryNavEntry> const& entries() const noexcept { return _entries; }
    std::vector<std::string> const& labels() const noexcept { return _labels; }

  private:
    std::vector<LibraryNavEntry> _entries{};
    std::vector<std::string> _labels{};
  };
} // namespace ao::tui
