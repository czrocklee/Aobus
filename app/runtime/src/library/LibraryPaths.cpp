// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/library/LibraryPaths.h>

#include <ao/Error.h>
#include <ao/library/MusicLibrary.h>
#include <ao/media/file/File.h>
#include <ao/utility/AtomicFile.h>
#include <ao/utility/FilesystemInspection.h>
#include <ao/utility/Path.h>

#include <filesystem>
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
  } // namespace

  Result<> validateLibraryDirectory(std::filesystem::path directory)
  {
    return utility::validateDirectoryPath(std::move(directory));
  }

  Result<> validateLibraryExportDestination(library::MusicLibrary const& library, std::filesystem::path const& path)
  {
    if (auto res = library.validateExportDestination(path); !res)
    {
      return res;
    }

    auto const targetRes = utility::atomicReplacementPath(path);

    if (!targetRes)
    {
      return makeFailure(targetRes.error());
    }

    if (media::file::File::isSupported(*targetRes))
    {
      return makeFailure(Error::Code::InvalidInput,
                         "Export filename must not use an audio extension: {}",
                         utility::quoteDiagnosticPath(path));
    }

    return {};
  }

  Result<LibraryDatabaseMarker> inspectLibraryDatabase(std::filesystem::path const& databasePath)
  {
    if (databasePath.empty())
    {
      return makeFailure(Error::Code::InvalidInput, "Missing database path");
    }

    auto const dataPath = databasePath / utility::pathFromUtf8(kLmdbDataFileName);
    auto const typeRes = utility::inspectFileType(dataPath);

    if (!typeRes)
    {
      return makeFailure(typeRes.error());
    }

    if (*typeRes == std::filesystem::file_type::not_found)
    {
      return validateLibraryDirectory(databasePath).transform([] { return LibraryDatabaseMarker::MissingOrEmpty; });
    }

    if (*typeRes != std::filesystem::file_type::regular)
    {
      return makeFailure(Error::Code::IoError, "Not a regular file: {}", utility::quoteDiagnosticPath(dataPath));
    }

    if (!std::ifstream{dataPath, std::ios::binary})
    {
      return makeFailure(Error::Code::IoError, "Cannot read {}", utility::quoteDiagnosticPath(dataPath));
    }

    auto error = std::error_code{};
    auto const size = std::filesystem::file_size(dataPath, error);

    if (error)
    {
      return makeFailure(
        Error::Code::IoError, "Cannot inspect {}: {}", utility::quoteDiagnosticPath(dataPath), error.message());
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
    if (!utility::hasValidPathEncoding(_managedDataPath))
    {
      return false;
    }

    auto error = std::error_code{};
    auto const size = std::filesystem::file_size(databasePath() / utility::pathFromUtf8(kLmdbDataFileName), error);
    return !error && size > 0;
  }
} // namespace ao::rt
