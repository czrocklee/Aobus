// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <filesystem>
#include <system_error>

namespace ao::utility::detail
{
  bool isMissingFileError(std::error_code error) noexcept;
  std::filesystem::path parentDirectory(std::filesystem::path const& path);
  bool hasReadAccess(std::filesystem::path const& path) noexcept;
} // namespace ao::utility::detail
