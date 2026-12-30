// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/library/track/TrackNavigation.h>

#include <ao/CoreIds.h>
#include <ao/query/Parser.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/TrackRow.h>
#include <ao/rt/library/LibrarySnapshot.h>
#include <ao/uimodel/field/TrackRowField.h>
#include <ao/uimodel/library/track/TrackFilter.h>

#include <string>
#include <string_view>
#include <utility>

namespace ao::uimodel
{
  std::string artistNavigationFilter(std::string_view const artist)
  {
    auto expression = trackFieldTextEqualityFilter(rt::TrackField::Artist, artist);

    if (!query::matchesExpressionSyntax(expression))
    {
      return {};
    }

    return expression;
  }

  TrackNavigationSubject trackNavigationSubject(rt::LibrarySnapshot const& snapshot, TrackId const trackId)
  {
    if (trackId == kInvalidTrackId)
    {
      return {};
    }

    auto optRow = snapshot.trackRow(trackId, rt::TrackRowPathMode::IfUntitled);

    if (!optRow)
    {
      return {.trackId = trackId, .missingFromLibrary = true};
    }

    return {
      .trackId = trackId,
      .title = trackTitleOrFilename(*optRow).value_or(""),
      .artist = std::move(optRow->artist),
      .album = std::move(optRow->album),
      .albumArtist = std::move(optRow->albumArtist),
      .composer = std::move(optRow->composer),
      .work = std::move(optRow->work),
    };
  }

  TrackNavigationSubject trackNavigationSubject(rt::LibrarySnapshot const& snapshot, rt::NowPlayingInfo const& playing)
  {
    auto subject = trackNavigationSubject(snapshot, playing.trackId);

    if (subject.missingFromLibrary)
    {
      subject.title = playing.title;
      subject.artist = playing.artist;
      subject.album = playing.album;
    }

    return subject;
  }

  TrackNavigationTarget TrackNavigationSubject::target(rt::TrackField const field) const noexcept
  {
    if (field == rt::TrackField::Artist && trackId != kInvalidTrackId && !artist.empty())
    {
      return FilterByArtist{};
    }

    if (!canRevealTrack())
    {
      return {};
    }

    if (field == rt::TrackField::Album)
    {
      return rt::BuiltinPreset::Albums;
    }

    if (field == rt::TrackField::Composer && !composer.empty())
    {
      return rt::BuiltinPreset::ClassicalComposers;
    }

    if (field == rt::TrackField::Work && !work.empty())
    {
      return rt::BuiltinPreset::ClassicalWorks;
    }

    return {};
  }
} // namespace ao::uimodel
