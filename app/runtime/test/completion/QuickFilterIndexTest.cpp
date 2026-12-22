// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Aobus Contributors

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include <ao/async/Runtime.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/CompletionResult.h>
#include <ao/rt/completion/CompletionService.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/rt/library/LibraryChanges.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ao::rt::test
{
  namespace
  {
    class PreparedFilter final
    {
    public:
      explicit PreparedFilter(MusicLibraryFixture& fixture, bool withAliases = false)
        : _changes{makeLibraryChanges(_executor, fixture.library())}
        , _policyPtr{withAliases ? i18n::createIcuCompletionAliasPolicy() : nullptr}
        , _service{fixture.library(), _changes, nullptr, _policyPtr.get(), &_runtime}
      {
        _service.enableQuickPreparation(withAliases ? i18n::createIcuCompletionAliasPolicy() : nullptr);
      }

      std::vector<CompletionItem> query(std::string_view prefix, std::size_t limit = kCompletionResultLimit)
      {
        CAPTURE(prefix, limit);
        auto matcher = QuickFilterMatcher{_service};
        auto matches = matcher.query(prefix, limit);

        if (_firstQuery)
        {
          REQUIRE(matches.status.isPending());
          _firstQuery = false;
        }

        if (matches.status.isPending())
        {
          auto const subscription = _service.onQuickReady([&] { matches = matcher.query(prefix, limit); });
          REQUIRE(_executor.tryDrainUntil([&] { return !matches.status.isPending(); }));
        }

        REQUIRE(matches.status.isDefinitive());
        return std::move(matches.items);
      }

      std::vector<CompletionItem> complete(std::string_view prefix, std::size_t limit)
      {
        return QuickFilterMatcher{_service}.complete(prefix, limit);
      }

    private:
      ManualExecutor _executor;
      LibraryChanges _changes;
      async::Runtime _runtime{_executor, 1};
      std::unique_ptr<CompletionAliasPolicy> _policyPtr;
      CompletionService _service;
      bool _firstQuery = true;
    };

    void checkDisplays(std::vector<CompletionItem> const& items, std::initializer_list<std::string_view> expected)
    {
      CAPTURE(expected);
      REQUIRE(items.size() == expected.size());
      std::size_t index = 0;

      for (auto const text : expected)
      {
        CAPTURE(index);
        CHECK(items[index].displayText == text);
        ++index;
      }
    }
  } // namespace

  TEST_CASE("QuickFilterMatcher - zero padding does not extend a short value through a literal NUL", "[concurrency]")
  {
    constexpr auto kValue = std::string_view{"ab\0x", 4};
    constexpr auto kPrefix = std::string_view{"ab\0", 3};
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("ab");
    fixture.addTrack(kValue);
    auto filter = PreparedFilter{fixture};

    checkDisplays(filter.query("ab", 2), {"ab", kValue});
    checkDisplays(filter.query(kPrefix, 2), {kValue});
    checkDisplays(filter.complete(kPrefix, 2), {kValue});
  }

  TEST_CASE("QuickFilterMatcher - matches a prefix ending in DEL literally", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("DEL\x7FSong");
    fixture.addTrack("DELxSong");
    auto filter = PreparedFilter{fixture};

    checkDisplays(filter.query("DEL\x7F"), {"DEL\x7FSong"});
  }

  TEST_CASE("QuickFilterMatcher - non-ASCII prefix bytes compare verbatim and are not word delimiters", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("CaféSong");
    fixture.addTrack("CAFÉSong");
    fixture.addTrack("Cafe Song");
    auto filter = PreparedFilter{fixture};

    checkDisplays(filter.query("café"), {"CaféSong"});
    checkDisplays(filter.query("Song"), {"Cafe Song"});
  }

  TEST_CASE("QuickFilterMatcher - verifies long prefixes before ranking direct and repeated word matches",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("WonderfulWorldWide");
    fixture.addTrack("WonderfulWorldWitch");
    fixture.addTrack("Song WonderfulWorldWide WonderfulWorldWide");
    fixture.addTrack("Song WonderfulWorldWitch");
    fixture.addTrack("WonderfulWorldWitch WonderfulWorldWide");
    auto filter = PreparedFilter{fixture};

    checkDisplays(
      filter.query("wonderfulworldwid"),
      {"WonderfulWorldWide", "Song WonderfulWorldWide WonderfulWorldWide", "WonderfulWorldWitch WonderfulWorldWide"});
    CHECK(filter.query("wonderfulworldwin").empty());
  }

  TEST_CASE("QuickFilterMatcher - checks colliding long word prefixes inside adjacent separators", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const dense = "Band" + std::string(65'450, '-') + "ABCDEFGHIJKLMNOPskip---abcdefghijklmnopLive";
    fixture.addTrack(dense);
    fixture.addTrack("Song---ABCDEFGHIJKLMNOPskip");
    auto filter = PreparedFilter{fixture};

    checkDisplays(filter.query("--ABCDEFGHIJKLMNOPlive"), {dense});
    CHECK(filter.query("--ABCDEFGHIJKLMNOPlost").empty());
    checkDisplays(filter.query("-"), {dense, "Song---ABCDEFGHIJKLMNOPskip"});
  }

  TEST_CASE("QuickFilterMatcher - ranks late words of many-word values in the same tier as ordinary words",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto numbered = std::string{};

    for (std::size_t number = 0; number < 128; ++number)
    {
      numbered += "-" + std::to_string(number);
    }

    auto const direct = "Zhou" + numbered + "-Zhou";
    auto const repeated = "Song Zhou" + numbered + "--ZhouTail";
    fixture.addTrack(direct);
    fixture.addTrack(repeated);
    fixture.addTrack(repeated);
    fixture.addTrack("Ahead Zhou");
    fixture.addTrack("周杰倫");
    fixture.addTrack("周杰倫");
    fixture.addTrack("周杰倫");
    auto filter = PreparedFilter{fixture, true};

    checkDisplays(filter.query("zhou", 2), {direct, repeated});
    auto const all = filter.query("zhou", 8);
    checkDisplays(all, {direct, repeated, "Ahead Zhou", "周杰倫"});
    CHECK(all[1].detail.frequency == 2);
    CHECK(all[3].detail.frequency == 3);
    checkDisplays(filter.query("-zhoutail"), {repeated});
  }

  TEST_CASE("QuickFilterMatcher - finds all 4097 hyphenated values by their final words", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const stem = std::string{"a-b-c-d-e-f-g-h-i-j-k-l-m-n-o-p-q-r-s-t-u-v-w-x-y-z-0-1-2-3-4-5-6-7-"};
    auto spec = library::test::TrackSpec{.title = stem + "Tail9999", .artist = "", .album = ""};

    for (std::size_t group = 0; group < 64; ++group)
    {
      for (std::size_t index = 0; index < 64; ++index)
      {
        spec.tags.push_back(stem + std::format("Tail{:02}{:02}", group, index));
      }
    }

    fixture.addTrack(spec);
    auto filter = PreparedFilter{fixture};
    checkDisplays(filter.query("Tail9999", 1), {spec.title});

    // The worker can visit tags in any order. Probe every exception in result-sized groups.
    for (std::size_t group = 0; group < 64; ++group)
    {
      CAPTURE(group);
      auto const matches = filter.query(std::format("Tail{:02}", group));
      auto const expected = std::span{spec.tags}.subspan(group * 64, 64);
      REQUIRE(std::ranges::equal(matches, expected, {}, &CompletionItem::displayText));
    }
  }

  TEST_CASE("QuickFilterMatcher - distinguishes numbered tags sharing long prefixes", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto spec = library::test::TrackSpec{};

    for (std::size_t number = 1000; number < 1256; ++number)
    {
      spec.tags.push_back("Collection Alpha " + std::to_string(number));
      spec.tags.push_back("Collection Beta " + std::to_string(number));
    }

    fixture.addTrack(spec);
    fixture.addTrack("Collection Beta 1249");
    auto filter = PreparedFilter{fixture};

    auto const broad = filter.query("collection", 3);
    checkDisplays(broad, {"Collection Beta 1249", "Collection Alpha 1000", "Collection Alpha 1001"});
    CHECK(broad.front().detail.frequency == 2);
    checkDisplays(filter.query("collection alpha 1255"), {"Collection Alpha 1255"});
    checkDisplays(filter.query("1255"), {"Collection Alpha 1255", "Collection Beta 1255"});
    CHECK(filter.query("1256").empty());
  }

  TEST_CASE("QuickFilterMatcher - words beyond 64 KiB in dictionary values compete with indexed words", "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const artist = std::string(65'537, 'Z') + " Echo Echo";
    auto const tag = std::string(65'537, 'B') + " Echo";
    fixture.addTrack(
      library::test::TrackSpec{.title = "Echo Direct", .artist = artist, .album = "Ahead Echo", .tags = {tag}});
    fixture.addTrack(library::test::TrackSpec{.artist = artist});
    auto filter = PreparedFilter{fixture};

    auto const limited = filter.query("echo", 2);
    checkDisplays(limited, {"Echo Direct", artist});
    CHECK(limited[1].detail.frequency == 2);
    checkDisplays(filter.query("echo", 5), {"Echo Direct", artist, "Ahead Echo", tag});
    checkDisplays(filter.complete("echo", 5), {"Echo Direct", artist, "Ahead Echo", tag});
  }

  TEST_CASE("QuickFilterMatcher - word table exhaustion preserves ranking and deduplication across the scan boundary",
            "[concurrency]")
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

    auto filter = PreparedFilter{fixture, true};

    for (std::size_t group = 10'000; group < 10'000 + kGroups; ++group)
    {
      auto const prefix = "zhoujielun" + std::to_string(group);
      CAPTURE(prefix);
      auto expected = std::vector<std::string>{};
      expected.reserve((2 * kPerInitial) + 1);
      appendWords(expected, 'Z', group);
      appendWords(expected, 'A', group);
      expected.push_back("周杰倫" + std::to_string(group));

      auto const all = filter.query(prefix, expected.size() + 1);
      REQUIRE(std::ranges::equal(all, expected, {}, &CompletionItem::displayText));
      auto const limited = filter.query(prefix, 3);
      REQUIRE(std::ranges::equal(limited, std::span{expected}.first(3), {}, &CompletionItem::displayText));
    }
  }
} // namespace ao::rt::test
