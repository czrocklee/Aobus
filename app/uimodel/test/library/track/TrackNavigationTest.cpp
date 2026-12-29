// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/uimodel/library/track/TrackNavigation.h>

#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include <ao/CoreIds.h>
#include <ao/rt/PlaybackState.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackPresentation.h>
#include <ao/rt/library/Library.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/library/LibrarySnapshot.h>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <variant>

namespace ao::uimodel::test
{
  TEST_CASE("TrackNavigation - only album navigation is available without track metadata")
  {
    auto const subject = TrackNavigationSubject{.trackId = TrackId{1}};
    CHECK(std::get<rt::BuiltinPreset>(subject.target(rt::TrackField::Album)) == rt::BuiltinPreset::Albums);
    CHECK(std::holds_alternative<std::monostate>(subject.target(rt::TrackField::Artist)));
    CHECK(std::holds_alternative<std::monostate>(subject.target(rt::TrackField::Composer)));
    CHECK(std::holds_alternative<std::monostate>(subject.target(rt::TrackField::Work)));
  }

  TEST_CASE("TrackNavigation - artist equality escapes the value and rejects oversized expressions")
  {
    CHECK(artistNavigationFilter(R"(A "duo"\B)") == R"($artist = "A \"duo\"\\B")");
    CHECK(artistNavigationFilter("").empty());
    CHECK(artistNavigationFilter(std::string(32768, '\\')).empty());
  }

  TEST_CASE("TrackNavigation - playback uses live metadata and retains only artist navigation after deletion")
  {
    auto storage = rt::test::MusicLibraryFixture{};
    auto changes = rt::test::makeStateOnlyLibraryChanges(storage.library());
    auto commands = rt::test::LibraryCommandsFixture{storage.library(), changes};
    auto const id = commands.addTrack({
      .title = "Live title",
      .artist = "Live artist",
      .album = "Live album",
      .albumArtist = "Album artist",
      .composer = "Composer",
      .work = "Work",
    });
    auto const playing = rt::NowPlayingInfo{
      .trackId = id,
      .title = "Launch title",
      .artist = "Launch artist",
      .album = "Launch album",
    };

    auto const live = trackNavigationSubject(commands.library().snapshot(), playing);
    CHECK(live.trackId == id);
    CHECK(live.canRevealTrack());
    CHECK(live.title == "Live title");
    CHECK(live.artist == "Live artist");
    CHECK(live.album == "Live album");
    CHECK(live.albumArtist == "Album artist");
    CHECK(live.composer == "Composer");
    CHECK(live.work == "Work");
    CHECK(std::holds_alternative<FilterByArtist>(live.target(rt::TrackField::Artist)));
    CHECK(std::get<rt::BuiltinPreset>(live.target(rt::TrackField::Composer)) == rt::BuiltinPreset::ClassicalComposers);
    CHECK(std::get<rt::BuiltinPreset>(live.target(rt::TrackField::Work)) == rt::BuiltinPreset::ClassicalWorks);
    CHECK(std::holds_alternative<std::monostate>(live.target(rt::TrackField::Title)));

    REQUIRE(commands.runTask(commands.commands().deleteTrackAsync(id)));
    auto const snapshot = commands.library().snapshot();
    auto const focused = trackNavigationSubject(snapshot, id);
    CHECK(focused.trackId == id);
    CHECK_FALSE(focused.canRevealTrack());
    CHECK(std::holds_alternative<std::monostate>(focused.target(rt::TrackField::Album)));
    CHECK(std::holds_alternative<std::monostate>(focused.target(rt::TrackField::Artist)));

    auto const retained = trackNavigationSubject(snapshot, playing);
    CHECK(retained.trackId == id);
    CHECK_FALSE(retained.canRevealTrack());
    CHECK(retained.title == playing.title);
    CHECK(retained.artist == playing.artist);
    CHECK(retained.album == playing.album);
    CHECK(std::holds_alternative<FilterByArtist>(retained.target(rt::TrackField::Artist)));
    CHECK(std::holds_alternative<std::monostate>(retained.target(rt::TrackField::Album)));
  }
} // namespace ao::uimodel::test
