// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/shell/ShellText.h"

#include <ao/i18n/MessageCatalog.h>
#include <ao/i18n/MessageRef.h>
#include <ao/i18n/SharedMessageId.h>
#include <ao/i18n/TuiMessageId.h>
#include <ao/library/FileStatus.h>
#include <ao/rt/TrackRow.h>
#include <ao/uimodel/field/TrackRowField.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace ao::tui
{
  using i18n::MessageArgument;
  using i18n::MessageCatalog;
  using i18n::requiredFormat;
  using i18n::requiredText;
  using i18n::SharedMessageId;

  std::optional<TrackFileIssue> trackFileIssue(library::FileStatus status) noexcept
  {
    switch (status)
    {
      case library::FileStatus::Available: break;
      case library::FileStatus::Missing:
        return TrackFileIssue{.marker = '?', .message = SharedMessageId::TrackFileMissing};
      case library::FileStatus::Error: return TrackFileIssue{.marker = '!', .message = SharedMessageId::TrackFileError};
    }

    return std::nullopt;
  }

  std::string chromeText(MessageCatalog const& catalog, i18n::MessageRef const id)
  {
    return std::string{requiredText(catalog, id)};
  }

  std::string playbackVolume(MessageCatalog const& catalog, std::int32_t const percent)
  {
    return requiredFormat(catalog, i18n::TuiMessageId::PlaybackVolume, {MessageArgument{"percent", percent}});
  }

  std::string trackDisplayTitle(MessageCatalog const& catalog, rt::TrackRow const& row)
  {
    if (auto optTitle = uimodel::trackTitleOrFilename(row); optTitle)
    {
      return std::move(*optTitle);
    }

    return requiredFormat(catalog, SharedMessageId::TrackFallback, {{"id", row.id.raw()}});
  }

  std::string librarySection(MessageCatalog const& catalog, std::string_view const name)
  {
    return requiredFormat(catalog, i18n::TuiMessageId::LibrarySection, {MessageArgument{"name", name}});
  }

  std::string libraryRevealedTrack(MessageCatalog const& catalog, std::string_view const track)
  {
    return requiredFormat(catalog, SharedMessageId::LibraryRevealedTrack, {MessageArgument{"track", track}});
  }

  std::string libraryUnknownView(MessageCatalog const& catalog, std::string_view const id)
  {
    return requiredFormat(catalog, SharedMessageId::LibraryUnknownView, {MessageArgument{"id", id}});
  }

  std::string libraryView(MessageCatalog const& catalog, std::string_view const id)
  {
    return requiredFormat(catalog, SharedMessageId::LibraryView, {MessageArgument{"id", id}});
  }
} // namespace ao::tui
