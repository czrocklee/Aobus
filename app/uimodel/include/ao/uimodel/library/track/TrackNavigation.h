// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/CoreIds.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>

#include <string>
#include <string_view>
#include <variant>

namespace ao::rt
{
  class LibrarySnapshot;
  struct NowPlayingInfo;
}

namespace ao::uimodel
{
  struct FilterByArtist final
  {};

  using TrackNavigationTarget = std::variant<std::monostate, FilterByArtist, rt::BuiltinPreset>;

  struct TrackNavigationSubject final
  {
    TrackId trackId = kInvalidTrackId;
    std::string title{};
    std::string artist{};
    std::string album{};
    std::string albumArtist{};
    std::string composer{};
    std::string work{};
    bool missingFromLibrary = false;

    bool canRevealTrack() const noexcept { return trackId != kInvalidTrackId && !missingFromLibrary; }
    TrackNavigationTarget target(rt::TrackField field) const noexcept;
    bool operator==(TrackNavigationSubject const&) const = default;
  };

  std::string artistNavigationFilter(std::string_view artist);
  TrackNavigationSubject trackNavigationSubject(rt::LibrarySnapshot const& snapshot, TrackId trackId);
  TrackNavigationSubject trackNavigationSubject(rt::LibrarySnapshot const& snapshot, rt::NowPlayingInfo const& playing);
} // namespace ao::uimodel
