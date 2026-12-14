// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include <ao/rt/completion/QuickFilterMatcher.h>

#include "test/library/TrackTestSupport.h"
#include "test/runtime/RuntimeLibraryTestSupport.h"
#include "test/runtime/completion/CompletionTestSupport.h"
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionService.h>

#include <catch2/catch_message.hpp>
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
  TEST_CASE("QuickFilterMatcher - zero limit leaves an unmaterialized aggregate untouched")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("Blue Moon");
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto const generation = service.aggregateGeneration();
    auto matcher = QuickFilterMatcher{service};

    CHECK(matcher.complete("blue", 0).empty());
    CHECK(service.aggregateGeneration() == generation);
    CHECK(insertTexts(matcher.complete("blue", 1)) == std::vector<std::string>{"\"Blue Moon\""});
    CHECK(service.aggregateGeneration() != generation);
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
    auto const quickGeneration = service.aggregateGeneration();

    constexpr auto kArtist = std::array{TrackField::Artist};
    auto const artists = service.aggregateValues({.fields = kArtist});
    REQUIRE(artists.size() == 1);
    REQUIRE(artists.front().value == "Blue Nile");
    auto const artistGeneration = service.aggregateGeneration();
    REQUIRE(artistGeneration != quickGeneration);

    CHECK(matcher.complete("blue", 0).empty());
    CHECK(service.aggregateGeneration() == artistGeneration);
    CHECK(insertTexts(matcher.complete("blue", 3)) == expected);
    auto const restoredGeneration = service.aggregateGeneration();
    CHECK(restoredGeneration != artistGeneration);
    CHECK(restoredGeneration != quickGeneration);
    CHECK(insertTexts(matcher.complete("note", 1)) == std::vector<std::string>{"\"Blue Note\""});
    CHECK(service.aggregateGeneration() == restoredGeneration);
  }

  TEST_CASE("QuickFilterMatcher - words beyond 64 KiB in dictionary values compete with indexed words")
  {
    auto fixture = MusicLibraryFixture{};
    auto const artist = std::string(65'537, 'Z') + " Echo Echo";
    auto const tag = std::string(65'537, 'B') + " Echo";
    fixture.addTrack(
      library::test::TrackSpec{.title = "Echo Direct", .artist = artist, .album = "Ahead Echo", .tags = {tag}});
    fixture.addTrack(library::test::TrackSpec{.artist = artist});
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    auto matcher = QuickFilterMatcher{service};

    auto const limited = matcher.complete("echo", 2);
    REQUIRE(limited.size() == 2);
    CHECK(limited[0].displayText == "Echo Direct");
    CHECK(limited[1].displayText == artist);
    CHECK(limited[1].detail.frequency == 2);

    auto const all = matcher.complete("echo", 5);
    REQUIRE(all.size() == 4);
    CHECK(all[0].displayText == "Echo Direct");
    CHECK(all[1].displayText == artist);
    CHECK(all[2].displayText == "Ahead Echo");
    CHECK(all[3].displayText == tag);
  }

  TEST_CASE("QuickFilterMatcher - word table exhaustion preserves ranking and deduplication across the scan boundary")
  {
    auto fixture = MusicLibraryFixture{};
    // With 30 distinct keys per word tag, the 32 MiB table fits exactly 23,684 of 23,808 tags.
    // That is not a multiple of 48, so at least one group straddles the cutoff in any aggregate order.
    constexpr std::size_t kGroups = 496;
    constexpr std::size_t kPerInitial = 24;
    auto const appendWords = [](std::vector<std::string>& tags, char initial, std::size_t group)
    {
      for (std::size_t index = 0; index < kPerInitial; ++index)
      {
        tags.push_back(
          std::format("{}{}-a-b-c-d-e-f-g-h-i-j-k-l-m-n-o-p-q-r-s-t-u-v-w-x-y-z-0-1-ZhouJieLun{}a-ZhouJieLun{}b",
                      initial,
                      100 + index,
                      group,
                      group));
      }
    };

    for (auto const initial : {'A', 'Z', 'Z'})
    {
      auto spec = library::test::TrackSpec{.title = "", .artist = "", .album = ""};
      spec.tags.reserve(kGroups * (kPerInitial + 1));

      for (std::size_t group = 10'000; group < 10'000 + kGroups; ++group)
      {
        appendWords(spec.tags, initial, group);
        spec.tags.push_back("周杰倫" + std::to_string(group));
      }

      fixture.addTrack(spec);
    }

    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto const aliasPolicyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, aliasPolicyPtr.get()};
    auto matcher = QuickFilterMatcher{service};

    for (std::size_t group = 10'000; group < 10'000 + kGroups; ++group)
    {
      auto const prefix = "zhoujielun" + std::to_string(group);
      CAPTURE(prefix);
      auto expected = std::vector<std::string>{};
      expected.reserve((2 * kPerInitial) + 1);
      appendWords(expected, 'Z', group);
      appendWords(expected, 'A', group);
      expected.push_back("周杰倫" + std::to_string(group));

      auto const all = matcher.complete(prefix, expected.size() + 1);
      REQUIRE(std::ranges::equal(all, expected, {}, &CompletionItem::displayText));
      auto const limited = matcher.complete(prefix, 3);
      REQUIRE(std::ranges::equal(limited, std::span{expected}.first(3), {}, &CompletionItem::displayText));
    }
  }
} // namespace ao::rt::test
