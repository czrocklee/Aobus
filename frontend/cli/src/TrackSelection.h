// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ao::library
{
  class MusicLibrary;
}

namespace ao::rt
{
  class LibrarySnapshot;
}

namespace ao::cli
{
  class CliRuntime;

  std::vector<TrackId> queryMatchingTrackIds(library::MusicLibrary const& library, std::string const& filter);
  std::vector<TrackId> requireTrackIds(rt::LibrarySnapshot const& snapshot, std::vector<std::uint32_t> const& rawIds);

  /// A selector is required, but a filter that matches no tracks returns an empty vector.
  std::vector<TrackId> resolveRequiredTrackIds(CliRuntime& cli,
                                               std::string_view command,
                                               std::vector<std::uint32_t> const& rawIds,
                                               std::optional<std::string> const& optFilter);
} // namespace ao::cli
