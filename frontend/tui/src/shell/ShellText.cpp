// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "tui/shell/ShellText.h"

#include <ao/i18n/MessageCatalog.h>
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
  using i18n::MessageId;
  using i18n::requiredFormat;
  using i18n::requiredText;

  std::optional<TrackFileIssue> trackFileIssue(library::FileStatus status) noexcept
  {
    switch (status)
    {
      case library::FileStatus::Available: break;
      case library::FileStatus::Missing:
        return TrackFileIssue{.marker = '?', .message = MessageId::TuiDetailFileMissing};
      case library::FileStatus::Error: return TrackFileIssue{.marker = '!', .message = MessageId::TuiDetailFileError};
    }

    return std::nullopt;
  }

  std::string chromeText(MessageCatalog const& catalog, MessageId const id)
  {
    switch (id)
    {
      case MessageId::TuiShellCommandPaletteFooter:
        return requiredFormat(catalog,
                              id,
                              {
                                MessageArgument{"completeKey", "Tab"},
                                MessageArgument{"runKey", "Enter"},
                                MessageArgument{"cancelKey", "Esc"},
                              });
      case MessageId::TuiShellQuickFilterFooter:
        return requiredFormat(catalog,
                              id,
                              {
                                MessageArgument{"acceptKey", "Enter"},
                                MessageArgument{"completeKey", "Tab"},
                                MessageArgument{"keepKey", "Esc"},
                              });
      case MessageId::TuiQuickFilterClearedFooter:
      case MessageId::TuiQuickFilterUnchangedFooter:
      case MessageId::TuiQuickFilterEmptyFooter:
      case MessageId::TuiQuickFilterLiteralFooter:
        return requiredFormat(catalog, id, {{"acceptKey", "Enter"}, {"keepKey", "Esc"}});
      case MessageId::TuiShellHelpFooter: return requiredFormat(catalog, id, {MessageArgument{"closeKey", "Esc"}});
      default: return std::string{requiredText(catalog, id)};
    }
  }

  std::string overlayHintText(MessageCatalog const& catalog, MessageId const id)
  {
    switch (id)
    {
      case MessageId::TuiShellHintPipeline:
        return requiredFormat(catalog,
                              id,
                              {
                                MessageArgument{"toggleState", "unbound"},
                                MessageArgument{"toggleKey", ""},
                                MessageArgument{"closeKey", "Esc"},
                              });
      case MessageId::TuiShellHintOutput:
      case MessageId::TuiShellHintViews:
        return requiredFormat(catalog,
                              id,
                              {
                                MessageArgument{"toggleState", "unbound"},
                                MessageArgument{"toggleKey", ""},
                                MessageArgument{"selectKey", "Enter"},
                                MessageArgument{"closeKey", "Esc"},
                              });
      default: return {};
    }
  }

  std::string playbackVolume(MessageCatalog const& catalog, std::int32_t const percent)
  {
    return requiredFormat(catalog, MessageId::TuiPlaybackVolume, {MessageArgument{"percent", percent}});
  }

  std::string trackDisplayTitle(MessageCatalog const& catalog, rt::TrackRow const& row)
  {
    if (auto optTitle = uimodel::trackTitleOrFilename(row); optTitle)
    {
      return std::move(*optTitle);
    }

    return requiredFormat(catalog, MessageId::TrackFallback, {{"id", row.id.raw()}});
  }

  std::string librarySection(MessageCatalog const& catalog, std::string_view const name)
  {
    return requiredFormat(catalog, MessageId::TuiLibrarySection, {MessageArgument{"name", name}});
  }

  std::string libraryRevealedTrack(MessageCatalog const& catalog, std::string_view const track)
  {
    return requiredFormat(catalog, MessageId::TuiLibraryRevealedTrack, {MessageArgument{"track", track}});
  }

  std::string libraryUnknownView(MessageCatalog const& catalog, std::string_view const id)
  {
    return requiredFormat(catalog, MessageId::TuiLibraryUnknownView, {MessageArgument{"id", id}});
  }

  std::string libraryView(MessageCatalog const& catalog, std::string_view const id)
  {
    return requiredFormat(catalog, MessageId::TuiLibraryView, {MessageArgument{"id", id}});
  }
} // namespace ao::tui
