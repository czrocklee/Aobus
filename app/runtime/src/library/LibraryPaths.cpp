// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryPaths.h>

#include <ao/Error.h>
#include <ao/utility/Path.h>
#include <ao/utility/UnicodeText.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstddef>
#endif

#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <string>
#include <system_error>
#include <utility>

namespace ao::rt
{
  namespace
  {
    constexpr auto kManagedDataDirectoryName = ".aobus";
    constexpr auto kDatabaseDirectoryName = "library";
    constexpr auto kLogsDirectoryName = "logs";
    constexpr auto kLmdbDataFileName = "data.mdb";

    std::string quotedPath(std::filesystem::path const& path)
    {
      return utility::quoteDiagnosticText(utility::pathToUtf8(path));
    }

    bool isMissing(std::filesystem::file_status status, std::error_code error)
    {
      if (status.type() != std::filesystem::file_type::not_found)
      {
        return false;
      }

#ifdef _WIN32
      // MSVC also maps ERROR_INVALID_NAME to std::errc::no_such_file_or_directory.
      return !error || error == std::error_code{ERROR_FILE_NOT_FOUND, std::system_category()} ||
             error == std::error_code{ERROR_PATH_NOT_FOUND, std::system_category()};
#else
      return !error || error == std::errc::no_such_file_or_directory;
#endif
    }

    Result<std::filesystem::file_type> inspectEntry(std::filesystem::path const& path)
    {
      auto error = std::error_code{};
      auto const status = std::filesystem::status(path, error);

      // A dangling link otherwise looks like an absent directory or data file.
      if (isMissing(status, error))
      {
        auto const entry = std::filesystem::symlink_status(path, error);

        if (isMissing(entry, error))
        {
          return std::filesystem::file_type::not_found;
        }

        if (!error)
        {
          return makeError(Error::Code::IoError, "Cannot resolve " + quotedPath(path));
        }
      }

      if (error)
      {
        return makeError(Error::Code::IoError, std::format("Cannot inspect {}: {}", quotedPath(path), error.message()));
      }

      return status.type();
    }

    std::filesystem::path parentDirectory(std::filesystem::path const& path)
    {
      auto parent = path.parent_path();
#ifdef _WIN32
      constexpr std::size_t kExtendedDriveNameLength = 6;
      // MSVC treats the drive in an extended path as a filename. Keep the root separator to avoid naming the volume.
      if (parent.native().starts_with(LR"(\\?\)") && parent.native().size() == kExtendedDriveNameLength &&
          parent.relative_path().has_root_name())
      {
        parent += L'\\';
      }
#endif
      return parent;
    }
  } // namespace

  Result<> validateLibraryDirectory(std::filesystem::path directory)
  {
    if (directory.empty())
    {
      return makeError(Error::Code::InvalidInput, "Missing directory path");
    }

    while (!directory.empty())
    {
      auto const typeRes = inspectEntry(directory);

      if (!typeRes)
      {
        return std::unexpected{typeRes.error()};
      }

      if (*typeRes == std::filesystem::file_type::directory)
      {
        return {};
      }

      if (auto parent = parentDirectory(directory);
          *typeRes == std::filesystem::file_type::not_found && parent != directory)
      {
        directory = std::move(parent);
        continue;
      }

      return makeError(Error::Code::IoError, "Not a directory: " + quotedPath(directory));
    }

    return {};
  }

  Result<LibraryDatabaseMarker> inspectLibraryDatabase(std::filesystem::path const& databasePath)
  {
    if (databasePath.empty())
    {
      return makeError(Error::Code::InvalidInput, "Missing database path");
    }

    auto const dataPath = databasePath / utility::pathFromUtf8(kLmdbDataFileName);
    auto const typeRes = inspectEntry(dataPath);

    if (!typeRes)
    {
      return std::unexpected{typeRes.error()};
    }

    if (*typeRes == std::filesystem::file_type::not_found)
    {
      return validateLibraryDirectory(databasePath).transform([] { return LibraryDatabaseMarker::MissingOrEmpty; });
    }

    if (*typeRes != std::filesystem::file_type::regular)
    {
      return makeError(Error::Code::IoError, "Not a regular file: " + quotedPath(dataPath));
    }

    if (!std::ifstream{dataPath, std::ios::binary})
    {
      return makeError(Error::Code::IoError, "Cannot read " + quotedPath(dataPath));
    }

    auto error = std::error_code{};
    auto const size = std::filesystem::file_size(dataPath, error);

    if (error)
    {
      return makeError(
        Error::Code::IoError, std::format("Cannot inspect {}: {}", quotedPath(dataPath), error.message()));
    }

    // Failed Windows preparation can leave an empty file before LMDB initializes the library.
    return size > 0 ? LibraryDatabaseMarker::Nonempty : LibraryDatabaseMarker::MissingOrEmpty;
  }

  LibraryPaths::LibraryPaths(std::filesystem::path musicRoot)
    : _managedDataPath{std::move(musicRoot)}
  {
    _managedDataPath /= utility::pathFromUtf8(kManagedDataDirectoryName);
  }

  std::filesystem::path LibraryPaths::managedDataPath() const
  {
    return _managedDataPath;
  }

  std::filesystem::path LibraryPaths::databasePath() const
  {
    return _managedDataPath / utility::pathFromUtf8(kDatabaseDirectoryName);
  }

  std::filesystem::path LibraryPaths::logsPath() const
  {
    return _managedDataPath / utility::pathFromUtf8(kLogsDirectoryName);
  }

  bool LibraryPaths::hasExistingDatabase() const
  {
    auto error = std::error_code{};
    auto const size = std::filesystem::file_size(databasePath() / utility::pathFromUtf8(kLmdbDataFileName), error);
    return !error && size > 0;
  }
} // namespace ao::rt
