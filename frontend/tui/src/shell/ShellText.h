// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#pragma once

#include <ao/i18n/MessageCatalog.h>
#include <ao/library/FileStatus.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ao::rt
{
  struct TrackRow;
}

namespace ao::tui
{
  struct TrackFileIssue final
  {
    char marker;
    i18n::MessageId message;
  };

  std::optional<TrackFileIssue> trackFileIssue(library::FileStatus status) noexcept;

  /// Resolves argument-free text and the fixed argument-bearing TUI chrome cases; other invalid selections fail closed.
  std::string chromeText(i18n::MessageCatalog const& catalog, i18n::MessageId id);
  std::string overlayHintText(i18n::MessageCatalog const& catalog, i18n::MessageId id);
  std::string playbackVolume(i18n::MessageCatalog const& catalog, std::int32_t percent);
  std::string trackDisplayTitle(i18n::MessageCatalog const& catalog, rt::TrackRow const& row);
  std::string librarySection(i18n::MessageCatalog const& catalog, std::string_view name);
  std::string libraryRevealedTrack(i18n::MessageCatalog const& catalog, std::string_view track);
  std::string libraryUnknownView(i18n::MessageCatalog const& catalog, std::string_view id);
  std::string libraryView(i18n::MessageCatalog const& catalog, std::string_view id);
} // namespace ao::tui
