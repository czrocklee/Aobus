// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>
#include <ao/rt/library/LibraryTransfer.h>

#include <filesystem>
#include <memory>

namespace ao::library
{
  class LibraryWrite;
  class MusicLibrary;
}

namespace ao::rt
{
  struct LibraryChangeSet;

  /** Source-private YAML importer shared by LibraryJobs and the synchronous offline operations. */
  class LibraryYamlImporter final
  {
  public:
    class PreparedImport final
    {
    public:
      ~PreparedImport();
      PreparedImport(PreparedImport&&) noexcept;
      PreparedImport& operator=(PreparedImport&&) noexcept;

      PreparedImport(PreparedImport const&) = delete;
      PreparedImport& operator=(PreparedImport const&) = delete;

    private:
      struct Impl;
      explicit PreparedImport(std::unique_ptr<Impl> implPtr);
      std::unique_ptr<Impl> _implPtr;

      friend class LibraryYamlImporter;
    };

    explicit LibraryYamlImporter(library::MusicLibrary& library);
    ~LibraryYamlImporter();

    LibraryYamlImporter(LibraryYamlImporter const&) = delete;
    LibraryYamlImporter& operator=(LibraryYamlImporter const&) = delete;
    LibraryYamlImporter(LibraryYamlImporter&&) noexcept;
    LibraryYamlImporter& operator=(LibraryYamlImporter&&) noexcept;

    Result<PreparedImport> prepare(std::filesystem::path const& path, ImportMode mode, bool buildChangeSet);
    Result<> checkPreviewBindings(PreparedImport const& prepared) const;

    // Run preview or apply as the root operation of a fresh write transaction.
    // Preview stages the same writes as apply; the caller must abort its transaction.
    Result<ImportReport> preview(PreparedImport const& prepared, library::LibraryWrite& write);

    // After a successful apply, build any required change set in the same transaction before the caller commits it.
    Result<ImportReport> apply(PreparedImport const& prepared, library::LibraryWrite& write);
    LibraryChangeSet buildChangeSet(PreparedImport const& prepared, library::LibraryWrite const& write) const;

    Result<ImportReport> importFromYamlOffline(std::filesystem::path const& path,
                                               ImportMode mode = ImportMode::Restore);
    Result<ImportReport> previewImportFromYamlOffline(std::filesystem::path const& path,
                                                      ImportMode mode = ImportMode::Restore);

  private:
    struct Impl;
    std::unique_ptr<Impl> _implPtr;
  };
} // namespace ao::rt
