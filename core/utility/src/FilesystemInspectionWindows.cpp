// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "utility/FilesystemInspectionPlatform.h"
#include <ao/utility/FilesystemInspection.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstddef>
#include <filesystem>
#include <system_error>
#include <tuple>

namespace ao::utility
{
  bool hasValidPathEncoding(std::filesystem::path const& path) noexcept
  {
    return !path.native().contains(L'\0') &&
           ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0, nullptr, nullptr) != 0;
  }
} // namespace ao::utility

namespace ao::utility::detail
{
  bool isMissingFileError(std::error_code error) noexcept
  {
    // MSVC also maps ERROR_INVALID_NAME to std::errc::no_such_file_or_directory.
    return error == std::error_code{ERROR_FILE_NOT_FOUND, std::system_category()} ||
           error == std::error_code{ERROR_PATH_NOT_FOUND, std::system_category()};
  }

  std::filesystem::path parentDirectory(std::filesystem::path const& path)
  {
    constexpr std::size_t kExtendedDriveNameLength = 6;
    auto parent = path.parent_path();

    // MSVC treats the drive in an extended path as a filename. Keep the root separator to avoid naming the volume.
    if (parent.native().starts_with(LR"(\\?\)") && parent.native().size() == kExtendedDriveNameLength &&
        parent.relative_path().has_root_name())
    {
      parent += L'\\';
    }

    return parent;
  }

  bool hasReadAccess(std::filesystem::path const& path) noexcept
  {
    auto* const handle = ::CreateFileW(path.c_str(),
                                       GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL,
                                       nullptr);

    if (handle == INVALID_HANDLE_VALUE)
    {
      return false;
    }

    std::ignore = ::CloseHandle(handle);
    return true;
  }
} // namespace ao::utility::detail
