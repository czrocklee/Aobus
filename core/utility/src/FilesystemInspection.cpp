// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/utility/FilesystemInspection.h>

#include "utility/FilesystemInspectionPlatform.h"
#include <ao/Error.h>
#include <ao/utility/Path.h>
#include <ao/utility/UnicodeText.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace ao::utility
{
  namespace
  {
    bool isMissing(std::filesystem::file_status status, std::error_code error)
    {
      return status.type() == std::filesystem::file_type::not_found && (!error || detail::isMissingFileError(error));
    }
  } // namespace

  std::string quoteDiagnosticPath(std::filesystem::path const& path)
  {
    try
    {
      return quoteDiagnosticText(pathToUtf8(path));
    }
    catch (std::system_error const&)
    {
      return quoteDiagnosticText("<unrepresentable path>");
    }
  }

  Result<std::filesystem::file_type> inspectReferentType(std::filesystem::path const& path)
  {
    if (!hasValidPathEncoding(path))
    {
      return makeFailure(Error::Code::InvalidInput, "Invalid filesystem path encoding");
    }

    auto error = std::error_code{};

    if (auto const status = std::filesystem::status(path, error); !error || isMissing(status, error))
    {
      return status.type();
    }

#ifndef _WIN32
    // A dangling link can name a child of a regular file, yielding ENOTDIR rather than ENOENT.
    if (error == std::errc::not_a_directory)
    {
      return std::filesystem::file_type::not_found;
    }
#endif

    return makeFailure(Error::Code::IoError, error.message());
  }

  Result<std::filesystem::file_type> inspectFileType(std::filesystem::path const& path)
  {
    if (!hasValidPathEncoding(path))
    {
      return makeFailure(Error::Code::InvalidInput, "Invalid filesystem path encoding");
    }

    auto error = std::error_code{};
    auto status = std::filesystem::status(path, error);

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
        // A concurrent creator may have supplied the entry between the two lookups.
        status = std::filesystem::status(path, error);

        if (isMissing(status, error))
        {
          return makeFailure(Error::Code::IoError, "Cannot resolve {}", quoteDiagnosticPath(path));
        }
      }
    }

    if (error)
    {
      return makeFailure(Error::Code::IoError, "Cannot inspect {}: {}", quoteDiagnosticPath(path), error.message());
    }

    return status.type();
  }

  Result<> validateDirectoryPath(std::filesystem::path directory)
  {
    if (directory.empty())
    {
      return makeFailure(Error::Code::InvalidInput, "Missing directory path");
    }

    bool unresolvedParent = false;

    while (!directory.empty())
    {
      auto const typeRes = inspectFileType(directory);

      if (!typeRes)
      {
        return makeFailure(typeRes.error());
      }

      if (*typeRes == std::filesystem::file_type::directory)
      {
        break;
      }

      if (auto parent = detail::parentDirectory(directory);
          *typeRes == std::filesystem::file_type::not_found && parent != directory)
      {
        unresolvedParent = unresolvedParent || directory.filename() == "..";
        directory = std::move(parent);
        continue;
      }

      return makeFailure(Error::Code::IoError, "Not a directory: {}", quoteDiagnosticPath(directory));
    }

    if (unresolvedParent)
    {
      return makeFailure(
        Error::Code::InvalidInput, "Invalid directory path: cannot resolve '..' before creation; use a direct path");
    }

    return {};
  }

  Result<std::uintmax_t> readableFileSize(std::filesystem::path const& path)
  {
    if (!hasValidPathEncoding(path))
    {
      return makeFailure(Error::Code::InvalidInput, "Invalid filesystem path encoding");
    }

    if (!detail::hasReadAccess(path))
    {
      return makeFailure(Error::Code::IoError, "Cannot read {}", quoteDiagnosticPath(path));
    }

    auto error = std::error_code{};
    auto const size = std::filesystem::file_size(path, error);

    if (error)
    {
      return makeFailure(Error::Code::IoError, "Cannot inspect {}: {}", quoteDiagnosticPath(path), error.message());
    }

    return size;
  }
} // namespace ao::utility
