// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryPaths.h>

#include <ao/Error.h>
#include <ao/utility/Path.h>

#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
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

    bool isMissing(std::filesystem::file_status status, std::error_code error)
    {
      return status.type() == std::filesystem::file_type::not_found &&
             (!error || error == std::errc::no_such_file_or_directory);
    }

    Result<LibraryDatabaseMarker> dataFileMarker(std::filesystem::path const& dataPath)
    {
      auto error = std::error_code{};
      auto const size = std::filesystem::file_size(dataPath, error);

      if (error)
      {
        return makeError(
          Error::Code::IoError, std::format("Cannot inspect {:?}: {}", utility::pathToUtf8(dataPath), error.message()));
      }

      // Failed Windows preparation can leave an empty file before LMDB initializes the library.
      return size > 0 ? LibraryDatabaseMarker::Nonempty : LibraryDatabaseMarker::MissingOrEmpty;
    }
  } // namespace

  Result<LibraryDatabaseMarker> inspectLibraryDatabase(std::filesystem::path const& databasePath)
  {
    if (databasePath.empty())
    {
      return makeError(Error::Code::InvalidInput, "Missing database path");
    }

    // A dangling ancestor otherwise looks like a missing database directory.
    auto const dataPath = databasePath / utility::pathFromUtf8(kLmdbDataFileName);
    auto path = dataPath.root_path();

    for (auto const& component : dataPath.relative_path())
    {
      path /= component;
      auto error = std::error_code{};
      auto const status = std::filesystem::status(path, error);

      if (isMissing(status, error))
      {
        auto const entry = std::filesystem::symlink_status(path, error);

        if (isMissing(entry, error))
        {
          return LibraryDatabaseMarker::MissingOrEmpty;
        }
      }

      if (error)
      {
        return makeError(
          Error::Code::IoError, std::format("Cannot inspect {:?}: {}", utility::pathToUtf8(path), error.message()));
      }

      auto const expected =
        path == dataPath ? std::filesystem::file_type::regular : std::filesystem::file_type::directory;

      if (status.type() != expected)
      {
        return makeError(Error::Code::IoError, std::format("Unexpected file type at {:?}", utility::pathToUtf8(path)));
      }
    }

    if (!std::ifstream{dataPath, std::ios::binary})
    {
      return makeError(Error::Code::IoError, std::format("Cannot read {:?}", utility::pathToUtf8(dataPath)));
    }

    return dataFileMarker(dataPath);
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
    return dataFileMarker(databasePath() / utility::pathFromUtf8(kLmdbDataFileName)) == LibraryDatabaseMarker::Nonempty;
  }
} // namespace ao::rt
