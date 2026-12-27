// SPDX-License-Identifier: MIT
// Copyright (c) 2024-2026 Aobus Contributors

#include <ao/rt/completion/CompletionService.h>

#include "async/testing/ExecutorTestSupport.h"
#include "library/testing/PhysicalStoreTestSupport.h"
#include "library/testing/TrackTestSupport.h"
#include "library/testing/WritableLibraryTestSupport.h"
#include "runtime/library/LibraryWriteLane.h"
#include "runtime/test/library/LibraryWriteLaneTestSupport.h"
#include "runtime/testing/AppRuntimeTestSupport.h"
#include "runtime/testing/RuntimeLibraryTestSupport.h"
#include "runtime/testing/library/LibraryChangesTestAccess.h"
#include "testing/TestFixtureSupport.h"
#include <ao/CoreIds.h>
#include <ao/Error.h>
#include <ao/async/Runtime.h>
#include <ao/i18n/IcuCompletionAliases.h>
#include <ao/i18n/IcuTextOrdering.h>
#include <ao/library/Credits.h>
#include <ao/library/DictionaryStore.h>
#include <ao/library/LibraryWrite.h>
#include <ao/library/WriteTransaction.h>
#include <ao/rt/ListMutation.h>
#include <ao/rt/TrackField.h>
#include <ao/rt/TrackMutation.h>
#include <ao/rt/completion/CompletionAliasPolicy.h>
#include <ao/rt/completion/CompletionItem.h>
#include <ao/rt/completion/QuickFilterMatcher.h>
#include <ao/rt/library/LibraryChanges.h>
#include <ao/rt/library/LibraryCommands.h>
#include <ao/rt/ordering/TextOrderingPolicy.h>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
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
    class RecordingCompletionAliasPolicy : public CompletionAliasPolicy
    {
    public:
      Result<> makeAliasesInto(std::vector<std::string>& output, std::string_view const text) const override
      {
        _inputs.emplace_back(text);
        output.clear();

        if (text == "周杰倫")
        {
          output.emplace_back("zhoujielun");
        }
        else if (text == "王菲")
        {
          output.emplace_back("wangfei");
        }
        else if (text == "宇多田ヒカル")
        {
          output.emplace_back("hikaru");
        }
        else if (text == "音乐")
        {
          output.emplace_back("yinle");
        }
        else if (text == "Echo Set")
        {
          output.emplace_back("echoes");
        }

        return {};
      }

      std::size_t callCount() const noexcept { return _inputs.size(); }

      std::size_t callCount(std::string_view const text) const
      {
        return static_cast<std::size_t>(std::ranges::count(_inputs, text));
      }

    private:
      mutable std::vector<std::string> _inputs;
    };

    std::vector<std::pair<std::string, std::uint32_t>> pairs(std::span<VocabularyEntry const> entries)
    {
      auto result = std::vector<std::pair<std::string, std::uint32_t>>{};

      for (auto const& entry : entries)
      {
        result.emplace_back(entry.value, entry.frequency);
      }

      return result;
    }

    std::vector<std::string> aliasValues(std::span<std::string const> aliases)
    {
      return {aliases.begin(), aliases.end()};
    }

    std::vector<std::pair<std::string, std::uint32_t>> sortedPairs(std::span<VocabularyEntry const> entries)
    {
      auto result = pairs(entries);
      std::ranges::sort(result);
      return result;
    }
  } // namespace

  TEST_CASE("CompletionService - frequency ranks first and locale orders vocabulary ties")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .artist = "ä"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Two", .artist = "z"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Three", .artist = "Zebra"});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Four", .artist = "Zebra"});
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto germanPolicyRes = i18n::createIcuTextOrderingPolicy("de-DE");
    auto swedishPolicyRes = i18n::createIcuTextOrderingPolicy("sv-SE");
    REQUIRE(germanPolicyRes);
    REQUIRE(swedishPolicyRes);

    auto german = CompletionService{libraryFixture.library(), changes, germanPolicyRes->get()};
    auto swedish = CompletionService{libraryFixture.library(), changes, swedishPolicyRes->get()};

    CHECK(pairs(german.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Zebra", 2}, {"ä", 1}, {"z", 1}});
    CHECK(pairs(swedish.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Zebra", 2}, {"z", 1}, {"ä", 1}});
  }

  TEST_CASE("CompletionService - live locale change invalidates materialized vocabulary")
  {
    auto libraryFixture = MusicLibraryFixture{};
    libraryFixture.addTrack(library::test::TrackSpec{
      .title = "One",
      .artist = "ä",
      .credits = {{.name = "Änne", .kind = library::CreditKind::Conductor}},
    });
    libraryFixture.addTrack(library::test::TrackSpec{
      .title = "Two",
      .artist = "z",
      .credits = {{.name = "Zoe", .kind = library::CreditKind::Conductor}},
    });
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto germanPolicyRes = i18n::createIcuTextOrderingPolicy("de-DE");
    auto swedishPolicyRes = i18n::createIcuTextOrderingPolicy("sv-SE");
    REQUIRE(germanPolicyRes);
    REQUIRE(swedishPolicyRes);

    auto aliases = RecordingCompletionAliasPolicy{};
    auto completion = CompletionService{libraryFixture.library(), changes, nullptr, &aliases};
    completion.setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const>{std::move(*germanPolicyRes)});
    CHECK(pairs(completion.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"ä", 1}, {"z", 1}});
    CHECK(pairs(completion.valuesFor(TrackField::Conductor)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Änne", 1}, {"Zoe", 1}});
    constexpr auto kFields = std::array{TrackField::Artist, TrackField::Conductor};
    auto const aggregate = completion.aggregateValues({.fields = kFields});
    REQUIRE(aggregate.size() == 4);
    auto const aggregateBefore = sortedPairs(aggregate);
    auto const aliasCalls = aliases.callCount();
    REQUIRE(aliasCalls == 4);

    completion.setTextOrderingPolicy(std::shared_ptr<TextOrderingPolicy const>{std::move(*swedishPolicyRes)});
    CHECK(pairs(completion.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"z", 1}, {"ä", 1}});
    CHECK(pairs(completion.valuesFor(TrackField::Conductor)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Zoe", 1}, {"Änne", 1}});
    auto const aggregateAfter = completion.aggregateValues({.fields = kFields});
    CHECK(aggregateAfter.data() == aggregate.data());
    CHECK(sortedPairs(aggregateAfter) == aggregateBefore);
    CHECK(aliases.callCount() == aliasCalls);
  }

  TEST_CASE("CompletionService - equal locale keys fall back to raw NFC bytes")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .tags = {"ＡＢＣ"}});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Two", .tags = {"ABC"}});
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policyRes = i18n::createIcuTextOrderingPolicy("en-US");
    REQUIRE(policyRes);
    auto service = CompletionService{libraryFixture.library(), changes, policyRes->get()};

    CHECK(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{{"ABC", 1}, {"ＡＢＣ", 1}});
  }

  TEST_CASE("CompletionService - builds tag and custom-key vocabularies")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                library::test::TrackSpec{
                                                  .title = "One",
                                                  .tags = {"Rock", "Favorite"},
                                                  .customMetadata = {{"Mood", "Bright"}, {"ReplayGain", "-6"}},
                                                });
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{.title = "Two", .tags = {"Rock", "Live"}, .customMetadata = {{"Mood", "Dark"}}});

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};

    CHECK(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{
                                     {"Rock", 2},
                                     {"Favorite", 1},
                                     {"Live", 1},
                                   });
    CHECK(pairs(service.customKeys()) == std::vector<std::pair<std::string, std::uint32_t>>{
                                           {"Mood", 2},
                                           {"ReplayGain", 1},
                                         });
  }

  TEST_CASE("CompletionService - builds metadata value vocabularies for supported fields")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "One",
        .artist = "Bach",
        .album = "Goldberg",
        .albumArtist = "Glenn Gould",
        .genre = "Classical",
        .composer = "Bach",
        .work = "Variations",
        .movement = "Aria",
        .credits =
          {
            {.name = "Carlos Kleiber", .kind = library::CreditKind::Conductor},
            {.name = "Vienna Philharmonic", .kind = library::CreditKind::Ensemble},
            {.name = "Glenn Gould", .kind = library::CreditKind::Soloist},
          },
      });
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "Two",
        .artist = "Bach",
        .album = "Cello Suites",
        .albumArtist = "Yo-Yo Ma",
        .genre = "Classical",
        .composer = "Bach",
        .work = "Suites",
        .movement = "Prelude",
        .credits =
          {
            {.name = "Carlos Kleiber", .kind = library::CreditKind::Conductor},
            {.name = "Staatskapelle Dresden", .kind = library::CreditKind::Ensemble},
            {.name = "Yo-Yo Ma", .kind = library::CreditKind::Soloist},
          },
      });
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "Three",
        .artist = "Glass",
        .album = "Glassworks",
        .albumArtist = "Philip Glass",
        .genre = "Minimal",
        .composer = "Glass",
        .work = "Glassworks",
        .movement = "Opening",
        .credits =
          {
            {.name = "Michael Riesman", .kind = library::CreditKind::Conductor},
            {.name = "Philip Glass Ensemble", .kind = library::CreditKind::Ensemble},
            {.name = "Philip Glass", .kind = library::CreditKind::Soloist},
          },
      });

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};

    CHECK(pairs(service.valuesFor(TrackField::Artist)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                            {"Bach", 2},
                                                            {"Glass", 1},
                                                          });
    CHECK(pairs(service.valuesFor(TrackField::Album)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                           {"Cello Suites", 1},
                                                           {"Glassworks", 1},
                                                           {"Goldberg", 1},
                                                         });
    CHECK(pairs(service.valuesFor(TrackField::Work)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                          {"Glassworks", 1},
                                                          {"Suites", 1},
                                                          {"Variations", 1},
                                                        });
    CHECK(pairs(service.valuesFor(TrackField::Conductor)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                               {"Carlos Kleiber", 2},
                                                               {"Michael Riesman", 1},
                                                             });
    CHECK(pairs(service.valuesFor(TrackField::Ensemble)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                              {"Philip Glass Ensemble", 1},
                                                              {"Staatskapelle Dresden", 1},
                                                              {"Vienna Philharmonic", 1},
                                                            });
    CHECK(pairs(service.valuesFor(TrackField::Movement)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                              {"Aria", 1},
                                                              {"Opening", 1},
                                                              {"Prelude", 1},
                                                            });
    CHECK(pairs(service.valuesFor(TrackField::Soloist)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                             {"Glenn Gould", 1},
                                                             {"Philip Glass", 1},
                                                             {"Yo-Yo Ma", 1},
                                                           });

    CHECK(supportsTrackFieldValueCompletion(TrackField::Composer));
    CHECK(supportsTrackFieldValueCompletion(TrackField::Conductor));
    CHECK(supportsTrackFieldValueCompletion(TrackField::Ensemble));
    CHECK(supportsTrackFieldValueCompletion(TrackField::Movement));
    CHECK(supportsTrackFieldValueCompletion(TrackField::Soloist));
    CHECK_FALSE(supportsTrackFieldValueCompletion(TrackField::Title));
    CHECK_FALSE(supportsTrackFieldValueCompletion(TrackField::Year));
    CHECK(service.valuesFor(TrackField::Title).empty());
  }

  TEST_CASE("CompletionService - an unsupported field does not load the snapshot")
  {
    auto fixture = MusicLibraryFixture{};
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto service = CompletionService{fixture.library(), changes};
    REQUIRE(service.valuesFor(TrackField::Title).empty());

    fixture.addTrack(library::test::TrackSpec{.title = "Song", .artist = "Bach"});
    CHECK(pairs(service.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Bach", 1}});
  }

  TEST_CASE("CompletionService - a cold aggregate skips field ordering and unrelated aliases")
  {
    struct CountingOrder final : TextOrderingPolicy
    {
      Result<> makeSortKeyInto(std::string& output, std::string_view text) const override
      {
        ++calls;
        output = text;
        return {};
      }

      mutable std::atomic<std::size_t> calls{0};
    };

    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{
      .artist = "王菲",
      .album = "Excluded",
      .credits = {{.name = "王菲", .kind = library::CreditKind::Conductor}},
    });
    fixture.addTrack(library::test::TrackSpec{
      .artist = "Echo Set",
      .credits = {{.name = "周杰倫", .kind = library::CreditKind::Conductor}},
    });
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto order = CountingOrder{};
    auto aliases = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{fixture.library(), changes, &order, &aliases};
    constexpr auto kFields = std::array{TrackField::Artist, TrackField::Conductor};
    CHECK(sortedPairs(service.aggregateValues({.fields = kFields})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Echo Set", 1}, {"周杰倫", 1}, {"王菲", 2}});
    CHECK(order.calls.load() == 0);
    CHECK(aliases.callCount("Excluded") == 0);
    CHECK(aliases.callCount() == 3);

    CHECK(service.valuesFor(TrackField::Artist).size() == 2);
    CHECK(service.valuesFor(TrackField::Conductor).size() == 2);
    CHECK(order.calls.load() > 0);
    CHECK(aliases.callCount() == 3);
  }

  TEST_CASE("CompletionService - aggregates selected live track values and tags")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "Shared",
        .artist = "Shared",
        .album = "Excluded Album",
        .work = "Selected Work",
        .credits = {{.name = "Excluded Conductor", .kind = library::CreditKind::Conductor}},
        .tags = {"Shared", "Tag Only"},
      });
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "Other",
        .artist = "Shared",
        .album = "Another Excluded Album",
        .work = "Selected Work",
        .credits = {{.name = "Another Excluded Conductor", .kind = library::CreditKind::Conductor}},
        .tags = {"Tag Only"},
      });

    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};
    constexpr auto kFields = std::to_array({TrackField::Work, TrackField::Artist, TrackField::Title});

    CHECK(sortedPairs(service.aggregateValues({.fields = kFields, .includeTags = true})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{
            {"Other", 1},
            {"Selected Work", 2},
            {"Shared", 4},
            {"Tag Only", 2},
          });

    constexpr auto kTitlesOnly = std::to_array({TrackField::Title});
    CHECK(sortedPairs(service.aggregateValues({.fields = kTitlesOnly})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{
            {"Other", 1},
            {"Shared", 1},
          });
  }

  TEST_CASE("CompletionService - switching aggregate specs replaces fields and tags without leaking prior values")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{.title = "Song", .artist = "Artist", .album = "Record", .tags = {"Live"}});
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};
    constexpr auto kFields = std::array{TrackField::Title, TrackField::Artist};
    auto const spec = TrackValueVocabularySpec{.fields = kFields};
    auto const expected = std::vector<std::pair<std::string, std::uint32_t>>{{"Artist", 1}, {"Song", 1}};
    REQUIRE(sortedPairs(service.aggregateValues(spec)) == expected);

    SECTION("Different fields with the same count")
    {
      constexpr auto kOtherFields = std::array{TrackField::Title, TrackField::Album};
      CHECK(sortedPairs(service.aggregateValues({.fields = kOtherFields})) ==
            std::vector<std::pair<std::string, std::uint32_t>>{{"Record", 1}, {"Song", 1}});
    }

    SECTION("Same fields with tags")
    {
      CHECK(sortedPairs(service.aggregateValues({.fields = kFields, .includeTags = true})) ==
            std::vector<std::pair<std::string, std::uint32_t>>{{"Artist", 1}, {"Live", 1}, {"Song", 1}});
    }

    SECTION("Empty spec")
    {
      CHECK(service.aggregateValues({}).empty());
    }

    CHECK(sortedPairs(service.aggregateValues(spec)) == expected);
  }

  TEST_CASE("CompletionService - list edits and clean reads preserve aggregate entries and borrowed aliases")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Song", .artist = "王菲", .tags = {"Live"}});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, &policy};
    constexpr auto kFields = std::array{TrackField::Artist};
    auto const aggregate = service.aggregateValues({.fields = kFields});
    REQUIRE(aggregate.size() == 1);
    auto const aliases = aggregate.front().aliases;
    REQUIRE(aliasValues(aliases) == std::vector<std::string>{"wangfei"});

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    REQUIRE(commandsFixture.runTask(commandsFixture.commands().createListAsync(ListDraft{.name = "Favorites"})));
    CHECK(service.tags().size() == 1);
    auto const current = service.aggregateValues({.fields = kFields});
    REQUIRE(current.size() == 1);
    CHECK(current.data() == aggregate.data());
    CHECK(current.front().aliases.data() == aliases.data());
    CHECK(aliasValues(current.front().aliases) == std::vector<std::string>{"wangfei"});
  }

  TEST_CASE("QuickFilterMatcher - a zero limit skips synchronous alias derivation")
  {
    auto fixture = MusicLibraryFixture{};
    fixture.addTrack("周杰倫");
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{fixture.library(), changes, nullptr, &policy};
    auto matcher = QuickFilterMatcher{service};

    CHECK(matcher.complete("zhou", 0).empty());
    CHECK(policy.callCount("周杰倫") == 0);
    auto const matches = matcher.complete("zhou", 1);
    REQUIRE(matches.size() == 1);
    CHECK(matches.front().displayText == "周杰倫");
    CHECK(policy.callCount("周杰倫") == 1);
  }

  TEST_CASE("CompletionService - one snapshot alias record serves every materialized vocabulary")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{.title = "周杰倫", .artist = "周杰倫", .albumArtist = "周杰倫", .tags = {"周杰倫"}});
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{.title = "Other", .artist = "王菲", .albumArtist = "宇多田ヒカル", .tags = {"音乐"}});
    auto const changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, &policy};

    auto const artists = service.valuesFor(TrackField::Artist);
    auto const shared = std::ranges::find(artists, std::string_view{"周杰倫"}, &VocabularyEntry::value);
    REQUIRE(shared != artists.end());
    REQUIRE(aliasValues(shared->aliases) == std::vector<std::string>{"zhoujielun"});
    auto const* const borrowedAliasData = shared->aliases.data();

    REQUIRE_FALSE(service.valuesFor(TrackField::AlbumArtist).empty());
    REQUIRE_FALSE(service.tags().empty());
    CHECK(shared->aliases.data() == borrowedAliasData);
    CHECK(aliasValues(shared->aliases) == std::vector<std::string>{"zhoujielun"});

    constexpr auto kFirstAggregate = std::to_array({TrackField::Title, TrackField::Artist});
    auto aggregate = service.aggregateValues({.fields = kFirstAggregate, .includeTags = true});
    auto aggregateShared = std::ranges::find(aggregate, std::string_view{"周杰倫"}, &VocabularyEntry::value);
    REQUIRE(aggregateShared != aggregate.end());
    CHECK(aggregateShared->frequency == 3);
    CHECK(aliasValues(aggregateShared->aliases) == std::vector<std::string>{"zhoujielun"});

    constexpr auto kSecondAggregate = std::to_array({TrackField::AlbumArtist, TrackField::Artist});
    aggregate = service.aggregateValues({.fields = kSecondAggregate, .includeTags = true});
    aggregateShared = std::ranges::find(aggregate, std::string_view{"周杰倫"}, &VocabularyEntry::value);
    REQUIRE(aggregateShared != aggregate.end());
    CHECK(aggregateShared->frequency == 3);
    CHECK(policy.callCount("周杰倫") == 1);
  }

  TEST_CASE("CompletionService - sparse live dictionary ids preserve frequencies and alias borrows")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto transaction = library::test::writeTransaction(libraryFixture.library());

    for (std::size_t index = 0; index < 4096; ++index)
    {
      REQUIRE(library::test::physicalDictionary(transaction).intern(std::format("Retired {}", index)));
    }

    REQUIRE(transaction.commit());
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                                     library::test::TrackSpec{
                                                                       .title = "周杰倫",
                                                                       .artist = "周杰倫",
                                                                       .album = "周杰倫",
                                                                       .tags = {"周杰倫"},
                                                                       .customMetadata = {{"音乐", "Value"}},
                                                                     });
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, &policy};
    auto const artists = service.valuesFor(TrackField::Artist);
    REQUIRE(artists.size() == 1);
    auto const* const borrowedAliases = artists.front().aliases.data();
    REQUIRE(service.tags().size() == 1);
    CHECK(service.tags().front().aliases.data() == borrowedAliases);
    constexpr auto kFields = std::to_array({TrackField::Title, TrackField::Artist, TrackField::Album});
    auto aggregate = service.aggregateValues({.fields = kFields, .includeTags = true});
    REQUIRE(aggregate.size() == 1);
    CHECK(aggregate.front().value == "周杰倫");
    CHECK(aggregate.front().frequency == 4);
    CHECK(aggregate.front().aliases.data() == borrowedAliases);
    REQUIRE(service.customKeys().size() == 1);
    CHECK(aliasValues(service.customKeys().front().aliases) == std::vector<std::string>{"yinle"});
    CHECK(aliasValues(artists.front().aliases) == std::vector<std::string>{"zhoujielun"});
    CHECK(policy.callCount("周杰倫") == 1);
    CHECK(policy.callCount("Retired 4095") == 0);

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    REQUIRE(commandsFixture.updateMetadata(std::array{trackId}, MetadataPatch{.optArtist = "王菲"}));
    aggregate = service.aggregateValues({.fields = kFields, .includeTags = true});
    CHECK(sortedPairs(aggregate) == std::vector<std::pair<std::string, std::uint32_t>>{{"周杰倫", 3}, {"王菲", 1}});
    auto const updatedArtists = service.valuesFor(TrackField::Artist);
    REQUIRE(updatedArtists.size() == 1);
    CHECK(aliasValues(updatedArtists.front().aliases) == std::vector<std::string>{"wangfei"});

    REQUIRE(commandsFixture.runTask(commandsFixture.commands().deleteTrackAsync(trackId)));
    CHECK(service.aggregateValues({.fields = kFields, .includeTags = true}).empty());
    CHECK(service.tags().empty());
    CHECK(service.customKeys().empty());
    CHECK(service.valuesFor(TrackField::Artist).empty());

    commandsFixture.addTrack(library::test::TrackSpec{
      .title = "Later",
      .artist = "王菲",
      .album = "音乐",
      .tags = {"王菲"},
      .customMetadata = {{"王菲", "Value"}},
    });
    CHECK(sortedPairs(service.aggregateValues({.fields = kFields, .includeTags = true})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Later", 1}, {"王菲", 2}, {"音乐", 1}});
    auto const newArtists = service.valuesFor(TrackField::Artist);
    REQUIRE(newArtists.size() == 1);
    CHECK(aliasValues(newArtists.front().aliases) == std::vector<std::string>{"wangfei"});
    REQUIRE(service.customKeys().size() == 1);
    CHECK(service.customKeys().front().aliases.data() == newArtists.front().aliases.data());
    CHECK(policy.callCount("王菲") == 2);
  }

  TEST_CASE("CompletionService - credit names and roles retain aliases alongside tags and custom keys after insertion")
  {
    class SelectiveAliasPolicy final : public RecordingCompletionAliasPolicy
    {
    public:
      bool canHaveAliases(std::string_view const text) const noexcept override { return text != "Literal Only"; }
    };

    auto fixture = MusicLibraryFixture{};
    fixture.addTrack(library::test::TrackSpec{
      .credits = {{.name = "王菲", .kind = library::CreditKind::Soloist, .role = "Echo Set"}},
      .tags = {"Literal Only", "周杰倫"},
      .customMetadata = {{"音乐", "Value"}},
    });
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto policy = SelectiveAliasPolicy{};
    auto service = CompletionService{fixture.library(), changes, nullptr, &policy};
    auto const checkSnapshot = [&](std::uint32_t const tagFrequency)
    {
      CAPTURE(tagFrequency);
      CHECK(sortedPairs(service.tags()) ==
            std::vector<std::pair<std::string, std::uint32_t>>{{"Literal Only", tagFrequency}, {"周杰倫", 1}});
      auto const names = service.creditNames(library::CreditKind::Soloist);
      auto const roles = service.creditRoles();
      auto const keys = service.customKeys();
      REQUIRE(names.size() == 1);
      REQUIRE(roles.size() == 1);
      REQUIRE(keys.size() == 1);
      CHECK(aliasValues(names.front().aliases) == std::vector<std::string>{"wangfei"});
      CHECK(aliasValues(roles.front().aliases) == std::vector<std::string>{"echoes"});
      CHECK(aliasValues(keys.front().aliases) == std::vector<std::string>{"yinle"});
      CHECK(policy.callCount("王菲") == 1);
      CHECK(policy.callCount("Echo Set") == 1);
      CHECK(policy.callCount("音乐") == 1);
      CHECK(policy.callCount("周杰倫") == 1);
      CHECK(policy.callCount("Literal Only") == 0);
    };

    checkSnapshot(1);
    addTrackAndPublish(fixture.library(), changes, library::test::TrackSpec{.tags = {"Literal Only"}});
    checkSnapshot(2);
  }

  TEST_CASE("CompletionService - widely separated live IDs keep independent votes across 256 tracks")
  {
    auto fixture = MusicLibraryFixture{};
    auto transaction = library::test::writeTransaction(fixture.library());
    REQUIRE(library::test::physicalDictionary(transaction).intern("Earlier"));

    for (std::size_t index = 1; index < 512; ++index)
    {
      REQUIRE(library::test::physicalDictionary(transaction)
                .intern(index == 256 ? "Later" : std::format("Retired {}", index)));
    }

    REQUIRE(library::test::physicalDictionary(transaction).intern("Echo Set"));
    auto const track = library::test::TrackSpec{
      .title = "Later",
      .artist = "Later",
      .credits =
        {
          {.name = "Earlier", .kind = library::CreditKind::Conductor, .role = "Earlier"},
          {.name = "Later", .kind = library::CreditKind::Conductor, .role = "Echo Set"},
          {.name = "Echo Set", .kind = library::CreditKind::Soloist, .role = "Later"},
          {.name = "Later", .kind = library::CreditKind::Soloist, .role = "Echo Set"},
        },
      .tags = {"Earlier", "Echo Set", "Later"},
    };
    REQUIRE(transaction.apply(
      [&](library::LibraryWrite& write) -> Result<>
      {
        for (std::size_t index = 0; index < 254; ++index)
        {
          library::test::addTrack(fixture.library(),
                                  write,
                                  library::test::TrackSpec{.title = "Later",
                                                           .artist = "Earlier",
                                                           .credits = {{.name = "Earlier", .role = "Later"}},
                                                           .uri = std::format("track-{}.flac", index)});
        }

        library::test::addTrack(fixture.library(), write, track);
        return {};
      }));
    REQUIRE(transaction.commit());
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{fixture.library(), changes, nullptr, &policy};

    CHECK(pairs(service.creditNames()) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Earlier", 255}, {"Echo Set", 1}, {"Later", 1}});
    CHECK(pairs(service.creditRoles()) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Later", 255}, {"Earlier", 1}, {"Echo Set", 1}});
    constexpr auto kFields = std::array{TrackField::Title, TrackField::Artist, TrackField::Conductor};
    CHECK(sortedPairs(service.aggregateValues({.fields = kFields, .includeTags = true})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Earlier", 256}, {"Echo Set", 1}, {"Later", 258}});
    REQUIRE(policy.callCount("Echo Set") == 1);
    REQUIRE(policy.callCount("Earlier") == 1);

    addTrackAndPublish(fixture.library(), changes, track);
    CHECK(pairs(service.creditNames()) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Earlier", 256}, {"Echo Set", 2}, {"Later", 2}});
    CHECK(pairs(service.creditRoles()) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Later", 256}, {"Earlier", 2}, {"Echo Set", 2}});
    CHECK(sortedPairs(service.aggregateValues({.fields = kFields, .includeTags = true})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Earlier", 258}, {"Echo Set", 2}, {"Later", 262}});
    auto const tags = service.tags();
    auto const echo = std::ranges::find(tags, std::string_view{"Echo Set"}, &VocabularyEntry::value);
    REQUIRE(echo != tags.end());
    CHECK(pairs(tags) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Earlier", 2}, {"Echo Set", 2}, {"Later", 2}});
    CHECK(aliasValues(echo->aliases) == std::vector<std::string>{"echoes"});
    CHECK(policy.callCount("Earlier") == 1);
    CHECK(policy.callCount("Echo Set") == 1);
  }

  TEST_CASE("CompletionService - snapshot invalidation retires stale aliases")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .artist = "周杰倫"});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, &policy};

    auto artists = service.valuesFor(TrackField::Artist);
    REQUIRE(artists.size() == 1);
    REQUIRE(aliasValues(artists.front().aliases) == std::vector<std::string>{"zhoujielun"});

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    REQUIRE(commandsFixture.updateMetadata(std::array{trackId}, MetadataPatch{.optArtist = "王菲"}));

    artists = service.valuesFor(TrackField::Artist);
    REQUIRE(artists.size() == 1);
    CHECK(artists.front().value == "王菲");
    CHECK(aliasValues(artists.front().aliases) == std::vector<std::string>{"wangfei"});
    CHECK(policy.callCount("周杰倫") == 1);
    CHECK(policy.callCount("王菲") == 1);
  }

  TEST_CASE("CompletionService - one library snapshot serves every vocabulary until insertion or reset publication")
  {
    auto const resetOnly = GENERATE(false, true);
    CAPTURE(resetOnly);
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                library::test::TrackSpec{
                                                  .title = "First Title",
                                                  .artist = "First Artist",
                                                  .work = "First Work",
                                                  .tags = {"First Tag"},
                                                  .customMetadata = {{"First Key", "Value"}},
                                                });
    auto const baselineRevision = [&]
    {
      auto const transaction = libraryFixture.library().readTransaction();
      return libraryFixture.library().libraryRevision(transaction);
    }();
    auto changesExecutor = ManualExecutor{};
    auto changes = LibraryChanges{changesExecutor, baselineRevision, "test-library"};
    auto service = CompletionService{libraryFixture.library(), changes};
    constexpr auto kAggregateFields = std::to_array({TrackField::Title, TrackField::Artist, TrackField::Work});

    REQUIRE(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{{"First Tag", 1}});

    auto asyncRuntime = async::Runtime{changesExecutor};
    auto const writeLane = LibraryWriteLane{
      asyncRuntime.callbackExecutor(), library::test::requireWritableLibrary(libraryFixture.library()), changes};
    auto task = executeInteractiveMutationAsync(
      writeLane.captureSubmission(),
      [&libraryFixture, resetOnly](library::LibraryWrite& write) -> Result<OperationOutcome<TrackId>>
      {
        auto const trackId = library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                                         write,
                                                                         library::test::TrackSpec{
                                                                           .title = "Second Title",
                                                                           .artist = "Second Artist",
                                                                           .work = "Second Work",
                                                                           .tags = {"Second Tag"},
                                                                           .customMetadata = {{"Second Key", "Value"}},
                                                                         });
        return Changed<TrackId>{
          .value = trackId,
          .changeSet =
            resetOnly ? LibraryChangeSet{.libraryReset = true} : LibraryChangeSet{.tracksInserted = {trackId}},
        };
      });
    auto future = asyncRuntime.spawn(std::move(task));
    changesExecutor.checkQueued();

    // Storage is committed, but publication is still queued. Every vocabulary
    // must keep using the same already-built snapshot until phase two arrives.

    CHECK(pairs(service.customKeys()) == std::vector<std::pair<std::string, std::uint32_t>>{{"First Key", 1}});
    CHECK(pairs(service.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"First Artist", 1}});
    CHECK(pairs(service.valuesFor(TrackField::Work)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"First Work", 1}});
    CHECK(sortedPairs(service.aggregateValues({.fields = kAggregateFields, .includeTags = true})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{
            {"First Artist", 1},
            {"First Tag", 1},
            {"First Title", 1},
            {"First Work", 1},
          });

    changesExecutor.runUntilIdle();
    auto executionRes = future.get();
    REQUIRE(executionRes);
    REQUIRE(executionRes->value != kInvalidTrackId);

    CHECK(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{
                                     {"First Tag", 1},
                                     {"Second Tag", 1},
                                   });
    CHECK(pairs(service.customKeys()) == std::vector<std::pair<std::string, std::uint32_t>>{
                                           {"First Key", 1},
                                           {"Second Key", 1},
                                         });
    CHECK(pairs(service.valuesFor(TrackField::Artist)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                            {"First Artist", 1},
                                                            {"Second Artist", 1},
                                                          });
    CHECK(pairs(service.valuesFor(TrackField::Work)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                          {"First Work", 1},
                                                          {"Second Work", 1},
                                                        });
    CHECK(sortedPairs(service.aggregateValues({.fields = kAggregateFields, .includeTags = true})) ==
          std::vector<std::pair<std::string, std::uint32_t>>{
            {"First Artist", 1},
            {"First Tag", 1},
            {"First Title", 1},
            {"First Work", 1},
            {"Second Artist", 1},
            {"Second Tag", 1},
            {"Second Title", 1},
            {"Second Work", 1},
          });
  }

  TEST_CASE("CompletionService - Quick invalidation follows track changes independently of preparation",
            "[concurrency]")
  {
    auto fixture = MusicLibraryFixture{};
    auto const original = fixture.addTrack("Blue Moon");
    auto publication = ManualExecutor{};
    auto changes = makeLibraryChanges(publication, fixture.library());
    auto executor = ManualExecutor{};
    auto runtime = async::Runtime{executor, 1};
    auto service = CompletionService{fixture.library(), changes, nullptr, nullptr, &runtime};
    service.enableQuickPreparation(nullptr);
    auto matcher = QuickFilterMatcher{service};
    auto const query = [&] { return matcher.query("blue", 8); };
    auto matches = query();
    auto const ready = service.onQuickReady([&] { matches = query(); });
    std::size_t invalidations = 0;
    auto const invalidated = service.onQuickInvalidated(
      [&]
      {
        ++invalidations;
        matches = query();
      });
    auto const checkRefresh = [&](std::size_t expectedCount, std::initializer_list<std::string_view> expected)
    {
      CAPTURE(expectedCount, expected);
      REQUIRE(invalidations == expectedCount);
      REQUIRE(matches.status.isPending());
      CHECK(matches.items.empty());
      REQUIRE(executor.tryDrainUntil([&] { return !matches.status.isPending(); }));
      CHECK(matches.status.isDefinitive());
      CHECK(std::ranges::equal(matches.items, expected, {}, &CompletionItem::displayText));
    };
    checkRefresh(0, {"Blue Moon"});

    auto const inserted = fixture.addTrack("Blue Sky");
    auto const insertedRevision = fixture.library().libraryRevision(fixture.library().readTransaction());
    LibraryChangesAccess::publish(changes, {.libraryRevision = insertedRevision, .tracksInserted = {inserted}});
    REQUIRE(publication.tryRunOne());
    checkRefresh(1, {"Blue Moon", "Blue Sky"});

    auto commands = LibraryCommandsFixture{fixture.library(), changes, publication};
    REQUIRE(commands.runTask(commands.commands().createListAsync(ListDraft{.name = "Favorites"})));
    REQUIRE(changes.appliedRevision() == insertedRevision + 1);
    CHECK(invalidations == 1);

    REQUIRE(commands.updateMetadata(std::array{inserted}, MetadataPatch{.optTitle = "Blue Dawn"}));
    checkRefresh(2, {"Blue Dawn", "Blue Moon"});

    REQUIRE(commands.runTask(commands.commands().deleteTrackAsync(inserted)));
    checkRefresh(3, {"Blue Moon"});

    service.stopQuickPreparation();
    REQUIRE(commands.runTask(commands.commands().deleteTrackAsync(original)));
    CHECK(invalidations == 4);
  }

  TEST_CASE("CompletionService - queued reset invalidation outlives the service but not the subscription")
  {
    auto fixture = MusicLibraryFixture{};
    auto executor = ManualExecutor{};
    auto changes = makeLibraryChanges(executor, fixture.library());
    auto servicePtr = std::make_unique<CompletionService>(fixture.library(), changes);
    auto notified = std::vector<std::string>{};
    auto const live = servicePtr->onQuickInvalidated([&] { notified.emplace_back("live"); });
    auto retired = servicePtr->onQuickInvalidated([&] { notified.emplace_back("retired"); });

    fixture.addTrack("New track");
    auto const revision = fixture.library().libraryRevision(fixture.library().readTransaction());
    LibraryChangesAccess::publish(changes, {.libraryRevision = revision, .libraryReset = true});
    servicePtr.reset();
    retired.reset();

    REQUIRE(executor.tryRunOne());
    CHECK(notified == std::vector<std::string>{"live"});
  }

  TEST_CASE("CompletionService - invalidates aggregate values for every track change kind")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const originalId = library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Original", .artist = "Original Artist"});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};
    constexpr auto kFields = std::to_array({TrackField::Title, TrackField::Artist});
    auto const vocabulary = [&] { return sortedPairs(service.aggregateValues({.fields = kFields})); };

    REQUIRE(vocabulary() == std::vector<std::pair<std::string, std::uint32_t>>{
                              {"Original", 1},
                              {"Original Artist", 1},
                            });

    SECTION("Insertion")
    {
      addTrackAndPublish(
        libraryFixture.library(), changes, library::test::TrackSpec{.title = "Inserted", .artist = "Inserted Artist"});

      CHECK(vocabulary() == std::vector<std::pair<std::string, std::uint32_t>>{
                              {"Inserted", 1},
                              {"Inserted Artist", 1},
                              {"Original", 1},
                              {"Original Artist", 1},
                            });
    }

    SECTION("Mutation")
    {
      auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
      REQUIRE(commandsFixture.updateMetadata(std::array{originalId}, MetadataPatch{.optTitle = "Changed"}));

      CHECK(vocabulary() == std::vector<std::pair<std::string, std::uint32_t>>{
                              {"Changed", 1},
                              {"Original Artist", 1},
                            });
    }

    SECTION("Deletion")
    {
      auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
      REQUIRE(commandsFixture.runTask(commandsFixture.commands().deleteTrackAsync(originalId)));
      CHECK(vocabulary().empty());
    }

    SECTION("Library reset")
    {
      addTrackAndPublishReset(
        libraryFixture.library(), changes, library::test::TrackSpec{.title = "Reset", .artist = "Reset Artist"});

      CHECK(vocabulary() == std::vector<std::pair<std::string, std::uint32_t>>{
                              {"Original", 1},
                              {"Original Artist", 1},
                              {"Reset", 1},
                              {"Reset Artist", 1},
                            });
    }
  }

  TEST_CASE("CompletionService - invalidates tag snapshots on track mutation")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "One", .tags = {"Rock"}});

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};

    CHECK(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{{"Rock", 1}});

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const tagsToAdd = std::array{std::string{"Jazz"}};
    auto const editRes = commandsFixture.editTags(std::array{trackId}, tagsToAdd, {});
    REQUIRE(editRes);
    CHECK_FALSE(editRes->changes.empty());

    CHECK(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{
                                     {"Jazz", 1},
                                     {"Rock", 1},
                                   });
  }

  TEST_CASE("CompletionService - invalidates metadata value vocabularies on track mutation")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "One",
        .artist = "Bach",
        .album = "Goldberg",
        .work = "Variations",
        .credits = {{.name = "Carlos Kleiber", .kind = library::CreditKind::Conductor}},
      });

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};

    CHECK(pairs(service.valuesFor(TrackField::Artist)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                            {"Bach", 1},
                                                          });
    CHECK(pairs(service.valuesFor(TrackField::Album)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                           {"Goldberg", 1},
                                                         });
    CHECK(pairs(service.valuesFor(TrackField::Work)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                          {"Variations", 1},
                                                        });
    CHECK(pairs(service.valuesFor(TrackField::Conductor)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                               {"Carlos Kleiber", 1},
                                                             });

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const updateRes = commandsFixture.updateMetadata(
      std::array{trackId},
      MetadataPatch{
        .optArtist = "Glass",
        .optAlbum = "Glassworks",
        .optWork = "Etudes",
        .optCredits =
          CreditReplacement{
            .kinds = 1,
            .entries = {{.name = "Michael Riesman", .kind = library::CreditKind::Conductor}},
          },
      });
    REQUIRE(updateRes);
    CHECK_FALSE(updateRes->changes.empty());

    CHECK(pairs(service.valuesFor(TrackField::Artist)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                            {"Glass", 1},
                                                          });
    CHECK(pairs(service.valuesFor(TrackField::Album)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                           {"Glassworks", 1},
                                                         });
    CHECK(pairs(service.valuesFor(TrackField::Work)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                          {"Etudes", 1},
                                                        });
    CHECK(pairs(service.valuesFor(TrackField::Conductor)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                               {"Michael Riesman", 1},
                                                             });
  }

  TEST_CASE("CompletionService - deleting the last contributor removes every cached vocabulary value")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(),
      library::test::TrackSpec{
        .title = "Only Track",
        .artist = "Only Artist",
        .album = "Only Album",
        .albumArtist = "Only Album Artist",
        .genre = "Only Genre",
        .composer = "Only Composer",
        .work = "Only Work",
        .movement = "Only Movement",
        .credits =
          {
            {.name = "Only Conductor", .kind = library::CreditKind::Conductor},
            {.name = "Only Ensemble", .kind = library::CreditKind::Ensemble},
            {.name = "Only Soloist", .kind = library::CreditKind::Soloist},
            {.name = "Only Performer", .role = "Only Role"},
          },
        .tags = {"Only Tag"},
        .customMetadata = {{"Only Key", "Value"}},
      });

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto service = CompletionService{libraryFixture.library(), changes};
    constexpr auto kValueFields = std::to_array({
      TrackField::Artist,
      TrackField::Album,
      TrackField::AlbumArtist,
      TrackField::Genre,
      TrackField::Composer,
      TrackField::Conductor,
      TrackField::Ensemble,
      TrackField::Work,
      TrackField::Movement,
      TrackField::Soloist,
    });

    REQUIRE_FALSE(service.tags().empty());
    REQUIRE_FALSE(service.customKeys().empty());
    REQUIRE_FALSE(service.creditNames().empty());
    REQUIRE_FALSE(service.creditRoles().empty());
    REQUIRE_FALSE(service.creditNames(library::CreditKind::Performer).empty());

    for (auto const field : kValueFields)
    {
      REQUIRE_FALSE(service.valuesFor(field).empty());
    }

    REQUIRE(commandsFixture.runTask(commandsFixture.commands().deleteTrackAsync(trackId)));

    CHECK(service.tags().empty());
    CHECK(service.customKeys().empty());
    CHECK(service.creditNames().empty());
    CHECK(service.creditRoles().empty());
    CHECK(service.creditNames(library::CreditKind::Performer).empty());

    for (auto const field : kValueFields)
    {
      CHECK(service.valuesFor(field).empty());
    }
  }

  TEST_CASE("CompletionService - insertion and reset changes invalidate every vocabulary kind")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};

    REQUIRE(service.tags().empty());
    REQUIRE(service.customKeys().empty());
    REQUIRE(service.valuesFor(TrackField::Artist).empty());
    REQUIRE(service.valuesFor(TrackField::Work).empty());

    bool libraryReset = false;

    SECTION("Track insertion")
    {
      libraryReset = false;
    }

    SECTION("Library reset")
    {
      libraryReset = true;
    }

    auto const spec = library::test::TrackSpec{
      .title = "Added",
      .artist = "Added Artist",
      .work = "Added Work",
      .tags = {"Added Tag"},
      .customMetadata = {{"Added Key", "Value"}},
    };

    if (libraryReset)
    {
      addTrackAndPublishReset(libraryFixture.library(), changes, spec);
    }
    else
    {
      addTrackAndPublish(libraryFixture.library(), changes, spec);
    }

    CHECK(pairs(service.tags()) == std::vector<std::pair<std::string, std::uint32_t>>{{"Added Tag", 1}});
    CHECK(pairs(service.customKeys()) == std::vector<std::pair<std::string, std::uint32_t>>{{"Added Key", 1}});
    CHECK(pairs(service.valuesFor(TrackField::Artist)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Added Artist", 1}});
    CHECK(pairs(service.valuesFor(TrackField::Work)) ==
          std::vector<std::pair<std::string, std::uint32_t>>{{"Added Work", 1}});
  }

  TEST_CASE("CompletionService - lazily rebuilds one dirty snapshot before deriving field values")
  {
    auto libraryFixture = MusicLibraryFixture{};
    auto const trackId = library::test::addTrackWithUniqueFixtureUri(libraryFixture.library(),
                                                                     library::test::TrackSpec{
                                                                       .title = "One",
                                                                       .artist = "Bach",
                                                                       .album = "Goldberg",
                                                                       .genre = "Classical",
                                                                       .work = "Variations",
                                                                     });

    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto service = CompletionService{libraryFixture.library(), changes};

    CHECK(pairs(service.valuesFor(TrackField::Artist)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                            {"Bach", 1},
                                                          });
    CHECK(pairs(service.valuesFor(TrackField::Album)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                           {"Goldberg", 1},
                                                         });
    CHECK(pairs(service.valuesFor(TrackField::Genre)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                           {"Classical", 1},
                                                         });
    CHECK(pairs(service.valuesFor(TrackField::Work)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                          {"Variations", 1},
                                                        });

    auto commandsFixture = LibraryCommandsFixture{libraryFixture.library(), changes};
    auto const updateRes = commandsFixture.updateMetadata(std::array{trackId},
                                                          MetadataPatch{
                                                            .optArtist = "Glass",
                                                            .optAlbum = "Glassworks",
                                                            .optWork = "Etudes",
                                                          });
    REQUIRE(updateRes);
    CHECK_FALSE(updateRes->changes.empty());

    CHECK(pairs(service.valuesFor(TrackField::Work)) == std::vector<std::pair<std::string, std::uint32_t>>{
                                                          {"Etudes", 1},
                                                        });

    CHECK(pairs(service.valuesFor(TrackField::Composer)).empty());
    CHECK(pairs(service.valuesFor(TrackField::Title)).empty());
  }

  TEST_CASE("CompletionService - starts empty when owned by CoreRuntime")
  {
    auto const tempDir = ao::test::TempDir{};
    auto ownerPtr = makeStateOnlyRuntime(tempDir);

    CHECK(ownerPtr->runtime().completion().tags().empty());
  }

  TEST_CASE("CompletionService - embedded NUL leaves the original text and unrelated ICU spellings available")
  {
    auto fixture = MusicLibraryFixture{};
    auto const withNul = std::string{"周\0杰", 7};
    fixture.addTrack(library::test::TrackSpec{.title = withNul, .artist = "周杰倫"});
    auto const changes = makeStateOnlyLibraryChanges(fixture.library());
    auto const policyPtr = i18n::createIcuCompletionAliasPolicy();
    auto service = CompletionService{fixture.library(), changes, nullptr, policyPtr.get()};
    constexpr auto kFields = std::array{TrackField::Title, TrackField::Artist};
    auto const aggregate = service.aggregateValues({.fields = kFields});
    REQUIRE(aggregate.size() == 2);
    auto const literal = std::ranges::find(aggregate, withNul, &VocabularyEntry::value);
    REQUIRE(literal != aggregate.end());
    CHECK(literal->aliases.empty());
    auto const artist = std::ranges::find(aggregate, std::string_view{"周杰倫"}, &VocabularyEntry::value);
    REQUIRE(artist != aggregate.end());
    CHECK(aliasValues(artist->aliases) == std::vector<std::string>{"zhoujielun"});
  }

  TEST_CASE("CompletionService - replacing a long title retires its cached empty alias result")
  {
    auto fixture = MusicLibraryFixture{};
    auto const longTitle = std::string(60000, 'x') + "é";
    auto const id = library::test::addTrackWithUniqueFixtureUri(
      fixture.library(), library::test::TrackSpec{.title = longTitle, .artist = "周杰倫"});
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes};
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{fixture.library(), changes, nullptr, &policy};
    constexpr auto kFields = std::array{TrackField::Title, TrackField::Artist};
    REQUIRE(service.aggregateValues({.fields = kFields}).size() == 2);
    REQUIRE(policy.callCount(longTitle) == 1);
    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optAlbum = "Other"}));
    REQUIRE(service.aggregateValues({.fields = kFields}).size() == 2);
    CHECK(policy.callCount(longTitle) == 1);
    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "Short"}));
    REQUIRE(service.tags().empty());
    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = longTitle}));
    REQUIRE(service.aggregateValues({.fields = kFields}).size() == 2);
    CHECK(policy.callCount(longTitle) == 2);
    CHECK(policy.callCount("周杰倫") == 1);
  }

  TEST_CASE("CompletionService - resolved aliases survive snapshot rebuilds without re-derivation")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "音乐", .artist = "周杰倫"});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, &policy};
    constexpr auto kFields = std::to_array({TrackField::Title, TrackField::Artist});

    auto aggregate = service.aggregateValues({.fields = kFields});
    auto const findValue = [](std::span<VocabularyEntry const> const entries, std::string_view const value)
    { return std::ranges::find(entries, value, &VocabularyEntry::value); };
    auto const aggArtist = findValue(aggregate, "周杰倫");
    auto const aggTitle = findValue(aggregate, "音乐");
    REQUIRE(aggArtist != aggregate.end());
    REQUIRE(aggTitle != aggregate.end());
    CHECK(aliasValues(aggArtist->aliases) == std::vector<std::string>{"zhoujielun"});
    CHECK(aliasValues(aggTitle->aliases) == std::vector<std::string>{"yinle"});
    CHECK(policy.callCount("周杰倫") == 1);
    CHECK(policy.callCount("音乐") == 1);

    addTrackAndPublish(
      libraryFixture.library(), changes, library::test::TrackSpec{.title = "Unrelated", .artist = "周杰倫"});
    aggregate = service.aggregateValues({.fields = kFields});
    CHECK(findValue(aggregate, "Unrelated") != aggregate.end());
    auto const artistAfter = findValue(aggregate, "周杰倫");
    auto const titleAfter = findValue(aggregate, "音乐");
    REQUIRE(artistAfter != aggregate.end());
    REQUIRE(titleAfter != aggregate.end());
    CHECK(artistAfter->frequency == 2);
    CHECK(aliasValues(artistAfter->aliases) == std::vector<std::string>{"zhoujielun"});
    CHECK(aliasValues(titleAfter->aliases) == std::vector<std::string>{"yinle"});
    CHECK(policy.callCount("周杰倫") == 1);
    CHECK(policy.callCount("音乐") == 1);
  }

  TEST_CASE("CompletionService - swapping title and artist preserves each original's aliases")
  {
    auto fixture = MusicLibraryFixture{};
    auto const id =
      fixture.addTrack(library::test::TrackSpec{.title = "Echo Set", .artist = "音乐", .album = "Unrequested"});
    auto changes = makeStateOnlyLibraryChanges(fixture.library());
    auto commands = LibraryCommandsFixture{fixture.library(), changes};
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{fixture.library(), changes, nullptr, &policy};
    constexpr auto kTitles = std::array{TrackField::Title};
    auto titles = service.aggregateValues({.fields = kTitles});
    auto artists = service.valuesFor(TrackField::Artist);
    REQUIRE(titles.size() == 1);
    REQUIRE(artists.size() == 1);
    REQUIRE(aliasValues(titles.front().aliases) == std::vector<std::string>{"echoes"});
    REQUIRE(aliasValues(artists.front().aliases) == std::vector<std::string>{"yinle"});

    REQUIRE(commands.updateMetadata(std::array{id}, MetadataPatch{.optTitle = "音乐", .optArtist = "Echo Set"}));
    titles = service.aggregateValues({.fields = kTitles});
    artists = service.valuesFor(TrackField::Artist);
    REQUIRE(pairs(titles) == std::vector<std::pair<std::string, std::uint32_t>>{{"音乐", 1}});
    REQUIRE(pairs(artists) == std::vector<std::pair<std::string, std::uint32_t>>{{"Echo Set", 1}});
    CHECK(aliasValues(titles.front().aliases) == std::vector<std::string>{"yinle"});
    CHECK(aliasValues(artists.front().aliases) == std::vector<std::string>{"echoes"});
    CHECK(policy.callCount("音乐") == 1);
    CHECK(policy.callCount("Echo Set") == 1);
    CHECK(policy.callCount("Unrequested") == 0);
  }

  TEST_CASE("CompletionService - custom alias policy derives ASCII title and dictionary aliases across reset")
  {
    auto libraryFixture = MusicLibraryFixture{};
    library::test::addTrackWithUniqueFixtureUri(
      libraryFixture.library(), library::test::TrackSpec{.title = "Echo Set", .artist = {}});
    auto changes = makeStateOnlyLibraryChanges(libraryFixture.library());
    auto policy = RecordingCompletionAliasPolicy{};
    auto service = CompletionService{libraryFixture.library(), changes, nullptr, &policy};
    constexpr auto kFields = std::to_array({TrackField::Title, TrackField::Artist});
    auto const titles = service.aggregateValues({.fields = kFields});
    REQUIRE(titles.size() == 1);
    CHECK(aliasValues(titles.front().aliases) == std::vector<std::string>{"echoes"});

    addTrackAndPublishReset(
      libraryFixture.library(), changes, library::test::TrackSpec{.title = "Echo Set", .artist = "Echo Set"});
    auto const artists = service.valuesFor(TrackField::Artist);
    REQUIRE(artists.size() == 1);
    CHECK(aliasValues(artists.front().aliases) == std::vector<std::string>{"echoes"});
    auto const aggregate = service.aggregateValues({.fields = kFields});
    REQUIRE(aggregate.size() == 1);
    CHECK(aggregate.front().frequency == 3);
    CHECK(aliasValues(aggregate.front().aliases) == std::vector<std::string>{"echoes"});
    CHECK(policy.callCount("Echo Set") == 1);
  }
} // namespace ao::rt::test
