// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include "test/library/TrackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/runtime/completion/CompletionTestSupport.h"
#include "test/runtime/library/LibraryChangesTestAccess.h"
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/library/MusicLibrary.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/library/LibraryChanges.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <span>
#include <string>
#include <vector>

namespace ao::rt::test
{
  TEST_CASE("QuickFilterMatcher - refreshes titles and artist aliases after a reset-only rebuild through tags")
  {
    auto fixture = MusicLibraryFixture{};
    auto const id =
      fixture.addTrack(library::test::TrackSpec{.title = "Alpha Song", .artist = "周杰倫", .tags = {"Original"}});
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    auto matcher = QuickFilterMatcher{service};
    REQUIRE(insertTexts(matcher.complete("Alpha", 8)) == std::vector<std::string>{"\"Alpha Song\""});
    REQUIRE(insertTexts(matcher.complete("zhoujielun", 8)) == std::vector<std::string>{"\"周杰倫\""});

    fixture.updateTrack(id,
                        [](library::test::TrackSpec& spec)
                        {
                          spec.title = "Bravo Tune";
                          spec.artist = "王菲";
                          spec.tags = {"Replaced"};
                        });
    auto const revision = fixture.library().libraryRevision(fixture.library().readTransaction());
    LibraryChangesAccess::publish(changes, LibraryChangeSet{.libraryRevision = revision, .libraryReset = true});
    auto const tags = service.tags();
    REQUIRE(tags.size() == 1);
    REQUIRE(tags.front().value == "Replaced");

    CHECK(matcher.complete("zhoujielun", 8).empty());
    CHECK(insertTexts(matcher.complete("wangfei", 8)) == std::vector<std::string>{"\"王菲\""});
    CHECK(matcher.complete("Alpha", 8).empty());
    CHECK(insertTexts(matcher.complete("Tune", 8)) == std::vector<std::string>{"\"Bravo Tune\""});
  }

  TEST_CASE("QuickFilterMatcher - a published insertion adds a second match to the same prefix")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("Alpha Song");
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};
    REQUIRE(insertTexts(matcher.complete("alp", 8)) == std::vector<std::string>{"\"Alpha Song\""});

    addTrackAndPublish(fixture.library(), changes, library::test::TrackSpec{.title = "Alpine Song"});

    CHECK(insertTexts(matcher.complete("alp", 8)) == std::vector<std::string>{"\"Alpha Song\"", "\"Alpine Song\""});
  }

  TEST_CASE("QuickFilterMatcher - oversized requests return the 64 highest ranked matches")
  {
    auto fixture = MusicLibraryFixture{};
    auto spec = library::test::TrackSpec{.title = "Session 65"};

    for (std::size_t number = 1; number <= 65; ++number)
    {
      spec.tags.push_back(std::format("Session {:02}", number));
    }

    fixture.addTrack(spec);
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};

    auto const items = matcher.complete("session", 65);
    REQUIRE(items.size() == 64);
    checkCompletionItem(items.front(), "Session 65", "\"Session 65\"", CompletionDetailKind::Frequency, 2, 0);
    checkCompletionItem(items.back(), "Session 63", "\"Session 63\"", CompletionDetailKind::Frequency, 1, 63);
    CHECK(std::ranges::equal(
      std::span{items}.subspan(1), std::span{spec.tags}.first(63), {}, &CompletionItem::displayText));
  }

  TEST_CASE("QuickFilterMatcher - restores Quick fields and tags after another aggregate evicts them")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{.title = "Blue Moon", .artist = "Blue Nile", .tags = {"Blue Note"}});
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};
    auto const expected = std::vector<std::string>{"\"Blue Moon\"", "\"Blue Nile\"", "\"Blue Note\""};
    REQUIRE(insertTexts(matcher.complete("blue", 3)) == expected);

    constexpr auto kArtist = std::array{TrackField::Artist};
    auto const artists = service.aggregateValues({.fields = kArtist});
    REQUIRE(artists.size() == 1);
    REQUIRE(artists.front().value == "Blue Nile");

    CHECK(insertTexts(matcher.complete("blue", 3)) == expected);
    CHECK(insertTexts(matcher.complete("note", 1)) == std::vector<std::string>{"\"Blue Note\""});
  }
} // namespace ao::rt::test
