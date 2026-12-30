// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <cstdint>
#include <filesystem>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  enum class LibraryDatabaseMarker : std::uint8_t
  {
    MissingOrEmpty,
    Nonempty,
  };

  /// Allows missing directories, but rejects dangling links and non-directory ancestors without creating anything.
  Result<> validateLibraryDirectory(std::filesystem::path directory);

  /// Rejects directories and open library storage, then checks the replacement name for audio extensions.
  /// The parent must exist. Keep the working directory and path bindings stable through replacement.
  Result<> validateLibraryExportDestination(library::MusicLibrary const& library, std::filesystem::path const& path);

  /// Inspects the database directory without creating it. A nonempty data file is a marker, not proof of a schema.
  Result<LibraryDatabaseMarker> inspectLibraryDatabase(std::filesystem::path const& databasePath);

  class LibraryPaths final
  {
  public:
    explicit LibraryPaths(std::filesystem::path musicRoot);

    std::filesystem::path managedDataPath() const;
    std::filesystem::path databasePath() const;
    std::filesystem::path logsPath() const;
    bool hasExistingDatabase() const;

  private:
    std::filesystem::path _managedDataPath;
  };
} // namespace ao::rt
