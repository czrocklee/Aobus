// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/i18n/MessageRef.h>
#include <ao/rt/library/LibraryTransfer.h>

#include <array>
#include <cstddef>
#include <string>

namespace ao::i18n
{
  class MessageCatalog;
}

namespace ao::uimodel
{
  struct LibraryExportOptionDescriptor final
  {
    rt::ExportMode mode;
    i18n::SharedMessageId messageId;

    bool operator==(LibraryExportOptionDescriptor const&) const = default;
  };

  extern std::array<LibraryExportOptionDescriptor, 4> const kLibraryExportOptions;
  extern std::size_t const kLibraryExportDefaultIndex;

  struct LibraryRestorePresentation final
  {
    std::string title;
    std::string message;
    std::string action;

    bool operator==(LibraryRestorePresentation const&) const = default;
  };

  LibraryRestorePresentation libraryRestorePresentation(i18n::MessageCatalog const& catalog,
                                                        rt::ImportReport const& report);
} // namespace ao::uimodel
