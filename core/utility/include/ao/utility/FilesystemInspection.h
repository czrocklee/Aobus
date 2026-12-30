// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/Error.h>

#include <cstdint>
#include <filesystem>
#include <string>

namespace ao::utility
{
  // Native paths cannot contain NUL. Windows paths must also round-trip through
  // UTF-8; POSIX filenames are byte strings, not necessarily valid UTF-8.
  bool hasValidPathEncoding(std::filesystem::path const& path) noexcept;

  // Diagnostic text only. An unrepresentable path must not mask the original failure.
  std::string quoteDiagnosticPath(std::filesystem::path const& path);

  // Follow links, reporting a missing referent (including a dangling final link) as not_found.
  Result<std::filesystem::file_type> inspectReferentType(std::filesystem::path const& path);

  // Follow links, reporting a dangling final link as an error rather than not_found.
  Result<std::filesystem::file_type> inspectFileType(std::filesystem::path const& path);

  // A missing suffix may not contain '..'. Empty paths, non-directory
  // ancestors and dangling links are errors.
  Result<> validateDirectoryPath(std::filesystem::path directory);

  // For a known regular file. The read-access probe permits concurrent replacement.
  Result<std::uintmax_t> readableFileSize(std::filesystem::path const& path);
} // namespace ao::utility
