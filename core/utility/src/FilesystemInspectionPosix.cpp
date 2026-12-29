// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "utility/FilesystemInspectionPlatform.h"
#include <ao/utility/FilesystemInspection.h>

#ifdef __APPLE__
#include <sys/unistd.h>
#endif
#include <unistd.h>

#include <filesystem>
#include <system_error>

namespace ao::utility
{
  bool hasValidPathEncoding(std::filesystem::path const& path) noexcept
  {
    return !path.native().contains('\0');
  }
} // namespace ao::utility

namespace ao::utility::detail
{
  bool isMissingFileError(std::error_code error) noexcept
  {
    return error == std::errc::no_such_file_or_directory;
  }

  std::filesystem::path parentDirectory(std::filesystem::path const& path)
  {
    return path.parent_path();
  }

  bool hasReadAccess(std::filesystem::path const& path) noexcept
  {
    return ::access(path.c_str(), R_OK) == 0;
  }
} // namespace ao::utility::detail
