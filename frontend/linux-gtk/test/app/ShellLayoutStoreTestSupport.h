// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <cstdint>
#include <filesystem>

namespace ao::gtk::test
{
  std::filesystem::file_time_type backdateWriteTime(std::filesystem::path const& path);

  /// Child process only: limits the size of every file write in the process.
  std::int32_t runLayoutPublicationProbe();
} // namespace ao::gtk::test
