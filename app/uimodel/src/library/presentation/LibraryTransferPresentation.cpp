// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/library/presentation/LibraryTransferPresentation.h>

#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/rt/library/LibraryTransfer.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>

namespace ao::uimodel
{
  constexpr std::array<LibraryExportOptionDescriptor, 4> kLibraryExportOptions =
    std::to_array<LibraryExportOptionDescriptor>({
      {.mode = rt::ExportMode::Delta, .messageId = i18n::SharedMessageId::LibraryExportModeDelta},
      {.mode = rt::ExportMode::Metadata, .messageId = i18n::SharedMessageId::LibraryExportModeMetadata},
      {.mode = rt::ExportMode::Full, .messageId = i18n::SharedMessageId::LibraryExportModeFull},
      {.mode = rt::ExportMode::ListOnly, .messageId = i18n::SharedMessageId::LibraryExportModeListOnly},
    });

  constexpr std::size_t kLibraryExportDefaultIndex = static_cast<std::size_t>(
    std::ranges::find(kLibraryExportOptions, rt::ExportMode::Full, &LibraryExportOptionDescriptor::mode) -
    kLibraryExportOptions.begin());
  static_assert(kLibraryExportDefaultIndex < kLibraryExportOptions.size());

  LibraryRestorePresentation libraryRestorePresentation(i18n::MessageCatalog const& catalog,
                                                        rt::ImportReport const& report)
  {
    using i18n::SharedMessageId;

    auto const isLibraryScope = report.targetScope == rt::ImportTargetScope::Library;
    auto const scope = i18n::requiredText(
      catalog,
      isLibraryScope ? SharedMessageId::LibraryRestoreScopeLibrary : SharedMessageId::LibraryRestoreScopeLists);

    return {
      .title = std::string{i18n::requiredText(catalog, SharedMessageId::LibraryConfirmRestore)},
      .message = i18n::requiredFormat(catalog,
                                      SharedMessageId::LibraryRestoreConfirmation,
                                      {
                                        {"scope", scope},
                                        {"version", report.payloadVersion},
                                        {"mode", rt::exportModeName(report.payloadMode)},
                                        {"tracksCreated", report.tracksCreated},
                                        {"tracksUpdated", report.tracksUpdated},
                                        {"tracksDeleted", report.tracksDeleted},
                                        {"listsCreated", report.listsCreated},
                                        {"listsDeleted", report.listsDeleted},
                                        {"dangling", report.danglingReferencesIgnored},
                                        {"invalidFilters", report.invalidFiltersKept},
                                      }),
      .action = std::string{i18n::requiredText(
        catalog, isLibraryScope ? SharedMessageId::LibraryRestoreLibrary : SharedMessageId::LibraryRestoreLists)},
    };
  }
} // namespace ao::uimodel
